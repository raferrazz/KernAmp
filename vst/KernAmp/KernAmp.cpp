// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Andre Zaiats (Zamphenom)
// Copyright (C) 2026 KernAmp contributors (modifications)
//
// This program is free software: you can redistribute it and/or modify it under
// the terms of the GNU General Public License as published by the Free Software
// Foundation, either version 3 of the License, or (at your option) any later
// version.
//
// This program is distributed in the hope that it will be useful, but WITHOUT
// ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
// FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License along with
// this program. If not, see <https://www.gnu.org/licenses/>.

#include "KernAmp.h"
#include "update/FirmwareImport.h"
#include "panel/MidiAssign.h"
#ifdef KERNAMP_RIGMANAGER_NET
#include "net/RmLink.h"   // Rig Manager over the network (not on Windows yet: BSD sockets)
#else
namespace kernamp { class RmLink {}; }
#endif

#include <fstream>

// generated from resources/fonts (CMakeLists.txt): the UI font, for when the resource lookup fails
extern const unsigned char* const kUiFontData;
extern const int kUiFontSize;
#include "IPlug_include_in_plug_src.h"
#include "IControls.h"
#include "IVNumberBoxControl.h"
#include "IVSpectrumAnalyzerControl.h"
#include "panel/TouchPanel.h"
#include "panel/TouchSettings.h"


#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#endif

#if defined(APP_API) && defined(_WIN32)
#include "IPlugAPP_host.h"   // the app host: the chrome metrics are registered with it (OnUIOpen)
extern HWND gHWND;   // the standalone app's main window (iPlug2's IPlugAPP_main.cpp)
#endif

// ---- constants -------------------------------------------------------------

static constexpr double kDspSampleRate = 44100.0;   // fixed internal DSP rate
// The app (Windows) draws its own title bar into the canvas (panel/AppChrome.h): the canvas is
// 34 logical units taller there; in a DAW build nothing changes. Everything that sizes the
// canvas / window uses these instead of PLUG_WIDTH / PLUG_HEIGHT directly.
#if defined(APP_API) && defined(_WIN32)
constexpr int kCanvasH = PLUG_HEIGHT + (int)kernamp::kAppTitleH;
#else
constexpr int kCanvasH = PLUG_HEIGHT;
#endif

static constexpr double k24BitScale = 8388608.0;    // 2^23
// Frontend Output gain (kOutputGain) after the DSP: a leveling stage, NOT part of the emulation.
// It used to default to +26 dB, set when the engine's main output sat near -40 dBFS. Since the engine
// fixes of 2026-11-18 the main output is at its real level (RMS about -20..-30 dBFS, peaks about
// -7..-14 dBFS with a -12 dB DI), and the UI test driver measured the old default driving the plugin
// output to an RMS of +4.5 dBFS -- clipping. 0 dB now; the range allows +-24 dB of trim.
static constexpr double kDefaultOutputDb = 0.0;

// ---- parameter -> NRPN map --------------------------------------------------
// Indexed by EParams. These 8 NRPNs are the ones measured to move the processed amp path.
// Values are 14-bit (0..16383); kCabinet is a 0/1 toggle.
static const int kParamNRPN[kNumNrpnParams] = {
  1284, // kGain
  1283, // kAmpVol
  1286, // kDefinition
  1291, // kTube
  1414, // kTreble -- was 1413, which is Stack/Tonestack/Middle: measured 2026-11-18 (6505 #2,
        //   Guitar DI): 1413 moves 200 Hz-2.5 kHz by ~2.4 dB, 1414 moves 2.5-16 kHz by up to 11 dB
  1295, // kDirectMix
  513,  // kRigVol
  1538, // kCabinet: Stack/Cabinet/[EnableParam] (CabEnabled). 1536 is the cabinet Type, 1537 "Enabled" -- neither
        // changes the sound; 1538 does (2026-11-19: cab off = +18..+35 dB above 5 kHz on Crunch). Until then this
        // parameter sent 1536 and did nothing.
};

// Encode a single NRPN parameter change as on-wire SysEx (matches kwire.py enc_single,
// func 0x0B "WriteSingle", slot 0). 8 bytes.
static inline void EncSingle(uint8_t out[8], int id, int value)
{
  out[0] = 0xF4;
  out[1] = 0x0B;
  out[2] = 0x00;
  out[3] = (uint8_t)((id >> 7) & 0x7F);
  out[4] = (uint8_t)(id & 0x7F);
  out[5] = (uint8_t)((value >> 7) & 0x7F);
  out[6] = (uint8_t)(value & 0x7F);
  out[7] = 0xF7;
}

// ---- helpers ---------------------------------------------------------------

// Test driver input (KERNAMP_TESTINPUT): a mono 16/24-bit PCM WAV as floats; empty on any problem.
static std::vector<float> LoadMonoWav(const char* path)
{
  std::vector<float> out;
  std::ifstream f(path, std::ios::binary);
  std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  if (b.size() < 44 || memcmp(b.data(), "RIFF", 4) != 0) return out;
  size_t i = 12;
  int ch = 1, bits = 16;
  while (i + 8 <= b.size())
  {
    const uint32_t n = b[i + 4] | (b[i + 5] << 8) | (b[i + 6] << 16) | ((uint32_t)b[i + 7] << 24);
    if (!memcmp(&b[i], "fmt ", 4) && i + 24 <= b.size()) { ch = b[i + 10]; bits = b[i + 22]; }
    if (!memcmp(&b[i], "data", 4))
    {
      const size_t step = (size_t)ch * (bits / 8), end = std::min(b.size(), i + 8 + (size_t)n);
      for (size_t k = i + 8; k + step <= end; k += step)
      {
        if (bits == 24) { int32_t v = (b[k] | (b[k + 1] << 8) | (b[k + 2] << 16)); if (v & 0x800000) v -= 0x1000000; out.push_back(v / 8388608.f); }
        else if (bits == 16) out.push_back((int16_t)(b[k] | (b[k + 1] << 8)) / 32768.f);
      }
      break;
    }
    i += 8 + n + (n & 1);
  }
  return out;
}


static inline int32_t ToDsp24(double x)
{
  double v = x * k24BitScale;
  if (v > 8388607.0) v = 8388607.0;
  if (v < -8388608.0) v = -8388608.0;
  return (int32_t)v;
}

static inline sample FromDsp24(int32_t v, double gain)
{
  return (sample)((double)v / k24BitScale * gain);
}


// ---- construction ----------------------------------------------------------

