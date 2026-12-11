// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// AppChrome: the Windows standalone app's own chrome, drawn into the IGraphics canvas.
//   AppTitleBar / AppTitleKey -- the title strip (KERNAMP wordmark, power LED, the window keys:
//     minimize / maximize / close and the settings gear). Dragging, double-click maximize,
//     Win+arrow snap and the system menu stay native: the app host hit-tests the strip as the
//     caption and the key cells as the client (IPlugAPPHost::SetChromeMetrics -- KernAmp
//     registers the geometry from OnUIOpen), so the OS keeps everything Windows does with a
//     title bar, only the pixels are ours.
//   AppSettingsView -- the in-app preferences page (the gear / Ctrl+,): audio driver, devices,
//     sample rate, buffer size and MIDI input, over the whole front panel. It replaces the
//     classic native dialog (File > Preferences), which the host still offers to plug-ins
//     that draw no settings of their own.
// In a DAW (VST3) or macOS build everything here compiles away; the page talks to the app host
// through AppSettingsSource, and KERNAMP_CHROME_PREVIEW lets the offscreen render harness show
// the same code with demo data.
#pragma once

#include "IControl.h"
#include "IControls.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace iplug
{
class IPlugAPPHost;
}

namespace kernamp
{

#if (defined(APP_API) && defined(_WIN32)) || defined(KERNAMP_CHROME_PREVIEW)

// The title strip's height in logical canvas units: the canvas is PLUG_HEIGHT + kAppTitleH tall
// in the Windows app (see KernAmp::kCanvasH); in a DAW build nothing changes.
inline constexpr float kAppTitleH = 34.f;

// ---- the settings page's data ------------------------------------------------

// One audio device as the page lists it. `isDefault` marks the OS default (the bullet in the row).
struct AppDeviceEntry
{
  std::string name;
  bool isDefault = false;
  int channels = 0;
};

struct AppDriverEntry
{
  uint32_t id = 0;
  std::string name;
};

// What the settings page shows: a copy of the app host's audio / MIDI state, taken on the UI
// thread whenever something changes it. The page stages its own selections on top of this.
struct AppSettingsSnapshot
{
  std::vector<AppDriverEntry> drivers;   // Windows: DirectSound, ASIO, WASAPI, WASAPI (exclusive)
  uint32_t driverId = 0;
  bool driverIsExclusive = false;        // the WASAPI (exclusive) driver is selected
  bool driverIsAsio = false;             // ASIO: one device, has a control panel

  std::vector<AppDeviceEntry> inDevs, outDevs;
  std::string inDev, outDev;             // the stream's current devices ("" when none)

  std::vector<int> sampleRates;          // valid for the current device pair ("" when unprobed)
  int sampleRate = 44100;
  std::vector<int> bufferSizes;          // the standard block sizes
  int bufferSize = 512;

  bool running = false;                  // the audio stream is running
  std::string error;                     // the last audio failure, "" when fine

  std::vector<std::string> midiIns;      // "off" first
  std::string midiIn;
};

// The seam between the page and the app host (UI thread only). The Windows app implements it
// over IPlugAPPHost; the offscreen render harness supplies demo data through the same interface.
class AppSettingsSource
{
 public:
  virtual ~AppSettingsSource() = default;
  virtual AppSettingsSnapshot Snapshot() const = 0;
  // Swap the driver type: re-probes the devices and picks the first ones (the stream stops
  // until Apply restarts it), like the classic dialog's driver combo did.
  virtual bool SetDriver(uint32_t driverId) = 0;
  // Apply in/out device, sample rate and buffer size: re-opens the stream and saves the ini.
  virtual bool Apply(const char* inDev, const char* outDev, uint32_t sampleRate, uint32_t bufferSize) = 0;
  // Select the MIDI input port (immediate; "off" closes it).
  virtual bool SetMidiInput(const char* name) = 0;
  // The ASIO driver's own control panel; false when the current driver has none.
  virtual bool ShowControlPanel() = 0;
  // Re-probe the audio devices (a hot-plugged interface appears).
  virtual void Rescan() = 0;
  // (2026-12-09, round 2) Factory reset of the host's audio/MIDI state (settings.ini):
  // defaults, delete + rewrite the ini, re-open the default stream. Returns a status message.
  virtual std::string ResetHostAudio() = 0;
};

// ---- the title strip ----------------------------------------------------------

class AppTitleBar final : public iplug::igraphics::IControl
{
 public:
  static constexpr int kNumKeys = 4;   // min, max, close, gear

