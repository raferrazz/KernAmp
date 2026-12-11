// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// The touchscreen front ends' drawing and gestures (see TouchPanel.h). All geometry follows the
// implementation guide's sections 6.3 (Big, 1600 x 900) and 6.4 (Small, 1024 x 600); every value is
// a design unit of that reference, scaled by S() = width / reference. The LCD is the same
// LcdRaster framebuffer the classic panel shows (driven by the user's own kaos.bin resources), so
// the firmware's 4-column screen table maps to the same 4 soft buttons / 4 soft knobs.
#include "TouchPanel.h"

#include "nanovg.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace iplug;
using namespace iplug::igraphics;

namespace kernamp {
namespace {

constexpr float kPi = 3.14159265358979f;

// enum-class arithmetic helpers (RackKnob / RackButton are enum class; the panels index them)
inline RackKnob softKnob(int i) { return (RackKnob)((int)RackKnob::Soft1 + i); }
inline RackButton softButton(int i) { return (RackButton)((int)RackButton::Soft1 + i); }
inline int asInt(RackKnob k) { return (int)k; }
inline int asInt(RackButton b) { return (int)b; }

NVGcolor rgba(uint32_t rgb, float a = 1.f) {
  return nvgRGBAf(((rgb >> 16) & 255) / 255.f, ((rgb >> 8) & 255) / 255.f, (rgb & 255) / 255.f, a);
}

void fillRR(NVGcontext* vg, float x, float y, float w, float h, float r, NVGpaint p) {
  nvgBeginPath(vg);
  nvgRoundedRect(vg, x, y, w, h, r);
  nvgFillPaint(vg, p);
  nvgFill(vg);
}

void fillRR(NVGcontext* vg, float x, float y, float w, float h, float r, NVGcolor c) {
  nvgBeginPath(vg);
  nvgRoundedRect(vg, x, y, w, h, r);
  nvgFillColor(vg, c);
  nvgFill(vg);
}

void strokeRR(NVGcontext* vg, float x, float y, float w, float h, float r, NVGcolor c, float width) {
  nvgBeginPath(vg);
  nvgRoundedRect(vg, x, y, w, h, r);
  nvgStrokeColor(vg, c);
  nvgStrokeWidth(vg, width);
  nvgStroke(vg);
}

void shadow(NVGcontext* vg, float x, float y, float w, float h, float r, float blur, float dy, float alpha) {
  NVGpaint p = nvgBoxGradient(vg, x, y + dy, w, h, r, blur, nvgRGBAf(0, 0, 0, alpha), nvgRGBAf(0, 0, 0, 0));
  nvgBeginPath(vg);
  nvgRect(vg, x - blur * 2, y - blur * 2 + dy, w + blur * 4, h + blur * 4);
  nvgFillPaint(vg, p);
  nvgFill(vg);
}

// The panel's faux bold (only Roboto Regular is loaded): three passes, a small horizontal offset.
void boldText(IGraphics& g, const IText& t, const char* s, const IRECT& r, float off) {
  g.DrawText(t, s, r.GetTranslated(-off, 0));
  g.DrawText(t, s, r.GetTranslated(off, 0));
  g.DrawText(t, s, r);
}

// A domed LED, lit with a hot core and a soft bloom (the classic panel's led(), no PWM).
void led(NVGcontext* vg, float cx, float cy, float r, bool on, uint32_t rgb, float k = 1.f) {
  if (on) {
    NVGpaint glow = nvgRadialGradient(vg, cx, cy, r * 0.6f, r * 3.2f, rgba(rgb, 0.5f * k * k), rgba(rgb, 0.f));
    nvgBeginPath(vg); nvgCircle(vg, cx, cy, r * 3.2f); nvgFillPaint(vg, glow); nvgFill(vg);
    const NVGcolor base = nvgLerpRGBA(nvgLerpRGBA(rgba(rgb), nvgRGBf(0, 0, 0), 0.45f), rgba(rgb), k);
    const NVGcolor hot = nvgLerpRGBA(base, nvgRGBf(1, 1, 1), 0.6f * k);
    NVGpaint lens = nvgRadialGradient(vg, cx - r * 0.15f, cy - r * 0.2f, 0, r * 1.05f, hot, base);
    nvgBeginPath(vg); nvgCircle(vg, cx, cy, r); nvgFillPaint(vg, lens); nvgFill(vg);
  } else {
    NVGpaint lens = nvgRadialGradient(vg, cx - r * 0.25f, cy - r * 0.3f, 0, r * 1.15f, nvgRGBf(0.66f, 0.68f, 0.67f), nvgRGBf(0.30f, 0.31f, 0.31f));
    nvgBeginPath(vg); nvgCircle(vg, cx, cy, r); nvgFillPaint(vg, lens); nvgFill(vg);
  }
  nvgBeginPath(vg); nvgCircle(vg, cx, cy, r);
  nvgStrokeColor(vg, nvgRGBAf(0, 0, 0, 0.75f)); nvgStrokeWidth(vg, r * 0.2f); nvgStroke(vg);
  nvgBeginPath(vg); nvgEllipse(vg, cx - r * 0.28f, cy - r * 0.36f, r * 0.32f, r * 0.2f);
  nvgFillColor(vg, nvgRGBAf(1, 1, 1, on ? 0.6f : 0.45f)); nvgFill(vg);
}

// An 8-segment dB / clip ladder (guide 6.4): -60..0 dBFS, the top two amber / red, clip latched red.
// `pkDb` is the peak since the last UI tick, `clip` a latched clip since the last read.
void drawMeterLadder(NVGcontext* vg, float x, float top, float w, float h, float pkDb, bool clip, bool vertical) {
  const int n = 8;
  const float segH = h / n, gap = vertical ? segH * 0.22f : w * 0.06f;
  const float dbPerSeg = 60.f / (n - 1);   // segments 0..6: -60..0 dB, segment 7: clip
  for (int i = 0; i < n; ++i) {
    const float lit = clip && i == n - 1 ? 2.f : (float)(pkDb >= -60.f + dbPerSeg * i);
    const uint32_t col = i >= n - 2 ? (i == n - 1 ? 0xE5484D : 0xF5A524) : i >= 4 ? 0x52BD6A : 0x2AA198;
    const float yy = top + h - (i + 1) * segH + gap / 2, hh = segH - gap;   // bottom-up
    fillRR(vg, x, yy, w, hh, std::min(1.4f, hh / 4), rgba(0x0B0D0C));
    if (lit > 0) {
      fillRR(vg, x, yy, w, hh, std::min(1.4f, hh / 4), nvgLerpRGBA(rgba(0x0B0D0C), rgba(col), 0.85f * std::min(1.f, lit)));
    }
    strokeRR(vg, x, yy, w, hh, std::min(1.4f, hh / 4), nvgRGBAf(0, 0, 0, 0.5f), 0.8f);
  }
}

// The chassis texture: fine isotropic speckle on #262928, built once per context (guide 3: "procedural
// fine grain"; the classic panel's powder coat, on the touch base tone).
int grainImage(NVGcontext* vg, int& slot) {
  if (slot < 0) {
    const int W = 256, H = 256;
    std::vector<uint8_t> px((size_t)W * H * 4);
    uint32_t seed = 0x9E3779B9u;
    auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return (seed >> 8) / 16777216.f; };
    for (size_t i = 0; i < (size_t)W * H; ++i) {
      const float v = rnd();
      uint8_t* q = &px[i * 4];
      q[0] = q[1] = q[2] = v > 0.5f ? 255 : 0;
      q[3] = (uint8_t)(std::fabs(v - 0.5f) * 2 * 16.f);
    }
    slot = nvgCreateImageRGBA(vg, W, H, NVG_IMAGE_REPEATX | NVG_IMAGE_REPEATY | NVG_IMAGE_NEAREST, px.data());
  }
  return slot;
}

// The module pads of both layouts, in signal-chain order (the classic panel's A..D, AMP..REV groups;
// Module maps them to their pages / on-off anchors). The STOMPS group has 4, STACK 3, EFFECTS 4.
struct PadSlot { Module m; RackButton b; const char* label; };
const PadSlot kPads[11] = {
    {Module::StompA, RackButton::StompA, "A"}, {Module::StompB, RackButton::StompB, "B"},
    {Module::StompC, RackButton::StompC, "C"}, {Module::StompD, RackButton::StompD, "D"},
    {Module::Amp, RackButton::Amp, "AMP"}, {Module::Eq, RackButton::Eq, "EQ"},
    {Module::Cab, RackButton::Cab, "CAB"}, {Module::X, RackButton::X, "X"},
    {Module::Mod, RackButton::Mod, "MOD"}, {Module::Delay, RackButton::Delay, "DLY"},
    {Module::Reverb, RackButton::Reverb, "REV"},
};

// Which module a pad index is (the touch panel routes by index; kPads holds the order)
Module padModule(int i) { return kPads[(size_t)i].m; }
RackButton padButton(int i) { return kPads[(size_t)i].b; }

// The knob list of the touch layouts. `id` is the RackKnob the control turns; the labels are the
// chassis silkscreen (guide 6.3 / 6.4 place them differently per layout).
struct KnobRef { RackKnob id; const char* label; };
const KnobRef kKnobIds[(int)RackKnob::Count] = {
    {RackKnob::NoiseGate, "NOISE GATE"}, {RackKnob::MasterVolume, "MASTER"}, {RackKnob::Type, "TYPE"},
    {RackKnob::Browse, "BROWSE"}, {RackKnob::Gain, "GAIN"}, {RackKnob::Volume, "VOLUME"},
    {RackKnob::DelayFeedback, "FEEDBACK"}, {RackKnob::DelayMix, "MIX"},
    {RackKnob::ReverbTime, "TIME"}, {RackKnob::ReverbMix, "MIX"},
    {RackKnob::Soft1, ""}, {RackKnob::Soft2, ""}, {RackKnob::Soft3, ""}, {RackKnob::Soft4, ""},
};

// The knobs' order in each layout's table (see the layout tables below): index into kKnobIds' ids.
constexpr int kNGate = 0, kMaster = 1, kType = 2, kBrowse = 3, kGain = 4, kVolume = 5,
              kDFeed = 6, kDMix = 7, kRTime = 8, kRMix = 9, kSoft1 = 10, kSoft2 = 11,
              kSoft3 = 12, kSoft4 = 13;

// The window title the touch chrome draws top-left (guide 6.4: "KernAMP // DSP56720 PROFILER ENGINE").
const char* kChromeTitle = "KERNAMP  //  DSP56720 PROFILER ENGINE";

}  // namespace

