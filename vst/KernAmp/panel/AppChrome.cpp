// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// The Windows app's own chrome (panel/AppChrome.h): the canvas-drawn title strip and the
// in-app preferences page. The drawing primitives are the panel's (same gradients, grain,
// rubber keys, silkscreen) so the chrome reads as part of the unit, not an OS afterthought.
// The settings page talks to the app host through AppSettingsSource; in a DAW or macOS build
// this file compiles to nothing. KERNAMP_CHROME_PREVIEW builds the same code for the offscreen
// render harness (no host, demo data), so the previews are the production pixels.
#include "AppChrome.h"

#if (defined(APP_API) && defined(_WIN32)) || defined(KERNAMP_CHROME_PREVIEW)

#include "BottomBar.h"

#include "nanovg.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>

using namespace iplug;
using namespace iplug::igraphics;

namespace kernamp
{

namespace
{

constexpr float kPi = 3.14159265358979f;

// the page's palette: DspInfoView's (the app's pages all share it)
const IColor kBack(250, 18, 19, 21), kHead(255, 30, 32, 36), kLine(255, 52, 55, 61),
    kText(255, 214, 218, 224), kDim(255, 132, 138, 148), kAccent(255, 255, 165, 0),
    kGood(255, 120, 200, 120), kAmber(255, 224, 168, 96), kRowAlt(255, 24, 25, 28), kSel(255, 44, 47, 53);
constexpr float kPad = 12.f, kHeadH = 44.f, kRowH = 16.f;
constexpr float kKeyFaceH = 21.f;   // a rubber key face, the bottom bar's measure

NVGcolor rgba(uint32_t rgb, float a = 1.f)
{
  return nvgRGBAf(((rgb >> 16) & 255) / 255.f, ((rgb >> 8) & 255) / 255.f, (rgb & 255) / 255.f, a);
}

void fillRR(NVGcontext* vg, float x, float y, float w, float h, float r, NVGpaint p)
{
  nvgBeginPath(vg);
  nvgRoundedRect(vg, x, y, w, h, r);
  nvgFillPaint(vg, p);
  nvgFill(vg);
}

void fillRR(NVGcontext* vg, float x, float y, float w, float h, float r, NVGcolor c)
{
  nvgBeginPath(vg);
  nvgRoundedRect(vg, x, y, w, h, r);
  nvgFillColor(vg, c);
  nvgFill(vg);
}

// the panel's faux bold: three passes with a small horizontal offset (only Roboto Regular is loaded)
void boldText(IGraphics& g, const IText& t, const char* s, const IRECT& r, float off)
{
  g.DrawText(t, s, r.GetTranslated(-off, 0));
  g.DrawText(t, s, r.GetTranslated(off, 0));
  g.DrawText(t, s, r);
}

double nowSec()
{
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// one line of the page's text, clipped with an ellipsis when it does not fit
std::string clipText(IGraphics& g, const IText& t, const std::string& s, float maxW)
{
  if (s.empty())
    return s;
  IRECT m;
  g.MeasureText(t, s.c_str(), m);
  if (m.W() <= maxW)
    return s;
  std::string out = s;
  while (out.size() > 1)
  {
    out.pop_back();
    const std::string withDots = out + "\xE2\x80\xA6";
    g.MeasureText(t, withDots.c_str(), m);
    if (m.W() <= maxW)
      return withDots;
  }
  return "\xE2\x80\xA6";
}

std::string kHz(int sr)
{
  char b[32];
  snprintf(b, sizeof b, sr % 1000 ? "%.1f" : "%g", sr / 1000.0);
  return b;
}

// the selected driver's display name ("" when the state holds an unknown id)
std::string currentDriverName(const AppSettingsSnapshot& s)
{
  for (const auto& d : s.drivers)
    if (d.id == s.driverId)
      return d.name;
  return {};
}

// what each driver is, for the line under the driver keys
const char* DriverHint(const std::string& name)
{
  if (name == "WASAPI (exclusive)")
    return "the device is taken exclusively: lowest latency, no mixing, no other app can play";
  if (name == "WASAPI")
    return "the Windows audio engine, shared with other apps";
  if (name == "ASIO")
    return "the interface's own driver (its control panel key, below)";
  if (name == "DirectSound")
    return "the legacy Windows mixer -- works with everything";
  return "";
}

}  // namespace

// ---- the title strip ------------------------------------------------------------------------------

constexpr int AppTitleBar::kNumKeys;

AppTitleBar::AppTitleBar(const IRECT& bounds) : IControl(bounds) {}

IRECT AppTitleBar::ButtonRect(const IRECT& strip, int idx)
{
  // the window cluster (min / max / close) flush at the right edge, like Windows draws it, and
  // the gear set off from it with a gap; full strip height, so the hover light reads as a band
  constexpr float kKeyW = 44.f, kGearW = 40.f, kGearGap = 10.f;
  switch (idx)
  {
    case 0: return IRECT(strip.R - 3 * kKeyW, strip.T, strip.R - 2 * kKeyW, strip.B);                 // min
    case 1: return IRECT(strip.R - 2 * kKeyW, strip.T, strip.R - kKeyW, strip.B);                     // max
    case 2: return IRECT(strip.R - kKeyW, strip.T, strip.R, strip.B);                                 // close
    default: return IRECT(strip.R - 3 * kKeyW - kGearGap - kGearW, strip.T, strip.R - 3 * kKeyW - kGearGap, strip.B);   // gear
  }
}

void AppTitleBar::Draw(IGraphics& g)
{
  NVGcontext* vg = (NVGcontext*)g.GetDrawContext();
  if (!vg)
    return;
  if (vg != mVg)
  {
    mVg = vg;
    mGrainImg = -1;
  }
  const float s = mRECT.H() / 34.f;   // design: a 34-unit strip

  // the powder-coat speckle, made once (RackPanel's / ChassisBar's grain)
  if (mGrainImg < 0)
  {
    const int W = 256, H = 256;
    std::vector<uint8_t> px((size_t)W * H * 4);
    uint32_t seed = 0x13572468u;
    auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return (seed >> 8) / 16777216.f; };
    for (size_t i = 0; i < (size_t)W * H; ++i)
    {
      const float v = rnd();
      uint8_t* q = &px[i * 4];
      q[0] = q[1] = q[2] = v > 0.5f ? 255 : 0;
      q[3] = (uint8_t)(std::fabs(v - 0.5f) * 2 * 22.f);
    }
    mGrainImg = nvgCreateImageRGBA(vg, W, H, NVG_IMAGE_REPEATX | NVG_IMAGE_REPEATY | NVG_IMAGE_NEAREST, px.data());
  }