KernAmp::KernAmp(const InstanceInfo& info)
// iplug:: qualified: with CLAP_API, unqualified 'Plugin' in KernAmp's base scopes finds the
// INJECTED-CLASS-NAME of clap::helpers::Plugin (IPlugCLAP's base) instead of the namespace
// alias, and the ctor call fails to compile. The upstream CLAP examples qualify it the same way.
: iplug::Plugin(info, MakeConfig(kNumParams, kNumPresets))
{
  // NOTE: nothing heavy here -- no DSP, no threads, never throws (scanner safety).
  kernamp::LoadConfig(mConfig);   // best-effort; leaves mConfig empty if no file yet
  mConfigLoadedOnce = true;
  // (0.2.0) the front end: classic rack panel (the default) or the touch layouts. Read before
  // MakeGraphics -- the design box (aspect) depends on it.
  mTouchLayout = mConfig.uiLayout == "touch" ? std::max(0, std::min(2, mConfig.uiTouchLayout)) : -1;
  mTouchAutoWidth = kernamp::kBigW;   // auto layout starts Big; a resize settles it (hysteresis)
  for (int i = 0; i < (int)kernamp::RackKnob::Count; ++i) { mKnobQueue[i] = 0.0; mKnobQueued[i] = false; }

  // Parameters (host automation + MIDI map come for free). Continuous ones display as 0..100 %
  // and map to the NRPN 14-bit range; Cabinet is a bypass toggle. Defaults are neutral -- they are
  // NOT pushed to the engine until the user moves the control (see SyncChangedParams).
  GetParam(kGain)->InitDouble("Gain", 50., 0., 100., 0.1, "%");
  GetParam(kAmpVol)->InitDouble("Amp Volume", 50., 0., 100., 0.1, "%");
  GetParam(kDefinition)->InitDouble("Definition", 50., 0., 100., 0.1, "%");
  GetParam(kTube)->InitDouble("Tube Shape", 50., 0., 100., 0.1, "%");
  GetParam(kTreble)->InitDouble("Treble", 50., 0., 100., 0.1, "%");
  GetParam(kDirectMix)->InitDouble("Direct Mix", 50., 0., 100., 0.1, "%");
  GetParam(kRigVol)->InitDouble("Rig Volume", 100., 0., 100., 0.1, "%");
  GetParam(kCabinet)->InitBool("Cabinet", false);
  GetParam(kOutputGain)->InitGain("Output", kDefaultOutputDb, -24., 24., 0.1);  // frontend trim
  // On: the rig tempo follows the host's tempo (what tempo synced delays / modulation use), and TAP only
  // moves the beat. Off: the rig's own tempo and TAP, as before. Not a rig parameter.
  GetParam(kTempoSync)->InitBool("Tempo Sync", true);
  // Live mode (2026-11-19): saved with the project, not automatable (switching it re-warms the engine)
  GetParam(kLiveMode)->InitBool("Live Mode", false, "", IParam::kFlagCannotAutomate);

  for (int p = 0; p < kNumNrpnParams; ++p) { mLastSent[p] = -1; mRigValue[p].store(-1); }

  // Panel data + rig (cheap file parsing, never throws by design; no threads, no engine -- the engine
  // is claimed and warmed by the first audio block).
  {
    kernamp::RackSettings rs;
    rs.segDir = mConfig.segDir;
    rs.fwDir = mConfig.fwDir;
    rs.model = mConfig.model;
    rs.rigPath = mConfig.rigStream;
    mRack.SetPedalLinks(mConfig.pedalLinks);   // SYSTEM > pedal links, a device setting (config.json)
    mRack.Configure(rs);
    SeedParamsFromModel(false);
  }

  // The host-facing preset bank (0.1.9): "Init" (the constructor defaults, what a fresh instance
  // starts with) followed by the shared folder's .kap files in name order. Declared once, here,
  // because iPlug2 sizes the bank at construction (MakeConfig above) and a host reads the names
  // right after init. New/removed files are picked up by the next instantiation; the in-plugin
  // browser always reads the folder live. Files that fail the read (corrupt, huge) are skipped
  // rather than poisoning the host menu. No file IO failure here may break the plugin: Scan()
  // returns an empty list on any problem and the bank is just "Init".
  {
    MakeDefaultPreset("Init", 1);   // slot 0: the defaults (an empty chunk never loads a stale rig)
    for (const auto& pf : kernamp::PresetBank::Scan())
    {
      if (!pf.error.empty()) continue;
      iplug::IByteChunk chunk;
      std::string error;
      if (kernamp::PresetBank::Read(pf.path, chunk, error))
        MakePresetFromChunk(pf.name.c_str(), chunk);
    }
    OnPresetScan();   // remember the name set (the browser's first Open does not need to rescan)
  }
  mRack.onSent = [this](int n, int v) {   // audio thread; feeds the test driver's dumps
    mNrpnSent.fetch_add(1, std::memory_order_relaxed);
    mLastNrpn.store(n, std::memory_order_relaxed);
    mLastNrpnValue.store(v, std::memory_order_relaxed);
  };
  if (const char* t = getenv("KERNAMP_UITEST"))
  {
    std::ifstream f(t);
    for (std::string line; std::getline(f, line);) if (!line.empty() && line[0] != '#') mUiTest.push_back(line);
    const std::string sp = t;
    mUiTestDir = sp.substr(0, sp.find_last_of('/') + 1);
    mUiTestNext = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  }
  if (const char* w = getenv("KERNAMP_TESTINPUT"))
    mTestInput = LoadMonoWav(w);

#if IPLUG_EDITOR
  mMakeGraphicsFunc = [&]() {
    return MakeGraphics(*this, TouchDesignW(), TouchDesignH(), PLUG_FPS, UiScale());
  };
#if defined(APP_API) && defined(_WIN32)
  // the window can be shrunk / blown up with the strip, not the bare panel. The touch layout's
  // window keeps the touch references' wider aspect; the design box itself is per front end.
  SetSizeConstraints(TouchDesignW() * 2 / 5, TouchDesignW() * 2, TouchDesignH() * 2 / 5, TouchDesignH() * 2);
#endif

  mLayoutFunc = [&](IGraphics* pGraphics) {
    pGraphics->AttachCornerResizer(EUIResizerMode::Scale, false);
    pGraphics->SetScaleConstraints(0.4f, 2.0f);
    pGraphics->AttachPanelBackground(IColor(255, 12, 12, 13));
    // the panel's UI font: from the plug-in's resources, else the copy compiled into the binary
    if (!pGraphics->LoadFont("Roboto-Regular", ROBOTO_FN))
      pGraphics->LoadFont("Roboto-Regular", const_cast<unsigned char*>(kUiFontData), kUiFontSize);
    const IRECT b = pGraphics->GetBounds();

    // (0.2.0) the front end the config asks for (classic rack panel / touch chassis). The touch
    // branch attaches its own chassis + LCD + overlay; the classic branch is the pre-0.2.0 layout
    // below. Both share the overlays' plug-in state (the browsers hide over either front end).
    if (mTouchLayout >= 0)
    {
      AttachTouchFrontEnd(pGraphics);
      return;
    }

#if defined(APP_API) && defined(_WIN32)
    // The app's own chrome (panel/AppChrome.h): the title strip with the wordmark, the power LED
    // and the window keys (drag / resize / maximize stay native: the host hit-tests the strip,
    // see RegisterChromeMetrics). The panel proper starts below the strip.
    const IRECT strip = b.GetFromTop(kernamp::kAppTitleH);
    pGraphics->AttachControl(new kernamp::AppTitleBar(strip));
    pGraphics->AttachControl(new kernamp::AppTitleKey(kernamp::AppTitleBar::ButtonRect(strip, 0),
      kernamp::AppTitleKey::kMin, []() { ShowWindow(gHWND, SW_MINIMIZE); }));
    pGraphics->AttachControl(new kernamp::AppTitleKey(kernamp::AppTitleBar::ButtonRect(strip, 1),
      kernamp::AppTitleKey::kMax, []() { SendMessage(gHWND, WM_SYSCOMMAND, IsZoomed(gHWND) ? SC_RESTORE : SC_MAXIMIZE, 0); }));
    pGraphics->AttachControl(new kernamp::AppTitleKey(kernamp::AppTitleBar::ButtonRect(strip, 2),
      kernamp::AppTitleKey::kClose, []() { PostMessage(gHWND, WM_CLOSE, 0, 0); }));   // posted, not sent: the key's own mouse-up is still on the stack
    pGraphics->AttachControl(new kernamp::AppTitleKey(kernamp::AppTitleBar::ButtonRect(strip, 3),
      kernamp::AppTitleKey::kGear, [this]() { ToggleAppSettings(); }));
    pGraphics->EnableMouseOver(true);   // the keys light on hover
    const IRECT content = b.GetReducedFromTop(kernamp::kAppTitleH);
#else
    const IRECT content = b;
#endif

    // The rack front panel: LEDs and LCD follow the panel model, which reads the user's own
    // firmware resources (fwDir) and rig -- see panel/PanelModel.h.
    pGraphics->AttachControl(new kernamp::RackPanel(content.GetFromTop(kernamp::RackPanel::kH), this), kCtrlPanel);

    // Bottom bar, drawn in the panel's design language (panel/BottomBar.h): the powder-coat chassis
    // rail the utility keys sit on, rubber keys in black sockets with silkscreen group labels, and
    // the status line in a recessed window. Groups: FIRMWARE (the BYOF import) / RIGS / VIEW /
    // ENGINE / REMOTE (the Remote's effect buttons), 10 units between keys, 18 between groups.
    pGraphics->AttachControl(new kernamp::ChassisBar(content.GetFromBottom(content.H() - kernamp::RackPanel::kH)));
    const IRECT bar = content.GetFromBottom(content.H() - kernamp::RackPanel::kH).GetPadded(-6.f);
    auto cell = [&](float l, float w) { return IRECT(bar.L + l, bar.T, bar.L + l + w, bar.B); };
    // Every button returns to its idle look after the click: IVButtonControl shows "pressed" from mouse-down
    // until its click animation ends, and an action of our own starts no animation -- so (until
    // 2026-11-19) the buttons stayed orange. The splash animation ends the press.
    auto click = [](std::function<void()> f) { return [f](IControl* c) { SplashClickActionFunc(c); f(); }; };
    float x = 0.f;
    pGraphics->AttachControl(new kernamp::PanelButtonControl(cell(x, 132), click([this] { OnLoadUiDataClicked(); }),
      "Import kaos.bin...", "FIRMWARE"), kCtrlLoadUi);
    // the DSP segment folder: set by the import; this picks another one (e.g. when the import could not take them)
    x += 142.f;
    pGraphics->AttachControl(new kernamp::PanelButtonControl(cell(x, 100), click([this] { OnChooseSegmentsClicked(); }),
      "Segments...", nullptr), kCtrlSegmentsBtn);
    // (0.1.9) the two new keys -- Presets (RIGS) and A/B (ENGINE) -- took 186 px of the status
    // window's width; the gaps between keys were re-spaced (10 -> 8 within a group, 18 -> 14
    // between groups) to give the status line back room (372 -> 254 px).
    x += 114.f;
    pGraphics->AttachControl(new kernamp::PanelButtonControl(cell(x, 66), click([this] { OnLoadRigClicked(); }),
      "Rig...", "RIGS"), kCtrlLoadRig);
    x += 74.f;
    pGraphics->AttachControl(new kernamp::PanelButtonControl(cell(x, 104), click([this] { ToggleRigManager(); }),
      "Rig Manager", nullptr), kCtrlRigMgrBtn);
    x += 112.f;
    // Presets (0.1.9): the browser over the panel, like the rig manager's; in the RIGS group,
    // right of Rig Manager.
    pGraphics->AttachControl(new kernamp::PanelButtonControl(cell(x, 86), click([this] { TogglePresets(); }),
      "Presets", nullptr), kCtrlPresetsBtn);
    x += 100.f;
    pGraphics->AttachControl(new kernamp::PanelButtonControl(cell(x, 88), click([this] { ToggleDspInfo(); }),
      "DSP Info", "VIEW"), kCtrlDspInfoBtn);
    x += 96.f;
    // status: engine state, firmware version, DSP load (the NRPN debug sender was removed 2026-11-19)
    pGraphics->AttachControl(new kernamp::PanelButtonControl(cell(x, 62), [this](IControl* c) { SplashClickActionFunc(c); ShowSizeMenu(c); },
      "Size...", nullptr), kCtrlSizeBtn);
    x += 70.f;
    // Live mode (2026-11-19): the "Live Mode" parameter
    pGraphics->AttachControl(new kernamp::PanelButtonControl(cell(x, 70), click([this] { ToggleLiveMode(); }),
      "Live: Off", "ENGINE"), kCtrlLiveBtn);
    x += 84.f;
#ifdef KERNAMP_RIGMANAGER_NET
    // Rig Manager network device: off until turned on here (per instance, not saved; 2026-11-19)
    pGraphics->AttachControl(new kernamp::PanelButtonControl(cell(x, 96), click([this] { ToggleRmLink(); }),
      "RM Link: Off", nullptr), kCtrlRmLinkBtn);
    x += 104.f;
    // A/B compare (0.1.9): swaps the live state with the other slot's snapshot (see ToggleAB).
    // In the ENGINE group, after RM Link; the label shows which slot is live.
    pGraphics->AttachControl(new kernamp::PanelButtonControl(cell(x, 64), click([this] { ToggleAB(); }),
      "A/B: A", nullptr), kCtrlABSlot);
    x += 78.f;
#else
    // without the RM Link key the A/B key still belongs after Live, in the ENGINE group
    pGraphics->AttachControl(new kernamp::PanelButtonControl(cell(x, 64), click([this] { ToggleAB(); }),
      "A/B: A", nullptr), kCtrlABSlot);
    x += 78.f;
#endif
    // effect buttons I-IIII (2026-11-21): the Remote / Stage keys the rack panel lacks (panel/EffectButtonsView.h)
    pGraphics->AttachControl(new kernamp::EffectButtonsView(cell(x, 172), mRack, [this] { FlushPanelWrites(); RedrawPanel(); }),
                             kCtrlFxButtons);
    x += 186.f;
    pGraphics->AttachControl(new kernamp::StatusDisplayControl(cell(x, bar.W() - x)), kCtrlStatus);

    // Rig manager: the rig folder as a list over the rack panel (Rig Manager button toggles it)
    auto* rigMgr = new kernamp::RigManagerView(content.GetFromTop(kernamp::RackPanel::kH), mRack, [this]() { RedrawPanel(); });
    pGraphics->AttachControl(rigMgr, kCtrlRigMgr);
    rigMgr->Hide(true);
    // Preset browser (0.1.9): the .kap files of the shared folder, over the panel like the rig
    // manager. Loading goes through LoadPresetFile (UnserializeState, a project-recall code
    // path); saving serializes the live state and hands the name back for the header.
    auto* presets = new kernamp::PresetBrowserView(
        content.GetFromTop(kernamp::RackPanel::kH),
        [this](const std::string& path) { return LoadPresetFile(path); },
        [this](std::string& name) {
          const std::string before = mPresetName;
          SavePreset(name);
          if (name.empty()) mPresetName = before;   // not saved: keep showing what is live
          return !name.empty();
        },
        [this]() { RedrawPanel(); });
    pGraphics->AttachControl(presets, kCtrlPresets);
    presets->Hide(true);
    // DSP info: firmware / program / engine / registers, over the panel (DSP Info button)
    auto* dspInfo = new kernamp::DspInfoView(content.GetFromTop(kernamp::RackPanel::kH), mRack,
      [this](const std::string& model) {   // switch MK1 / MK2: stored, engine re-warmed
        mConfig.model = model;
        kernamp::SaveConfig(mConfig);
        RequestRewarm();
      },
      [this]() { RedrawPanel(); });
    pGraphics->AttachControl(dspInfo, kCtrlDspInfo);
    dspInfo->Hide(true);
#if defined(APP_API) && defined(_WIN32)
    // The app's preferences page (the gear / Ctrl+,): over the panel and the bottom bar, under the
    // title strip. It talks to the app host directly (audio driver / devices / MIDI input).
    auto* settings = new kernamp::AppSettingsView(content, GetAppHost(), [this]() { UpdateStatusText(); },
      [this]() {   // (round 2) Reset also clears the plug-in's own config: firmware folders, rig, UI scale
        mConfig = kernamp::Config{};
        kernamp::SaveConfig(mConfig);
        RequestRewarm();
      },
      [this](int layout) { SetTouchLayout(layout); });   // (0.2.0) the Front Panel row
    settings->SetFrontPanel(mTouchLayout);
    pGraphics->AttachControl(settings, kCtrlAppSettings);
    settings->Hide(true);
#endif

    UpdateStatusText();
    UpdateRmLinkButton();
    UpdateLiveButton();
    UpdateABButton();
  };
#endif
}

// ---- (0.2.0) the touch front end -----------------------------------------------------------------------

// The design box of the attached front end: the classic rack panel (1400 x kCanvasH) or the touch
// reference the current layout uses (Big 1600 x 900 / Small 1024 x 600, + the app title strip).
// MakeGraphics, the size constraints and OnParentWindowResize all ask these, so the window has the
// right aspect before the first Draw.
int KernAmp::TouchDesignW() const
{
  if (mTouchLayout < 0) return PLUG_WIDTH;
  const bool big = mTouchLayout == 0 ? mTouchAutoWidth >= kernamp::kTouchBreakpointPx
                  : mTouchLayout == 1;
  return (int)(big ? kernamp::kBigW : kernamp::kSmallW);
}

int KernAmp::TouchDesignH() const
{
  if (mTouchLayout < 0) return kCanvasH;
  const bool big = mTouchLayout == 0 ? mTouchAutoWidth >= kernamp::kTouchBreakpointPx
                  : mTouchLayout == 1;
  return (int)(big ? kernamp::kBigH : kernamp::kSmallH) + (kCanvasH - PLUG_HEIGHT);
}

// The touch branch of the layout function: the chassis (its LCD window rides on it), the LCD
// control, the shared overlays (rig manager / presets / DSP info -- they position themselves over
// the whole canvas and work unchanged over either front end) and the settings overlay on top.
void KernAmp::AttachTouchFrontEnd(IGraphics* pGraphics)
{
  const IRECT b = pGraphics->GetBounds();
#if defined(APP_API) && defined(_WIN32)
  // the app's title strip stays: the native window keys and the gear all keep working in touch
  // mode (the strip's gear opens the app settings page, the touch gear the touch overlay)
  const IRECT strip = b.GetFromTop(kernamp::kAppTitleH);
  pGraphics->AttachControl(new kernamp::AppTitleBar(strip));
  pGraphics->AttachControl(new kernamp::AppTitleKey(kernamp::AppTitleBar::ButtonRect(strip, 0),
    kernamp::AppTitleKey::kMin, []() { ShowWindow(gHWND, SW_MINIMIZE); }));
  pGraphics->AttachControl(new kernamp::AppTitleKey(kernamp::AppTitleBar::ButtonRect(strip, 1),
    kernamp::AppTitleKey::kMax, []() { SendMessage(gHWND, WM_SYSCOMMAND, IsZoomed(gHWND) ? SC_RESTORE : SC_MAXIMIZE, 0); }));
  pGraphics->AttachControl(new kernamp::AppTitleKey(kernamp::AppTitleBar::ButtonRect(strip, 2),
    kernamp::AppTitleKey::kClose, []() { PostMessage(gHWND, WM_CLOSE, 0, 0); }));
  pGraphics->AttachControl(new kernamp::AppTitleKey(kernamp::AppTitleBar::ButtonRect(strip, 3),
    kernamp::AppTitleKey::kGear, [this]() { ToggleAppSettings(); }));
  pGraphics->EnableMouseOver(true);
  const IRECT content = b.GetReducedFromTop(kernamp::kAppTitleH);
#else
  const IRECT content = b;
#endif

  // the chassis: modes, pads, knobs, utilities, TOOLS drawer, meters, telemetry
  auto* chassis = new kernamp::TouchPanelControl(content, this, this);
  pGraphics->AttachControl(chassis, kCtrlTouchPanel);
  // the LCD window (a control of its own: the slider bay + soft-key band + swipe paging)
  pGraphics->AttachControl(new kernamp::TouchLcdControl(chassis->LcdRect(), this, this,
    content.W() >= kernamp::kTouchBreakpointPx), kCtrlTouchLcd);
  // (v3.1 2.2) the TOOLS drawer's modal layer, above the LCD (z-order), below the overlays: it
  // draws the scrim + the card over the live panel and eats every tap while the drawer is open
  pGraphics->AttachControl(new kernamp::TouchDrawerLayer(content, chassis), kCtrlTouchDrawer);

  // the shared overlays, exactly as the classic branch attaches them (they hide over the canvas)
  auto* rigMgr = new kernamp::RigManagerView(content, mRack, [this]() { RedrawPanel(); });
  pGraphics->AttachControl(rigMgr, kCtrlRigMgr);
  rigMgr->Hide(true);
  auto* presets = new kernamp::PresetBrowserView(
      content,
      [this](const std::string& path) { return LoadPresetFile(path); },
      [this](std::string& name) {
        const std::string before = mPresetName;
        SavePreset(name);
        if (name.empty()) mPresetName = before;
        return !name.empty();
      },
      [this]() { RedrawPanel(); });
  pGraphics->AttachControl(presets, kCtrlPresets);
  presets->Hide(true);
  auto* dspInfo = new kernamp::DspInfoView(content, mRack,
    [this](const std::string& model) {
      mConfig.model = model;
      kernamp::SaveConfig(mConfig);
      RequestRewarm();
    },
    [this]() { RedrawPanel(); });
  pGraphics->AttachControl(dspInfo, kCtrlDspInfo);
  dspInfo->Hide(true);
#if defined(APP_API) && defined(_WIN32)
  auto* settings = new kernamp::AppSettingsView(content, GetAppHost(), [this]() { UpdateStatusText(); },
    [this]() {
      mConfig = kernamp::Config{};
      kernamp::SaveConfig(mConfig);
      RequestRewarm();
    },
    [this](int layout) { SetTouchLayout(layout); });   // (0.2.0) the Front Panel row
  settings->SetFrontPanel(mTouchLayout);
  pGraphics->AttachControl(settings, kCtrlAppSettings);
  settings->Hide(true);
#endif

  // the touch settings overlay, topmost (the gear)
  auto* overlay = new kernamp::TouchSettingsOverlay(content, this);
  pGraphics->AttachControl(overlay, kCtrlTouchSettings);
  overlay->Hide(true);

  mTouchAttached = true;
  UpdateStatusText();
  UpdateRmLinkButton();
  UpdateLiveButton();
  UpdateABButton();
}