// ---- shared pad drawing ---------------------------------------------------------------------------

void DrawTouchPad(IGraphics& g, const IRECT& r, const char* label, float lit, bool pressed, float radius, float textSize) {
  NVGcontext* vg = (NVGcontext*)g.GetDrawContext();
  if (!vg) return;
  const float x = r.L, y = r.T + (pressed ? 1.5f : 0.f), w = r.W(), h = r.H();
  if (!pressed) shadow(vg, x, y, w, h, radius, 4.f, 2.5f, 0.55f);
  // idle: #EAEFED face; lit: #D8F5EA inner glow + a #27E89E halo ring
  if (lit > 0) {
    nvgBeginPath(vg); nvgRoundedRect(vg, x - 3.f, y - 3.f, w + 6.f, h + 6.f, radius + 3.f);
    nvgStrokeColor(vg, rgba(touch::kHalo, 0.35f + 0.5f * lit)); nvgStrokeWidth(vg, 2.2f); nvgStroke(vg);
    fillRR(vg, x, y, w, h, radius, nvgLinearGradient(vg, 0, y, 0, y + h, rgba(touch::kPadLit, 0.98f), rgba(0xFFFFFF, 0.94f)));
  } else {
    fillRR(vg, x, y, w, h, radius, nvgLinearGradient(vg, 0, y, 0, y + h, rgba(touch::kPadIdle), nvgLerpRGBA(rgba(touch::kPadIdle), nvgRGBf(0, 0, 0), 0.10f)));
  }
  strokeRR(vg, x, y, w, h, radius, nvgRGBAf(0, 0, 0, 0.55f), 1.f);
  if (label)
    boldText(g, IText(textSize, IColor(255, 24, 28, 27), "Roboto-Regular", EAlign::Center, EVAlign::Middle),
             label, IRECT(x, y, x + w, y + h), textSize * 0.03f);
}

// ---- the gesture machines -------------------------------------------------------------------------

int ModulePadGestures::Down(float x, float y) {
  mDownPos[0] = (int)x; mDownPos[1] = (int)y;
  mGestureHandled = false;
  mPressed = true;
  mDownTime = std::chrono::steady_clock::now();
  return 0;
}

int ModulePadGestures::Drag(float x, float y) {
  if (!mPressed || mGestureHandled) return 0;
  const float dy = y - (float)mDownPos[1];
  if (std::fabs(dy) >= 14.f) {   // guide 5.2: a vertical flick toggles bypass, LCD focus untouched
    mGestureHandled = true;
    mPulseUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(120);
    return 2;
  }
  return 0;
}

int ModulePadGestures::DblClick(float x, float y) {
  if (mGestureHandled) return 0;
  mGestureHandled = true;
  mPulseUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(120);
  return 2;
}

int ModulePadGestures::Up(float x, float y) {
  const bool tap = !mGestureHandled &&
      std::hypot((float)((int)x - mDownPos[0]), (float)((int)y - mDownPos[1])) < 14.f;
  mPressed = false;
  return tap ? 1 : 0;   // guide 5.2: only a still press focuses the module
}

float ModulePadGestures::pulse(std::chrono::steady_clock::time_point now) const {
  if (now >= mPulseUntil) return 0.f;
  return (float)std::chrono::duration_cast<std::chrono::milliseconds>(mPulseUntil - now).count() / 120.f;
}

bool TouchKnobGestures::Down(float x, float y) {
  mDown = true;
  mDownX = x;
  mLastY = y;
  mHoriz = 0.f;
  mScale = 1.f;
  return true;
}

bool TouchKnobGestures::Drag(float x, float y, float& delta01) {
  if (!mDown) return false;
  // guide 5.4: horizontal offset > 45 px engages the 0.25x fine gear
  mHoriz = std::fabs(x - mDownX);
  const float gear = mHoriz > 45.f ? 0.25f : 1.f;
  if (gear != mScale) {   // the gear shifted: re-anchor the sweep at the finger, no jump
    mScale = gear;
    mLastY = y;
  }
  delta01 = (mLastY - y) / 200.f * mScale;   // 200 px = the full 0..1 sweep
  mLastY = y;
  return true;
}

bool TouchKnobGestures::Up(float x, float y) {
  if (!mDown) return false;
  mDown = false;
  return true;
}

// ---- TouchLcdControl ------------------------------------------------------------------------------

TouchLcdControl::TouchLcdControl(const IRECT& bounds, RackHost* rack, TouchHost* touch, bool big)
: IControl(bounds), mRack(rack), mTouch(touch), mBig(big) {
}

TouchLcdControl::~TouchLcdControl() {
  if (mVg && mLcdImg >= 0) nvgDeleteImage((NVGcontext*)mVg, mLcdImg);
}

IRECT TouchLcdControl::softKeyRect(int i) const {
  // the device's soft buttons sit above their soft-knob columns: 4 equal columns of the LCD width.
  // The hit band follows the framebuffer's tab band (LcdRaster draws the soft-key text at fb y 4..14
  // of 96) and stops above the title box (fb y 17), so a tap on the title never fires a soft key.
  const float colW = mRECT.W() / 4.f;
  const float bandB = mRECT.T + mRECT.H() * (16.f / LcdRaster::kH);
  return IRECT(mRECT.L + colW * i + 2.f, mRECT.T, mRECT.L + colW * (i + 1) - 2.f, bandB);
}

int TouchLcdControl::columnAt(float x) const {
  const int col = (int)((x - mRECT.L) / (mRECT.W() / 4.f));
  return col >= 0 && col < 4 ? col : -1;
}

bool TouchLcdControl::slidersActive() const {
  // guide 5.3 point 1: only over a 4-parameter edit page -- never a list, the tuner, a dialog, the
  // no-firmware screen. The model's page state says exactly that (softNrpn = the bound knobs, and
  // the home page's knobs are the tone stack, which IS a bound parameter set... but the home page
  // is a rig list in BROWSER mode, so it must stay a plain screen: hence home==false required).
  const LcdState& L = mRack->Panel().lcd;
  if (L.noFirmware || L.home || L.dialog || L.profiling) return false;
  // a knob's value popup opens over the page the moment the first queued turn flushes -- during a
  // scrub the bay must stay up (the bar is the control in hand), so an open popup only hides it
  // when no column is being scrubbed
  if (L.popup && mScrubCol < 0) return false;
  if (L.mode != 2) return false;   // BROWSER pages only; tuner / performance / profiler are not edit pages
  int bound = 0;
  for (int i = 0; i < 4; ++i) if (mRack->Panel().softNrpn[(size_t)i] >= 0) ++bound;
  return bound > 0;
}

float TouchLcdControl::sliderLevel(int col) const {
  // while a column is being scrubbed the bar shows the finger's target (guide 5.1: 0 ms visual
  // latency); the model's value follows on the 40 Hz flush
  if (mScrubCol == col && mScrubVisual >= 0.0) return (float)mScrubVisual;
  return (float)mRack->KnobValue(softKnob(col));   // RackHost::KnobValue, the 0..1 position
}

TouchLcdControl::Track TouchLcdControl::track(int col) const {
  // guide 5.3 / 6.4: width 24 px, the band spanning the bottom parameter columns. The band follows
  // the framebuffer's own layout: it starts under the title box's rule (fb y 48 of 96, the
  // "y: 358..466" range of the 1024 x 600 reference) and ends at the soft values' baseline
  // (fb y 92), so the tracks never cross the page title or the top soft-key band while the knob
  // labels (fb y 63) and values (fb y 91) ride under the 35%-opacity fill, legible through it.
  const float colW = mRECT.W() / 4.f;
  const float top = mRECT.T + mRECT.H() * (48.f / LcdRaster::kH);
  const float bottom = mRECT.T + mRECT.H() * (92.f / LcdRaster::kH);
  return Track{mRECT.L + colW * (col + 0.5f), top, bottom};
}