  // the top plate: a little lighter than the chassis rail (light comes from above), the top
  // corners rounded to meet the OS's window rounding
  nvgBeginPath(vg);
  nvgRoundedRectVarying(vg, mRECT.L, mRECT.T, mRECT.W(), mRECT.H(), 5.f * s, 5.f * s, 0.f, 0.f);
  nvgFillPaint(vg, nvgLinearGradient(vg, 0, mRECT.T, 0, mRECT.B, rgba(0x34363A), rgba(0x27292C)));
  nvgFill(vg);
  if (mGrainImg >= 0)
  {
    nvgBeginPath(vg);
    nvgRoundedRectVarying(vg, mRECT.L, mRECT.T, mRECT.W(), mRECT.H(), 5.f * s, 5.f * s, 0.f, 0.f);
    nvgFillPaint(vg, nvgImagePattern(vg, mRECT.L, mRECT.T, 128.f * s, 128.f * s, 0.f, mGrainImg, 1.f));
    nvgFill(vg);
  }

  // the seam where the strip meets the faceplate: a dark joint, then a machined edge catching
  // the light (the rail's seam at its own top, mirrored)
  nvgBeginPath(vg); nvgRect(vg, mRECT.L, mRECT.B - 1.f, mRECT.W(), 1.f);
  nvgFillColor(vg, nvgRGBAf(0, 0, 0, 0.55f)); nvgFill(vg);
  nvgBeginPath(vg); nvgRect(vg, mRECT.L, mRECT.B - 2.6f * s, mRECT.W(), 1.6f * s);
  nvgFillPaint(vg, nvgLinearGradient(vg, 0, mRECT.B - 2.6f * s, 0, mRECT.B - 1.f, nvgRGBAf(1, 1, 1, 0), nvgRGBAf(1, 1, 1, 0.12f)));
  nvgFill(vg);

  // the plate's border
  nvgBeginPath(vg);
  nvgRoundedRectVarying(vg, mRECT.L + 0.5f, mRECT.T + 0.5f, mRECT.W() - 1.f, mRECT.H() - 1.f, 5.f * s, 5.f * s, 0.f, 0.f);
  nvgStrokePaint(vg, nvgLinearGradient(vg, 0, mRECT.T, 0, mRECT.B, nvgRGBAf(1, 1, 1, 0.14f), nvgRGBAf(0, 0, 0, 0.6f)));
  nvgStrokeWidth(vg, 1.5f);
  nvgStroke(vg);