// Switch the front end (classic / touch, and Big / Small inside touch). Called from the settings
// (the overlay's layout switch, the app settings page's Front Panel row) and from a window resize
// that crosses the auto breakpoint. `layout`: -1 classic, 0 auto, 1 Big, 2 Small.
void KernAmp::SetTouchLayout(int layout)
{
  layout = std::max(-1, std::min(2, layout));
  IGraphics* g = GetUI();
  const int old = mTouchLayout;
  if (g)
  {
    // persist first: a relayout rebuilds every control from the config-driven state
    mTouchLayout = layout;
    if (layout >= 0)
    {
      mConfig.uiLayout = "touch";
      mConfig.uiTouchLayout = layout;
    }
    else
    {
      mConfig.uiLayout = "classic";
    }
    kernamp::SaveConfig(mConfig);
    // the design box changed (classic 1400x474 / Big 1600x934 / Small 1024x634): resize the
    // graphics to the new aspect and rebuild every control from scratch (the window-open path)
    g->Resize(TouchDesignW(), TouchDesignH(), g->GetDrawScale());
    g->RemoveAllControls();
    LayoutUI(g);   // re-attaches the front end the (updated) config asks for
    if (layout != old) RedrawPanel();
    return;
  }
  // no UI open: only remember it (the next open attaches it)
  mTouchLayout = layout;
  if (layout >= 0) { mConfig.uiLayout = "touch"; mConfig.uiTouchLayout = layout; }
  else mConfig.uiLayout = "classic";
  kernamp::SaveConfig(mConfig);
}

int KernAmp::TouchLayout() const
{
  // the overlay shows Auto / Big / Small of the touch front end; -1 reports classic, which its
  // Classic key asks for by name
  return mTouchLayout;
}

// The window-size presets (guide 6.1 section 3): a resize to a given pixel size, like the Size
// menu's factors but in absolute pixels. In auto layout a preset below the breakpoint flips Small.
void KernAmp::ResizeWindow(int w, int h)
{
  IGraphics* g = GetUI();
  if (!g) return;
  // the preset is a window size; the design box keeps the current front end's aspect, so the
  // scale follows from the width (the same math OnParentWindowResize uses)
  const float pws = g->GetPlatformWindowScale();
  const float s = std::max(0.4f, std::min(2.0f, (float)w / (pws * (float)TouchDesignW())));
  g->Resize(TouchDesignW(), TouchDesignH(), s);
  // (v3.1 4.2) remember the preset so the settings overlay lights the matching key; a manual
  // window drag stops matching it, and CurrentWindowSize then reports none -- the truth
  mTouchSizeW = w;
  mTouchSizeH = h;
}

// (v3.1 4.2) the window-size preset currently applied, for the settings overlay's active key
void KernAmp::CurrentWindowSize(int& w, int& h) const
{
  const IGraphics* g = GetUI();
  if (g && mTouchSizeW > 0 && g->WindowWidth() == mTouchSizeW && g->WindowHeight() == mTouchSizeH)
  {
    w = mTouchSizeW;
    h = mTouchSizeH;
    return;
  }
  w = h = 0;
}

// (v3.1 4.2) a Remote effect button's LED state, for the settings overlay's active footswitch
bool KernAmp::EffectButtonLit(int index) const
{
  return index >= 0 && index < 4 && mRack.EffectButtonLed(index).on;
}

// The touch gear: the settings overlay over everything (the classic overlays hide first, like
// ToggleAppSettings does for the app settings page).
void KernAmp::OpenTouchSettings()
{
  IGraphics* g = GetUI();
  if (!g) return;
  auto* v = dynamic_cast<kernamp::TouchSettingsOverlay*>(g->GetControlWithTag(kCtrlTouchSettings));
  if (!v) return;
  CloseOverlaysForSettings();
  if (auto* aps = g->GetControlWithTag(kCtrlAppSettings)) aps->Hide(true);   // one settings page at a time
  if (v->IsHidden()) v->Open();
  else v->Close();
  RedrawPanel();
}

void KernAmp::CloseOverlaysForSettings()
{
  IGraphics* g = GetUI();
  if (!g) return;
  if (auto* rm = g->GetControlWithTag(kCtrlRigMgr)) rm->Hide(true);
  if (auto* di = g->GetControlWithTag(kCtrlDspInfo)) di->Hide(true);
}

// ---- TouchHost: the relocated bottom-bar actions, telemetry, meters, the 40 Hz queue -----------

bool KernAmp::RmLinkOn() const
{
#ifdef KERNAMP_RIGMANAGER_NET
  return mRmLink && mRmLink->Enabled();
#else
  return false;
#endif
}

bool KernAmp::FirmwareImported() const
{
  return !mConfig.fwDir.empty();
}

std::string KernAmp::StatusLine() const
{
  return mStatusLine;
}

// The meters (guide 6.4's ladders): dBFS peak + clip since the UI last looked. The audio thread
// accumulates in AccumulateMeters (linear peak), the UI reads here (and resets the accumulators).
void KernAmp::InLevelDb(float& peakDb, bool& clip) const
{
  peakDb = mInPeakDb.load(std::memory_order_relaxed);
  clip = const_cast<std::atomic<bool>&>(mInClip).exchange(false, std::memory_order_relaxed);
}

void KernAmp::OutLevelDb(float& peakDb, bool& clip) const
{
  peakDb = mOutPeakDb.load(std::memory_order_relaxed);
  clip = const_cast<std::atomic<bool>&>(mOutClip).exchange(false, std::memory_order_relaxed);
}

// Audio thread: fold this block's peaks into the atomics (called from ProcessBlock).
void KernAmp::AccumulateMeters(const sample* in, const sample* out0, const sample* out1, int n)
{
  double inPk = 0.0, outPk = 0.0;
  for (int s = 0; s < n; ++s)
  {
    if (in) { const double a = std::fabs((double)in[s]); if (a > inPk) inPk = a; }
    if (out0) { const double a = std::fabs((double)out0[s]); if (a > outPk) outPk = a; }
    if (out1) { const double a = std::fabs((double)out1[s]); if (a > outPk) outPk = a; }
  }
  if (inPk > 0.0)
  {
    mInPeakDb.store((float)(20.0 * std::log10(std::max(1e-9, inPk))), std::memory_order_relaxed);
    if (inPk >= 1.0) mInClip.store(true, std::memory_order_relaxed);
  }
  if (outPk > 0.0)
  {
    mOutPeakDb.store((float)(20.0 * std::log10(std::max(1e-9, outPk))), std::memory_order_relaxed);
    if (outPk >= 1.0) mOutClip.store(true, std::memory_order_relaxed);
  }
}

// The 40 Hz NRPN coalescing queue (guide 5.1): every OnMouseDrag of a touch knob updates the
// visuals and lands here; OnIdle flushes at most once per 25 ms, mouse-up flushes at once so the
// final value always reaches the DSP.
void KernAmp::QueueKnobTurn(kernamp::RackKnob k, double delta)
{
  mKnobQueue[(int)k] += delta;
  mKnobQueued[(int)k] = true;
}

void KernAmp::FlushQueuedKnobTurns()
{
  for (int i = 0; i < (int)kernamp::RackKnob::Count; ++i)
    if (mKnobQueued[i])
    {
      KnobMoved((kernamp::RackKnob)i, mKnobQueue[i]);
      mKnobQueue[i] = 0.0;
      mKnobQueued[i] = false;
    }
}

// A module pad's flick / double-tap (guide 5.2): toggle that module's bypass without opening its
// page. The model owns the anchor (the same one ON/OFF presses for the open module); the value
// popup shows the pad's name, as the ON/OFF key does on the classic panel.
void KernAmp::ToggleModuleBypass(kernamp::Module m, const char* padLabel)
{
  if (mRack.ToggleModuleOnOff(m))
  {
    const bool on = mRack.ModuleOnOff(m);
    mRack.ShowKnobValue(padLabel ? padLabel : "Module", on ? "On" : "Off");
    FlushPanelWrites();
    RedrawPanel();
  }
}

// "RM Link": this instance becomes the Rig Manager network device (net/RmLink.h). Off by default
// (owner, 2026-11-19): several instances must not all announce themselves, and Rig Manager writes an
// autobackup of the device every time one connects. Turning it on here turns it off in the instance
// that had it (one device per process).
void KernAmp::ToggleRmLink()
{
#ifdef KERNAMP_RIGMANAGER_NET
  if (!mRmLink) mRmLink = std::make_unique<kernamp::RmLink>(this);
  mRmLink->SetEnabled(!mRmLink->Enabled());
  UpdateRmLinkButton();
  UpdateStatusText();
#endif
}

void KernAmp::UpdateRmLinkButton()
{
#ifdef KERNAMP_RIGMANAGER_NET
  IGraphics* g = GetUI();
  auto* b = g ? dynamic_cast<kernamp::PanelButtonControl*>(g->GetControlWithTag(kCtrlRmLinkBtn)) : nullptr;
  if (!b) return;
  const bool on = mRmLink && mRmLink->Enabled();
  const char* want = on ? "RM Link: On" : "RM Link: Off";
  if (strcmp(b->GetLabelStr(), want) != 0)
  {
    b->SetLabelStr(want);
    b->SetLit(on);   // the key lights up warm white, like the panel's backlit keys
    b->SetDirty(false);
  }
#endif
}

void KernAmp::ToggleDspInfo()
{
  IGraphics* g = GetUI();
  if (!g) return;
  auto* v = dynamic_cast<kernamp::DspInfoView*>(g->GetControlWithTag(kCtrlDspInfo));
  if (!v) return;
  if (auto* rm = g->GetControlWithTag(kCtrlRigMgr)) rm->Hide(true);
  if (v->IsHidden()) v->Open();
  else v->Hide(true);
  RedrawPanel();
}

void KernAmp::ToggleRigManager()
{
  IGraphics* g = GetUI();
  if (!g) return;
  auto* v = dynamic_cast<kernamp::RigManagerView*>(g->GetControlWithTag(kCtrlRigMgr));
  if (!v) return;
  if (auto* di = g->GetControlWithTag(kCtrlDspInfo)) di->Hide(true);
  if (v->IsHidden()) v->Open();
  else v->Hide(true);
  RedrawPanel();
}

KernAmp::~KernAmp()
{
  mRack.Release();
}

// The VST3 wrapper builds its own parameter objects (what the host reads with getParamNormalized, shows,
// automates and may send back to the processor) in initialize(), AFTER the constructor -- from each
// parameter's DEFAULT, not its value. The constructor seeds the mirrored params from the rig without telling
// a host (there is none yet), so until 2026-11-19 the first rig of a freshly inserted instance had the host
// believing Gain 50 %, Amp Volume 50 %, Rig Volume 100 %... while the plugin held the rig's values (6505 #2:
// Gain 70 %, Amp Volume 42 %, Rig Volume 50 %). Every later rig load seeds with SendParameterValueFromUI,
// and a project reopen ends in SetState -> UpdateParams, both of which update the host's copy: only the
// first rig was affected. Anything the host sends back from its copy is a real change that SyncChangedParams
// plays (measured with the rack_e2e harness by sending the defaults to the DSP: Rig Volume 100 % instead of the rig's 0 dB is
// +11.6 dB on 6505 #2 with a -12 dB DI, all the defaults together +8.3 dB). Suspected cause of "the level
// does not match the rig on the first load" (2026-11-19), not reproduced in a host: the stale copy follows
// from the code, whether and when a host sends it back is up to the host. initialize() calls this right
// after building those objects (VST3 single component: IPlugVST3::initialize, after
// IPlugVST3ControllerBase::Initialize -- nothing calls it earlier): copy the seeded values in.
void KernAmp::OnHostIdentified()
{
#if defined(VST3_API)
  UpdateParams(this, GetBypassed() ? 1 : 0);
#endif
}

// ---- engine (kernamp::RackEngine) ------------------------------------------

void KernAmp::ToggleLiveMode()
{
  const double v = GetParam(kLiveMode)->Bool() ? 0.0 : 1.0;
  GetParam(kLiveMode)->Set(v);
  SendParameterValueFromUI(kLiveMode, v);   // the host saves it with the project
  UpdateLiveButton();
}

void KernAmp::UpdateLiveButton()
{
  IGraphics* g = GetUI();
  if (!g) return;
  if (auto* c = dynamic_cast<kernamp::PanelButtonControl*>(g->GetControlWithTag(kCtrlLiveBtn)))
  {
    const bool on = GetParam(kLiveMode)->Bool();
    const char* want = on ? "Live: On" : "Live: Off";
    if (strcmp(c->GetLabelStr(), want) != 0)
    {
      c->SetLabelStr(want);
      c->SetLit(on);   // the key lights up warm white, like the panel's backlit keys
      c->SetDirty(false);   // redraw with the new look now
    }
  }
}

void KernAmp::RequestRewarm()
{
  kernamp::RackSettings rs;
  rs.segDir = mConfig.segDir;
  rs.fwDir = mConfig.fwDir;
  rs.model = mConfig.model;
  rs.rigPath = mConfig.rigStream;
  mRack.Configure(rs);       // tears the old engine down; the next audio block warms a new one
  SeedParamsFromModel(true);
  RedrawPanel();
}

// ---- window size ----------------------------------------------------------------
// The whole UI scales (vector panel, LCD texture, controls). "auto": 1.3x where the screen has room -- at 1x
// the LCD's 416 dots are under one point each and the dot matrix is hard to see -- shrunk to fit smaller
// screens. A fixed factor from the Size menu is kept in the config (all instances, next start too).
float KernAmp::UiScale()
{
  if (mConfig.uiScale != "auto")
  {
    const float f = (float)std::atof(mConfig.uiScale.c_str());
    if (f >= 0.4f && f <= 3.0f) return f;
  }
  const float kPreferred = 1.3f;
  return kPreferred * GetScaleForScreen((int)(TouchDesignW() * kPreferred), (int)(TouchDesignH() * kPreferred));
}