void TouchLcdControl::Draw(IGraphics& g) {
  NVGcontext* vg = (NVGcontext*)g.GetDrawContext();
  if (!vg) return;
  if (vg != mVg) { mVg = vg; mLcdImg = -1; mLcdRev = 0xFFFFFFFF; }
  const float x = mRECT.L, y = mRECT.T, w = mRECT.W(), h = mRECT.H();

  // bezel: #141716 recessed surround with a subtle inner drop shadow (guide 3)
  shadow(vg, x, y, w, h, 6.f, 5.f, 3.f, 0.65f);
  fillRR(vg, x - 3.f, y - 3.f, w + 6.f, h + 6.f, 7.f, rgba(touch::kLcdBezel));
  strokeRR(vg, x - 3.f, y - 3.f, w + 6.f, h + 6.f, 7.f, rgba(touch::kSilk, 0.35f), 1.f);
  fillRR(vg, x, y, w, h, 4.f, nvgLinearGradient(vg, 0, y - 3.f, 0, y + h + 3.f, rgba(0x3A403E), rgba(0x232926)));
  // inner shadow of the bezel
  fillRR(vg, x, y, w, h, 4.f, nvgBoxGradient(vg, x, y, w, h, 4.f, 6.f, nvgRGBAf(0, 0, 0, 0), nvgRGBAf(0, 0, 0, 0.4f)));

  // the framebuffer, as the classic panel's DrawLcd: 416 x 96 -> dot texture (3x3 dot + 1 texel gap)
  const PanelState& st = mRack->Panel();
  mLcd.render(st.lcd);
  constexpr int T = 4, TW = LcdRaster::kW * T, TH = LcdRaster::kH * T;
  if (mLcdImg < 0 || mLcd.revision() != mLcdRev) {
    static const uint8_t bg[3] = {0xD6, 0xE0, 0xE2}, lv[4][3] = {{0xC9, 0xD4, 0xD6}, {0xA4, 0xAC, 0xAF}, {0x86, 0x8D, 0x91}, {0x2A, 0x2F, 0x33}};
    uint8_t dotPx[4][4], gapPx[4][4];
    for (int l = 0; l < 4; ++l) {
      for (int i = 0; i < 3; ++i) { dotPx[l][i] = lv[l][i]; gapPx[l][i] = (uint8_t)((lv[l][i] * 3 + bg[i]) / 4); }
      dotPx[l][3] = gapPx[l][3] = 255;
    }
    mLcdTex.resize((size_t)TW * TH * 4);
    const uint8_t* px = mLcd.pixels();
    const size_t rowBytes = (size_t)TW * 4;
    for (int yp = 0; yp < LcdRaster::kH; ++yp) {
      uint8_t* dotRow = &mLcdTex[(size_t)yp * T * rowBytes];
      uint8_t* gapRow = dotRow + (size_t)(T - 1) * rowBytes;
      const uint8_t* src = px + (size_t)yp * LcdRaster::kW;
      for (int xp = 0; xp < LcdRaster::kW; ++xp) {
        const int l = src[xp];
        uint8_t* d = dotRow + (size_t)xp * T * 4;
        uint8_t* gr = gapRow + (size_t)xp * T * 4;
        for (int t = 0; t < T - 1; ++t) { std::memcpy(d + t * 4, dotPx[l], 4); std::memcpy(gr + t * 4, gapPx[l], 4); }
        std::memcpy(d + (T - 1) * 4, gapPx[l], 4);
        std::memcpy(gr + (T - 1) * 4, gapPx[l], 4);
      }
      for (int t = 1; t < T - 1; ++t) std::memcpy(dotRow + (size_t)t * rowBytes, dotRow, rowBytes);
    }
    if (mLcdImg >= 0) nvgDeleteImage(vg, mLcdImg);
    mLcdImg = nvgCreateImageRGBA(vg, TW, TH, NVG_IMAGE_GENERATE_MIPMAPS, mLcdTex.data());
    mLcdRev = mLcd.revision();
  }
  nvgBeginPath(vg);
  nvgRect(vg, x, y, w, h);
  nvgFillPaint(vg, nvgImagePattern(vg, x, y, w, h, 0, mLcdImg, 1.f));
  nvgFill(vg);

  // the vertical slider bay (guide 5.3 point 1): over bound parameters only. Track 24 x 76 design
  // px, #1C241F 1.5px outline, bottom-up fill at 35% opacity so the page text stays legible.
  if (slidersActive()) {
    for (int col = 0; col < 4; ++col) {
      if (mRack->Panel().softNrpn[(size_t)col] < 0) continue;
      const Track t = track(col);
      const float tw = 24.f, th = t.bottom - t.top;
      const float tx = t.cx - tw / 2;
      fillRR(vg, tx, t.top, tw, th, 3.f, rgba(touch::kLcdInk, 0.16f));
      strokeRR(vg, tx, t.top, tw, th, 3.f, rgba(touch::kLcdInk, 0.85f), 1.5f);
      const float level = std::clamp(sliderLevel(col), 0.f, 1.f);
      if (level > 0.003f)
        fillRR(vg, tx + 1.5f, t.bottom - th * level, tw - 3.f, th * level, 2.f, rgba(touch::kLcdInk, 0.35f));
      // the grip: a small bar at the fill's top edge
      fillRR(vg, tx + 1.5f, t.bottom - th * level - 1.8f, tw - 3.f, 3.6f, 1.8f, rgba(touch::kLcdInk, 0.6f));
    }
  }
  // glass reflection, as the classic panel's
  nvgBeginPath(vg);
  nvgRect(vg, x, y, w, h * 0.45f);
  nvgFillPaint(vg, nvgLinearGradient(vg, 0, y, 0, y + h * 0.45f, nvgRGBAf(1, 1, 1, 0.14f), nvgRGBAf(1, 1, 1, 0)));
  nvgFill(vg);
}

bool TouchLcdControl::IsDirty() {
  if (mLcd.scrolling()) SetDirty(false);
  return IControl::IsDirty();
}

void TouchLcdControl::OnMouseDown(float x, float y, const IMouseMod& mod) {
  // guide 5.3: hit-test the top soft-label boxes first -- they fire immediately
  for (int i = 0; i < 4; ++i)
    if (softKeyRect(i).Contains(x, y)) {
      mRack->ButtonPressed(softButton(i));
      SetDirty(false);
      return;
    }
  mDownPos[0] = (int)x; mDownPos[1] = (int)y;
  mAxis = Axis::None;
  mScrubCol = slidersActive() ? columnAt(x) : -1;
  mScrubVisual = -1.0;
  if (mScrubCol >= 0) mScrubStart = sliderLevel(mScrubCol);
}

void TouchLcdControl::OnMouseDrag(float x, float y, float dX, float dY, const IMouseMod& mod) {
  if (mScrubCol < 0) return;
  const float dx = x - (float)mDownPos[0], dy = y - (float)mDownPos[1];
  if (mAxis == Axis::None) {
    if (std::max(std::fabs(dx), std::fabs(dy)) < 12.f) return;   // the 12 px deadzone
    mAxis = std::fabs(dy) >= std::fabs(dx) && slidersActive() && mScrubCol >= 0 ? Axis::VerticalScrub
                                                                               : Axis::HorizontalSwipe;
  }
  if (mAxis == Axis::VerticalScrub) {
    const Track t = track(mScrubCol);
    // absolute mapping on the bar (guide 5.3); the visual is immediate, the NRPN rides the 40 Hz
    // queue (guide 5.1): the model only catches up on the flush, so mScrubVisual carries the bar
    const float v = std::clamp((t.bottom - y) / (t.bottom - t.top), 0.f, 1.f);
    const double delta = (double)v - mScrubStart;
    if (delta != 0.0) {
      mTouch->QueueKnobTurn(softKnob(mScrubCol), delta);
      mScrubVisual = (double)v;
      mScrubStart = (double)v;   // the next drag event continues from here
      SetDirty(false);
    }
  }
}

void TouchLcdControl::OnMouseUp(float x, float y, const IMouseMod& mod) {
  // guide 5.3: a horizontal swipe >= 48 px pages left / right
  if (mAxis == Axis::HorizontalSwipe) {
    const float dx = x - (float)mDownPos[0];
    if (std::fabs(dx) >= 48.f) {
      mRack->ButtonPressed(dx < 0 ? RackButton::PageRight : RackButton::PageLeft);
      SetDirty(false);
    }
  } else if (mAxis == Axis::VerticalScrub) {
    mTouch->FlushQueuedKnobTurns();   // guide 5.1: the final resting value reaches the DSP now
    mScrubVisual = -1.0;              // the model has the final value; the bar follows it again
  }
  mAxis = Axis::None;
  mScrubCol = -1;
}

void TouchLcdControl::OnMouseDblClick(float x, float y, const IMouseMod& mod) {
  // a double-tap on a slider column resets that soft knob to the rig's value (like the knobs)
  const int col = columnAt(x);
  if (col >= 0 && slidersActive() && track(col).bottom >= y && y >= track(col).top)
    mRack->KnobReset(softKnob(col));
}

// ---- TouchPanelControl ---------------------------------------------------------------------------