  explicit AppTitleBar(const iplug::igraphics::IRECT& bounds);
  void Draw(iplug::igraphics::IGraphics& g) override;

  // The key cells in logical canvas units, on the strip: 0 min, 1 max, 2 close (the Windows
  // cluster, right-justified), 3 the gear, set off from them. The host gets these to hit-test.
  static iplug::igraphics::IRECT ButtonRect(const iplug::igraphics::IRECT& strip, int idx);

 private:
  void* mVg = nullptr;   // NanoVG context the grain texture belongs to
  int mGrainImg = -1;
};

// One window key: a borderless glyph cell that lights on hover (the close key goes Windows'
// red), fires on mouse-up like a native caption button, and swallows the second click of a
// double-click so double-clicking maximize does not toggle twice.
class AppTitleKey final : public iplug::igraphics::IControl
{
 public:
  enum EKind { kMin, kMax, kClose, kGear };

  AppTitleKey(const iplug::igraphics::IRECT& bounds, EKind kind, std::function<void()> action);
  void Draw(iplug::igraphics::IGraphics& g) override;
  void OnMouseDown(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseUp(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseDblClick(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseOver(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseOut() override;

 private:
  EKind mKind;
  std::function<void()> mAction;
  bool mHover = false, mPressed = false, mSwallowUp = false;
};

// ---- the preferences page ------------------------------------------------------

class AppSettingsView final : public iplug::igraphics::IControl
{
 public:
  // The app host supplies the data (the Windows app build; the source is owned). onResetPlugin
  // (round 2) fires after the host's audio state was reset: the app build clears its own
  // config.json there (firmware folders, rig, UI scale).
  AppSettingsView(const iplug::igraphics::IRECT& bounds, iplug::IPlugAPPHost* host,
                  std::function<void()> onStatusChange,
                  std::function<void()> onResetPlugin = nullptr,
                  std::function<void(int)> onFrontPanel = nullptr);   // (0.2.0) -1 classic / 0..2 touch
  // Any source (the offscreen render harness).
  AppSettingsView(const iplug::igraphics::IRECT& bounds, AppSettingsSource* source,
                  std::function<void()> onStatusChange,
                  std::function<void(int)> onFrontPanel = nullptr);
  ~AppSettingsView() override;

  void Open();    // re-reads the state and shows the page
  void Close();
  // (0.2.0) the Front Panel row's selection: -1 classic, 0..2 touch (auto / big / small)
  void SetFrontPanel(int layout) { mFrontPanel = layout; }

  void Draw(iplug::igraphics::IGraphics& g) override;
  void OnMouseDown(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseWheel(float x, float y, const iplug::igraphics::IMouseMod& mod, float d) override;
  bool OnKeyDown(float x, float y, const iplug::IKeyPress& key) override;
  bool IsDirty() override;   // refreshes the live state a couple of times a second while open

 private:
  struct Hit
  {
    iplug::igraphics::IRECT r;
    int kind;
    int value;
  };

  iplug::igraphics::IRECT closeRect() const;
  iplug::igraphics::IRECT inListRect() const;
  iplug::igraphics::IRECT outListRect() const;
  iplug::igraphics::IRECT midiListRect() const;
  int inShownRows() const;    // the lists are as tall as their content (bounded): no dead space
  int outShownRows() const;
  int midiShownRows() const;
  iplug::igraphics::IRECT keyRect(float x, float w) const;

  void refresh();   // re-read the snapshot, reconcile the staged selections
  void apply();     // send the staged selections to the source
  bool pending() const;

  AppSettingsSource* mSource = nullptr;
  bool mOwnsSource = false;
  std::function<void()> mOnStatus;
  std::function<void()> mOnResetPlugin;   // (round 2) fired after a factory reset
  std::function<void(int)> mOnFrontPanel;   // (0.2.0) the Front Panel row's choice
  int mFrontPanel = -1;                     // (0.2.0) what the row shows: -1 classic, 0..2 touch
  std::string mResetNote;                // (round 2) what the reset did, shown under the keys

  AppSettingsSnapshot mSnap;
  std::string mSelIn, mSelOut;   // staged devices (Apply sends them); empty = not staged yet
  int mSelRate = 0, mSelBuf = 0;   // 0 = not staged yet: refresh() fills both from the snapshot
  int mInScroll = 0, mOutScroll = 0, mMidiScroll = 0;

  std::vector<Hit> mHits;   // built during Draw, consumed by OnMouseDown (RigManagerView's way)
  double mLastRefresh = 0.0;
};

#endif  // (APP_API && _WIN32) || KERNAMP_CHROME_PREVIEW

}  // namespace kernamp