void KernAmp::ShowSizeMenu(IControl* caller)
{
  // (0.2.0) the front end rides the Size menu's head: Classic rack panel / Touch (Auto / Big / Small),
  // checked like the sizes, so the switch is reachable from the classic UI without opening the app
  // settings page (a VST3 host has no gear of its own).
  static const struct { const char* label; const char* value; } kSizes[] = {
    {"Front panel: Classic rack", "classic"}, {"Front panel: Touch (auto)", "touch-auto"},
    {"Front panel: Touch (big)", "touch-big"}, {"Front panel: Touch (small)", "touch-small"},
    {"Auto (fit the screen)", "auto"}, {"50 %", "0.5"}, {"60 %", "0.6"}, {"70 %", "0.7"}, {"80 %", "0.8"}, {"90 %", "0.9"},
    {"100 %", "1"}, {"115 %", "1.15"}, {"130 %", "1.3"}, {"150 %", "1.5"}, {"175 %", "1.75"}, {"200 %", "2"}};
  mSizeMenu.Clear();
  // The tag carries the index. Note IPopupMenu::AddItem(str, index, flags) takes an insert *position*, not a
  // tag (the tag stays -1): until 2026-11-19 the menu was built that way and every choice was dropped below.
  for (int i = 0; i < (int)(sizeof kSizes / sizeof kSizes[0]); ++i)
  {
    bool checked = mConfig.uiScale == kSizes[i].value;
    if (kSizes[i].value == std::string("classic")) checked = mTouchLayout < 0;
    else if (kSizes[i].value == std::string("touch-auto")) checked = mTouchLayout == 0;
    else if (kSizes[i].value == std::string("touch-big")) checked = mTouchLayout == 1;
    else if (kSizes[i].value == std::string("touch-small")) checked = mTouchLayout == 2;
    mSizeMenu.AddItem(new IPopupMenu::Item(kSizes[i].label,
                                           checked ? IPopupMenu::Item::kChecked : IPopupMenu::Item::kNoFlags, i));
  }
  mSizeMenu.SetFunction([this](IPopupMenu* menu) {
    const IPopupMenu::Item* it = menu->GetChosenItem();
    IGraphics* g = GetUI();
    if (!it || !g) return;
    const int i = it->GetTag();
    if (i < 0 || i >= (int)(sizeof kSizes / sizeof kSizes[0])) return;
    // (0.2.0) the front-end entries switch the layout instead of the scale
    if (strcmp(kSizes[i].value, "classic") == 0) { SetTouchLayout(-1); return; }
    if (strcmp(kSizes[i].value, "touch-auto") == 0) { SetTouchLayout(0); return; }
    if (strcmp(kSizes[i].value, "touch-big") == 0) { SetTouchLayout(1); return; }
    if (strcmp(kSizes[i].value, "touch-small") == 0) { SetTouchLayout(2); return; }
    mConfig.uiScale = kSizes[i].value;
    kernamp::SaveConfig(mConfig);
    g->Resize(TouchDesignW(), TouchDesignH(), UiScale());
  });
  float x, y;
  caller->GetUI()->GetMouseDownPoint(x, y);
  caller->GetUI()->CreatePopupMenu(*caller, mSizeMenu, x, y);
}

#if IPLUG_EDITOR
// The host resized the window (a drag in the DAW, or its answer to the Size menu): the layout is fixed at
// PLUG_WIDTH x PLUG_HEIGHT design units, so a window size is a scale. iPlug2's default would make the window
// size the new design size at scale 1, which stretches the bottom bar and leaves the panel alone.
void KernAmp::OnParentWindowResize(int width, int height)
{
  IGraphics* g = GetUI();
  if (!g || width <= 0 || height <= 0) return;
  const float pws = g->GetPlatformWindowScale();
  const float designW = (float)TouchDesignW(), designH = (float)TouchDesignH();
  const float s = std::min(width / (pws * designW), height / (pws * designH));
  g->Resize((int)designW, (int)designH, std::clamp(s, 0.4f, 2.0f), false);
  // (0.2.0) the auto layout follows the window width across the 1150 px breakpoint (guide 4):
  // flip once, 40 px past the break, so a drag along the boundary does not toggle every pixel.
  if (mTouchLayout == 0)
  {
    const float w = width / pws;
    const bool wantBig = w >= kernamp::kTouchBreakpointPx + (mTouchAutoWidth < kernamp::kTouchBreakpointPx ? 40.f : 0.f);
    const bool wantSmall = w < kernamp::kTouchBreakpointPx - (mTouchAutoWidth >= kernamp::kTouchBreakpointPx ? 40.f : 0.f);
    if ((wantBig && mTouchAutoWidth < kernamp::kTouchBreakpointPx) ||
        (wantSmall && mTouchAutoWidth >= kernamp::kTouchBreakpointPx))
    {
      mTouchAutoWidth = wantBig ? kernamp::kBigW : kernamp::kSmallW;
      // the design box flips aspect: resize into it and rebuild (the same path a switch takes)
      g->Resize(TouchDesignW(), TouchDesignH(), g->GetDrawScale());
      g->RemoveAllControls();
      LayoutUI(g);
      RedrawPanel();
    }
    else if (mTouchAutoWidth == 0.f) mTouchAutoWidth = wantBig ? kernamp::kBigW : kernamp::kSmallW;
  }
}

bool KernAmp::ConstrainEditorResize(int& w, int& h) const
{
  // the width decides; the height follows the layout's aspect (also for the design size IGraphics passes)
  const int w0 = w, h0 = h;
  const double s = std::clamp((double)w / TouchDesignW(), 0.4, 2.0);
  w = (int)std::lround(TouchDesignW() * s);
  h = (int)std::lround(TouchDesignH() * s);
  return w == w0 && h == h0;
}
#endif

// ---- project state ---------------------------------------------------------------
// Until 2026-11-19 the state was iPlug2's default (the parameters only, 9 doubles), and the rig came from
// config.json -- one file for every instance, so with several instances all of them came back with the rig
// the last one had loaded, and every panel edit not stored into the rig file was lost with the project.
// Now: magic, version, this instance's rig path, its panel edits (nrpn -> value, what STORE would write),
// then the parameters. A state without the magic is the old layout (its first 4 bytes are the low half of
// the first parameter's double, which matching the magic by chance is a 1 in 2^32 event). The VST3 wrapper
// writes its bypass flag after whatever SerializeState wrote and reads it at the position
// UnserializeState returns.
namespace {
constexpr int32_t kStateMagic = 0x5A504832;   // "ZPH2"
constexpr int32_t kStateVersion = 4;          // 1: rig path; 2: + panel edits; 3: the Cabinet parameter means
                                              // something (1538); before, its saved value is not a choice;
                                              // 4: + the Live Mode parameter (kNumParams params; before: 10)
constexpr int kPreLiveStateParams = 10;       // kGain .. kTempoSync, the layout before kLiveMode
constexpr int kLegacyStateParams = 9;         // kGain .. kOutputGain, the layout before kTempoSync
}

bool KernAmp::SerializeState(IByteChunk& chunk) const
{
  const std::string& cur = mRack.Settings().rigPath;
  // a performance slot ("perf:...") or a Rig Manager preview ("preview:...") is not a file; the config field
  // keeps the last rig file (the edits belong to the slot / preview rig, so they are not kept either)
  const bool perf = !kernamp::RackEngine::IsFilePath(cur);
  const std::string rig = perf ? mConfig.rigStream : cur;
  chunk.Put(&kStateMagic);
  chunk.Put(&kStateVersion);
  chunk.PutStr(rig.c_str());
  const int32_t nEdits = perf ? 0 : (int32_t)mRack.Model().Edits().size();
  chunk.Put(&nEdits);
  if (!perf)
    for (const auto& e : mRack.Model().Edits())
    {
      const int32_t n = e.first, v = e.second;
      chunk.Put(&n);
      chunk.Put(&v);
    }
  return SerializeParams(chunk);
}

int KernAmp::UnserializeState(const IByteChunk& chunk, int startPos)
{
  int32_t magic = 0, version = 0;
  int pos = chunk.Get(&magic, startPos);
  if (pos < 0 || magic != kStateMagic)
  {
    // the old layout: the parameters there were, nothing else (the rig stays what config.json said)
    pos = startPos;
    ENTER_PARAMS_MUTEX
    for (int p = 0; p < kLegacyStateParams && pos >= 0; ++p)
    {
      double v = 0.0;
      pos = chunk.Get(&v, pos);
      if (pos >= 0) GetParam(p)->Set(v);
    }
    OnParamReset(kPresetRecall);
    LEAVE_PARAMS_MUTEX
    // Builds before 2026-11-18 did not seed the mirrored params from the rig, so their projects saved the
    // constructor defaults there (Gain 50 %, ..., Rig Volume 100 %, Cabinet off), not values anyone chose.
    // Since priming plays every param that differs from the rig (SyncChangedParams, 2026-11-19), such a project
    // came back off on its first rig (Rig Volume 100 %: +11.6 dB on 6505 #2, -12 dB DI) and right again after
    // any rig change, which re-seeds from the new rig. Exactly that signature -- every mirrored param at its
    // default -- is replaced by the loaded rig's values; anything else is kept and played, as a deliberate
    // setting (the 2026-11-19 priming fix). The Output trim is not a rig parameter and is kept either way.
    bool unseeded = true;
    for (int p = 0; p < kNumNrpnParams; ++p) unseeded &= GetParam(p)->Value() == GetParam(p)->GetDefault();
    if (unseeded) SeedParamsFromModel(false);
    // the Cabinet parameter did nothing in these builds (it sent 1536): the rig's own cabinet switch
    GetParam(kCabinet)->Set(mRack.Model().Value(kParamNRPN[kCabinet], 1) ? 1.0 : 0.0);
    return pos;
  }
  pos = chunk.Get(&version, pos);
  if (pos < 0) return pos;
  // (0.1.9, the CLAP minefield part) Version and every count/length below are validated before
  // use: a state chunk is no longer something only our own SerializeState wrote. A CLAP/VST3
  // host hands us whatever bytes it has (another plugin's state it copied by mistake, a truncated
  // project, a preset from a future version), and the old reader would happily read a 2 GB edit
  // count out of four bytes and spin. Unknown future versions load their tail as parameters,
  // exactly like a v4 chunk with extra fields we do not know yet (forward compatibility: the
  // preset is not lost, the fields we do not understand are skipped).
  if (version < 1 || version > 0xFFFF) version = 1;
  // (0.1.9 hardened) The rig string's length is validated BEFORE GetStr copies anything.
  // IByteChunk::GetStr checks "pos + len <= size" in a signed int: a hostile length
  // (0x7FFFFFFF) wraps the sum negative, the check passes and WDL_String::Set then scans
  // for the terminating NUL right past the chunk buffer -- a heap over-read on a corrupt,
  // foreign or future chunk. The old after-the-fact GetLength() check came too late.
  // 4096 stays far above any rig path; state_test's reader rejects oversize and negative
  // lengths at this exact spot, and pins it with two hostile chunks of its own.
  WDL_String rig;
  if (pos >= 0)
  {
    int32_t rigLen = 0;
    if (chunk.Get(&rigLen, pos) < 0 || rigLen < 0 || rigLen > 4096 || pos + 4 + rigLen > chunk.Size())
      pos = -1;   // a rig path of this size (or past this chunk's end) is hostile
    else
      pos = chunk.GetStr(rig, pos);
  }
  std::map<int, int> edits;
  if (pos >= 0 && version >= 2)
  {
    int32_t count = 0;
    pos = chunk.Get(&count, pos);
    if (pos >= 0)
    {
      if (count < 0 || count > 4096) { pos = -1; }   // more edits than the panel model can hold: hostile
      else
      {
        for (int32_t i = 0; i < count && pos >= 0; ++i)
        {
          int32_t n = 0, v = 0;
          pos = chunk.Get(&n, pos);
          if (pos >= 0) pos = chunk.Get(&v, pos);
          if (pos >= 0) edits[n] = v;
        }
      }
    }
  }
  if (pos < 0) return pos;

  // The rig first, then its edits, then the parameters: the mirrored ones (Gain, Treble...) end up with the
  // saved values, as when the constructor loaded the rig and the host restored the parameters. A rig file
  // that is gone keeps the current rig and drops the edits (they were made to the other rig). No
  // SaveConfig: config.json stays the default for new instances. Seed without notifying the host (this is
  // the host restoring, not the user editing). The engine is rebuilt only when it must be: another rig, or
  // the current one carrying edits other than the saved ones. Before the first audio block (opening a
  // project) there is no engine yet and Configure is just file parsing.
  const std::string path = rig.Get();
  const bool exists = !path.empty() && std::ifstream(path, std::ios::binary).good();
  if (exists)
  {
    // compared by value: an edit turned back to the rig's own value is no longer in the model's edit list
    const auto& model = mRack.Model();
    bool foreign = false;   // the current rig carries a change the saved state does not have
    for (const auto& kv : model.Edits())
    {
      const auto it = edits.find(kv.first);
      if (it == edits.end() ? true : it->second != kv.second) { foreign = true; break; }
    }
    if (path != mRack.Settings().rigPath || foreign)
    {
      mConfig.rigStream = path;
      kernamp::RackSettings rs = mRack.Settings();
      rs.segDir = mConfig.segDir;
      rs.fwDir = mConfig.fwDir;
      rs.model = mConfig.model;
      rs.rigPath = path;
      mRack.Configure(rs);
      SeedParamsFromModel(false);
    }
    bool missing = false;
    for (const auto& kv : edits) missing |= mRack.Model().Value(kv.first, -1) != kv.second;
    if (missing)
    {
      // written like a panel change (an edit: STORE writes it, the rig shows as changed), not undoable;
      // reaches the DSP through the ring once the engine has loaded the rig. NRPNs a host parameter
      // mirrors are left to that parameter (restored below), without telling the host.
      mRack.Model().ApplyValues(std::vector<std::pair<int, int>>(edits.begin(), edits.end()), false);
      mRack.Flush([](int nrpn, int) {
        for (int p = 0; p < kNumNrpnParams; ++p)
          if (kParamNRPN[p] == nrpn) return true;
        return false;
      });
    }
    RedrawPanel();
  }
  // The parameters this version saved -- not iPlug2's UnserializeParams, which reads as many as there are now:
  // a state from before kLiveMode has 10, and the VST3 wrapper's bypass flag follows right after them.
  {
    const int count = version >= 4 ? (int)kNumParams : kPreLiveStateParams;
    ENTER_PARAMS_MUTEX
    for (int p = 0; p < count && pos >= 0; ++p)
    {
      double v = 0.0;
      pos = chunk.Get(&v, pos);
      // (0.1.9) NaN/inf in a saved parameter cannot happen from our own writer (Set clamps),
      // but a hand-edited or foreign chunk can carry it -- and a NaN parameter poisons the
      // audio path (it propagates through every block). Clamp instead: outside = nearest edge.
      if (!(v == v) || v > 1e30 || v < -1e30) v = 0.0;
      if (pos >= 0) GetParam(p)->Set(v);
    }
    OnParamReset(kPresetRecall);
    LEAVE_PARAMS_MUTEX
  }
  // Before state version 3 the Cabinet parameter sent the cabinet Type (1536), which changes nothing, so the
  // value saved for it was never a choice -- mostly the constructor's "off". Restored as is it would now switch
  // every old project's cabinet off; it takes the rig's own value instead.
  if (version < 3)
  {
    const int v = mRack.Model().Value(kParamNRPN[kCabinet], 1);
    GetParam(kCabinet)->Set(v ? 1.0 : 0.0);
  }
  // The saved rig is gone (2026-11-19): its mirrored values (Gain, Rig Volume...) were set for that rig, not
  // for the one that stays loaded, and priming would play them on it -- that rig's own values instead.
  if (!exists) SeedParamsFromModel(false);
  return pos;
}