namespace {

// How a hit was classified; the handlers dispatch on it (the classic panel does the same by
// re-running KnobAt / ButtonAt, this keeps the press and the release consistent under a finger
// that moved off the control).
enum HitKind { kHitNone = 0, kHitPad = 1, kHitKnob = 2, kHitLadder = 3, kHitPageBar = 4, kHitHeader = 5, kHitTools = 6, kHitChrome = 7 };

struct Rect { float l, t, r, b; };

// A knob a layout places: its RackKnob id plus the placement (design units) and the silkscreen
// label ("" = the page's soft-knob name / an arc label of the layout's own).
struct LayoutKnob { RackKnob id; float cx, cy, d; const char* label; };

// -- Big Touchscreen geometry (guide 6.3; 1600 x 900, scaled by width / 1600) -----------------------
namespace big {

// top chrome (y 0..42): the wordmark + the gear key (44 x 44 at x 1365..1415 in the guide; the
// settings overlay attaches its own full-canvas control, so this is only the hit zone to open it)
constexpr float kGearX = 1365.f, kGearY = 0.f, kGearW = 50.f, kGearH = 42.f;

// left mode stack (x 36..148, 112 x 68 keys)
const Rect kModes[4] = {{36, 120, 148, 188}, {36, 210, 148, 278}, {36, 300, 148, 368}, {36, 390, 148, 458}};
const char* const kModeNames[4] = {"TUNER", "BROWSER", "PERFORM", "PROFILER"};

// signal-chain groups (y 95..335): the panels' full boxes...
const Rect kGroups[3] = {{255, 95, 645, 335}, {658, 95, 942, 335}, {955, 95, 1295, 335}};
// ...their headers (y 95..140, the merged group-bypass touch zones)...
const Rect kGroupHeads[3] = {{255, 95, 645, 140}, {658, 95, 942, 140}, {955, 95, 1295, 140}};
const char* const kGroupNames[3] = {"STOMPS", "STACK", "EFFECTS"};
// ...and the module pads (y 185..265, 76 x 76) with their category LEDs (y 158). The pad rows
// centre inside their group boxes (guide 6.3: the pads sit in the panels, x 255..645 / 658..942 /
// 955..1295) with 9 px gaps, so no pad crosses its panel's edge or crowds the OUTPUT flank.
const int kGroupPads[3] = {4, 3, 4};   // pads per group, in kPads order
const Rect kPadsBig[11] = {{284.5f, 185, 360.5f, 265}, {369.5f, 185, 445.5f, 265}, {454.5f, 185, 530.5f, 265}, {539.5f, 185, 615.5f, 265},
                           {677, 185, 753, 265}, {762, 185, 838, 265}, {847, 185, 923, 265},
                           {959.5f, 185, 1035.5f, 265}, {1044.5f, 185, 1120.5f, 265}, {1129.5f, 185, 1205.5f, 265}, {1214.5f, 185, 1290.5f, 265}};
constexpr float kLedY = 158.f;

// INPUT / NOISE GATE / OUTPUT / MASTER (guide 6.3's left and right flanks)
const Rect kInputBtn = {68, 545, 134, 615}, kInputMeter = {68, 625, 134, 695};
const Rect kOutputBtn = {1335, 145, 1400, 215}, kOutputMeter = {1335, 225, 1400, 295};

const LayoutKnob kKnobs[] = {
    {RackKnob::NoiseGate, 102, 805, 94, "NOISE GATE"},
    {RackKnob::MasterVolume, 1500, 225, 104, "MASTER VOLUME"},
    {RackKnob::Type, 460, 455, 74, "TYPE"},
    {RackKnob::Browse, 1105, 455, 74, "BROWSE"},
    {RackKnob::Gain, 355, 805, 94, "GAIN"},
    {RackKnob::Volume, 1225, 805, 94, "VOLUME"},
    {RackKnob::DelayFeedback, 1420, 435, 68, "FEEDBACK"},
    {RackKnob::DelayMix, 1520, 435, 68, "MIX"},
    {RackKnob::ReverbTime, 1420, 605, 68, "TIME"},
    {RackKnob::ReverbMix, 1520, 605, 68, "MIX"},
    {RackKnob::Soft1, 595, 805, 94, ""},
    {RackKnob::Soft2, 725, 805, 94, ""},
    {RackKnob::Soft3, 855, 805, 94, ""},
    {RackKnob::Soft4, 985, 805, 94, ""},
};
constexpr int kNumKnobs = (int)(sizeof kKnobs / sizeof kKnobs[0]);

// central LCD (530 x 173 at x 525..1055, y 535..708) and the soft keys above it (y 432..478)
const Rect kLcd = {525, 535, 1055, 708};
const Rect kSoftKeys[4] = {{558, 432, 632, 478}, {688, 432, 762, 478}, {818, 432, 892, 478}, {948, 432, 1022, 478}};
const Rect kExit = {1195, 432, 1265, 478};

// left utilities: SYSTEM, RIG, QUICK, STORE (y 555..602), UNDO, REDO (y 625..672)
const Rect kUtilsL[6] = {{255, 555, 340, 602}, {350, 555, 435, 602}, {445, 555, 520, 602},
                         {255, 625, 340, 672}, {350, 625, 435, 672}, {445, 625, 520, 672}};
const char* const kUtilsLName[6] = {"SYSTEM", "RIG", "QUICK", "UNDO", "REDO", "STORE"};
// right utilities: ON/OFF, LOCK, COPY, PASTE (y 555..602), < PAGE > (y 625..672). The guide
// gives these no x-range; they must stay clear of the right FX boxes (x >= 1365), so they sit
// between the LCD (ends 1055) and the DELAY / REVERB panels -- 4 keys of 48 with 8 px gaps.
const Rect kUtilsR[5] = {{1130, 555, 1178, 602}, {1186, 555, 1234, 602}, {1242, 555, 1290, 602}, {1298, 555, 1346, 602},
                         {1130, 625, 1346, 672}};
const char* const kUtilsRName[5] = {"ON/OFF", "LOCK", "COPY", "PASTE", "< PAGE >"};

// right FX boxes (guide 6.3): DELAY (y 350..500), REVERB (y 520..670) -- the knobs above sit inside
const Rect kDelayBox = {1365, 350, 1575, 500}, kReverbBox = {1365, 520, 1575, 670};

// RIG D-pad (cx 1380, cy 805) + TAP (x 1485..1565, y 772..838)
const Rect kRigPad = {1310, 735, 1450, 875};
const Rect kTap = {1485, 772, 1565, 838};

}  // namespace big

// -- Small Touchscreen geometry (guide 6.4; 1024 x 600, scaled by width / 1024) ----------------------
namespace small {

constexpr float kGearX = 974.f, kGearY = 0.f, kGearW = 50.f, kGearH = 34.f;

const Rect kModes[4] = {{24, 184, 176, 228}, {24, 236, 176, 280}, {24, 288, 176, 332}, {24, 340, 176, 384}};
const char* const kModeNames[4] = {"TUNER", "BROWSER", "PERFORM", "PROFILE"};

// top full-width strip (y 42..162)
const Rect kInBtn = {20, 74, 82, 132}, kInMeter = {92, 54, 118, 152};
const Rect kOutBtn = {942, 74, 1004, 132}, kOutMeter = {906, 54, 932, 152};
// group panels with pads (54 x 52 at y 98..150, LEDs at y 78)
const Rect kGroups[3] = {{130, 42, 412, 162}, {422, 42, 624, 162}, {634, 42, 894, 162}};
const Rect kGroupHeads[3] = {{130, 42, 412, 92}, {422, 42, 624, 92}, {634, 42, 894, 92}};
const char* const kGroupNames[3] = {"STOMPS", "STACK", "EFFECTS"};
const int kGroupPads[3] = {4, 3, 4};
const Rect kPadsSmall[11] = {{136, 98, 190, 150}, {198, 98, 252, 150}, {260, 98, 314, 150}, {326, 98, 380, 150},
                             {428, 98, 482, 150}, {490, 98, 544, 150}, {552, 98, 606, 150},
                             {640, 98, 694, 150}, {702, 98, 756, 150}, {764, 98, 818, 150}, {826, 98, 880, 150}};
constexpr float kLedY = 78.f;

// left mode & rig column (x 24..176)
const Rect kPrev = {24, 404, 96, 462}, kNext = {104, 404, 176, 462};

// central LCD & slider bay (guide 6.4): soft keys y 186..234, page bars x 210..254 / 746..790
// (y 248..474), LCD 476 x 230 at x 262..738 y 246..476, soft knobs cy 534
const Rect kLcd = {262, 246, 738, 476};
const Rect kSoftKeys[4] = {{263, 186, 367, 234}, {383, 186, 487, 234}, {503, 186, 607, 234}, {623, 186, 727, 234}};
const Rect kPageL = {210, 248, 254, 474}, kPageR = {746, 248, 790, 474};

// the knobs the small layout keeps (guide 6.4 + section 4: NOISE GATE, VOLUME and the direct
// DELAY / REVERB knobs are hidden; DLY / REV pads bring those parameters onto the LCD sliders)
const LayoutKnob kKnobs[] = {
    {RackKnob::Gain, 860, 252, 78, "GAIN"},
    {RackKnob::MasterVolume, 954, 252, 78, "MASTER"},
    {RackKnob::Type, 860, 376, 74, "TYPE"},
    {RackKnob::Browse, 100, 532, 82, "BROWSE"},
    {RackKnob::Soft1, 315, 534, 78, ""},
    {RackKnob::Soft2, 435, 534, 78, ""},
    {RackKnob::Soft3, 555, 534, 78, ""},
    {RackKnob::Soft4, 675, 534, 78, ""},
};
constexpr int kNumKnobs = (int)(sizeof kKnobs / sizeof kKnobs[0]);

const Rect kStore = {818, 448, 902, 502}, kExit = {912, 448, 996, 502};
const Rect kTools = {818, 518, 996, 576};
// round glowing TAP pad (guide 6.4: cx 954, cy 376, d 72)
const Rect kTap = {954.f - 36.f, 376.f - 36.f, 954.f + 36.f, 376.f + 36.f};

// the TOOLS drawer (guide 6.2): x 520..1004, y 174..584, over the right half of the lower panel
const Rect kDrawer = {520, 174, 1004, 584};
// its button grid: 104 x 58 pads, 10 px gaps, 3 rows x 4
const char* const kDrawerRows[3][4] = {
    {"ON/OFF", "LOCK", "COPY", "PASTE"},
    {"UNDO", "REDO", "QUICK", "EXIT"},
    {"SYSTEM", "RIG", "BANK -", "BANK +"},
};
const RackButton kDrawerBtn[3][4] = {
    {RackButton::OnOff, RackButton::Lock, RackButton::Copy, RackButton::Paste},
    {RackButton::Undo, RackButton::Redo, RackButton::Quick, RackButton::Exit},
    {RackButton::System, RackButton::Rig, RackButton::RigUp, RackButton::RigDown},
};

}  // namespace small

}  // namespace

TouchPanelControl::TouchPanelControl(const IRECT& bounds, RackHost* rack, TouchHost* touch)
: IControl(bounds), mRack(rack), mTouch(touch) {
  // the layout follows the window width at attach time (KernAmp::ApplyLayout already picked it);
  // OnResize re-picks when the window crosses the breakpoint
  mLayout = bounds.W() >= kTouchBreakpointPx ? Layout::Big : Layout::Small;
  SetTooltip("KernAmp touchscreen front panel. Tap a module pad to open it on the LCD; double-tap or "
             "flick it up/down to toggle its bypass. Drag knobs vertically; sideways = fine tune; "
             "double-tap = reset. On the LCD: tap the top tabs, drag the slider columns, swipe "
             "left/right = page.");
}

TouchPanelControl::~TouchPanelControl() {
  if (mVg && mGrainImg >= 0) nvgDeleteImage((NVGcontext*)mVg, mGrainImg);
}

IRECT TouchPanelControl::LcdRect() const {
  const Rect& L = mLayout == Layout::Big ? big::kLcd : small::kLcd;
  return IRECT(X(L.l), Y(L.t), X(L.r), Y(L.b));
}

void TouchPanelControl::OnResize() {
  const Layout want = mRECT.W() >= kTouchBreakpointPx ? Layout::Big : Layout::Small;
  if (want != mLayout) mLayout = want;   // the plugin re-attaches on a crossing (ApplyLayout)
}

// ---- hit testing (design units of the active layout; the classic panel re-runs KnobAt / ButtonAt) ----