  // the power LED and the wordmark
  {
    NVGpaint glow = nvgRadialGradient(vg, mRECT.L + 17.f, mRECT.MH(), 2.f, 11.f, rgba(0xFFE4B0, 0.35f), rgba(0xFFE4B0, 0.f));
    nvgBeginPath(vg); nvgCircle(vg, mRECT.L + 17.f, mRECT.MH(), 11.f); nvgFillPaint(vg, glow); nvgFill(vg);
    NVGpaint lens = nvgRadialGradient(vg, mRECT.L + 16.5f, mRECT.MH() - 0.7f, 0, 3.7f,
                                      nvgLerpRGBA(rgba(0xFFE4B0), nvgRGBf(1, 1, 1), 0.5f), nvgLerpRGBA(rgba(0xFFE4B0), nvgRGBf(0, 0, 0), 0.45f));
    nvgBeginPath(vg); nvgCircle(vg, mRECT.L + 17.f, mRECT.MH(), 3.4f); nvgFillPaint(vg, lens); nvgFill(vg);
    nvgBeginPath(vg); nvgCircle(vg, mRECT.L + 17.f, mRECT.MH(), 3.4f);
    nvgStrokeColor(vg, nvgRGBAf(0, 0, 0, 0.75f)); nvgStrokeWidth(vg, 0.8f); nvgStroke(vg);
    nvgBeginPath(vg); nvgEllipse(vg, mRECT.L + 16.f, mRECT.MH() - 1.2f, 1.1f, 0.7f);
    nvgFillColor(vg, nvgRGBAf(1, 1, 1, 0.6f)); nvgFill(vg);
  }
  {
    // (KernAmp fix, 2026-12-09, round 3) the wordmark, third try. Round 1 drew it glyph by glyph
    // with a fixed pitch, which dropped every kerning pair ("K e r n  A M P"). Round 2 drew the
    // whole word in one call -- the font's own kerning, but the round-3 screenshot showed that
    // reads too tight: Roboto kerns "Ke" and "rn" so close the strokes seem to overlap. Round 3
    // keeps the kerning but adds a small uniform tracking: every glyph is placed at the pen
    // position the kerned string gives it (the measured width of the prefix up to it), and a
    // hair of letterspacing opens every gap by the same amount -- the kern pairs stay tighter
    // than the wide ones, nothing overlaps, and the mark reads as one word.
    const IColor print(232, 230, 231, 232);
    const IText t(12.5f, print, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
    const char* word = "KernAMP";
    const float x0 = mRECT.L + 30.f;
    const size_t n = strlen(word);
    std::vector<float> pen(n + 1);
    pen[0] = 0.f;
    for (size_t i = 1; i <= n; ++i)
    {
      char pref[9];
      memcpy(pref, word, i); pref[i] = 0;
      IRECT m;
      g.MeasureText(t, pref, m);
      pen[i] = m.W();   // the kerned pen position after glyph i-1
    }
    float track = 0.95f;   // between the font's raw kerning (overlaps) and a fixed pitch ("K e r n")
#ifdef KERNAMP_CHROME_PREVIEW
    if (const char* e = getenv("KERNAMP_TRACK"))   // the render harness tries values
      track = (float)atof(e);
#endif
    float x = x0;
    for (size_t i = 0; i < n; ++i)
    {
      const float adv = (pen[i + 1] - pen[i]) + track;
      char ch[2] = {word[i], 0};
      boldText(g, t, ch, IRECT(x, mRECT.T, x + adv + 4.f, mRECT.B), 0.4f);
      x += adv;
    }
    // the model line under the name, like a rack unit's label
    const IText sub(8.5f, IColor(200, 178, 182, 186), "Roboto-Regular", EAlign::Near, EVAlign::Middle);
    g.DrawText(sub, "DSP56720 PROFILER ENGINE", IRECT(x0, mRECT.T + 21.5f, x0 + 220.f, mRECT.B));
  }

  // a machined divider between the gear and the window keys
  {
    const float sx = mRECT.R - 3.f * 44.f - 5.f;
    nvgBeginPath(vg);
    nvgMoveTo(vg, sx, mRECT.MH() - 9.f);
    nvgLineTo(vg, sx, mRECT.MH() + 9.f);
    nvgStrokeColor(vg, nvgRGBAf(1, 1, 1, 0.08f));
    nvgStrokeWidth(vg, 1.f);
    nvgStroke(vg);
  }
}

// ---- a window key ---------------------------------------------------------------------------------

AppTitleKey::AppTitleKey(const IRECT& bounds, EKind kind, std::function<void()> action)
: IControl(bounds), mKind(kind), mAction(std::move(action)) {}

void AppTitleKey::Draw(IGraphics& g)
{
  NVGcontext* vg = (NVGcontext*)g.GetDrawContext();
  if (!vg)
    return;
  const IRECT r = mRECT;

  // the hover band; the close key goes Windows' red, the others a light wash
  if (mKind == kClose && mHover)
    fillRR(vg, r.L, r.T, r.W(), r.H(), 0.f, rgba(0xC42B1C, mPressed ? 0.85f : 1.f));
  else if (mHover)
    fillRR(vg, r.L, r.T, r.W(), r.H(), 0.f, nvgRGBAf(1, 1, 1, mPressed ? 0.05f : 0.10f));
  else if (mPressed)
    fillRR(vg, r.L, r.T, r.W(), r.H(), 0.f, nvgRGBAf(1, 1, 1, 0.06f));

  NVGcolor col = (mKind == kClose && mHover) ? nvgRGBf(1, 1, 1)
                                           : (mHover ? rgba(0xF0F2F4) : rgba(0x9AA0A6));
  if (mPressed)
    col = nvgLerpRGBA(col, nvgRGBf(0, 0, 0), 0.25f);

  const float cx = r.MW(), cy = r.MH();
  nvgStrokeColor(vg, col);
  nvgFillColor(vg, col);
  nvgStrokeWidth(vg, 2.f);
  nvgLineCap(vg, NVG_ROUND);
  nvgLineJoin(vg, NVG_ROUND);

  switch (mKind)
  {
    case kMin:
      nvgBeginPath(vg);
      nvgMoveTo(vg, cx - 6.f, cy + 5.5f);
      nvgLineTo(vg, cx + 6.f, cy + 5.5f);
      nvgStroke(vg);
      break;
    case kMax:
      nvgBeginPath(vg);
      nvgRoundedRect(vg, cx - 5.5f, cy - 5.5f, 11.f, 11.f, 1.2f);
      nvgStroke(vg);
      nvgBeginPath(vg);   // a heavier top edge, as the OS draws it
      nvgRoundedRect(vg, cx - 5.5f, cy - 5.5f, 11.f, 2.6f, 1.2f);
      nvgFill(vg);
      break;
    case kClose:
      nvgBeginPath(vg);
      nvgMoveTo(vg, cx - 5.f, cy - 5.f);
      nvgLineTo(vg, cx + 5.f, cy + 5.f);
      nvgMoveTo(vg, cx - 5.f, cy + 5.f);
      nvgLineTo(vg, cx + 5.f, cy - 5.f);
      nvgStroke(vg);
      break;
    case kGear:
    {
      // eight teeth, then the ring (a hole via opposite winding), all one colour
      nvgBeginPath(vg);
      for (int i = 0; i < 8; i++)
      {
        nvgSave(vg);
        nvgTranslate(vg, cx, cy);
        nvgRotate(vg, i * 2.f * kPi / 8.f);
        nvgRect(vg, -1.8f, -8.6f, 3.6f, 3.2f);
        nvgRestore(vg);
      }
      nvgFill(vg);
      nvgBeginPath(vg);
      nvgCircle(vg, cx, cy, 6.3f);
      nvgPathWinding(vg, NVG_CW);
      nvgCircle(vg, cx, cy, 2.1f);
      nvgPathWinding(vg, NVG_CCW);
      nvgFill(vg);
      break;
    }
  }
}

void AppTitleKey::OnMouseDown(float x, float y, const IMouseMod& mod)
{
  mPressed = true;
  SetDirty(false);
}

void AppTitleKey::OnMouseUp(float x, float y, const IMouseMod& mod)
{
  const bool fire = mPressed && mRECT.Contains(x, y);
  mPressed = false;
  SetDirty(false);
  if (mSwallowUp)   // the second click of a double-click: the first one already acted
  {
    mSwallowUp = false;
    return;
  }
  if (fire && mAction)
    mAction();
}

void AppTitleKey::OnMouseDblClick(float x, float y, const IMouseMod& mod)
{
  mSwallowUp = true;
}

void AppTitleKey::OnMouseOver(float x, float y, const IMouseMod& mod)
{
  if (!mHover)
  {
    mHover = true;
    SetDirty(false);
  }
}

void AppTitleKey::OnMouseOut()
{
  if (mHover || mPressed)
  {
    mHover = false;
    mPressed = false;
    SetDirty(false);
  }
}

// ---- the preferences page -------------------------------------------------------------------------

AppSettingsView::AppSettingsView(const IRECT& bounds, AppSettingsSource* source, std::function<void()> onStatus,
                                 std::function<void(int)> onFrontPanel)
: IControl(bounds), mSource(source), mOnStatus(std::move(onStatus)), mOnFrontPanel(std::move(onFrontPanel))
{
}

AppSettingsView::~AppSettingsView()
{
  if (mOwnsSource)
    delete mSource;
}

void AppSettingsView::Open()
{
  refresh();
  mInScroll = mOutScroll = mMidiScroll = 0;
  Hide(false);
  SetDirty(false);
}

void AppSettingsView::Close()
{
  Hide(true);
  SetDirty(false);
}

IRECT AppSettingsView::closeRect() const
{
  return IRECT(mRECT.R - kPad - 26, mRECT.T + 9, mRECT.R - kPad, mRECT.T + 35);
}

IRECT AppSettingsView::inListRect() const
{
  return IRECT(mRECT.L + kPad, mRECT.T + 131, mRECT.L + 640, mRECT.T + 131 + kRowH * inShownRows());
}

IRECT AppSettingsView::outListRect() const
{
  return IRECT(mRECT.L + kPad, mRECT.T + 235, mRECT.L + 640, mRECT.T + 235 + kRowH * outShownRows());
}

IRECT AppSettingsView::midiListRect() const
{
  return IRECT(mRECT.L + 660, mRECT.T + 178, mRECT.R - kPad, mRECT.T + 178 + kRowH * midiShownRows());
}

// the lists are as tall as their content, bounded (a two-row box says "(no devices)")
int AppSettingsView::inShownRows() const
{
  const int n = (int)mSnap.inDevs.size();
  return n == 0 ? 2 : std::min(n, 5);
}

int AppSettingsView::outShownRows() const
{
  const int n = (int)mSnap.outDevs.size();
  return n == 0 ? 2 : std::min(n, 5);
}

int AppSettingsView::midiShownRows() const
{
  const int n = (int)mSnap.midiIns.size();
  return n == 0 ? 2 : std::min(n, 8);
}

void AppSettingsView::refresh()
{
  mLastRefresh = nowSec();
  if (!mSource)
    return;
  mSnap = mSource->Snapshot();

  auto devKnown = [](const std::vector<AppDeviceEntry>& v, const std::string& n) {
    return !n.empty() && std::any_of(v.begin(), v.end(), [&](const AppDeviceEntry& e) { return e.name == n; });
  };
  if (!devKnown(mSnap.inDevs, mSelIn))
    mSelIn = devKnown(mSnap.inDevs, mSnap.inDev) ? mSnap.inDev
            : (mSnap.inDevs.empty() ? std::string() : mSnap.inDevs.front().name);
  if (!devKnown(mSnap.outDevs, mSelOut))
    mSelOut = devKnown(mSnap.outDevs, mSnap.outDev) ? mSnap.outDev
             : (mSnap.outDevs.empty() ? std::string() : mSnap.outDevs.front().name);

  const auto rateKnown = [&](int r) {
    return std::find(mSnap.sampleRates.begin(), mSnap.sampleRates.end(), r) != mSnap.sampleRates.end();
  };
  if (!rateKnown(mSelRate))
    mSelRate = rateKnown(mSnap.sampleRate) ? mSnap.sampleRate
              : (mSnap.sampleRates.empty() ? 44100 : mSnap.sampleRates.front());

  const auto bufKnown = [&](int b) {
    return std::find(mSnap.bufferSizes.begin(), mSnap.bufferSizes.end(), b) != mSnap.bufferSizes.end();
  };
  if (!bufKnown(mSelBuf))
    mSelBuf = bufKnown(mSnap.bufferSize) ? mSnap.bufferSize
             : (mSnap.bufferSizes.empty() ? 512 : mSnap.bufferSizes.front());

  const int inVis = (int)(inListRect().H() / kRowH), outVis = (int)(outListRect().H() / kRowH),
            midiVis = (int)(midiListRect().H() / kRowH);
  mInScroll = std::max(0, std::min(mInScroll, std::max(0, (int)mSnap.inDevs.size() - inVis)));
  mOutScroll = std::max(0, std::min(mOutScroll, std::max(0, (int)mSnap.outDevs.size() - outVis)));
  mMidiScroll = std::max(0, std::min(mMidiScroll, std::max(0, (int)mSnap.midiIns.size() - midiVis)));

  SetDirty(false);
}

bool AppSettingsView::pending() const
{
  return mSelIn != mSnap.inDev || mSelOut != mSnap.outDev || mSelRate != mSnap.sampleRate || mSelBuf != mSnap.bufferSize;
}

void AppSettingsView::apply()
{
  if (mSource)
    mSource->Apply(mSelIn.c_str(), mSelOut.c_str(), (uint32_t)mSelRate, (uint32_t)mSelBuf);
  refresh();
  if (mOnStatus)
    mOnStatus();   // the bottom bar's status line follows the stream
}

bool AppSettingsView::IsDirty()
{
  if (!IsHidden() && nowSec() - mLastRefresh > 0.6)
    refresh();   // the stream state is live while the page is open
  return IControl::IsDirty();
}

void AppSettingsView::Draw(IGraphics& g)
{
  mHits.clear();

  const float L = mRECT.L, T = mRECT.T, R = mRECT.R;
  const IText title(17.f, kText, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
  const IText lab(12.f, kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
  const IText val(12.f, kText, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
  const IText dim11(11.f, kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle);
  const IText tag(10.f, kDim, "Roboto-Regular", EAlign::Far, EVAlign::Middle);
  const IText emptyTxt(13.f, kDim, "Roboto-Regular", EAlign::Center, EVAlign::Middle);

  g.FillRect(kBack, mRECT);
  g.FillRect(kHead, IRECT(L, T, R, T + kHeadH));
  g.DrawText(title, "Settings", IRECT(L + kPad, T, L + 200, T + kHeadH));
  g.DrawText(dim11, "audio and MIDI -- the app's own devices (a DAW host decides these in the plug-in)",
             IRECT(L + 108, T, R - 70, T + kHeadH));

  const IRECT cr = closeRect();
  g.FillRoundRect(IColor(255, 44, 47, 53), cr, 4.f);
  g.DrawLine(kText, cr.L + 8, cr.T + 8, cr.R - 8, cr.B - 8, nullptr, 1.5f);
  g.DrawLine(kText, cr.R - 8, cr.T + 8, cr.L + 8, cr.B - 8, nullptr, 1.5f);
  mHits.push_back({cr, 6, 0});

  // a list of rows: alternating ground, the staged / current marks, the scrollbar. `selLabel`
  // is the row the next Apply uses (the device lists) or the current port (MIDI, immediate).
  auto drawList = [&](const IRECT& lr, const std::vector<AppDeviceEntry>* devs,
                      const std::vector<std::string>* names, const std::string& selLabel,
                      const std::string& curLabel, int scroll) {
    const int visible = (int)(lr.H() / kRowH);
    const size_t n = devs ? devs->size() : names->size();
    for (int i = 0; i < visible && scroll + i < (int)n; ++i)
    {
      const int row = scroll + i;
      const IRECT rr(lr.L, lr.T + i * kRowH, lr.R, lr.T + (i + 1) * kRowH);
      std::string name = devs ? (*devs)[(size_t)row].name : (*names)[(size_t)row];
      const bool isDefault = devs && (*devs)[(size_t)row].isDefault;
      const int chans = devs ? (*devs)[(size_t)row].channels : 0;
      const bool isSel = name == selLabel, isCur = name == curLabel;

      if (isSel)
      {
        g.FillRect(kSel, rr);
        g.FillRect(kAccent, IRECT(rr.L, rr.T, rr.L + 3, rr.B));
      }
      else if (row % 2)
      {
        g.FillRect(kRowAlt, rr);
      }
      std::string shown = isDefault ? "\xE2\x80\xA2 " + name : name;   // the OS default device
      shown = clipText(g, isCur ? val : lab, shown, lr.W() - (chans ? 110.f : 90.f));
      g.DrawText(isCur ? val : lab, shown.c_str(), IRECT(rr.L + 8, rr.T, rr.R, rr.B));
      if (chans > 0)
        g.DrawText(tag, (std::to_string(chans) + " ch").c_str(), IRECT(rr.L, rr.T, rr.R - 10, rr.B));
      else if (isDefault)
        g.DrawText(tag, "default", IRECT(rr.L, rr.T, rr.R - 10, rr.B));
    }
    if (n == 0)
      g.DrawText(emptyTxt, devs ? "(no devices)" : "(no MIDI inputs)", lr);
    if ((int)n > visible)
    {
      const float frac = (float)visible / (float)n, pos = (float)scroll / (float)n;
      g.FillRoundRect(IColor(255, 70, 74, 82), IRECT(lr.R - 4, lr.T + pos * lr.H(), lr.R, lr.T + (pos + frac) * lr.H()), 2.f);
    }
    g.DrawRect(kLine, lr);
  };

  // ---- the audio column ----

  DrawSilkscreenLabel(g, "AUDIO DRIVER", IRECT(L + kPad, T + 54, L + 320, T + 67), 8.5f);
  for (size_t i = 0; i < mSnap.drivers.size(); ++i)
  {
    const float x = L + kPad + i * 141.f;
    const IRECT face(x, T + 71, x + 132.f, T + 71 + kKeyFaceH);
    const bool sel = mSnap.drivers[i].id == mSnap.driverId;
    DrawRubberKey(g, face, mSnap.drivers[i].name.c_str(), sel ? 1.f : 0.f, false, 10.f);
    mHits.push_back({face.GetPadded(4.f), 0, (int)i});
  }
  if (const char* hint = DriverHint(currentDriverName(mSnap)))
    g.DrawText(dim11, hint, IRECT(L + kPad, T + 96, L + 640, T + 111));

  DrawSilkscreenLabel(g, "INPUT DEVICE", IRECT(L + kPad, T + 118, L + 240, T + 131), 8.5f);
  drawList(inListRect(), &mSnap.inDevs, nullptr, mSelIn, mSnap.inDev, mInScroll);

  DrawSilkscreenLabel(g, "OUTPUT DEVICE", IRECT(L + kPad, T + 221, L + 240, T + 234), 8.5f);
  drawList(outListRect(), &mSnap.outDevs, nullptr, mSelOut, mSnap.outDev, mOutScroll);

  DrawSilkscreenLabel(g, "SAMPLE RATE (KHZ)", IRECT(L + kPad, T + 322, L + 320, T + 335), 8.5f);
  if (mSnap.sampleRates.empty())
  {
    g.DrawText(dim11, "(the devices decide)", IRECT(L + kPad, T + 343, L + 400, T + 364));
  }
  else
  {
    // (KernAmp fix, 2026-12-09) two changes. (1) rates below the engine's internal 44.1 kHz are
    // never useful -- WASAPI's mix-format probing lists a dozen of them (4000 Hz up), which
    // the row was drawing in one line straight across the page. (2) the row now wraps within
    // the audio column instead of running under the Apply/Rescan keys: perRow from the
    // column's width, fixed key pitch, the next line indented under the first.
    static constexpr int kMinUsefulRate = 44100;
    std::vector<int> shown;
    for (int r : mSnap.sampleRates)
      if (r >= kMinUsefulRate)
        shown.push_back(r);
    if (shown.empty())
      shown.push_back(44100);   // never an empty row: the engine's own rate

    const float keyW = 52.f, pitch = 58.f, colW = 640.f - 2.f * kPad;
    const int perRow = std::max(1, (int)(colW / pitch));
    float y = T + 339.f;
    for (size_t i = 0; i < shown.size(); ++i)
    {
      const float x = L + kPad + (i % perRow) * pitch;
      if (i > 0 && i % perRow == 0)
        y += kKeyFaceH + 6.f;
      const IRECT face(x, y, x + keyW, y + kKeyFaceH);
      const bool sel = shown[i] == mSelRate;
      DrawRubberKey(g, face, kHz(shown[i]).c_str(), sel ? 1.f : 0.f, false, 10.f);
      mHits.push_back({face.GetPadded(4.f), 1, (int)i});
    }
  }

  // ---- the status / MIDI column ----

  DrawSilkscreenLabel(g, "STATUS", IRECT(L + 660, T + 54, L + 860, T + 67), 8.5f);
  {
    const IRECT panel(L + 660, T + 70, R - kPad, T + 155);
    g.FillRect(IColor(255, 24, 25, 28), panel);
    g.DrawRect(kLine, panel);
    if (NVGcontext* vg = (NVGcontext*)g.GetDrawContext())
    {
      NVGpaint lens = nvgRadialGradient(vg, L + 674, T + 86, 0.8f, 4.2f,
                                        nvgLerpRGBA(rgba(mSnap.running ? 0x50C860 : 0xE0A050), nvgRGBf(1, 1, 1), mSnap.running ? 0.4f : 0.3f),
                                        nvgLerpRGBA(rgba(mSnap.running ? 0x50C860 : 0xE0A050), nvgRGBf(0, 0, 0), 0.45f));
      nvgBeginPath(vg); nvgCircle(vg, L + 674, T + 86, 4.f); nvgFillPaint(vg, lens); nvgFill(vg);
      nvgBeginPath(vg); nvgCircle(vg, L + 674, T + 86, 4.f);
      nvgStrokeColor(vg, nvgRGBAf(0, 0, 0, 0.75f)); nvgStrokeWidth(vg, 0.9f); nvgStroke(vg);
    }
    const float tx = L + 692;
    if (mSnap.running)
    {
      char b[96];
      snprintf(b, sizeof b, "stream: running @ %d Hz, %d frames", (int)mSnap.sampleRate, (int)mSnap.bufferSize);
      g.DrawText(IText(12.f, kGood, "Roboto-Regular", EAlign::Near, EVAlign::Middle), b, IRECT(tx, T + 78, panel.R - 12, T + 95));
    }
    else
    {
      g.DrawText(IText(12.f, kAmber, "Roboto-Regular", EAlign::Near, EVAlign::Middle), "stream: not running",
                 IRECT(tx, T + 78, panel.R - 12, T + 95));
    }
    g.DrawText(val, ("out: " + clipText(g, val, mSnap.outDev.empty() ? "(none)" : mSnap.outDev, panel.W() - 120.f)).c_str(),
               IRECT(tx, T + 95, panel.R - 12, T + 112));
    g.DrawText(val, ("in:  " + clipText(g, val, mSnap.inDev.empty() ? "(none)" : mSnap.inDev, panel.W() - 120.f)).c_str(),
               IRECT(tx, T + 112, panel.R - 12, T + 129));
    if (!mSnap.error.empty())
      g.DrawText(IText(11.f, kAmber, "Roboto-Regular", EAlign::Near, EVAlign::Middle),
                 clipText(g, dim11, mSnap.error, panel.W() - 140.f).c_str(), IRECT(tx, T + 129, panel.R - 12, T + 146));
    else
      g.DrawText(IText(11.f, kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle),
                 "the engine runs at 44.1 kHz internally -- any device rate works",
                 IRECT(tx, T + 129, panel.R - 12, T + 146));
  }

  DrawSilkscreenLabel(g, "MIDI INPUT", IRECT(L + 660, T + 162, L + 860, T + 175), 8.5f);
  drawList(midiListRect(), nullptr, &mSnap.midiIns, mSnap.midiIn, mSnap.midiIn, mMidiScroll);

  // (KernAmp fix, 2026-12-09) the buffer keys moved to the right column, level with the sample
  // rate row: the left column grew (the rate keys wrap), and one vertical stack of five key
  // groups does not fit the page any more. Same key faces, same hit handling.
  DrawSilkscreenLabel(g, "BUFFER SIZE (FRAMES)", IRECT(L + 660, T + 322, L + 980, T + 335), 8.5f);
  for (size_t i = 0; i < mSnap.bufferSizes.size(); ++i)
  {
    const float x = L + 660.f + i * 47.f;
    const IRECT face(x, T + 339, x + 44.f, T + 339 + kKeyFaceH);
    const bool sel = mSnap.bufferSizes[i] == mSelBuf;
    DrawRubberKey(g, face, std::to_string(mSnap.bufferSizes[i]).c_str(), sel ? 1.f : 0.f, false, 9.5f);
    mHits.push_back({face.GetPadded(3.5f), 2, (int)i});
  }

  // the note under the MIDI list: a pending change waits for Apply
  if (pending())
    g.DrawText(IText(11.f, kAccent, "Roboto-Regular", EAlign::Near, EVAlign::Middle),
               "changes pending -- Apply restarts the stream", IRECT(L + 660, midiListRect().B + 12, R - kPad, midiListRect().B + 29));

  // (0.2.0) the Front Panel row: the classic rack panel / the touchscreen layouts, the same
  // switch the touch settings overlay and the Size menu carry. Left column, under the MIDI list.
  {
    DrawSilkscreenLabel(g, "FRONT PANEL", IRECT(L + 6, T + 322, L + 300, T + 335), 8.5f);
    const char* const names[4] = {"Classic rack", "Touch auto", "Touch big", "Touch small"};
    for (int i = 0; i < 4; ++i)
    {
      const float x = L + 6.f + i * 118.f;
      const IRECT face(x, T + 339, x + 110.f, T + 339 + kKeyFaceH);
      const bool sel = mFrontPanel == i - 1;   // -1 classic -> key 0; 0..2 touch -> keys 1..3
      DrawRubberKey(g, face, names[i], sel ? 1.f : 0.f, false, 10.f);
      mHits.push_back({face.GetPadded(3.5f), 7, i - 1});
    }
  }

  // the action keys
  {
    const float fy = T + 366;   // (KernAmp fix) below the buffer row, clear of every key group
    const IRECT applyFace(L + 660, fy, L + 770, fy + kKeyFaceH);
    DrawRubberKey(g, applyFace, "Apply", pending() ? 1.f : 0.f, false, 10.5f);
    mHits.push_back({applyFace.GetPadded(4.f), 3, 0});
    if (mSnap.driverIsAsio)
    {
      const IRECT cpFace(L + 782, fy, L + 932, fy + kKeyFaceH);
      DrawRubberKey(g, cpFace, "Control Panel...", 0.f, false, 10.f);
      mHits.push_back({cpFace.GetPadded(4.f), 4, 0});
    }
    const IRECT rsFace(L + 944, fy, L + 1034, fy + kKeyFaceH);
    DrawRubberKey(g, rsFace, "Rescan", 0.f, false, 10.f);
    mHits.push_back({rsFace.GetPadded(4.f), 5, 0});
    // (2026-12-09, round 2) the factory reset: audio/MIDI state + the plug-in's own config
    // (config.json: firmware folders, rig, UI scale). Imported firmware files stay on disk --
    // the note says so; deleting user files without a native confirm is not this app's style.
    const IRECT rstFace(L + 1046, fy, L + 1136, fy + kKeyFaceH);
    DrawRubberKey(g, rstFace, "Reset", 0.f, false, 10.f);
    mHits.push_back({rstFace.GetPadded(4.f), 6, 0});
  }

  // (round 2) what the last Reset did, in the accent colour so it is noticed
  if (!mResetNote.empty())
    g.DrawText(IText(11.f, kAccent, "Roboto-Regular", EAlign::Near, EVAlign::Middle),
               mResetNote.c_str(), IRECT(L + 660, T + 404, R - kPad, T + 419));

  // the fine print at the page's foot: how the page behaves, where the settings live
  g.DrawText(IText(11.f, kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle),
             "MIDI input takes effect on click; audio changes apply on Apply",
             IRECT(L + 660, T + 389, R - kPad, T + 404));
  g.DrawText(IText(11.f, kDim, "Roboto-Regular", EAlign::Near, EVAlign::Middle),
             "settings are kept in %LOCALAPPDATA%\\KernAmp\\settings.ini",
             IRECT(L + 660, T + 404, R - kPad, T + 406));

  g.DrawRect(kLine, mRECT);
}

void AppSettingsView::OnMouseDown(float x, float y, const IMouseMod& mod)
{
  if (IsHidden())
    return;
  if (closeRect().Contains(x, y))
  {
    Close();
    if (mOnStatus)
      mOnStatus();
    return;
  }

  for (const Hit& h : mHits)
  {
    if (!h.r.Contains(x, y))
      continue;
    switch (h.kind)
    {
      case 0:   // driver: applied at once (the device lists re-probe); Apply restarts the stream
        if (mSource && h.value < (int)mSnap.drivers.size())
          mSource->SetDriver(mSnap.drivers[(size_t)h.value].id);
        refresh();
        if (mOnStatus)
          mOnStatus();
        return;
      case 1:
        if (h.value < (int)mSnap.sampleRates.size())
        {
          mSelRate = mSnap.sampleRates[(size_t)h.value];
          SetDirty(false);
        }
        return;
      case 2:
        if (h.value < (int)mSnap.bufferSizes.size())
        {
          mSelBuf = mSnap.bufferSizes[(size_t)h.value];
          SetDirty(false);
        }
        return;
      case 3:
        apply();
        return;
      case 4:
        if (mSource)
          mSource->ShowControlPanel();
        return;
      case 5:
        if (mSource)
          mSource->Rescan();
        refresh();
        return;
      case 7:   // (0.2.0) the Front Panel row: hand the choice to the plug-in (SetTouchLayout)
        if (mOnFrontPanel)
          mOnFrontPanel(h.value);
        SetDirty(false);
        return;
      case 6:   // (round 2) factory reset: audio/MIDI ini + the plug-in's own config
      {
        std::string msg = mSource ? mSource->ResetHostAudio() : std::string();
        if (mOnResetPlugin)
          mOnResetPlugin();
        mResetNote = msg;
        mSelRate = mSnap.sampleRate = 44100;   // the refreshed snapshot lands on next refresh()
        mSelBuf = mSnap.bufferSize = 512;
        refresh();
        if (mOnStatus)
          mOnStatus();
        return;
      }
      default:
        return;
    }
  }

  // the lists: row under the click
  const IRECT inR = inListRect(), outR = outListRect(), midiR = midiListRect();
  auto rowAt = [](const IRECT& lr, float yy) { return (int)((yy - lr.T) / kRowH); };
  if (inR.Contains(x, y))
  {
    const int row = mInScroll + rowAt(inR, y);
    if (row >= 0 && row < (int)mSnap.inDevs.size())
    {
      mSelIn = mSnap.inDevs[(size_t)row].name;
      SetDirty(false);
    }
  }
  else if (outR.Contains(x, y))
  {
    const int row = mOutScroll + rowAt(outR, y);
    if (row >= 0 && row < (int)mSnap.outDevs.size())
    {
      mSelOut = mSnap.outDevs[(size_t)row].name;
      SetDirty(false);
    }
  }
  else if (midiR.Contains(x, y))
  {
    const int row = mMidiScroll + rowAt(midiR, y);
    if (row >= 0 && row < (int)mSnap.midiIns.size() && mSource)
    {
      mSource->SetMidiInput(mSnap.midiIns[(size_t)row].c_str());   // MIDI applies at once
      refresh();
    }
  }
}

void AppSettingsView::OnMouseWheel(float x, float y, const IMouseMod& mod, float d)
{
  if (IsHidden())
    return;
  const int step = (int)std::lround(d * 3.f);
  const IRECT inR = inListRect(), outR = outListRect(), midiR = midiListRect();
  if (inR.Contains(x, y))
    mInScroll = std::max(0, std::min(mInScroll - step, std::max(0, (int)mSnap.inDevs.size() - (int)(inR.H() / kRowH))));
  else if (outR.Contains(x, y))
    mOutScroll = std::max(0, std::min(mOutScroll - step, std::max(0, (int)mSnap.outDevs.size() - (int)(outR.H() / kRowH))));
  else if (midiR.Contains(x, y))
    mMidiScroll = std::max(0, std::min(mMidiScroll - step, std::max(0, (int)mSnap.midiIns.size() - (int)(midiR.H() / kRowH))));
  else
    return;
  SetDirty(false);
}

bool AppSettingsView::OnKeyDown(float x, float y, const IKeyPress& key)
{
  if (IsHidden())
    return false;
  if (key.VK == kVK_ESCAPE)
  {
    Close();
    if (mOnStatus)
      mOnStatus();
    return true;
  }
  return false;
}

}  // namespace kernamp

#endif  // (APP_API && _WIN32) || KERNAMP_CHROME_PREVIEW

#if defined(APP_API) && defined(_WIN32)

// ---- the app host adapter (the Windows app build only) ---------------------------------------------

#include "IPlugAPP_host.h"

namespace kernamp
{

namespace
{

// AppSettingsSource over IPlugAPPHost's modern settings surface. UI thread only, like the
// surface itself. The two special drivers are matched by name (the host's list is the truth).
class WinHostSource final : public AppSettingsSource
{
 public:
  explicit WinHostSource(IPlugAPPHost* host) : mHost(host) {}

  AppSettingsSnapshot Snapshot() const override
  {
    AppSettingsSnapshot s;
    for (const auto& d : mHost->GetAudioDriverNames())
      s.drivers.push_back({d.mId, d.mName});
    const IPlugAPPHost::AppState& st = mHost->GetAppState();
    s.driverId = st.mAudioDriverType;
    for (const auto& d : s.drivers)
    {
      if (d.id != s.driverId)
        continue;
      s.driverIsExclusive = (d.name == "WASAPI (exclusive)");
      s.driverIsAsio = (d.name == "ASIO");
    }
    for (const auto& e : mHost->GetAudioDeviceList(true))
      s.inDevs.push_back({e.mName, e.mIsDefault, e.mChannels});
    for (const auto& e : mHost->GetAudioDeviceList(false))
      s.outDevs.push_back({e.mName, e.mIsDefault, e.mChannels});
    s.inDev = st.mAudioInDev.Get();
    s.outDev = st.mAudioOutDev.Get();
    s.sampleRates = mHost->GetSampleRateList();
    s.sampleRate = (int)st.mAudioSR;
    s.bufferSizes = IPlugAPPHost::GetBufferSizeList();
    s.bufferSize = (int)st.mBufferSize;
    s.running = mHost->IsAudioRunning();
    s.error = mHost->GetLastAudioError();
    s.midiIns = mHost->GetMidiInputDeviceNames();
    s.midiIn = st.mMidiInDev.Get();
    return s;
  }

  bool SetDriver(uint32_t driverId) override { return mHost->SetAudioDriverType(driverId); }
  bool Apply(const char* inDev, const char* outDev, uint32_t sampleRate, uint32_t bufferSize) override
  {
    return mHost->ApplyAudioSettings(inDev, outDev, sampleRate, bufferSize);
  }
  bool SetMidiInput(const char* name) override { return mHost->SelectMIDIDevice(ERoute::kInput, name); }
  bool ShowControlPanel() override { return mHost->ShowAudioDriverControlPanel(); }
  void Rescan() override { mHost->ProbeAudioIO(); }
  std::string ResetHostAudio() override { return mHost->ResetAudioSettings(); }

 private:
  IPlugAPPHost* mHost;
};

}  // namespace

AppSettingsView::AppSettingsView(const IRECT& bounds, iplug::IPlugAPPHost* host, std::function<void()> onStatus,
                                 std::function<void()> onResetPlugin, std::function<void(int)> onFrontPanel)
: AppSettingsView(bounds, new WinHostSource(host), std::move(onStatus), std::move(onFrontPanel))
{
  mOwnsSource = true;
  mOnResetPlugin = std::move(onResetPlugin);
}

}  // namespace kernamp

#endif  // APP_API && _WIN32