// ---- presets + A/B compare (0.1.9) ---------------------------------------------
// The browser's files, the host's bank and the A/B slots all hold the same thing: the state chunk
// SerializeState writes (see "project state" above). One format means a preset saved in the browser
// loads through a host's preset menu, through a project recall and through A/B -- all roads go
// through UnserializeState, so there is exactly one code path to test and one to trust.

void KernAmp::CaptureAB(int slot)
{
  mAB[slot].chunk.Clear();
  if (SerializeState(mAB[slot].chunk))
  {
    mAB[slot].valid = true;
    // the dirty-check fields follow what was captured (only for the live slot A; B is frozen)
    if (slot == 0)
    {
      mABEditsSize = mRack.Model().Edits().size();
      mABRig = mRack.Settings().rigPath;
    }
    const std::string label = slot == 0 ? "A" : "B";
    if (!mPresetName.empty()) mAB[slot].name = label + ": " + mPresetName;
    else
    {
      const std::string& rig = mRack.Settings().rigPath;
      const size_t sep = rig.find_last_of("\\/");
      mAB[slot].name = label + ": " + (sep == std::string::npos ? std::string("no rig") : rig.substr(sep + 1));
    }
  }
}

void KernAmp::UpdateABButton()
{
  IGraphics* g = GetUI();
  if (!g) return;
  if (auto* c = dynamic_cast<kernamp::PanelButtonControl*>(g->GetControlWithTag(kCtrlABSlot)))
  {
    const char* want = mABLive ? "A/B: A" : "A/B: B";
    if (strcmp(c->GetLabelStr(), want) != 0)
    {
      c->SetLabelStr(want);
      c->SetLit(!mABLive);   // B lights: it is the "away" slot you compare against
      c->SetDirty(false);
    }
  }
}

void KernAmp::ToggleAB()
{
  // First use: slot A holds what is live now; B starts empty and takes the live state on the
  // first switch to it (the first press is "hold this, let me change things").
  if (!mAB[0].valid) CaptureAB(0);
  const int from = mABLive ? 0 : 1, to = mABLive ? 1 : 0;
  if (!mAB[to].valid)
  {
    if (to == 1) { CaptureAB(1); mABLive = false; UpdateABButton(); return; }
  }
  // swap: the live state's snapshot goes into the slot we leave, the target's chunk becomes live.
  // The slots hold full state (rig + edits + params), so a swap re-warms the engine when the rigs
  // differ -- the same behaviour as a preset load, one code path.
  CaptureAB(from);
  if (mAB[to].valid)
    UnserializeState(mAB[to].chunk, 0);
  mABLive = !mABLive;
  UpdateABButton();
  RedrawPanel();
}

bool KernAmp::OnPresetScan()
{
  // Read the folder once; remember the name set so the next call can tell "changed" cheaply.
  // The host bank itself is declared once in the constructor (iPlug2 has no API to resize the
  // preset list after init), so this tracks only whether a rescan is worth announcing: the
  // browser always rescans live from disk, and the constructor's bank catches new names on the
  // next instantiation (a reopen of the project, a rescan of the plugin). True = names changed.
  std::vector<std::string> names;
  for (const auto& pf : kernamp::PresetBank::Scan())
  {
    if (!pf.error.empty()) continue;
    if ((int)names.size() < kNumPresets - 1) names.push_back(pf.name);
  }
  bool changed = names != mPresetNames;
  mPresetNames = names;
  return changed;
}

void KernAmp::SavePreset(std::string& name)
{
  std::string error;
  IByteChunk chunk;
  if (!SerializeState(chunk))
  {
    name.clear();
    return;
  }
  const std::string path = kernamp::PresetBank::Save(name, chunk, error);
  if (path.empty())
  {
    name = "";   // the browser shows error already; an empty name means "did not save"
    return;
  }
  mPresetName = name;
  // the host bank follows the folder (the file may be new): cheap rescan next idle is enough,
  // but the slot list the host sees must contain the name now -- RebuildPresetList happens in
  // OnIdle when the browser is closed, or right here when the UI is up.
  OnPresetScan();
}

bool KernAmp::LoadPresetFile(const std::string& path)
{
  std::string error;
  IByteChunk chunk;
  if (!kernamp::PresetBank::Read(path, chunk, error)) return false;
  const int pos = UnserializeState(chunk, 0);
  if (pos < 0) return false;
  // the preset's name is the file's (a .kap that came off disk keeps its name; a host recall of a
  // bank slot keeps the slot's name because RestorePreset set it first -- see the bank's scan)
  const std::string fn = path;
  const size_t slash = fn.find_last_of("/\\"), dot = fn.find_last_of('.');
  mPresetName = fn.substr(slash + 1, dot == std::string::npos ? std::string::npos : dot - slash - 1);
  return true;
}

void KernAmp::TogglePresets()
{
  IGraphics* g = GetUI();
  if (!g) return;
  auto* v = dynamic_cast<kernamp::PresetBrowserView*>(g->GetControlWithTag(kCtrlPresets));
  if (!v) return;
  if (auto* rm = g->GetControlWithTag(kCtrlRigMgr)) rm->Hide(true);
  if (auto* di = g->GetControlWithTag(kCtrlDspInfo)) di->Hide(true);
  if (v->IsHidden()) v->Open(mPresetName);
  else v->Hide(true);
  RedrawPanel();
}

void KernAmp::OnLoadRigClicked()
{
  IGraphics* g = GetUI();
  if (!g) return;
  WDL_String fileName, path;
  g->PromptForFile(fileName, path, EFileAction::Open, "kipr krig stream");
  if (fileName.GetLength() == 0) return;   // cancelled
  mConfig.rigStream = fileName.Get();
  kernamp::SaveConfig(mConfig);
  RequestRewarm();
}

void KernAmp::OnLoadUiDataClicked()
{
  // One step from the user's own update file (kaos.bin): unpacked next to the config, DSP segments and factory rigs
  // extracted, the folders set; the engine re-warms. If the update gave no segments and none are set yet, ask for
  // a folder right away.
  IGraphics* g = GetUI();
  if (!g) return;
  WDL_String fileName, path;
  g->PromptForFile(fileName, path, EFileAction::Open, "bin");
  if (fileName.GetLength() == 0) return;   // cancelled
  ImportKaos(fileName.Get());
  if (!mConfig.fwDir.empty() && kernamp::CountSegmentFiles(mConfig.segDir) == 0) OnChooseSegmentsClicked();
}

void KernAmp::OnChooseSegmentsClicked()
{
  IGraphics* g = GetUI();
  if (!g) return;
  WDL_String dir(mConfig.segDir.c_str());
  g->PromptForDirectory(dir);
  if (dir.GetLength() == 0) return;   // cancelled
  if (!SetSegmentFolder(dir.Get()))
  {
    mImportNote = std::string("No DSP segment files (seg*.p24) in ") + dir.Get();
    UpdateStatusText();
  }
}