TouchPanelControl::Hit TouchPanelControl::hitTest(float x, float y) const {
  Hit h;
  const bool big = mLayout == Layout::Big;
  auto in = [&](const Rect& r) { return x >= r.l && x < r.r && y >= r.t && y < r.b; };
  const Rect* const pads = big ? big::kPadsBig : small::kPadsSmall;

  // the small layout's drawer, while open, takes the whole drawer zone (guide 6.2: outside taps close)
  if (!big && mToolsOpen) {
    if (in(small::kTools)) { h.kind = kHitTools; h.index = -2; return h; }   // the TOOLS key re-tapped: close
    if (!in(small::kDrawer)) { h.kind = kHitTools; h.index = -1; return h; }   // outside: dismiss (guide 6.2)
    const float gx = small::kDrawer.l + 8.f, gy = small::kDrawer.t + 8.f;
    const float kw = 104.f, kh = 58.f, gap = 10.f;
    for (int r = 0; r < 3; ++r)
      for (int c = 0; c < 4; ++c) {
        const Rect cell{gx + c * (kw + gap), gy + r * (kh + gap), gx + c * (kw + gap) + kw, gy + r * (kh + gap) + kh};
        if (in(cell)) { h.kind = kHitTools; h.index = r * 4 + c; return h; }
      }
    h.kind = kHitTools;   // a tap inside the drawer but off the grid: dismiss
    h.index = -3;
    return h;
  }

  // the gear (chrome)
  if (in(big ? Rect{big::kGearX, big::kGearY, big::kGearX + big::kGearW, big::kGearY + big::kGearH}
             : Rect{small::kGearX, small::kGearY, small::kGearX + small::kGearW, small::kGearY + small::kGearH})) {
    h.kind = kHitChrome;
    return h;
  }

  // knobs (a generous radius: touch targets are the collar, not the cap)
  {
    const LayoutKnob* K = big ? big::kKnobs : small::kKnobs;
    const int n = big ? big::kNumKnobs : small::kNumKnobs;
    for (int i = 0; i < n; ++i) {
      const float r = K[i].d * 0.72f + 8.f;
      if (std::hypot(x - K[i].cx, y - K[i].cy) <= r) { h.kind = kHitKnob; h.index = i; h.knob = (int)K[i].id; return h; }
    }
  }

  // module pads (before their group headers' check below: the headers stop above kLedY)
  for (int i = 0; i < 11; ++i)
    if (in(pads[i])) { h.kind = kHitPad; h.index = i; h.button = (int)padButton(i); return h; }

  // group headers (merged bypass keys, guide section 4)
  for (int i = 0; i < 3; ++i)
    if (in(big ? big::kGroupHeads[i] : small::kGroupHeads[i])) {
      h.kind = kHitHeader;
      h.index = i;
      h.button = (int)(i == 0 ? RackButton::Stomps : i == 1 ? RackButton::Stack : RackButton::Effects);
      return h;
    }

  // group panel bodies (a miss inside a group's box lights nothing but must not fall through to the
  // chassis: swallow it so a finger that slides off a pad does not page the LCD below)
  for (int i = 0; i < 3; ++i)
    if (in(big ? big::kGroups[i] : small::kGroups[i])) { h.kind = kHitNone; h.index = -1; return h; }

  // meters (tap -> the input / output pages)
  if (in(big ? big::kInputMeter : small::kInMeter) || in(big ? big::kInputBtn : small::kInBtn)) {
    h.kind = kHitLadder; h.index = 0; h.button = (int)RackButton::Input; return h;
  }
  if (in(big ? big::kOutputMeter : small::kOutMeter) || in(big ? big::kOutputBtn : small::kOutBtn)) {
    h.kind = kHitLadder; h.index = 1; h.button = (int)RackButton::Output; return h;
  }

  // page bars (small only; the big layout's < PAGE > utility does it)
  if (!big && in(small::kPageL)) { h.kind = kHitPageBar; h.button = (int)RackButton::PageLeft; return h; }
  if (!big && in(small::kPageR)) { h.kind = kHitPageBar; h.button = (int)RackButton::PageRight; return h; }

  // soft keys (above the LCD; the LCD control takes the LCD itself)
  for (int i = 0; i < 4; ++i)
    if (in(big ? big::kSoftKeys[i] : small::kSoftKeys[i])) {
      h.kind = kHitPad; h.index = 20 + i;   // the soft keys ride the pad path (a plain press)
      h.button = asInt(softButton(i));
      return h;
    }

  // EXIT
  if (in(big ? big::kExit : small::kExit)) { h.kind = kHitPad; h.index = 30; h.button = (int)RackButton::Exit; return h; }

  // utilities (big only; the small layout folds them into the drawer / steppers)
  for (int i = 0; i < 6; ++i)
    if (big && in(big::kUtilsL[i])) {
      h.kind = kHitPad; h.index = 40 + i;
      h.button = (int)(i == 0 ? RackButton::System : i == 1 ? RackButton::Rig : i == 2 ? RackButton::Quick
              : i == 3 ? RackButton::Undo : i == 4 ? RackButton::Redo : RackButton::Store);
      return h;
    }
  for (int i = 0; i < 5; ++i)
    if (big && in(big::kUtilsR[i])) {
      h.kind = kHitPad; h.index = 50 + i;
      if (i < 4) {
        h.button = (int)(i == 0 ? RackButton::OnOff : i == 1 ? RackButton::Lock : i == 2 ? RackButton::Copy
                : RackButton::Paste);
      } else {   // the < PAGE > zone: left half pages back, right half pages forward
        const Rect& R = big::kUtilsR[4];
        h.button = (int)(x < (R.l + R.r) / 2 ? RackButton::PageLeft : RackButton::PageRight);
      }
      return h;
    }

  // mode stack (the index carries which: 0 TUNER .. 3 PROFILER / PROFILE)
  for (int i = 0; i < 4; ++i)
    if (in(big ? big::kModes[i] : small::kModes[i])) { h.kind = kHitPad; h.index = 60 + i; h.button = -1; return h; }

  // the small layout's rig steppers / STORE / TOOLS
  if (!big) {
    if (in(small::kPrev)) { h.kind = kHitPad; h.index = 70; h.button = (int)RackButton::RigLeft; return h; }
    if (in(small::kNext)) { h.kind = kHitPad; h.index = 71; h.button = (int)RackButton::RigRight; return h; }
    if (in(small::kStore)) { h.kind = kHitPad; h.index = 72; h.button = (int)RackButton::Store; return h; }
    if (in(small::kTools)) { h.kind = kHitTools; h.index = -2; return h; }
  }

  // TAP + the big layout's RIG D-pad
  if (in(big ? big::kTap : small::kTap)) { h.kind = kHitPad; h.index = 80; h.button = (int)RackButton::Tap; return h; }
  if (big && in(big::kRigPad)) {
    const Rect& R = big::kRigPad;
    const float cx = (R.l + R.r) / 2, cy = (R.t + R.b) / 2;
    h.kind = kHitPad; h.index = 81;
    if (std::fabs(y - cy) > std::fabs(x - cx)) h.button = (int)(y < cy ? RackButton::RigUp : RackButton::RigDown);
    else h.button = (int)(x < cx ? RackButton::RigLeft : RackButton::RigRight);
    return h;
  }
  return h;
}

// ---- drawing ---------------------------------------------------------------------------------------

void TouchPanelControl::Draw(IGraphics& g) {
  NVGcontext* vg = (NVGcontext*)g.GetDrawContext();
  if (!vg) return;
  if (vg != mVg) { mVg = vg; mGrainImg = -1; }
  const bool big = mLayout == Layout::Big;
  const float s = S();
  auto rx = [&](float v) { return X(v); };
  auto ry = [&](float v) { return Y(v); };
  auto L = [&](float v) { return v * s; };
  auto rect = [&](const Rect& r) { return IRECT(X(r.l), Y(r.t), X(r.r), Y(r.b)); };
  const PanelState& st = mRack->Panel();

  // ---- chassis: #262928 base + procedural fine grain (guide 3) ----
  nvgBeginPath(vg);
  nvgRoundedRect(vg, mRECT.L, mRECT.T, mRECT.W(), mRECT.H(), L(6));
  nvgFillPaint(vg, nvgLinearGradient(vg, 0, mRECT.T, 0, mRECT.B, rgba(0x2B2E2D), rgba(touch::kChassis)));
  nvgFill(vg);
  nvgBeginPath(vg);
  nvgRoundedRect(vg, mRECT.L, mRECT.T, mRECT.W(), mRECT.H(), L(6));
  nvgFillPaint(vg, nvgImagePattern(vg, rx(0), ry(0), L(128), L(128), 0, grainImage(vg, mGrainImg), 0.9f));
  nvgFill(vg);
  nvgBeginPath(vg);
  nvgRoundedRect(vg, mRECT.L + 0.5f, mRECT.T + 0.5f, mRECT.W() - 1, mRECT.H() - 1, L(6));
  nvgStrokePaint(vg, nvgLinearGradient(vg, 0, mRECT.T, 0, mRECT.B, rgba(touch::kSilk, 0.30f), rgba(0x000000, 0.55f)));
  nvgStrokeWidth(vg, 1.f); nvgStroke(vg);

  // ---- top chrome: the wordmark + the gear ----
  {
    const float chromeH = big ? 42.f : 34.f;
    boldText(g, IText((big ? 19.f : 15.f) * s, IColor(255, 200, 214, 206), "Roboto-Regular", EAlign::Near, EVAlign::Middle),
             kChromeTitle, IRECT(X(16), Y(4), X(1000), Y(chromeH)), 0.35f * s);
    const Rect gear = big ? Rect{big::kGearX, big::kGearY, big::kGearX + big::kGearW, big::kGearY + big::kGearH}
                          : Rect{small::kGearX, small::kGearY, small::kGearX + small::kGearW, small::kGearY + small::kGearH};
    const IRECT gr = rect(gear);
    const float gcx = gr.MW(), gcy = gr.MH(), gr2 = std::min(gr.W(), gr.H()) * 0.30f;
    nvgBeginPath(vg); nvgCircle(vg, gcx, gcy, gr2 * 1.9f);
    nvgFillColor(vg, rgba(touch::kGroupFill, mPressed >= 0 && mPressedKind == kHitChrome ? 1.f : 0.85f));
    nvgFill(vg);
    nvgStrokeColor(vg, rgba(touch::kSilk, 0.9f)); nvgStrokeWidth(vg, L(1.1f));
    // the gear glyph: a ring + 8 teeth + the hub
    nvgBeginPath(vg);
    nvgArc(vg, gcx, gcy, gr2, 0, 2 * kPi, NVG_CW);
    nvgStrokeColor(vg, rgba(touch::kSilk)); nvgStrokeWidth(vg, L(2.2f)); nvgStroke(vg);
    for (int i = 0; i < 8; ++i) {
      const float a = (float)(i * kPi / 4);
      const float x0 = gcx + gr2 * 0.78f * std::cos(a), y0 = gcy + gr2 * 0.78f * std::sin(a);
      const float x1 = gcx + gr2 * 1.42f * std::cos(a), y1 = gcy + gr2 * 1.42f * std::sin(a);
      nvgBeginPath(vg); nvgMoveTo(vg, x0, y0); nvgLineTo(vg, x1, y1);
      nvgStrokeColor(vg, rgba(touch::kSilk)); nvgStrokeWidth(vg, L(2.6f)); nvgLineCap(vg, NVG_ROUND); nvgStroke(vg);
    }
    nvgBeginPath(vg); nvgCircle(vg, gcx, gcy, gr2 * 0.30f);
    nvgFillColor(vg, rgba(touch::kSilk)); nvgFill(vg);
    // a lit rim when the engine is not configured yet: the settings hold the import
    if (!mTouch->EngineReady() && mTouch->FirmwareImported() == false) {
      nvgBeginPath(vg); nvgArc(vg, gcx, gcy, gr2 * 1.9f, 0, 2 * kPi, NVG_CW);
      nvgStrokeColor(vg, rgba(0xF5A524, 0.8f)); nvgStrokeWidth(vg, L(1.6f)); nvgStroke(vg);
    }
  }

  // ---- the inlaid group panels: #1E4332 fill + #244F3B bevel + silkscreen border (guide 3) ----
  for (int i = 0; i < 3; ++i) {
    const Rect& R = big ? big::kGroups[i] : small::kGroups[i];
    const IRECT rr = rect(R);
    const bool muted = st.sectionMuted[(size_t)i];
    shadow(vg, rr.L, rr.T, rr.W(), rr.H(), L(8), L(4), L(3), 0.5f);
    fillRR(vg, rr.L, rr.T, rr.W(), rr.H(), L(8), nvgLinearGradient(vg, 0, rr.T, 0, rr.B,
             rgba(muted ? 0x27332B : touch::kGroupFill), rgba(muted ? 0x1D2A22 : 0x183A2B)));
    fillRR(vg, rr.L, rr.T, rr.W(), rr.H(), L(8), nvgBoxGradient(vg, rr.L, rr.T + L(3), rr.W(), rr.H(), L(8), L(5),
             nvgRGBAf(1, 1, 1, muted ? 0.04f : 0.10f), nvgRGBAf(1, 1, 1, 0)));
    strokeRR(vg, rr.L, rr.T, rr.W(), rr.H(), L(8), rgba(touch::kGroupBevel), L(1.2f));
    strokeRR(vg, rr.L + 0.5f, rr.T + 0.5f, rr.W() - 1, rr.H() - 1, L(8), rgba(touch::kSilk, 0.55f), 1.f);

    // the merged group-bypass header (guide section 4): the group's name + a bypass LED
    const Rect& H = big ? big::kGroupHeads[i] : small::kGroupHeads[i];
    const IRECT hr = rect(H);
    const bool headPressed = mPressed >= 0 && mPressedKind == kHitHeader && mPressed == i;
    fillRR(vg, hr.L, hr.T, hr.W(), hr.H(), L(6), nvgLinearGradient(vg, 0, hr.T, 0, hr.B,
             rgba(headPressed ? 0x274F3B : touch::kGroupBevel), rgba(0x1B3F30)));
    // the name, and its state: lit green while the section is in the signal path
    boldText(g, IText((big ? 17.f : 13.f) * s, IColor(255, muted ? 120 : 220, muted ? 160 : 240, muted ? 130 : 200),
             "Roboto-Regular", EAlign::Center, EVAlign::Middle), big ? big::kGroupNames[i] : small::kGroupNames[i],
             IRECT(hr.L, hr.T, hr.R, hr.B), 0.35f * s);
    led(vg, hr.R - L(16), hr.MH(), L(4), !muted, touch::kHalo);
  }

  // ---- the module pads + their category LEDs ----
  {
    const Rect* const pads = big ? big::kPadsBig : small::kPadsSmall;
    const float ledY = big ? big::kLedY : small::kLedY;
    const int perGroup[3] = {4, 3, 4};
    int idx = 0;
    for (int grp = 0; grp < 3; ++grp) {
      for (int p = 0; p < perGroup[grp]; ++p, ++idx) {
        const IRECT pr = rect(pads[idx]);
        const Module m = kPads[(size_t)idx].m;
        // the pad's LED: the module state's colour where there is one (stomp slots), the chain
        // state for AMP (the home page's chain strip), else the LED-off tone
        bool ledOn = false;
        uint32_t ledRgb = touch::kLedDead;
        const LedState& ls = st.moduleLed[(size_t)m];
        if (ls.on) { ledOn = true; ledRgb = ls.rgb; }
        else if (!ls.on && ls.rgb > 1) ledRgb = ls.rgb;
        if (m == Module::Amp) { ledOn = !st.sectionMuted[1] && st.rigLoaded; ledRgb = touch::kHalo; }
        float lit = 0.f;
        const float pulse = mPadGestures[(size_t)idx].pulse(std::chrono::steady_clock::now());
        if (ledOn) lit = 0.55f + 0.45f * pulse;
        else if (pulse > 0) { lit = pulse * 0.5f; ledRgb = touch::kHalo; }
        // the focused module (its page is open on the LCD) glows steady (guide 3, "focused module pad")
        if (mTouch->OpenModuleId() == (int)m) lit = std::max(lit, 0.85f);
        DrawTouchPad(g, pr, kPads[(size_t)idx].label, lit, mPadGestures[(size_t)idx].pressed(), L(6),
                     (big ? 17.f : 12.5f) * s);
        // the category LED above the pad
        led(vg, pr.MW(), Y(ledY), L(4.2f), ledOn || pulse > 0, ledRgb);
      }
    }
  }

  // ---- mode stack ----
  for (int i = 0; i < 4; ++i) {
    const IRECT mr = rect(big ? big::kModes[i] : small::kModes[i]);
    const int mode = mRack->Mode();   // 0 off, 1 tuner, 2 browser, 3 perform, 4 profiler
    const bool active = mode == i + 1;
    DrawTouchPad(g, mr, big ? big::kModeNames[i] : small::kModeNames[i], active ? 1.f : 0.f,
                 mPressed == 60 + i && mPressedKind == kHitPad, L(7), (big ? 16.f : 12.5f) * s);
  }

  // ---- input / output ladders + their buttons ----
  {
    const IRECT inb = rect(big ? big::kInputBtn : small::kInBtn);
    const IRECT outb = rect(big ? big::kOutputBtn : small::kOutBtn);
    const IRECT inm = rect(big ? big::kInputMeter : small::kInMeter);
    const IRECT outm = rect(big ? big::kOutputMeter : small::kOutMeter);
    DrawTouchPad(g, inb, big ? "INPUT" : "IN", mPressed == 0 && mPressedKind == kHitLadder ? 0.4f : 0.f,
                 mPressed == 0 && mPressedKind == kHitLadder, L(5), (big ? 13.f : 11.f) * s);
    DrawTouchPad(g, outb, big ? "OUTPUT" : "OUT", mPressed == 1 && mPressedKind == kHitLadder ? 0.4f : 0.f,
                 mPressed == 1 && mPressedKind == kHitLadder, L(5), (big ? 13.f : 11.f) * s);
    float pk; bool clip;
    mTouch->InLevelDb(pk, clip);
    drawMeterLadder(vg, inm.L, inm.T, inm.W(), inm.H(), pk, clip, true);
    mTouch->OutLevelDb(pk, clip);
    drawMeterLadder(vg, outm.L, outm.T, outm.W(), outm.H(), pk, clip, true);
    // clip labels (band sits inside the 10 px gap between the button and its ladder, clear of both)
    boldText(g, IText(8.5f * s, IColor(255, 200, 214, 206), "Roboto-Regular", EAlign::Center, EVAlign::Top),
             "IN", IRECT(inm.L - 2, inm.T - 9 * s, inm.R + 2, inm.T), 0.3f * s);
    boldText(g, IText(8.5f * s, IColor(255, 200, 214, 206), "Roboto-Regular", EAlign::Center, EVAlign::Top),
             "OUT", IRECT(outm.L - 2, outm.T - 9 * s, outm.R + 2, outm.T), 0.3f * s);
  }

  // ---- the knobs ----
  {
    const LayoutKnob* K = big ? big::kKnobs : small::kKnobs;
    const int n = big ? big::kNumKnobs : small::kNumKnobs;
    for (int i = 0; i < n; ++i) {
      const float cx = X(K[i].cx), cy = Y(K[i].cy), r = K[i].d / 2 * s;
      const bool soft = asInt(K[i].id) >= asInt(RackKnob::Soft1) && asInt(K[i].id) <= asInt(RackKnob::Soft4);
      const double v = mRack->KnobValue(K[i].id);
      // the label: the layout's silkscreen, or the page's soft-knob name (the LCD's own column)
      std::string label = K[i].label;
      if (soft) {
        const LcdState& Lc = st.lcd;
        label = Lc.knobLabel[(size_t)(asInt(K[i].id) - asInt(RackKnob::Soft1))];
        if (label.empty()) label = "-";
      }
      // radial brushed silver cap (guide 3: #B4BAB8 -> #7C8280), dark indicator line
      shadow(vg, cx - r, cy - r, 2 * r, 2 * r, r, L(4), L(2), 0.6f);
      nvgBeginPath(vg); nvgCircle(vg, cx, cy, r);
      nvgFillPaint(vg, nvgRadialGradient(vg, cx - r * 0.35f, cy - r * 0.4f, r * 0.1f, r * 1.2f,
                   rgba(touch::kKnobHi), rgba(touch::kKnobLo)));
      nvgFill(vg);
      nvgBeginPath(vg); nvgCircle(vg, cx, cy, r * 0.97f);
      nvgStrokeColor(vg, nvgRGBAf(0, 0, 0, 0.5f)); nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
      // the position mark (a knob that has no value yet sits at noon)
      const double vv = std::max(0.0, std::min(1.0, v));
      const float a = (float)(-135.0 + 270.0 * vv) * kPi / 180.f;
      nvgBeginPath(vg);
      nvgMoveTo(vg, cx + r * 0.30f * std::sin(a), cy - r * 0.30f * std::cos(a));
      nvgLineTo(vg, cx + r * 0.86f * std::sin(a), cy - r * 0.86f * std::cos(a));
      nvgStrokeColor(vg, nvgRGBAf(0.09f, 0.09f, 0.10f, 0.95f)); nvgStrokeWidth(vg, std::max(1.4f, 0.075f * r));
      nvgLineCap(vg, NVG_ROUND); nvgStroke(vg);
      // the 11-13 collar LEDs (guide 3): 13 segments, #27E89E lit, #18221E unlit
      const int segs = 13;
      const int litCount = (int)std::lround(vv * (segs - 1));
      for (int k = 0; k < segs; ++k) {
        const float sa = (float)(-135.0 + 270.0 * k / (segs - 1)) * kPi / 180.f;
        led(vg, cx + (r + L(7)) * std::sin(sa), cy - (r + L(7)) * std::cos(sa), L(2.6f),
            k <= litCount && vv > 0.001, touch::kHalo);
      }
      // the fine-tune hint arc (guide 5.4): the 0.25x gear engaged
      if (mDragKnob == i && mKnobGesture.fine()) {
        nvgBeginPath(vg);
        nvgArc(vg, cx, cy, r * 1.35f, -kPi / 2, -kPi / 2 + kPi * 0.5f, NVG_CW);
        nvgStrokeColor(vg, rgba(0xF5A524, 0.85f)); nvgStrokeWidth(vg, L(1.8f)); nvgStroke(vg);
      }
      // the silkscreen label under the knob
      if (!label.empty() && !soft) {
        boldText(g, IText((big ? 11.f : 9.f) * s, IColor(255, 200, 214, 206), "Roboto-Regular", EAlign::Center, EVAlign::Top),
                 label.c_str(), IRECT(cx - 70 * s, cy + r + L(9), cx + 70 * s, cy + r + L(30)), 0.3f * s);
      } else if (!label.empty()) {   // soft knobs: the name under the collar
        boldText(g, IText((big ? 11.f : 9.5f) * s, IColor(255, 200, 214, 206), "Roboto-Regular", EAlign::Center, EVAlign::Top),
                 label.c_str(), IRECT(cx - 52 * s, cy + r + L(9), cx + 52 * s, cy + r + L(30)), 0.3f * s);
      }
    }
  }

  // ---- the soft keys above the LCD + EXIT ----
  for (int i = 0; i < 4; ++i) {
    const IRECT skr = rect(big ? big::kSoftKeys[i] : small::kSoftKeys[i]);
    const bool on = st.lcd.softButtonOn[(size_t)i];
    DrawTouchPad(g, skr, nullptr, on ? 0.7f : 0.f, mPressed == 20 + i && mPressedKind == kHitPad, L(5), 0.f);
    // the tab label comes from the framebuffer -- but a bold name rides the key itself for touch
    const std::string& lbl = st.lcd.softButton[(size_t)i];
    if (!lbl.empty())
      boldText(g, IText((big ? 11.f : 9.5f) * s, IColor(255, 24, 28, 27), "Roboto-Regular", EAlign::Center, EVAlign::Middle),
               lbl.c_str(), skr, 0.3f * s);
  }
  DrawTouchPad(g, rect(big ? big::kExit : small::kExit), "EXIT",
               mPressed == 30 && mPressedKind == kHitPad ? 0.5f : 0.f,
               mPressed == 30 && mPressedKind == kHitPad, L(5), (big ? 13.f : 11.f) * s);

  // ---- utilities (big layout only; the small layout folds them into TOOLS / steppers) ----
  if (big) {
    for (int i = 0; i < 6; ++i) {
      const IRECT ur = rect(big::kUtilsL[i]);
      DrawTouchPad(g, ur, big::kUtilsLName[i], mPressed == 40 + i && mPressedKind == kHitPad ? 0.5f : 0.f,
                   mPressed == 40 + i && mPressedKind == kHitPad, L(5), 11.5f * s);
    }
    for (int i = 0; i < 5; ++i) {
      const IRECT ur = rect(big::kUtilsR[i]);
      DrawTouchPad(g, ur, big::kUtilsRName[i], mPressed == 50 + i && mPressedKind == kHitPad ? 0.5f : 0.f,
                   mPressed == 50 + i && mPressedKind == kHitPad, L(5), 11.5f * s);
    }
    // the DELAY / REVERB green boxes (the knobs inside were drawn above)
    for (const Rect* R : {&big::kDelayBox, &big::kReverbBox}) {
      const IRECT br = rect(*R);
      strokeRR(vg, br.L, br.T, br.W(), br.H(), L(8), rgba(touch::kGroupFill), L(1.4f));
      strokeRR(vg, br.L + 0.5f, br.T + 0.5f, br.W() - 1, br.H() - 1, L(8), rgba(touch::kSilk, 0.5f), 1.f);
    }
    boldText(g, IText(12.f * s, IColor(255, 200, 214, 206), "Roboto-Regular", EAlign::Center, EVAlign::Top),
             "DELAY", IRECT(X(1365), Y(350), X(1575), Y(372)), 0.3f * s);
    boldText(g, IText(12.f * s, IColor(255, 200, 214, 206), "Roboto-Regular", EAlign::Center, EVAlign::Top),
             "REVERB", IRECT(X(1365), Y(520), X(1575), Y(542)), 0.3f * s);
    // the RIG D-pad
    const IRECT rp = rect(big::kRigPad);
    fillRR(vg, rp.L, rp.T, rp.W(), rp.H(), L(10), rgba(0x1B3F30));
    strokeRR(vg, rp.L, rp.T, rp.W(), rp.H(), L(10), rgba(touch::kSilk, 0.6f), L(1.2f));
    boldText(g, IText(12.f * s, IColor(255, 200, 214, 206), "Roboto-Regular", EAlign::Center, EVAlign::Middle),
             "RIG", IRECT(rp.L, rp.T + rp.H() * 0.42f, rp.R, rp.B), 0.3f * s);
    for (int k = 0; k < 4; ++k) {   // the four arrows
      const float ax = k == 2 ? rp.MW() - rp.W() * 0.32f : k == 3 ? rp.MW() + rp.W() * 0.32f : rp.MW();
      const float ay = k == 0 ? rp.MH() - rp.H() * 0.32f : k == 1 ? rp.MH() + rp.H() * 0.32f : rp.MH();
      const float aw = L(9), ah = L(5.5f);
      nvgBeginPath(vg);
      if (k == 0) { nvgMoveTo(vg, ax, ay - ah); nvgLineTo(vg, ax - aw, ay + ah); nvgLineTo(vg, ax + aw, ay + ah); }
      else if (k == 1) { nvgMoveTo(vg, ax, ay + ah); nvgLineTo(vg, ax - aw, ay - ah); nvgLineTo(vg, ax + aw, ay - ah); }
      else if (k == 2) { nvgMoveTo(vg, ax - aw, ay); nvgLineTo(vg, ax + aw, ay - ah); nvgLineTo(vg, ax + aw, ay + ah); }
      else { nvgMoveTo(vg, ax + aw, ay); nvgLineTo(vg, ax - aw, ay - ah); nvgLineTo(vg, ax - aw, ay + ah); }
      nvgClosePath(vg);
      nvgFillColor(vg, rgba(touch::kSilk, 0.85f)); nvgFill(vg);
    }
  }

  // ---- the small layout's page bars / steppers / STORE / TAP / TOOLS ----
  if (!big) {
    for (int side = 0; side < 2; ++side) {
      const IRECT pb = rect(side == 0 ? small::kPageL : small::kPageR);
      fillRR(vg, pb.L, pb.T, pb.W(), pb.H(), L(5), rgba(0x1B3F30, 0.9f));
      strokeRR(vg, pb.L, pb.T, pb.W(), pb.H(), L(5), rgba(touch::kSilk, 0.5f), 1.f);
      boldText(g, IText(20.f * s, IColor(255, 200, 214, 206), "Roboto-Regular", EAlign::Center, EVAlign::Middle),
               side == 0 ? "<" : ">", IRECT(pb.L, pb.T, pb.R, pb.B), 0.3f * s);
    }
    DrawTouchPad(g, rect(small::kPrev), "< PREV", mPressed == 70 && mPressedKind == kHitPad ? 0.5f : 0.f,
                 mPressed == 70 && mPressedKind == kHitPad, L(5), 11.f * s);
    DrawTouchPad(g, rect(small::kNext), "NEXT >", mPressed == 71 && mPressedKind == kHitPad ? 0.5f : 0.f,
                 mPressed == 71 && mPressedKind == kHitPad, L(5), 11.f * s);
    DrawTouchPad(g, rect(small::kStore), "STORE", mPressed == 72 && mPressedKind == kHitPad ? 0.5f : 0.f,
                 mPressed == 72 && mPressedKind == kHitPad, L(5), 11.f * s);
    // the TAP pad: round, glowing while the button light says the tempo page is live
    {
      const IRECT tr = rect(small::kTap);
      const float lit = mRack->ButtonLight(RackButton::Tap);
      const float r = tr.W() / 2;
      if (lit > 0) {
        nvgBeginPath(vg); nvgCircle(vg, tr.MW(), tr.MH(), r * 1.25f);
        nvgFillPaint(vg, nvgRadialGradient(vg, tr.MW(), tr.MH(), r * 0.5f, r * 1.25f, rgba(touch::kHalo, 0.45f * lit), rgba(touch::kHalo, 0)));
        nvgFill(vg);
      }
      nvgBeginPath(vg); nvgCircle(vg, tr.MW(), tr.MH(), r);
      nvgFillPaint(vg, nvgLinearGradient(vg, 0, tr.T, 0, tr.B, rgba(touch::kPadIdle), nvgLerpRGBA(rgba(touch::kPadIdle), nvgRGBf(0, 0, 0), 0.12f)));
      nvgFill(vg);
      strokeRR(vg, tr.L, tr.T, tr.W(), tr.H(), r, nvgRGBAf(0, 0, 0, 0.55f), 1.f);
      boldText(g, IText(12.f * s, IColor(255, 24, 28, 27), "Roboto-Regular", EAlign::Center, EVAlign::Middle),
               "TAP", IRECT(tr.L, tr.T, tr.R, tr.B), 0.3f * s);
    }
    // the LCD window's under-frame. The LCD control draws its own bezel over it while attached, but
    // while the TOOLS drawer is open the plugin hides the LCD (KernAmp::OnIdle syncs it, so the
    // drawer's taps cannot land on the LCD it covers) and this recess shows underneath: the window
    // then reads as the dark screen the drawer slid over, not a hole in the chassis.
    {
      const IRECT lr = LcdRect();
      shadow(vg, lr.L, lr.T, lr.W(), lr.H(), L(6), L(5), L(3), 0.65f);
      fillRR(vg, lr.L - L(3), lr.T - L(3), lr.W() + L(6), lr.H() + L(6), L(7), rgba(touch::kLcdBezel));
      strokeRR(vg, lr.L - L(3), lr.T - L(3), lr.W() + L(6), lr.H() + L(6), L(7), rgba(touch::kSilk, 0.35f), 1.f);
      fillRR(vg, lr.L, lr.T, lr.W(), lr.H(), L(4), rgba(0x141716));
    }
    // the TOOLS key (guide 6.2): the green button bottom-right
    {
      const IRECT tr = rect(small::kTools);
      fillRR(vg, tr.L, tr.T, tr.W(), tr.H(), L(6), nvgLinearGradient(vg, 0, tr.T, 0, tr.B,
               rgba(mToolsOpen ? 0x27E89E : touch::kGroupBevel), rgba(0x183A2B)));
      strokeRR(vg, tr.L, tr.T, tr.W(), tr.H(), L(6), rgba(touch::kSilk, 0.7f), L(1.1f));
      boldText(g, IText(14.f * s, IColor(255, 200, 214, 206), "Roboto-Regular", EAlign::Center, EVAlign::Middle),
               "TOOLS", IRECT(tr.L, tr.T, tr.R, tr.B), 0.3f * s);
    }
    // the drawer, over the right half (guide 6.2): slides over the panel, top chain unobstructed
    if (mToolsOpen) {
      const IRECT dr = rect(small::kDrawer);
      shadow(vg, dr.L, dr.T, dr.W(), dr.H(), L(8), L(8), L(4), 0.7f);
      fillRR(vg, dr.L, dr.T, dr.W(), dr.H(), L(8), nvgLinearGradient(vg, 0, dr.T, 0, dr.B, rgba(0x232625), rgba(0x1D201F)));
      strokeRR(vg, dr.L, dr.T, dr.W(), dr.H(), L(8), rgba(touch::kSilk, 0.6f), L(1.2f));
      const float kw = 104.f * s, kh = 58.f * s, gap = 10.f * s;
      const float gx = dr.L + 8 * s, gy = dr.T + 8 * s;
      for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 4; ++c) {
          const IRECT cell(gx + c * (kw + gap), gy + r * (kh + gap), gx + c * (kw + gap) + kw, gy + r * (kh + gap) + kh);
          const int bi = r * 4 + c;
          DrawTouchPad(g, cell, small::kDrawerRows[r][c], 0.f, mToolsPressed == bi, L(6), 11.5f * s);
        }
    }
  }

  // ---- telemetry strip (the status line's live text, small and quiet): the top chrome's right,
  // aligned to the gear -- the bottom band belongs to the knob labels (guide 6.3/6.4 give the
  // bottom row's y to the tone / soft knobs and their silkscreen) ----
  {
    const std::string line = mTouch->StatusLine();
    if (!line.empty()) {
      const float gearL = big ? big::kGearX : small::kGearX;
      const float chromeH = big ? 42.f : 34.f;
      nvgSave(vg);
      nvgScissor(vg, X(360), Y(2), X(gearL - 12) - X(360), L(chromeH));
      g.DrawText(IText((big ? 11.5f : 10.f) * s, IColor(255, 190, 205, 199), "Roboto-Regular", EAlign::Far, EVAlign::Middle),
                 line.c_str(), IRECT(X(360), Y(2), X(gearL - 14), Y(chromeH - 2)));
      nvgRestore(vg);
    }
  }
}