bool KernAmp::SetSegmentFolder(const std::string& folder)
{
  std::string dir = folder;
  while (dir.size() > 1 && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();   // dialogs end it with a separator
  const int n = kernamp::CountSegmentFiles(dir);
  if (n == 0) return false;
  mConfig.segDir = dir;
  kernamp::SaveConfig(mConfig);
  mImportNote = std::to_string(n) + " DSP segment files in " + dir;
  RequestRewarm();
  UpdateStatusText();
  return true;
}

void KernAmp::ImportKaos(const std::string& kaosPath)
{
  std::string base = kernamp::GetConfigPath();
  base = base.substr(0, base.find_last_of("\\/"));
  kernamp::ImportResult r;
  std::string err;
  if (!kernamp::ImportUpdate(kaosPath, base, r, err))
  {
    mImportNote = "Import failed: " + err;
    UpdateStatusText();
    return;
  }
  mConfig.fwDir = r.fwDir;
  if (!r.segDir.empty()) mConfig.segDir = r.segDir;
  std::ifstream rigFile(mConfig.rigStream, std::ios::binary);
  if ((mConfig.rigStream.empty() || !rigFile) && !r.firstRig.empty()) mConfig.rigStream = r.firstRig;
  kernamp::SaveConfig(mConfig);
  mImportNote = "Firmware " + r.version + " imported: " + std::to_string(r.segments) + " DSP segments, " + std::to_string(r.rigs) + " factory rigs" +
                (r.engineVersion ? "" : " -- the engine is only verified with 14.2.1 / 14.2.2") +
                (kernamp::CountSegmentFiles(mConfig.segDir) > 0 ? ""
                 : ". No DSP segments (" + r.segError + "): choose a segment folder (Segments...)");
  RequestRewarm();
  UpdateStatusText();
}

void KernAmp::RedrawPanel()
{
  if (IGraphics* g = GetUI())
    if (IControl* c = g->GetControlWithTag(kCtrlPanel)) c->SetDirty(false);
}

// ---- front panel <-> engine ---------------------------------------------------

// Start the mirrored host params at the rig's values, so the first (priming) pass of
// SyncChangedParams captures exactly what the engine was loaded with and sends nothing.
void KernAmp::SeedParamsFromModel(bool fromUi)
{
  for (int p = 0; p < kNumNrpnParams; ++p)
  {
    const int v = mRack.Model().Value(kParamNRPN[p], -1);
    mRigValue[p].store(v < 0 ? -1 : p == kCabinet ? (v ? 1 : 0) : v, std::memory_order_relaxed);
    if (v < 0) continue;
    const double norm = p == kCabinet ? (v ? 1.0 : 0.0) : v / 16383.0;
    GetParam(p)->SetNormalized(norm);
    if (fromUi) SendParameterValueFromUI(p, norm);
  }
}

// NRPNs a host parameter mirrors go through that parameter, so host automation stays the single
// source of truth (SyncChangedParams sends them); everything else goes through RackEngine's ring.
bool KernAmp::MirrorWrite(int nrpn, int value)
{
  for (int p = 0; p < kNumNrpnParams; ++p)
  {
    if (kParamNRPN[p] != nrpn) continue;
    const double norm = p == kCabinet ? (value ? 1.0 : 0.0) : value / 16383.0;
    GetParam(p)->SetNormalized(norm);
    SendParameterValueFromUI(p, norm);
    return true;
  }
  return false;
}

void KernAmp::FlushPanelWrites()
{
  mRack.Flush([this](int n, int v) { return MirrorWrite(n, v); });
  RedrawPanel();
}

void KernAmp::SyncPanelFromParams()
{
  bool changed = false;
  for (int p = 0; p < kNumNrpnParams; ++p)
  {
    const int v = p == kCabinet ? (GetParam(p)->Value() > 0.5 ? 1 : 0) : (int)std::lround(GetParam(p)->GetNormalized() * 16383.0);
    if (mRack.Model().Value(kParamNRPN[p], -1) != v) { mRack.Model().SyncValue(kParamNRPN[p], v); changed = true; }
  }
  if (changed) RedrawPanel();
}

double KernAmp::KnobValue(kernamp::RackKnob k) const
{
  double v = 0.0;
  if (mRack.KnobValue(k, v)) return v;
  if (k == kernamp::RackKnob::Gain) return GetParam(kGain)->GetNormalized();
  if (k == kernamp::RackKnob::Volume) return GetParam(kRigVol)->GetNormalized();
  return 0.0;
}

void KernAmp::KnobMoved(kernamp::RackKnob k, double delta)
{
  if (!mRack.HandleKnob(k, delta))
  {
    // host-owned knobs: GAIN (mirrors Stack/Amp/Gain) and VOLUME (mirrors Patch/Volume, the rig volume, as on
    // the device; until 2026-11-19 it was the plugin's output trim, which is not part of the rig and so never
    // followed it -- that one is the host parameter "Output" now)
    const int p = k == kernamp::RackKnob::Gain ? kGain : k == kernamp::RackKnob::Volume ? kRigVol : -1;
    if (p >= 0)
    {
      const double v = std::clamp(GetParam(p)->GetNormalized() + delta, 0.0, 1.0);
      GetParam(p)->SetNormalized(v);
      SendParameterValueFromUI(p, v);
      SyncPanelFromParams();
      if (p == kGain) mRack.ShowKnobValue("Gain", mRack.FormatValue("Stack/Amp/Gain", (int)std::lround(v * 16383.0)));
      else mRack.ShowKnobValue("Rig Volume", mRack.FormatValue("Patch/Volume", (int)std::lround(v * 16383.0)));
    }
  }
  FlushPanelWrites();
}

// Double-click on a knob: back to the loaded rig's value (RackEngine::ResetKnob). GAIN and VOLUME are host parameters
// mirroring Stack/Amp/Gain and Patch/Volume: the rig's value of those, set like a turn of the knob (the host sees it).
void KernAmp::KnobReset(kernamp::RackKnob k)
{
  if (!mRack.ResetKnob(k))
  {
    const int p = k == kernamp::RackKnob::Gain ? kGain : k == kernamp::RackKnob::Volume ? kRigVol : -1;
    const int v = p >= 0 ? mRack.Model().LoadedValue(kParamNRPN[p], -1) : -1;
    if (v >= 0)
    {
      const double norm = v / 16383.0;
      GetParam(p)->SetNormalized(norm);
      SendParameterValueFromUI(p, norm);
      SyncPanelFromParams();
      if (p == kGain) mRack.ShowKnobValue("Gain", mRack.FormatValue("Stack/Amp/Gain", v));
      else mRack.ShowKnobValue("Rig Volume", mRack.FormatValue("Patch/Volume", v));
    }
  }
  FlushPanelWrites();
}

void KernAmp::ButtonPressed(kernamp::RackButton b)
{
  mRack.HandleButton(b);
  FlushPanelWrites();
}

void KernAmp::UpdateStatusText()
{
  IGraphics* g = GetUI();
  if (!g) return;
  IControl* c = g->GetControlWithTag(kCtrlStatus);   // the classic status window (touch: null)

  // the status window's tone, and the Import key breathing on the very first run (no firmware yet)
  kernamp::StatusDisplayControl::Tone tone = kernamp::StatusDisplayControl::Tone::kNeutral;
  bool importEmphasis = false;
  const char* msg = "not configured";
  switch (mRack.GetStatus())
  {
    case kernamp::RackEngine::kNotConfigured:
      msg = mConfig.fwDir.empty() ? "not configured -- Import kaos.bin... (your Profiler update file)"
          : mConfig.segDir.empty() ? "not configured -- Segments... (the folder with your DSP segment files)"
                                   : "not configured -- Rig... (choose a rig)";
      tone = kernamp::StatusDisplayControl::Tone::kAttention;
      importEmphasis = mConfig.fwDir.empty();
      break;
    case kernamp::RackEngine::kWarming:
    {
      // The engine is built by the first audio block. No block for a while = no audio at all (2026-11-20, a MacBook:
      // the standalone app's stream had not opened on a mono input, and "loading engine..." stayed forever)
      using clk = std::chrono::steady_clock;
      if (mRack.AudioStarted()) mNoAudioSince = clk::time_point{};
      else if (mNoAudioSince == clk::time_point{}) mNoAudioSince = clk::now();
      const bool noAudio = !mRack.AudioStarted() && clk::now() - mNoAudioSince > std::chrono::seconds(3);
#if defined(APP_API)
#if defined(_WIN32)
      msg = noAudio ? "waiting for audio -- the device did not start: open the audio settings (the gear, top right)" : "loading engine...";
#else
      msg = noAudio ? "waiting for audio -- the device did not start: check the audio settings" : "loading engine...";
#endif
#else
      msg = noAudio ? "waiting for audio from the host" : "loading engine...";
#endif
      break;
    }
    case kernamp::RackEngine::kReady:
      msg = (mHostSampleRate == kDspSampleRate) ? "ready" : mHostRateOn ? "ready (resampled to 44.1 kHz, +2.3 ms)" : "ready (best at 44.1 kHz)";
      tone = kernamp::StatusDisplayControl::Tone::kReady;
      break;
    case kernamp::RackEngine::kFailed: msg = "failed to load -- check the firmware/rig paths"; tone = kernamp::StatusDisplayControl::Tone::kWarn; break;
    default: break;
  }
  std::string full = msg;
  // what is loaded: firmware version (the user's update, X/Versions.xml) and the Profiler generation
  const auto& ver = mRack.Firmware().versions();
  const auto vn = ver.find("Version.Number");
  if (vn != ver.end()) full += "   |   OS " + vn->second + " " + mRack.Settings().model;
  if (mRack.GetStatus() == kernamp::RackEngine::kReady)
  {
    // basic performance: share of real time the emulated DSP takes, its instruction rate
    const kernamp::DspInfo d = mRack.GetDspInfo();
    if (d.running)
    {
      char perf[64];
      snprintf(perf, sizeof perf, "   |   DSP %.0f%%  %.0f MIPS", d.load * 100.0, d.mips);
      full += perf;
      if (d.lookahead)   // Live mode: the DSP's own latency, and whether every early sample was final
        full += d.lookaheadMismatches ? "   |   LIVE (check DSP Info: mismatches)" : "   |   LIVE: DSP latency 2.9 ms";
    }
  }
  const std::string& pending = mRack.PendingRig();
  if (!pending.empty()) full += "   |   next rig: " + pending.substr(pending.find_last_of("\\/") + 1);
  if (!mRack.Error().empty()) full += "   |   " + mRack.Error();
  if (!mImportNote.empty()) full += "   |   " + mImportNote;
  if (mRack.HostTempoActive())
  {
    char t[48];
    snprintf(t, sizeof t, "   |   tempo: host %.1f bpm", mRack.TempoBpm());
    full += t;
  }
#ifdef KERNAMP_RIGMANAGER_NET
  if (mRmLink)
  {
    using S = kernamp::RmLink::State;
    switch (mRmLink->GetState())
    {
      case S::Starting: full += "   |   RM: starting (needs a loaded engine)"; break;
      case S::Waiting: full += "   |   RM: waiting for Rig Manager"; break;
      case S::Connected: full += "   |   RM: connected"; break;
      case S::Error: full += "   |   RM: " + mRmLink->LastError(); break;
      default: break;
    }
  }
#endif
  // (0.2.0) the touch chassis has no classic status window: the text still builds (the touch
  // telemetry strip and the settings overlay read it); the classic controls are written when they
  // are attached.
  mStatusLine = full;
  if (!c) return;
  c->As<ITextControl>()->SetStr(full.c_str());
  if (auto* s = dynamic_cast<kernamp::StatusDisplayControl*>(c)) s->SetTone(tone);
  if (auto* import = dynamic_cast<kernamp::PanelButtonControl*>(g->GetControlWithTag(kCtrlLoadUi)))
    import->SetEmphasis(importEmphasis);
}

// Audio thread, engine ready. Prime once per engine (capture current values without sending, so the
// loaded profile is not overwritten), then push only CHANGED values as single-NRPN SysEx.
void KernAmp::SyncChangedParams(KemperCore& core)
{
  const uint32_t gen = mRack.EngineGeneration();
  if (mPrimedGen != gen) { mParamsPrimed = false; mPrimedGen = gen; }
  for (int p = 0; p < kNumNrpnParams; ++p)
  {
    const int val14 = (p == kCabinet)
      ? (GetParam(p)->Value() > 0.5 ? 1 : 0)
      : (int)std::lround(GetParam(p)->GetNormalized() * 16383.0);

    // A fresh engine has what its rig stream gave it: the rig's own values. A param that differs from those
    // (restored with the project, automated, moved while the engine warmed) is sent now. Before
    // 2026-11-19 priming took the params' current values as "sent", so a project reopened with GAIN at 70 %
    // on a rig stored at 50 % showed 70 % and played 50 %. A param the rig does not have keeps the old
    // rule: not sent until it moves (its default is not a value the rig asked for).
    if (!mParamsPrimed)
    {
      const int rigV = mRigValue[p].load(std::memory_order_relaxed);
      mLastSent[p] = rigV >= 0 ? rigV : val14;
    }
    if (val14 != mLastSent[p])
    {
      uint8_t msg[8];
      EncSingle(msg, kParamNRPN[p], val14);
      core.sendSysEx(msg, 8);
      mLastSent[p] = val14;
    }
  }
  mParamsPrimed = true;
}

#if IPLUG_DSP

void KernAmp::SetupHostRate()
{
  // Called on activation AND on every host reset (rate / buffer-size change) -- the standalone's
  // settings dialog reconfigures the stream without re-activating the plug, so OnActivate alone
  // left a stale rate here and the resampler converted with the wrong ratio (pitch + tone shift).
  mHostSampleRate = GetSampleRate();
  const double ratio = kDspSampleRate / mHostSampleRate;
  const size_t cap = (size_t)(GetBlockSize() * std::max(1.0, ratio)) + 8;
  mDspIn.assign(cap, 0);
  mDspOutL.assign(cap, 0);
  mDspOutR.assign(cap, 0);
  mDspRet.assign(cap, 0);
  mDspSend.assign(cap, 0);
  mTestBuf.assign((size_t)GetBlockSize() + 8, 0);
  mDspFramesAccum = 0.0;
  // another host rate: the streaming resampler (starts empty: its FIFO holds the head start, see HostRate.h)
  mHostRateOn = mHostRate.Setup(mHostSampleRate, kDspSampleRate, GetBlockSize());
  for (auto* v : {&mHrIn0, &mHrIn1, &mHrOut0, &mHrOut1, &mHrOut2}) v->assign((size_t)GetBlockSize() + 8, 0.0);
}

void KernAmp::OnActivate(bool active)
{
  if (active)
  {
    SetupHostRate();
  }
  else
  {
    mRack.Release();                  // the next activation claims and warms again
  }
}

void KernAmp::OnReset()
{
  SetupHostRate();
#if !defined(APP_API)
  // the resampler's group delay is part of the plug-in's reported latency (hosts only; the app
  // knows its own device latency). Report it so hosts can compensate in PDC.
  SetLatency(mHostRateOn ? mHostRate.LatencyHostFrames() : 0);
#endif
  RedrawPanel();   // the status line ("resampled to 44.1 kHz") depends on the rate
}

void KernAmp::OnIdle()
{
  mSender.TransmitData(*this);   // push analyzer data + run the FFT (main thread)
#if IPLUG_EDITOR
  // (0.2.0, guide 5.1) the touch knobs' coalesced turns: flushed at most every 25 ms, so a 120 Hz
  // drag cannot flood the DSP's write queue; the final value went out on mouse-up already
  {
    bool any = false;
    for (int i = 0; i < (int)kernamp::RackKnob::Count && !any; ++i) any = mKnobQueued[i];
    if (any)
    {
      const auto now = std::chrono::steady_clock::now();
      if (now - mKnobQueueLast >= std::chrono::milliseconds(25))
      {
        mKnobQueueLast = now;
        FlushQueuedKnobTurns();
      }
    }
  }
  // (v3.1 section 2.2) the small layout's TOOLS drawer rides its modal layer control: while it is
  // open the layer draws the scrim + card over the chassis AND the live LCD (the kaos.bin page
  // stays visible through the scrim, never a black screen), and it takes every tap itself -- the
  // LCD needs no mouse-ignore and no hide; the layer is above it in the z-order.
  if (mTouchAttached)
  {
    IGraphics* g = GetUI();
    if (g)
    {
      const auto* chassis = dynamic_cast<const kernamp::TouchPanelControl*>(g->GetControlWithTag(kCtrlTouchPanel));
      IControl* lcd = g->GetControlWithTag(kCtrlTouchLcd);
      IControl* drawer = g->GetControlWithTag(kCtrlTouchDrawer);
      if (chassis && lcd && drawer)
      {
        const bool open = chassis->toolsOpen();
        if (drawer->IsHidden() == open)   // keep them in lockstep, exactly once
        {
          drawer->Hide(!open);
          g->SetAllControlsDirty();   // the scrim covers everything; repaint the canvas once
        }
      }
    }
  }
  UpdateStatusText();
  SyncPanelFromParams();
  // host tempo -> the panel model (and back over a tempo edited by hand); the DSP already has it
  if (mRack.FollowHostTempo()) FlushPanelWrites();
#ifdef KERNAMP_RIGMANAGER_NET
  // Rig Manager: its parameter writes go into the model (flushed here), its rig loads are applied by
  // mRack.Idle() below; the plugin's own changes are reported back (net/RmLink.h)
  if (mRmLink && mRmLink->Idle(mRack)) FlushPanelWrites();
  UpdateRmLinkButton();   // turned on in another instance: this one went off
#endif
  UpdateLiveButton();     // the host may have restored the parameter
  // MIDI Program Change (stored by ProcessMidiMsg): the rig its MIDI assignment names, or by default the
  // n-th rig in browse order (panel/MidiAssign.h). Loaded like a rig chosen in the browser -- SelectRig,
  // applied by mRack.Idle() just below. Not in PERFORM mode: there the device's program changes pick
  // performance slots, which this plugin does not do yet.
  // MIDI Control Changes (stored by ProcessMidiMsg), in order
  for (uint32_t t = mCcTail.load(std::memory_order_relaxed); t != mCcHead.load(std::memory_order_acquire); ++t)
  {
    const uint16_t m = mCcRing[t % kCcRing];
    mCcTail.store(t + 1, std::memory_order_release);
    HandleMidiCC(m >> 8, m & 0x7f);
  }
  const int program = mPendingProgram.exchange(-1);
  if (program >= 0 && mRack.Mode() != 3)
  {
    const std::string rig = kernamp::RigForProgram(mRack.BrowseFolder(), mRack.BrowseList(), program);
    if (!rig.empty() && rig != mRack.Settings().rigPath) mRack.SelectRig(rig, false);
  }
  // pushes writes the ring had no room for; applies a debounced rig step (BROWSE / RIG keys)
  if (mRack.Idle())
  {
    // a performance slot ("perf:...") is not a file: the config keeps the last rig file
    if (kernamp::RackEngine::IsFilePath(mRack.Settings().rigPath)) mConfig.rigStream = mRack.Settings().rigPath;
    kernamp::SaveConfig(mConfig);
    SeedParamsFromModel(true);
    RedrawPanel();
  }
  if (mRack.TakePedalLinksChanged())   // a pedal link toggled on the SYSTEM page: kept like the device keeps it
  {
    mConfig.pedalLinks = mRack.PedalLinks();
    kernamp::SaveConfig(mConfig);
    RedrawPanel();   // the partner of the toggled link may have gone off
  }
  if (mRack.TakeRedraw()) RedrawPanel();   // e.g. a notice on the LCD timed out
  if (mRack.TakeProfileChanged()) { SeedParamsFromModel(true); RedrawPanel(); }   // a new profile's amp values
  // A/B (0.1.9): the A slot follows the state whenever it is the live one and the user changed
  // something (a knob, a rig) -- so "A" always means "what I am hearing and editing", and the
  // swap only needs to restore B. Cheap: SerializeState is a few hundred bytes, once a tick.
  if (mABLive && (mRack.Model().Edits().size() != mABEditsSize || mRack.Settings().rigPath != mABRig))
    CaptureAB(0);
  if (!mUiTest.empty()) RunUiTestStep();
#endif
}

void KernAmp::ProcessMidiMsg(const IMidiMsg& msg)
{
  // audio thread: nothing but the hand-off (the last program wins if several arrive between idle ticks)
  if (msg.StatusMsg() == IMidiMsg::kProgramChange) mPendingProgram.store(msg.Program(), std::memory_order_relaxed);
  else if (msg.StatusMsg() == IMidiMsg::kControlChange)
  {
    const uint32_t h = mCcHead.load(std::memory_order_relaxed);
    if (h - mCcTail.load(std::memory_order_acquire) < kCcRing)
    {
      mCcRing[h % kCcRing] = (uint16_t)(((msg.mData1 & 0x7f) << 8) | (msg.mData2 & 0x7f));
      mCcHead.store(h + 1, std::memory_order_release);
    }
  }
}

// A Control Change from a floorboard / the host (UI thread, in order). The device's CC map (RackEngine::HandleMidiCC),
// its NRPN (CC 99/98 address, then 6 + 38, or 119 with a 7-bit value), and the two that are the plug-in's: 31 opens /
// closes the tuner (the mode knob), 72 is GAIN (a host parameter, so the host sees it move). All MIDI channels (the
// device's default, OMNI).
void KernAmp::HandleMidiCC(int cc, int v)
{
  switch (cc)
  {
    case 99: mNrpnMsb = v; return;
    case 98: mNrpnLsb = v; return;
    case 6: mNrpnValMsb = v; return;
    case 38: case 119:
      if (mNrpnMsb >= 0 && mNrpnLsb >= 0)
        mRack.HandleMidiNrpn(mNrpnMsb * 128 + mNrpnLsb, cc == 38 ? mNrpnValMsb * 128 + v : kernamp::RackEngine::Midi7To14(v));
      break;
    case 31:   // 1 opens the tuner, 0 closes it (back to the mode it came from)
      if (v != 0 && mPanelMode != 1) { mModeBeforeTuner = mPanelMode; SetMode(1); }
      else if (v == 0 && mPanelMode == 1) SetMode(mModeBeforeTuner > 0 ? mModeBeforeTuner : 2);
      return;
    case 72:
    {
      const double norm = kernamp::RackEngine::Midi7To14(v) / 16383.0;
      GetParam(kGain)->SetNormalized(norm);
      SendParameterValueFromUI(kGain, norm);
      SyncPanelFromParams();
      mRack.ShowKnobValue("Gain", mRack.FormatValue("Stack/Amp/Gain", (int)std::lround(norm * 16383.0)));
      break;
    }
    default:
      if (!mRack.HandleMidiCC(cc, v)) return;
      break;
  }
  FlushPanelWrites();
  RedrawPanel();
}

void KernAmp::ProcessBlock(sample** inputs, sample** outputs, int nFrames)
{
  const int nOut = NOutChansConnected();
  const int nIn = NInChansConnected();

  // KERNAMP_TESTINPUT: a looped file replaces the input (test driver only; buffer from OnActivate)
  if (!mTestInput.empty() && (int)mTestBuf.size() >= nFrames)
  {
    for (int s = 0; s < nFrames; ++s)
    {
      mTestBuf[(size_t)s] = (sample)mTestInput[mTestInputPos];
      if (++mTestInputPos >= mTestInput.size()) mTestInputPos = 0;
    }
    mTestIn[0] = mTestBuf.data();
    mTestIn[1] = nIn > 1 ? inputs[1] : nullptr;   // the Return stays the host's
    inputs = mTestIn;
  }

  // RackEngine: claims + warms the engine on the first block after a (re)configure; while it warms, or
  // when another instance owns the engine, there is no core and we output silence. EndBlock must run
  // on every path (the guard), since teardown waits for in-flight blocks.
  struct BlockGuard { kernamp::RackEngine& r; ~BlockGuard() { r.EndBlock(); } } blockGuard{mRack};
  mRack.FeedInput(nIn > 0 ? inputs[0] : nullptr, nFrames, mHostSampleRate);   // tuner (only while tuning)
  // mode knob at OFF: the device is off -- silence (runs before EndBlock: declared after blockGuard)
  struct OffGuard { kernamp::RackEngine& r; sample** o; int nc, nf; ~OffGuard() {
    if (r.Mode() == 0) for (int c = 0; c < nc; ++c) for (int s = 0; s < nf; ++s) o[c][s] = (sample)0; } }
    offGuard{mRack, outputs, nOut, nFrames};
  // Host tempo for the rig tempo and the TAP light. The standalone app has no host: its "tempo" is a fixed
  // default, so it keeps the rig's tempo.
#if defined(APP_API)
  mRack.SetFollowHostTempo(false);
#else
  mRack.SetFollowHostTempo(GetParam(kTempoSync)->Bool());
  mRack.SetHostTime(GetTempo(), GetPPQPos(), GetTransportIsRunning());
#endif
  mRack.SetLiveMode(GetParam(kLiveMode)->Bool());   // the setting the next engine warms with
  KemperCore* core = mRack.BeginBlock(GetRenderingOffline());
  if (!core)
  {
    for (int c = 0; c < nOut; ++c)
      for (int s = 0; s < nFrames; ++s)
        outputs[c][s] = (sample)0;
    AccumulateMeters(nIn > 0 ? inputs[0] : nullptr, nullptr, nullptr, nFrames);
    FeedAnalyzer(inputs, outputs, nIn, nFrames);
    return;
  }

  // Live mode: the main output 64 frames early, switched at once (RackEngine::SetLiveMode)
  core->setOutputLookahead(GetParam(kLiveMode)->Bool() ? kernamp::RackEngine::kLiveLookahead : 0);

  // Push any changed knob/automation values + queued panel NRPNs into the engine (live).
  SyncChangedParams(*core);
  mRack.DrainWrites(*core);
  mRack.SendHostTempo(*core);   // after the panel's writes: the host tempo wins over a stale one in the ring

  const double outGain = DBToAmp(GetParam(kOutputGain)->Value());
  // PROFILER mode: input R is the Return from the reference amp, output R the Send to it (stereo I/O kept:
  // an extra bus would change the plug-in's layout in existing projects)
  const bool profIo = mRack.ProfilingIo();
  // KERNAMP_PROFLOOP (test driver): the Send of the previous block comes back as the Return -- a perfect
  // cable from output R to input R, through the host-rate path (resampling included)
  static const bool kProfLoop = getenv("KERNAMP_PROFLOOP") != nullptr;
  if ((int)mLoopBuf.size() < nFrames) mLoopBuf.assign((size_t)nFrames, (sample)0);
  const sample* retIn = !profIo ? nullptr : kProfLoop ? mLoopBuf.data() : (nIn > 1 ? inputs[1] : nullptr);
  const bool native = std::fabs(mHostSampleRate - kDspSampleRate) < 1.0;

  if (native)
  {
    // 1:1 fast path (the tested configuration).
    for (int s = 0; s < nFrames; ++s)
      mDspIn[s] = ToDsp24(nIn > 0 ? inputs[0][s] : (sample)0);
    if (profIo)
      for (int s = 0; s < nFrames; ++s)
        mDspRet[s] = ToDsp24(retIn ? retIn[s] : (sample)0);

    core->setProfilingIo(profIo ? mDspRet.data() : nullptr, profIo ? mDspSend.data() : nullptr);
    core->renderBlock(mDspIn.data(), mDspOutL.data(), mDspOutR.data(), (size_t)nFrames);
    mRack.AfterRender(*core);
    if (profIo) mRack.MeterProfilingIo(mDspSend.data(), mDspRet.data(), (size_t)nFrames);

    for (int s = 0; s < nFrames; ++s)
    {
      const sample l = FromDsp24(mDspOutL[s], outGain);
      const sample r = FromDsp24(mDspOutR[s], outGain);
      if (nOut > 0) outputs[0][s] = l;
      for (int c = 1; c < nOut; ++c) outputs[c][s] = r;
      // PROFILER: output R is the Send to the reference amp, at the DSP's own level (no output trim)
      if (profIo)
      {
        const sample snd = FromDsp24(mDspSend[s], 1.0);
        mLoopBuf[(size_t)s] = snd;
        if (nOut > 1) outputs[1][s] = snd;
      }
    }
    AccumulateOutput(outputs, nOut, nFrames);
    AccumulateMeters(nIn > 0 ? inputs[0] : nullptr, nOut > 0 ? &outputs[0][0] : nullptr,
                     nOut > 1 ? outputs[1] : nullptr, nFrames);
    FeedAnalyzer(inputs, outputs, nIn, nFrames);
    return;
  }

  // Another host rate: the streaming polyphase resampler, in (guitar, Return) and out (L, R, Send) -- HostRate.h
  if (mHostRateOn)
  {
    if ((int)mHrIn0.size() < nFrames)   // a host block above GetBlockSize(): allowed by nothing, but cheap to survive
      for (auto* v : {&mHrIn0, &mHrIn1, &mHrOut0, &mHrOut1, &mHrOut2}) v->assign((size_t)nFrames, 0.0);
    for (int s = 0; s < nFrames; ++s)
    {
      mHrIn0[(size_t)s] = nIn > 0 ? (double)inputs[0][s] : 0.0;
      mHrIn1[(size_t)s] = (profIo && retIn) ? (double)retIn[s] : 0.0;
    }
    auto render = [&](const double* i0, const double* i1, int k, double* o0, double* o1, double* o2)
    {
      if ((size_t)k > mDspIn.size()) { mDspIn.resize((size_t)k); mDspOutL.resize((size_t)k); mDspOutR.resize((size_t)k); mDspRet.resize((size_t)k); mDspSend.resize((size_t)k); }
      for (int j = 0; j < k; ++j)
      {
        mDspIn[(size_t)j] = ToDsp24(i0[j]);
        if (profIo) mDspRet[(size_t)j] = ToDsp24(i1[j]);
      }
      core->setProfilingIo(profIo ? mDspRet.data() : nullptr, profIo ? mDspSend.data() : nullptr);
      if (k > 0) core->renderBlock(mDspIn.data(), mDspOutL.data(), mDspOutR.data(), (size_t)k);   // k can be 0 for a tiny host block
      mRack.AfterRender(*core);
      if (profIo && k > 0) mRack.MeterProfilingIo(mDspSend.data(), mDspRet.data(), (size_t)k);
      for (int j = 0; j < k; ++j)
      {
        o0[j] = (double)mDspOutL[(size_t)j];
        o1[j] = (double)mDspOutR[(size_t)j];
        o2[j] = profIo ? (double)mDspSend[(size_t)j] : 0.0;
      }
    };
    mHostRate.Process(mHrIn0.data(), mHrIn1.data(), nFrames, mHrOut0.data(), mHrOut1.data(), mHrOut2.data(), render);
    for (int s = 0; s < nFrames; ++s)
    {
      const sample l = (sample)(mHrOut0[(size_t)s] / k24BitScale * outGain);
      const sample r = (sample)(mHrOut1[(size_t)s] / k24BitScale * outGain);
      if (nOut > 0) outputs[0][s] = l;
      for (int c = 1; c < nOut; ++c) outputs[c][s] = r;
      if (profIo)
      {
        const sample snd = (sample)(mHrOut2[(size_t)s] / k24BitScale);   // the Send at the DSP's own level, as at 44.1 kHz
        mLoopBuf[(size_t)s] = snd;
        if (nOut > 1) outputs[1][s] = snd;
      }
    }
    AccumulateOutput(outputs, nOut, nFrames);
    AccumulateMeters(nIn > 0 ? inputs[0] : nullptr, nOut > 0 ? &outputs[0][0] : nullptr,
                     nOut > 1 ? outputs[1] : nullptr, nFrames);
    mSender.ProcessBlock(outputs, nFrames, kCtrlSpectrum, nOut);
    return;
  }

  // A host rate with no small integer ratio to 44.1 kHz: block-local linear resample (the old v0 path; aliases and
  // glitches at block boundaries, see HostRate.h -- kept only so such a host still gets sound).
  mDspFramesAccum += nFrames * (kDspSampleRate / mHostSampleRate);
  int k = (int)std::floor(mDspFramesAccum);
  mDspFramesAccum -= k;
  if (k < 1) k = 1;
  if ((size_t)k > mDspIn.size()) { mDspIn.resize(k); mDspOutL.resize(k); mDspOutR.resize(k); mDspRet.resize(k); mDspSend.resize(k); }

  // host input (nFrames) -> dsp input (k)
  for (int j = 0; j < k; ++j)
  {
    double sp = (j + 0.5) * (double)nFrames / (double)k - 0.5;
    int i0 = (int)std::floor(sp);
    double frac = sp - i0;
    int i1 = i0 + 1;
    i0 = std::clamp(i0, 0, nFrames - 1);
    i1 = std::clamp(i1, 0, nFrames - 1);
    const sample a = nIn > 0 ? inputs[0][i0] : (sample)0;
    const sample b = nIn > 0 ? inputs[0][i1] : (sample)0;
    mDspIn[j] = ToDsp24(a + (b - a) * frac);
    if (profIo)
    {
      const sample ra = retIn ? retIn[i0] : (sample)0;
      const sample rb = retIn ? retIn[i1] : (sample)0;
      mDspRet[j] = ToDsp24(ra + (rb - ra) * frac);
    }
  }

  core->setProfilingIo(profIo ? mDspRet.data() : nullptr, profIo ? mDspSend.data() : nullptr);
  core->renderBlock(mDspIn.data(), mDspOutL.data(), mDspOutR.data(), (size_t)k);
  mRack.AfterRender(*core);
  if (profIo) mRack.MeterProfilingIo(mDspSend.data(), mDspRet.data(), (size_t)k);

  // dsp output (k) -> host output (nFrames)
  for (int s = 0; s < nFrames; ++s)
  {
    double dp = (s + 0.5) * (double)k / (double)nFrames - 0.5;
    int i0 = (int)std::floor(dp);
    double frac = dp - i0;
    int i1 = i0 + 1;
    i0 = std::clamp(i0, 0, k - 1);
    i1 = std::clamp(i1, 0, k - 1);
    const sample l = FromDsp24((int32_t)(mDspOutL[i0] + (mDspOutL[i1] - mDspOutL[i0]) * frac), outGain);
    const sample r = FromDsp24((int32_t)(mDspOutR[i0] + (mDspOutR[i1] - mDspOutR[i0]) * frac), outGain);
    if (nOut > 0) outputs[0][s] = l;
    for (int c = 1; c < nOut; ++c) outputs[c][s] = r;
    if (profIo)
    {
      const sample snd = FromDsp24((int32_t)(mDspSend[i0] + (mDspSend[i1] - mDspSend[i0]) * frac), 1.0);
      mLoopBuf[(size_t)s] = snd;
      if (nOut > 1) outputs[1][s] = snd;
    }
  }
  AccumulateOutput(outputs, nOut, nFrames);
  AccumulateMeters(nIn > 0 ? inputs[0] : nullptr, nOut > 0 ? &outputs[0][0] : nullptr,
                     nOut > 1 ? outputs[1] : nullptr, nFrames);
  mSender.ProcessBlock(outputs, nFrames, kCtrlSpectrum, nOut);
}

// Feed the analyzer with dry input (ch0) overlaid against amp output (ch1) for comparison.
void KernAmp::FeedAnalyzer(sample** inputs, sample** outputs, int nIn, int nFrames)
{
  sample* viz[2] = { (nIn > 0 && inputs && inputs[0]) ? inputs[0] : outputs[0], outputs[0] };
  mSender.ProcessBlock(viz, nFrames, kCtrlSpectrum, 2);
}

// Spectrum analyzer plumbing (mirrors the iPlug2 IPlugVisualizer example).
void KernAmp::SyncSpectrumUI()
{
  auto sr = GetSampleRate();
  auto fftSize = mSender.GetFFTSize();
  auto overlap = mSender.GetOverlap();
  auto windowType = static_cast<int>(mSender.GetWindowType());
  SendControlMsgFromDelegate(kCtrlSpectrum, IVSpectrumAnalyzerControl<>::kMsgTagSampleRate, sizeof(double), &sr);
  SendControlMsgFromDelegate(kCtrlSpectrum, IVSpectrumAnalyzerControl<>::kMsgTagFFTSize, sizeof(int), &fftSize);
  SendControlMsgFromDelegate(kCtrlSpectrum, IVSpectrumAnalyzerControl<>::kMsgTagOverlap, sizeof(int), &overlap);
  SendControlMsgFromDelegate(kCtrlSpectrum, IVSpectrumAnalyzerControl<>::kMsgTagWindowType, sizeof(int), &windowType);
}

bool KernAmp::OnMessage(int msgTag, int ctrlTag, int dataSize, const void* pData)
{
  if (msgTag == IVSpectrumAnalyzerControl<>::kMsgTagFFTSize)
  {
    mSender.SetFFTSize(*reinterpret_cast<const int*>(pData));
    return true;
  }
  if (msgTag == IVSpectrumAnalyzerControl<>::kMsgTagOverlap)
  {
    mSender.SetFFTSizeAndOverlap(mSender.GetFFTSize(), *reinterpret_cast<const int*>(pData));
    return true;
  }
  if (msgTag == IVSpectrumAnalyzerControl<>::kMsgTagWindowType)
  {
    mSender.SetWindowType(static_cast<ISpectrumSender<2>::EWindowType>(*reinterpret_cast<const int*>(pData)));
    return true;
  }
  return false;
}

void KernAmp::OnUIOpen()
{
  SyncSpectrumUI();
#if defined(APP_API) && defined(_WIN32)
  RegisterChromeMetrics();   // tell the app host where the canvas title strip sits (see below)
#endif
}

#if defined(APP_API) && defined(_WIN32)

// The app's preferences page: the gear key / Ctrl+, open it; the page sits over the panel and the
// bottom bar (their own overlays close, like the DSP Info / Rig Manager pages do).
void KernAmp::ToggleAppSettings()
{
  IGraphics* g = GetUI();
  if (!g) return;
  auto* v = dynamic_cast<kernamp::AppSettingsView*>(g->GetControlWithTag(kCtrlAppSettings));
  if (!v) return;
  CloseOverlaysForSettings();
  if (auto* ts = g->GetControlWithTag(kCtrlTouchSettings)) ts->Hide(true);   // one settings page at a time
  if (v->IsHidden()) v->Open();
  else v->Close();
  RedrawPanel();
}

void KernAmp::OnAppPreferencesRequested()
{
  ToggleAppSettings();
}

// Tell the app host where the custom title strip and its keys sit, in logical canvas units -- the
// host maps them to pixels at hit-test time, so any window scale / DPI follows without a word.
// Called when the UI opens (the layout is fixed: the metrics never change afterwards).
void KernAmp::RegisterChromeMetrics()
{
  IPlugAPPHost* host = GetAppHost();
  IGraphics* g = GetUI();
  if (!host || !g) return;
  IPlugAPPHost::ChromeMetrics m;
  m.mEnabled = true;
  m.mCanvasW = (float)g->Width();
  m.mCanvasH = (float)g->Height();
  m.mTitleH = kernamp::kAppTitleH;
  const IRECT strip(0.f, 0.f, m.mCanvasW, m.mTitleH);
  for (int i = 0; i < kernamp::AppTitleBar::kNumKeys; i++)
    m.mBtnL[i] = kernamp::AppTitleBar::ButtonRect(strip, i).L;
  const IRECT key = kernamp::AppTitleBar::ButtonRect(strip, 0);
  m.mBtnT = key.T;
  m.mBtnW = key.W();
  m.mBtnH = key.H();
  host->SetChromeMetrics(m);
}

#endif  // APP_API && _WIN32

// ---- test driver ---------------------------------------------------------------

void KernAmp::AccumulateOutput(sample** outputs, int nOut, int nFrames)
{
  if (mUiTest.empty() || nOut < 1) return;   // only the test driver reads these
  double e = 0.0;
  for (int s = 0; s < nFrames; ++s) e += (double)outputs[0][s] * outputs[0][s];
  mOutSumSq.store(mOutSumSq.load(std::memory_order_relaxed) + e, std::memory_order_relaxed);   // single writer
  mOutFrames.store(mOutFrames.load(std::memory_order_relaxed) + nFrames, std::memory_order_relaxed);
}

void KernAmp::DumpUiTestState(const std::string& name)
{
  static double lastE = 0.0;
  static long lastN = 0;
  const double e = mOutSumSq.load(), de = e - lastE;
  const long n = mOutFrames.load(), dn = n - lastN;
  lastE = e;
  lastN = n;
  std::ofstream o(mUiTestDir + name + ".txt");
  const kernamp::PanelState& st = mRack.Model().State();
  const kernamp::LcdState& L = st.lcd;
  o << "status " << mRack.GetStatus() << "\nerror " << mRack.Error() << "\nrig " << mRack.Settings().rigPath << "\n";
  {
    const kernamp::DspInfo di = mRack.GetDspInfo();
    o << "live " << di.lookahead << " mismatches " << di.lookaheadMismatches << " load " << di.load << "\n";
  }
  o << "lcd.home " << L.home << "\nlcd.message " << L.message << "\nlcd.title " << L.title << "\nlcd.subtitle " << L.subtitle
    << "\nlcd.info " << L.info1 << " | " << L.info2 << "\n";
  o << "lcd.popup " << (L.popup ? L.popupLabel + " = " + L.popupValue : std::string()) << "\n";
  o << "looper " << mRack.LooperState() << "\n";   // the DSP's looper state (RackEngine::LooperState)
  for (int i = 0; i < 4; ++i) {
    const auto led = mRack.EffectButtonLed(i);
    char c[16];
    snprintf(c, sizeof c, "%06X", (unsigned)led.rgb);
    o << "fx.led" << i << " " << led.on << " " << c << "\n";
  }
  o << "fx.page " << mRack.EffectButtonPage() << "\n";
  for (int i = 0; i < 4; ++i) o << "lcd.soft" << i << " " << L.softButton[(size_t)i] << (L.softButtonOn[(size_t)i] ? " [on]" : "") << "\n";
  for (int i = 0; i < 9; ++i) o << "lcd.chain" << i << " " << L.chainTag[(size_t)i] << (L.chainOn[(size_t)i] ? " [on]" : "") << "\n";
  for (int i = 0; i < 4; ++i) o << "lcd.knob" << i << " " << L.knobLabel[(size_t)i] << " = " << L.knobValue[(size_t)i] << "\n";
  static const char* mods[] = {"input", "a", "b", "c", "d", "amp", "eq", "cab", "x", "mod", "delay", "reverb", "output", "rig", "system", "quick"};
  for (int m = 0; m < (int)kernamp::Module::Count; ++m)
    if (st.moduleLed[(size_t)m].on) { char c[16]; snprintf(c, sizeof c, "%06X", st.moduleLed[(size_t)m].rgb); o << "led " << mods[m] << " " << c << "\n"; }
  for (int k = 0; k < (int)kernamp::RackKnob::Count; ++k) o << "knob" << k << " " << KnobValue((kernamp::RackKnob)k) << "\n";
  o << "mode " << mPanelMode << "\n";
  o << "gain.model " << mRack.Model().Value(kParamNRPN[kGain], -1) << "\ngain.param " << std::lround(GetParam(kGain)->GetNormalized() * 16383.0)
    << "\ngain.led " << st.gain << "\n";
  o << "audio.frames " << dn << "\naudio.rms_db " << (dn > 0 ? 10.0 * std::log10(de / dn + 1e-30) : -999.0) << "\n";
  o << "nrpn.sent " << mNrpnSent.load() << "\nnrpn.last " << mLastNrpn.load() << " " << mLastNrpnValue.load() << "\n";
}

void KernAmp::RunUiTestStep()
{
  if (mUiTestPos >= mUiTest.size() || std::chrono::steady_clock::now() < mUiTestNext) return;
  IGraphics* g = GetUI();
  auto* panel = g ? dynamic_cast<kernamp::RackPanel*>(g->GetControlWithTag(kCtrlPanel)) : nullptr;
  if (!panel) return;
  std::istringstream in(mUiTest[mUiTestPos++]);
  std::string cmd;
  in >> cmd;
  float x = 0, y = 0, d = 0;
  int ms = 150;   // default pause between steps
  IMouseMod mod;
  // clicks go to the rig manager while it is open (it lies over the panel), else to the panel
  auto* rigMgr = dynamic_cast<kernamp::RigManagerView*>(g->GetControlWithTag(kCtrlRigMgr));
  IControl* dspInfo = g->GetControlWithTag(kCtrlDspInfo);
  IControl* target = rigMgr && !rigMgr->IsHidden() ? static_cast<IControl*>(rigMgr)
                     : dspInfo && !dspInfo->IsHidden() ? dspInfo : static_cast<IControl*>(panel);
  if (cmd == "click") { in >> x >> y; target->OnMouseDown(x, y, mod); target->OnMouseUp(x, y, mod); }
  else if (cmd == "rigmgr") { ToggleRigManager(); }   // the "Rig Manager" button
  else if (cmd == "dspinfo") { ToggleDspInfo(); }     // the "DSP Info" button
  else if (cmd == "rmlink") { ToggleRmLink(); }       // the "RM Link" button
  else if (cmd == "live") { ToggleLiveMode(); }       // the "Live" button
  else if (cmd == "fx") { int i = 0, v = 0; in >> i >> v; mRack.EffectButton(i, v != 0); FlushPanelWrites(); RedrawPanel(); }   // effect key press 1 / release 0
  else if (cmd == "fxpage") { int i = 0; in >> i; mRack.OpenEffectButtonPage(i); RedrawPanel(); }   // its assignment page (right-click)
  else if (cmd == "mode") { int m = 2; in >> m; SetMode(m); }   // the mode knob: 0 off .. 4 profiler
  else if (cmd == "cc")   // a MIDI Control Change: cc <number> <value>, through the audio thread's hand-off
  {
    int c = 0, v = 0;
    in >> c >> v;
    IMidiMsg m;   // raw bytes: MakeControlChangeMsg goes through value / 127 and back, and truncates
    m.mStatus = (uint8_t)(IMidiMsg::kControlChange << 4);
    m.mData1 = (uint8_t)(c & 0x7f);
    m.mData2 = (uint8_t)(v & 0x7f);
    ProcessMidiMsg(m);
  }
  else if (cmd == "pc")   // a MIDI Program Change (data byte 0..127), through the audio thread's hand-off
  {
    int p = 0;
    in >> p;
    IMidiMsg m;
    m.MakeProgramChange(p, 0);
    ProcessMidiMsg(m);
  }
  else if (cmd == "import") { std::string p; std::getline(in >> std::ws, p); ImportKaos(p); }   // "Import kaos.bin..."
  else if (cmd == "segments") { std::string p; std::getline(in >> std::ws, p); SetSegmentFolder(p); }   // "Segments..."
  else if (cmd == "key")
  {
    std::string k;
    in >> k;
    IKeyPress kp("", k == "up" ? kVK_UP : k == "down" ? kVK_DOWN : kVK_ESCAPE);
    target->OnKeyDown(0, 0, kp);
  }
  else if (cmd == "drag")
  {
    std::string fine;
    in >> x >> y >> d >> fine;
    mod.S = fine == "shift";
    panel->OnMouseDown(x, y, mod);
    const int steps = 10;
    for (int i = 1; i <= steps; ++i) panel->OnMouseDrag(x, y + d * i / steps, 0.f, d / steps, mod);
    panel->OnMouseUp(x, y + d, mod);
  }
  else if (cmd == "wheel") { in >> x >> y >> d; target->OnMouseWheel(x, y, mod, d); }
  else if (cmd == "wait") { in >> ms; }
  else if (cmd == "scale") { float f = 1.f; in >> f; g->Resize(PLUG_WIDTH, PLUG_HEIGHT, f); }   // window size (not saved)
  else if (cmd == "waitready")
  {
    // stay on this step until the engine is ready (or 60 s pass)
    static auto since = std::chrono::steady_clock::now();
    if (mRack.GetStatus() != kernamp::RackEngine::kReady && std::chrono::steady_clock::now() - since < std::chrono::seconds(60))
    { --mUiTestPos; ms = 100; }
    else since = std::chrono::steady_clock::now();
  }
  else if (cmd == "dump") { std::string name; in >> name; DumpUiTestState(name); }
  else if (cmd == "snap")
  {
    // ask the outside harness for a screenshot: write the name, hold still for a while
    std::string name; in >> name;
    std::ofstream(mUiTestDir + "snap") << name << "\n";
    ms = 1500;
  }
  std::ofstream(mUiTestDir + "progress") << mUiTestPos << " / " << mUiTest.size() << "\n";
  mUiTestNext = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
}

#endif // IPLUG_DSP