bool TouchPanelControl::IsDirty() {
  // the LED / knob states ride the model's redraws (RedrawPanel), the meters poll at the UI rate
  if (IControl::IsDirty()) return true;
  float pk; bool clip;
  mTouch->InLevelDb(pk, clip);
  if (pk != mInPeakDb || clip != mInClip) { mInPeakDb = pk; mInClip = clip; return true; }
  mTouch->OutLevelDb(pk, clip);
  if (pk != mOutPeakDb || clip != mOutClip) { mOutPeakDb = pk; mOutClip = clip; return true; }
  const auto now = std::chrono::steady_clock::now();
  for (int i = 0; i < 11; ++i)
    if (mPadGestures[(size_t)i].pulse(now) > 0.f) return true;   // a post-toggle LED pulse
  return false;
}

// ---- events -----------------------------------------------------------------------------------------

void TouchPanelControl::OnMouseDown(float x, float y, const IMouseMod& mod) {
  const float dx = DX(x), dy = DY(y);
  const Hit h = hitTest(dx, dy);
  mPressedKind = h.kind;
  mPressed = h.index;
  switch (h.kind) {
    case kHitChrome:
      mTouch->OpenSettings();   // the gear: the touch settings overlay (guide 6.1)
      SetDirty(false);
      return;
    case kHitKnob:
      mDragKnob = h.index;
      mKnobGesture.Down(dx, dy);
      SetDirty(false);
      return;
    case kHitPad:
      if (h.index < 11) {   // a module pad: the deferred-focus state machine (guide 5.2)
        mPadGestures[(size_t)h.index].Down(dx, dy);
        SetDirty(false);
        return;
      }
      if (h.index >= 60 && h.index < 64) {   // the mode stack: 0 TUNER .. 3 PROFILER / PROFILE
        mRack->SetMode(h.index - 60 + 1);
        SetDirty(false);
        return;
      }
      if (h.button >= 0) mRack->ButtonPressed((RackButton)h.button);
      SetDirty(false);
      return;
    case kHitHeader:   // a group header tap toggles the section bypass (guide section 4)
      mRack->ButtonPressed((RackButton)h.button);
      SetDirty(false);
      return;
    case kHitLadder:
      mRack->ButtonPressed((RackButton)h.button);   // INPUT / OUTPUT open their pages
      SetDirty(false);
      return;
    case kHitPageBar:
      mRack->ButtonPressed((RackButton)h.button);
      SetDirty(false);
      return;
    case kHitTools:
      if (h.index == -2) { mToolsOpen = !mToolsOpen; mToolsPressed = -1; }   // the TOOLS key itself
      else if (h.index >= 0) {
        const int r = h.index / 4, c = h.index % 4;
        mToolsPressed = h.index;
        mRack->ButtonPressed(small::kDrawerBtn[r][c]);
        // guide 6.2: a key that opens an LCD menu closes the drawer, so the menu is in view at once
        const RackButton b = small::kDrawerBtn[r][c];
        if (b == RackButton::System || b == RackButton::Rig || b == RackButton::Quick || b == RackButton::Exit)
          mToolsOpen = false;
      } else {   // -1 outside / -3 off the grid: the drawer auto-dismisses (guide 6.2)
        mToolsOpen = false;
        mToolsPressed = -1;
      }
      SetDirty(false);
      return;
    default:
      return;
  }
}

void TouchPanelControl::OnMouseDrag(float x, float y, float dX, float dY, const IMouseMod& mod) {
  const float dx = DX(x), dy = DY(y);
  if (mDragKnob >= 0) {
    float delta01 = 0.f;
    if (mKnobGesture.Drag(dx, dy, delta01)) {
      if (delta01 != 0.f) {
        const LayoutKnob* K = mLayout == Layout::Big ? big::kKnobs : small::kKnobs;
        const RackKnob k = K[mDragKnob].id;
        mTouch->QueueKnobTurn(k, (double)delta01);   // guide 5.1: visuals now, NRPN at 40 Hz
        SetDirty(false);
      }
    }
    return;
  }
  if (mPressedKind == kHitPad && mPressed >= 0 && mPressed < 11) {
    const int act = mPadGestures[(size_t)mPressed].Drag(dx, dy);
    if (act == 2) {   // a vertical flick: toggle the module's bypass, LCD focus untouched
      mTouch->ToggleModuleBypass(kPads[(size_t)mPressed].m, kPads[(size_t)mPressed].label);
    }
    SetDirty(false);
  }
}

void TouchPanelControl::OnMouseUp(float x, float y, const IMouseMod& mod) {
  const float dx = DX(x), dy = DY(y);
  if (mDragKnob >= 0) {
    mKnobGesture.Up(dx, dy);
    mDragKnob = -1;
    mTouch->FlushQueuedKnobTurns();   // guide 5.1: the final value reaches the DSP now
    SetDirty(false);
    return;
  }
  if (mPressedKind == kHitPad && mPressed >= 0 && mPressed < 11) {
    const int act = mPadGestures[(size_t)mPressed].Up(dx, dy);
    if (act == 1) mRack->ButtonPressed(padButton(mPressed));   // a still tap focuses the module
    SetDirty(false);
  }
  mPressedKind = kHitNone;
  mPressed = -1;
  SetDirty(false);
}

void TouchPanelControl::OnMouseDblClick(float x, float y, const IMouseMod& mod) {
  const float dx = DX(x), dy = DY(y);
  const Hit h = hitTest(dx, dy);
  if (h.kind == kHitKnob) {
    // guide 5.4: a double-tap resets to the rig's value; bipolar soft knobs go to centre
    const LayoutKnob* K = mLayout == Layout::Big ? big::kKnobs : small::kKnobs;
    const RackKnob k = K[h.index].id;
    // guide 5.4: a double-tap resets the knob -- bipolar parameters (Bass / Middle / Treble /
    // Presence / Pick / Panorama) to their centre, the others to the rig's value. The centre of a
    // bipolar parameter is the value its Rig default declares (the firmware's `center`), which is
    // what RackHost::KnobReset lands on for these; a non-bipolar knob goes to the rig's value.
    mRack->KnobReset(k);
    SetDirty(false);
    return;
  }
  if (h.kind == kHitPad && h.index < 11) {   // guide 5.2: a double-tap toggles bypass
    const int act = mPadGestures[(size_t)h.index].DblClick(dx, dy);
    if (act == 2) mTouch->ToggleModuleBypass(kPads[(size_t)h.index].m, kPads[(size_t)h.index].label);
    SetDirty(false);
    return;
  }
  // elsewhere: fall through to a plain press (the pad's own gesture object handles it on up)
  OnMouseDown(x, y, mod);
}

void TouchPanelControl::OnMouseWheel(float x, float y, const IMouseMod& mod, float d) {
  const float dx = DX(x), dy = DY(y);
  const Hit h = hitTest(dx, dy);
  if (h.kind != kHitKnob) return;
  const LayoutKnob* K = mLayout == Layout::Big ? big::kKnobs : small::kKnobs;
  mTouch->QueueKnobTurn(K[h.index].id, d * (mod.S ? 0.002 : 0.02));   // as the classic panel's wheel
  SetDirty(false);
}

}  // namespace kernamp
