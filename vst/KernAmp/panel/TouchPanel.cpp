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

// One hue for every green on the panel, the classic panel's print green (RackPanel.cpp's green():
// measured off front-panel photos, hue 156). The touch layouts keep the classic material language:
// the same greens carry the inlays, headers and the RIG cross.
constexpr float kGreenHue = 156.f;
uint32_t green(float sat, float light) {   // HSL, hue kGreenHue
  const float c = (1.f - std::fabs(2.f * light - 1.f)) * sat, hp = kGreenHue / 60.f;
  const float x = c * (1.f - std::fabs(std::fmod(hp, 2.f) - 1.f)), m = light - c / 2;
  float r = 0, g = 0, b = 0;
  if (hp < 1) { r = c; g = x; } else if (hp < 2) { r = x; g = c; } else if (hp < 3) { g = c; b = x; }
  else if (hp < 4) { g = x; b = c; } else if (hp < 5) { r = x; b = c; } else { r = c; b = x; }
  auto u8 = [](float v) { return (uint32_t)std::lround(std::max(0.f, std::min(1.f, v)) * 255.f); };
  return u8(r + m) << 16 | u8(g + m) << 8 | u8(b + m);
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

// The touch knob's cap: the classic panel's fluted cap (RackPanel::DrawKnob) -- ten shallow flutes
// around a brushed silver face, a bright bevel rim, the shallow dish, and the value mark groove in
// the cap. The flutes rotate with the value like the classic's; the touch collar of domed LEDs
// rides just outside the cap (the guide's 13-segment ring, drawn by the caller).
// (v4 section 2.2) The knob, redrawn to the guide's exact concentric geometry. One center (cx, cy)
// for everything: the dark skirt, the LED collar track, the brushed cap and the pointer. Radii as
// strict ratios of the outer control radius R -- R_led = 0.86R leaves the 0.13R dark moat between
// the 0.66R silver cap and the LED dots, and the cap shadow is drawn into that moat so the
// perceived center of the ring never shifts. `ring = false` (TYPE / BROWSE) drops the collar and
// renders the classic's plain dark-bezel stepping encoder with its printed tick scale instead.
void led(NVGcontext* vg, float cx, float cy, float r, bool on, uint32_t rgb, float k);   // below (default k = 1)
void knobCap(NVGcontext* vg, float cx, float cy, float R, float s, double v01, bool valued, bool ring = true) {
  // (v6 2.1) the flutes spin with the value in the same unified frame as the LED dots:
  // 0 at 7:30 (135deg) through 12:00 (270deg) to 4:30 (405deg), wrapping free
  const float posDeg = knobThetaDeg(std::max(0.0, std::min(1.0, v01))) - 360.f;
  const float spin = posDeg * kPi / 180.f;   // the flutes turn with the value, as the classic's
  auto flutes = [&](float rad, float rot) {
    nvgBeginPath(vg);
    const int N = 120;
    for (int i = 0; i <= N; ++i) {
      const float t = 2 * kPi * i / N, rr = rad * (1.f - 0.045f * std::pow(0.5f * (1.f - std::cos(10 * (t - rot))), 3.f));
      if (i == 0) nvgMoveTo(vg, cx + rr * std::sin(t), cy - rr * std::cos(t)); else nvgLineTo(vg, cx + rr * std::sin(t), cy - rr * std::cos(t));
    }
    nvgClosePath(vg);
  };
  const float rCap = R * 0.66f;   // the brushed silver top
  // 1. the outer dark skirt / LED housing edge (R_outer = 1.00 * R), concentric, NO shadow:
  //    (v4 2.2 point 1) the outer ring casts nothing, so its circle reads perfectly centered
  nvgBeginPath(vg); nvgCircle(vg, cx, cy, R);
  nvgFillPaint(vg, nvgRadialGradient(vg, cx, cy, R * 0.80f, R, nvgRGBAf(0.020f, 0.020f, 0.020f, 1.f), nvgRGBAf(0.055f, 0.055f, 0.06f, 1.f)));
  nvgFill(vg);
  nvgBeginPath(vg); nvgCircle(vg, cx, cy, R - 0.5f);
  nvgStrokeColor(vg, nvgRGBAf(0, 0, 0, 0.8f)); nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
  if (ring) {
    // 2. the LED collar track: the guide's clean dark circular moat (#141615) the dots sit in,
    //    an annulus from the cap bevel out past the LED centerline (0.73R .. 0.97R)
    nvgBeginPath(vg);
    nvgCircle(vg, cx, cy, R * 0.97f);
    nvgCircle(vg, cx, cy, R * 0.73f);
    nvgPathWinding(vg, NVG_HOLE);
    nvgFillColor(vg, nvgRGBAf(0x14 / 255.f, 0x16 / 255.f, 0x15 / 255.f, 1.f));
    nvgFill(vg);
  }
  // 3. the cap's own shadow, small and drawn only under the cap (v4 2.2 point 1): it lives in the
  //    moat and the skirt, never offset past the outer ring's edge
  shadow(vg, cx - rCap, cy - rCap * 0.92f, 2.f * rCap, 1.92f * rCap, rCap * 0.55f, 3.5f * s, 2.f * s, 0.55f);
  // 4. the brushed aluminum cap with its ten flutes, the dish and the bright bevel
  flutes(rCap + 0.6f * s, spin);
  nvgFillColor(vg, nvgRGBAf(0, 0, 0, 0.8f)); nvgFill(vg);
  flutes(rCap, spin);
  nvgFillPaint(vg, nvgLinearGradient(vg, cx - rCap * 0.7f, cy - rCap * 0.8f, cx + rCap * 0.6f, cy + rCap * 0.9f, nvgRGBf(0.80f, 0.81f, 0.82f), nvgRGBf(0.46f, 0.47f, 0.49f)));
  nvgFill(vg);
  flutes(rCap, spin);
  nvgFillPaint(vg, nvgRadialGradient(vg, cx, cy, rCap * 0.3f, rCap * 0.95f, nvgRGBAf(0, 0, 0, 0.14f), nvgRGBAf(1, 1, 1, 0.08f)));
  nvgFill(vg);
  flutes(rCap - 0.7f * s, spin);
  nvgStrokePaint(vg, nvgLinearGradient(vg, cx, cy - rCap, cx, cy + rCap, nvgRGBAf(1, 1, 1, 0.95f), nvgRGBAf(1, 1, 1, 0.75f)));
  nvgStrokeWidth(vg, 1.6f * s); nvgStroke(vg);
  if (valued) {   // the position mark: a dark groove from near the centre to the cap's rim, at
    // the unified sweep angle theta = 135deg + normVal * 270deg (v6 2.1) -- the exact angle the
    // LED dots sit at, so the arc always terminates precisely at the needle
    const float a = knobThetaDeg(std::max(0.0, std::min(1.0, v01))) * kPi / 180.f;
    nvgBeginPath(vg);
    nvgMoveTo(vg, cx + rCap * 0.30f * std::cos(a), cy + rCap * 0.30f * std::sin(a));
    nvgLineTo(vg, cx + rCap * 0.86f * std::cos(a), cy + rCap * 0.86f * std::sin(a));
    nvgStrokeColor(vg, nvgRGBAf(0.08f, 0.08f, 0.09f, 0.9f)); nvgStrokeWidth(vg, std::max(1.5f, 0.09f * rCap)); nvgLineCap(vg, NVG_ROUND); nvgStroke(vg);
  }
}

// (v6 2.1) The LED collar's sweep, unified with the pointer needle's exact frame: 13 dots at
// theta_i = 135° + i * 22.5° (screen coords, +Y down) -- index 0 at 7:30 o'clock, index 6 at
// 12:00 top-dead-center, index 12 at 4:30. Unipolar knobs light 0..round(normVal*12) so the
// arc starts at 7:30 and terminates precisely at the needle; bipolar knobs light from the 12:00
// center index outward (0.0 lights only the single top dot), the classic's center-detent read.
// The dot positions and the illumination span both come from the shared helpers in TouchPanel.h,
// so the ring can never drift from the pointer again.
void collarRing(NVGcontext* vg, float cx, float cy, float R, double normVal, bool bipolar) {
  const float rLed = R * 0.86f;                    // the LED centerline
  const float rDot = std::max(2.2f, 0.062f * R);   // the dot radius
  const double vv = std::max(0.0, std::min(1.0, normVal));
  for (int i = 0; i < 13; ++i) {
    const float th = knobThetaDeg(i / 12.0) * kPi / 180.f;
    const float dx = cx + rLed * std::cos(th), dy = cy + rLed * std::sin(th);
    const bool on = knobLedLit(i, vv, bipolar);
    // unlit: the dark-emerald lens bead #182A22 with its 1px #0D1210 rim; lit: the emerald core
    // with the 6px soft bloom (guide 2.1 point 2), both strictly inside R_outer
    if (!on) {
      nvgBeginPath(vg); nvgCircle(vg, dx, dy, rDot);
      nvgFillPaint(vg, nvgRadialGradient(vg, dx - rDot * 0.2f, dy - rDot * 0.25f, 0, rDot * 1.05f,
               nvgRGBAf(0x18 / 255.f, 0x2A / 255.f, 0x22 / 255.f, 1.f), nvgRGBAf(0x0D / 255.f, 0x12 / 255.f, 0x10 / 255.f, 1.f)));
      nvgFill(vg);
      nvgBeginPath(vg); nvgCircle(vg, dx, dy, rDot - 0.4f);
      nvgStrokeColor(vg, nvgRGBAf(0x0D / 255.f, 0x12 / 255.f, 0x10 / 255.f, 0.9f)); nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
      nvgBeginPath(vg); nvgEllipse(vg, dx - rDot * 0.25f, dy - rDot * 0.3f, rDot * 0.28f, rDot * 0.17f);
      nvgFillColor(vg, nvgRGBAf(1, 1, 1, 0.20f)); nvgFill(vg);
    } else {
      led(vg, dx, dy, rDot, true, touch::kHalo, 1.f);
    }
  }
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

// The knob collar's LED: the guide's collar ring (guide 3: #27E89E lit, #18221E unlit). Unlit the
// dome is a dark green-black well with a faint edge, so the ring reads as an LED collar rather
// than a row of grey rivets; lit it is the panel's own domed LED with its bloom.
void collarLed(NVGcontext* vg, float cx, float cy, float r, bool on, uint32_t rgb) {
  if (!on) {
    // unlit, the guide's #18221E: a dark green LED dome, milky enough to be visible in the bezel
    nvgBeginPath(vg); nvgCircle(vg, cx, cy, r);
    nvgFillPaint(vg, nvgRadialGradient(vg, cx - r * 0.2f, cy - r * 0.25f, 0, r * 1.05f,
             nvgRGBAf(0.24f, 0.29f, 0.26f, 1.f), nvgRGBAf(0.09f, 0.13f, 0.11f, 1.f)));
    nvgFill(vg);
    nvgBeginPath(vg); nvgCircle(vg, cx, cy, r);
    nvgStrokeColor(vg, nvgRGBAf(0, 0, 0, 0.65f)); nvgStrokeWidth(vg, r * 0.2f); nvgStroke(vg);
    nvgBeginPath(vg); nvgEllipse(vg, cx - r * 0.25f, cy - r * 0.3f, r * 0.28f, r * 0.17f);
    nvgFillColor(vg, nvgRGBAf(1, 1, 1, 0.22f)); nvgFill(vg);
  } else {
    led(vg, cx, cy, r, true, rgb);
  }
}

// An 8-segment dB / clip ladder (guide 6.4): -60..0 dBFS, the top two amber / red, clip latched red.
// `pkDb` is the peak since the last UI tick, `clip` a latched clip since the last read. The segments
// are drawn like the panel's LEDs: a dark well per segment, the lit fill with a lens sheen, and a
// red bloom over the ladder while clip is latched.
void drawMeterLadder(NVGcontext* vg, float x, float top, float w, float h, float pkDb, bool clip, bool vertical) {
  const int n = 8;
  const float segH = h / n, gap = vertical ? segH * 0.22f : w * 0.06f;
  const float dbPerSeg = 60.f / (n - 1);   // segments 0..6: -60..0 dB, segment 7: clip
  // the socket around the ladder, as the keys': a dark well whose upper wall shades the segments
  const float m = std::max(2.f, std::min(w, h) * 0.05f);
  fillRR(vg, x - m, top - m, w + 2 * m, h + 2 * m, m, rgba(0x040404));
  fillRR(vg, x - m, top - m, w + 2 * m, h + 2 * m, m, nvgBoxGradient(vg, x - m, top - m, w + 2 * m, (h + 2 * m) * 0.6f, m,
           6.f, nvgRGBAf(0, 0, 0, 0.5f), nvgRGBAf(0, 0, 0, 0)));
  nvgBeginPath(vg); nvgRoundedRect(vg, x - m + 0.5f, top - m + 0.5f, w + 2 * m - 1, h + 2 * m - 1, m);
  nvgStrokePaint(vg, nvgLinearGradient(vg, 0, top - m, 0, top + h + m, nvgRGBAf(1, 1, 1, 0.10f), nvgRGBAf(1, 1, 1, 0.20f)));
  nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
  if (clip) {   // the clip LED's bloom over the ladder's top
    nvgBeginPath(vg); nvgRect(vg, x - 4.f, top - 4.f, w + 8.f, segH * 2.5f + 8.f);
    nvgFillPaint(vg, nvgRadialGradient(vg, x + w / 2, top + segH * 1.25f, w * 0.2f, w * 1.4f + segH * 1.25f,
                 nvgRGBAf(0.9f, 0.28f, 0.3f, 0.32f), nvgRGBAf(0.9f, 0.28f, 0.3f, 0)));
    nvgFill(vg);
  }
  for (int i = 0; i < n; ++i) {
    const float lit = clip && i == n - 1 ? 2.f : (float)(pkDb >= -60.f + dbPerSeg * i);
    const uint32_t col = i >= n - 2 ? (i == n - 1 ? 0xE5484D : 0xF5A524) : i >= 4 ? 0x52BD6A : 0x2AA198;
    const float yy = top + h - (i + 1) * segH + gap / 2, hh = segH - gap;   // bottom-up
    const float rr = std::min(1.4f, hh / 4);
    fillRR(vg, x, yy, w, hh, rr, rgba(0x050606));
    if (lit > 0) {
      fillRR(vg, x, yy, w, hh, rr, nvgLerpRGBA(rgba(0x0B0D0C), rgba(col), 0.85f * std::min(1.f, lit)));
      // the lens: a hot core toward the segment's lit end and a sheen along its face
      fillRR(vg, x, yy, w, hh, rr, nvgLinearGradient(vg, x, yy, x + w, yy + hh,
               nvgRGBAf(1, 1, 1, 0.10f * std::min(1.f, lit)), nvgRGBAf(0, 0, 0, 0)));
      fillRR(vg, x + w * 0.12f, yy + hh * 0.08f, w * 0.4f, hh * 0.3f, rr * 0.6f, nvgRGBAf(1, 1, 1, 0.22f));
    }
    strokeRR(vg, x, yy, w, hh, rr, nvgRGBAf(0, 0, 0, 0.5f), 0.8f);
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

void DrawTouchPad(IGraphics& g, const IRECT& r, const char* label, float lit, bool pressed, float radius, float textSize,
                  bool slate, float silverLit) {
  NVGcontext* vg = (NVGcontext*)g.GetDrawContext();
  if (!vg) return;
  const float x = r.L, y = r.T + (pressed ? 1.2f : 0.f), w = r.W(), h = r.H();
  // The classic key recipe (RackPanel::DrawButton): a black socket well a few units larger than the
  // key, its rim catching a little light, and a translucent rubber key in it. Idle the face is the
  // (v4 3.1) dark-slate hardware cap; lit it takes the mint glow (#DCF7EA -> near-white) with the
  // #27E89E halo. (v3.1) `slate` tunes the sheen depth; both cap families share the hardware look.
  // (v5 2.5) `silverLit`: the ENGAGED-module variant -- instead of the mint fill, a lit pad takes
  // the brighter brushed-silver/slate cap #8C9692 with the #27E89E border glow and a dark #141817
  // label, so On reads distinctly from both Off (#2A2E30) and the LCD-focused #DCF7EA pad.
  const float m = std::max(2.5f, std::min(std::min(w, h) * 0.07f, 4.f));
  const float rs = radius + m * 0.6f;
  // (v4 3.1) the Classic's recessed slot: a 1px #121414 border around the cap
  fillRR(vg, x - m, y - m, w + 2 * m, h + 2 * m, rs, rgba(touch::kPadSlot));
  // the socket's own depth: its upper wall shades the gap and the key's top (the panel's light
  // comes from above, so a recessed key sits half in shadow), and its rim catches a little light
  fillRR(vg, x - m, y - m, w + 2 * m, h + 2 * m, rs, nvgBoxGradient(vg, x - m, y - m, w + 2 * m, (h + 2 * m) * 0.6f, rs * 0.7f,
           6.f, nvgRGBAf(0, 0, 0, 0.55f), nvgRGBAf(0, 0, 0, 0)));
  nvgBeginPath(vg); nvgRoundedRect(vg, x - m + 0.5f, y - m + 0.5f, w + 2 * m - 1, h + 2 * m - 1, rs);
  nvgStrokePaint(vg, nvgLinearGradient(vg, 0, y - m, 0, y + h + m, nvgRGBAf(1, 1, 1, 0.10f), nvgRGBAf(1, 1, 1, 0.20f)));
  nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
  if (!pressed) shadow(vg, x, y, w, h, radius, 3.5f, 2.f, 0.45f);
  auto darken = [&](NVGcolor c) { return pressed ? nvgLerpRGBA(c, nvgRGBf(0, 0, 0), 0.14f) : c; };
  if (lit > 0 && silverLit <= 0.f) {
    // (v6 2.2) TIER 3 -- the focused / selected / latched cap: the crisp backlit cool-white
    // #ECEFED fill with its 1.5px pure-white border and a soft neutral-white outer glow
    // rgba(235,242,239,0.30) -- no green anywhere on the face or the rim
    nvgBeginPath(vg); nvgRoundedRect(vg, x - m - 1.5f, y - m - 1.5f, w + 2 * m + 3.f, h + 2 * m + 3.f, rs + 1.5f);
    nvgFillPaint(vg, nvgBoxGradient(vg, x - m - 2.f, y - m - 2.f, w + 2 * m + 4.f, h + 2 * m + 4.f, rs + 2.f, 5.f,
             nvgRGBAf(235.f / 255.f, 242.f / 255.f, 239.f / 255.f, 0.55f * lit), nvgRGBAf(235.f / 255.f, 242.f / 255.f, 239.f / 255.f, 0)));
    nvgFill(vg);
    nvgBeginPath(vg); nvgRoundedRect(vg, x - m - 0.75f, y - m - 0.75f, w + 2 * m + 1.5f, h + 2 * m + 1.5f, rs + 0.75f);
    nvgStrokeColor(vg, nvgRGBAf(1, 1, 1, 0.85f * lit)); nvgStrokeWidth(vg, 1.5f); nvgStroke(vg);
    nvgBeginPath(vg); nvgRoundedRect(vg, x - m + 1.f, y - m + 1.f, w + 2 * m - 2.f, h + 2 * m - 2.f, rs);
    nvgFillPaint(vg, nvgBoxGradient(vg, x, y, w, h, radius, 4.f, nvgRGBAf(1, 1, 1, 0.30f * lit), nvgRGBAf(1, 1, 1, 0)));
    nvgFill(vg);
  }
  // the cap face: (v6 2.2) the three-tier neutral monochrome hierarchy. Tier 1 idle: the
  // recessed neutral slate #2E3235 -> #202325 with its 1px recessed slot. Tier 2 (silverLit,
  // the engaged module): the brushed neutral grey #767B7A -> #646967 -- zero green hue. Tier 3
  // (lit): the crisp backlit cool-white #ECEFED.
  const NVGcolor litTop = silverLit > 0.f ? rgba(touch::kPadOnHi) : rgba(touch::kPadLit);
  const NVGcolor litBot = silverLit > 0.f ? rgba(touch::kPadOnLo)
                                          : nvgLerpRGBA(rgba(touch::kPadLit), nvgRGBf(0, 0, 0), 0.18f);
  const NVGcolor top = darken(nvgLerpRGBA(rgba(touch::kPadIdleHi), litTop, 0.88f * lit));
  const NVGcolor bot = darken(nvgLerpRGBA(rgba(touch::kPadIdleLo), litBot, 0.88f * lit));
  fillRR(vg, x, y, w, h, radius, nvgLinearGradient(vg, 0, y, 0, y + h, top, bot));
  if (lit > 0.02f && silverLit > 0.f) {   // (v7 2.1.5) TIER 2: the engaged module's 1px #A8AEAC rim
    nvgBeginPath(vg); nvgRoundedRect(vg, x + 0.5f, y + 0.5f, w - 1, h - 1, radius);
    nvgStrokeColor(vg, rgba(touch::kPadOnRim, 0.95f * lit)); nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
    // and its subtle #B8C0BE top bevel -- the machined edge catching the panel's light
    nvgBeginPath(vg); nvgRoundedRect(vg, x + 0.75f, y + 0.75f, w - 1.5f, h - 1.5f, radius * 0.9f);
    nvgStrokePaint(vg, nvgLinearGradient(vg, 0, y, 0, y + h * 0.45f, rgba(touch::kPadOnBevel, 0.75f * lit), rgba(touch::kPadOnBevel, 0)));
    nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
  } else if (lit > 0.02f) {   // (v6 2.2) TIER 3: the focused cap's 1.5px pure-white border
    nvgBeginPath(vg); nvgRoundedRect(vg, x + 0.5f, y + 0.5f, w - 1, h - 1, radius);
    nvgStrokeColor(vg, nvgRGBAf(1, 1, 1, 0.85f * lit)); nvgStrokeWidth(vg, 1.5f); nvgStroke(vg);
  } else {   // the idle cap's recessed slot edge (Tier 1: no bevel print, the slot shades it)
    nvgBeginPath(vg); nvgRoundedRect(vg, x + 0.75f, y + 0.75f, w - 1.5f, h - 1.5f, radius * 0.9f);
    nvgStrokePaint(vg, nvgLinearGradient(vg, 0, y, 0, y + h * 0.45f, rgba(touch::kPadBevel, 0.9f), rgba(touch::kPadBevel, 0.f)));
    nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
  }
  // the cap's rounded sides: darker towards the edge, most at the bottom
  fillRR(vg, x, y, w, h, radius, nvgBoxGradient(vg, x + w * 0.045f, y + h * 0.035f, w * 0.91f, h * 0.90f, radius * 0.7f, 3.f,
           nvgRGBAf(0, 0, 0, 0), nvgRGBAf(0.03f, 0.04f, 0.04f, 0.34f - 0.22f * lit)));
  // the top-face sheen: a faint gloss over the upper third, then the line along the top edge
  fillRR(vg, x, y, w, h * 0.34f, radius, nvgLinearGradient(vg, 0, y, 0, y + h * 0.34f,
           nvgRGBAf(1, 1, 1, (slate ? 0.06f : 0.10f) + 0.10f * lit), nvgRGBAf(1, 1, 1, 0)));
  fillRR(vg, x + w * 0.05f, y + h * 0.03f, w * 0.9f, std::max(1.2f, h * 0.05f), h * 0.025f,
         nvgRGBAf(1, 1, 1, (slate ? 0.12f : 0.18f) + 0.16f * lit));
  // the socket's floor catching light at the key's lower edge: the far wall of a recessed socket
  // is the brightest part of the gap
  fillRR(vg, x + w * 0.08f, y + h - std::max(1.f, h * 0.045f), w * 0.84f, std::max(1.f, h * 0.045f), h * 0.02f,
         nvgRGBAf(1, 1, 1, 0.08f + 0.1f * lit));
  nvgBeginPath(vg); nvgRoundedRect(vg, x + 0.5f, y + 0.5f, w - 1, h - 1, radius);
  nvgStrokeColor(vg, nvgRGBAf(0, 0, 0, 0.6f)); nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
  if (label) {   // (v6 2.2) the labels: Tier 1 #C8CECC neutral off-white; Tier 2 pure white
    // #FFFFFF bold; Tier 3 deep charcoal #141817 bold on the backlit cap
    const bool on = lit > 0.5f;
    const bool engaged = on && silverLit > 0.f;
    const IColor ink = engaged ? IColor(255, 255, 255, 255)
                               : (on ? IColor(255, 20, 24, 23) : IColor(255, 200, 206, 204));
    boldText(g, IText(textSize, ink, "Roboto-Regular", EAlign::Center, EVAlign::Middle),
             label, IRECT(x, y, x + w, y + h), textSize * 0.03f);
  }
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

  // bezel, the classic panel's DrawLcd recipe: a light silver frame around a thin dark recess,
  // then the glass. The frame stays clear of the flanking key sockets (the big layout's STORE
  // column ends 5 px left of the glass; the small layout's page bars sit 8 px left and right)
  const float s = h / (mBig ? 173.f : 230.f);
  const float f = (mBig ? 4.f : 4.f) * s, i = (mBig ? 2.f : 2.f) * s;
  shadow(vg, x - f, y - f, w + 2 * f, h + 2 * f, 4 * s, 2.5f * s, 1.5f * s, 0.5f);
  fillRR(vg, x - f, y - f, w + 2 * f, h + 2 * f, 5 * s, nvgLinearGradient(vg, 0, y - f, 0, y + h + f, rgba(0xF2F6F8), rgba(0xA4ABAF)));
  nvgBeginPath(vg); nvgRoundedRect(vg, x - f + 0.5f, y - f + 0.5f, w + 2 * f - 1, h + 2 * f - 1, 5 * s);
  nvgStrokeColor(vg, nvgRGBAf(0, 0, 0, 0.45f)); nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
  fillRR(vg, x - i, y - i, w + 2 * i, h + 2 * i, 2.5f * s, nvgLinearGradient(vg, 0, y - i, 0, y + h + i, rgba(0x3A3E41), rgba(0x6E7478)));
  fillRR(vg, x, y, w, h, 4 * s, nvgLinearGradient(vg, 0, y, 0, y + h, rgba(0x3A403E), rgba(0x232926)));
  // inner shadow of the bezel
  fillRR(vg, x, y, w, h, 4 * s, nvgBoxGradient(vg, x, y, w, h, 4 * s, 6 * s, nvgRGBAf(0, 0, 0, 0), nvgRGBAf(0, 0, 0, 0.4f)));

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
  // uneven backlight (darker towards the edges), as the classic panel's DrawLcd
  nvgBeginPath(vg);
  nvgRect(vg, x, y, w, h);
  nvgFillPaint(vg, nvgBoxGradient(vg, x + w * 0.08f, y + h * 0.06f, w * 0.84f, h * 0.88f, 8.f, 40.f, nvgRGBAf(0, 0, 0, 0), nvgRGBAf(0, 0, 0, 0.08f)));
  nvgFill(vg);

  // the vertical slider bay (v4 4.2 point 1): the SMALL layout's own -- the big one has its rotary
  // soft knobs directly below the LCD and draws no bay. Each bound column renders as the guide's
  // clean borderless translucent sage-green bottom-up fill, rgba(30,67,50,0.16) across the whole
  // column, with a narrow 4 px vertical level bar tucked along the column's far-left edge (2 px
  // from the divider). No horizontal cross-lines anywhere: the kaos.bin parameter name and its
  // numeric readout stay 100% crisp and uncrossed.
  if (!mBig && slidersActive()) {
    for (int col = 0; col < 4; ++col) {
      if (mRack->Panel().softNrpn[(size_t)col] < 0) continue;
      const Track t = track(col);
      // (v6 3.6) each column overlay spans its kaos.bin parameter column with symmetric 6 px
      // horizontal margins inside the column's own bounds
      const float colW = mRECT.W() / 4.f;
      const float tw = colW - 12.f, th = t.bottom - t.top;
      const float tx = mRECT.L + colW * col + 6.f;
      const float level = std::clamp(sliderLevel(col), 0.f, 1.f);
      // the bottom-up fill: translucent sage-green over the lower `level` of the column
      if (level > 0.003f)
        fillRR(vg, tx, t.bottom - th * level, tw, th * level, 0.f, nvgRGBAf(30.f / 255.f, 67.f / 255.f, 50.f / 255.f, 0.16f));
      // the 4 px vertical level bar along the column's far-left edge, 6 px off the divider
      fillRR(vg, tx, t.top, 4.f, th, 2.f, rgba(touch::kLcdInk, 0.16f));
      if (level > 0.003f)   // its filled span, bottom-up
        fillRR(vg, tx, t.bottom - th * level, 4.f, th * level, 2.f, rgba(0x1E4332, 0.85f));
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
  // (v3.1 2.3) the bay is the small layout's only: a big-layout LCD press never starts a scrub
  mScrubCol = !mBig && slidersActive() ? columnAt(x) : -1;
  mScrubVisual = -1.0;
  if (mScrubCol >= 0) mScrubStart = sliderLevel(mScrubCol);
}

void TouchLcdControl::OnMouseDrag(float x, float y, float dX, float dY, const IMouseMod& mod) {
  const float dx = x - (float)mDownPos[0], dy = y - (float)mDownPos[1];
  if (mAxis == Axis::None) {
    if (std::max(std::fabs(dx), std::fabs(dy)) < 12.f) return;   // the 12 px deadzone
    // (v3.1 2.3) a vertical scrub needs a bound column (the big layout has none -- its bay is
    // off), but a horizontal swipe pages on every layout
    mAxis = std::fabs(dy) >= std::fabs(dx) && mScrubCol >= 0 ? Axis::VerticalScrub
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
  // a double-tap on a slider column resets that soft knob to the rig's value (like the knobs);
  // the big layout has no bay (v3.1 2.3), so there is nothing to reset there
  const int col = !mBig ? columnAt(x) : -1;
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

// top chrome (y 0..42): the wordmark + the gear key. (v3.1 section 3.4) a 44 x 44 touch target with a
// 24 x 24 icon and a 16 px right margin from the window edge (x 1540..1584); the settings overlay
// attaches its own full-canvas control, so this is only the hit zone to open it
constexpr float kGearX = 1540.f, kGearY = 0.f, kGearW = 44.f, kGearH = 42.f;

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

// INPUT / NOISE GATE / OUTPUT / MASTER (guide 6.3's left and right flanks). (v6 3.3) both
// ladders sit 4 px lower than the button row so the IN / OUT header text gets a full 14 px
// line-height box with symmetric 4 px padding above and below, never clipped against the
// housing's rim or the INPUT / OUTPUT button above.
const Rect kInputBtn = {68, 545, 134, 615}, kInputMeter = {68, 629, 134, 695};
const Rect kOutputBtn = {1335, 145, 1400, 215}, kOutputMeter = {1335, 229, 1400, 295};

const LayoutKnob kKnobs[] = {
    {RackKnob::NoiseGate, 102, 805, 88, "NOISE GATE"},
    {RackKnob::MasterVolume, 1500, 225, 98, "MASTER VOLUME"},
    {RackKnob::Type, 460, 455, 70, "TYPE"},
    {RackKnob::Browse, 1105, 455, 70, "BROWSE"},
    {RackKnob::Gain, 355, 805, 88, "GAIN"},
    {RackKnob::Volume, 1225, 805, 88, "VOLUME"},
    // (v6 2.3) the right-flank FX knobs: 68 px outer (R_outer = 34), 124 px apart at
    // cx 1408 / 1532, cy 425 / 595 on the 1600 x 900 grid -- concentric with the 42 px
    // figure-eight collar rings (a uniform 8 px green ring all the way around each knob)
    {RackKnob::DelayFeedback, 1408, 425, 68, "FEEDBACK"},
    {RackKnob::DelayMix, 1532, 425, 68, "MIX"},
    {RackKnob::ReverbTime, 1408, 595, 68, "TIME"},
    {RackKnob::ReverbMix, 1532, 595, 68, "MIX"},
    {RackKnob::Soft1, 595, 805, 88, ""},
    {RackKnob::Soft2, 725, 805, 88, ""},
    {RackKnob::Soft3, 855, 805, 88, ""},
    {RackKnob::Soft4, 985, 805, 88, ""},
};
constexpr int kNumKnobs = (int)(sizeof kKnobs / sizeof kKnobs[0]);

// central LCD (530 x 173 at x 525..1055, y 535..708) and the soft keys above it (y 432..478)
const Rect kLcd = {525, 535, 1055, 708};
const Rect kSoftKeys[4] = {{558, 432, 632, 478}, {688, 432, 762, 478}, {818, 432, 892, 478}, {948, 432, 1022, 478}};
const Rect kExit = {1195, 432, 1265, 478};

// left utilities: SYSTEM, RIG, QUICK, STORE, UNDO, REDO. (v6 3.4) both utility wings share the
// EXACT same top and bottom Y (y 545..676), flush against the LCD bezel (y 535..708).
const Rect kUtilsL[6] = {{255, 556, 340, 604}, {350, 556, 435, 604}, {445, 556, 520, 604},
                         {255, 616, 340, 664}, {350, 616, 435, 664}, {445, 616, 520, 664}};
const char* const kUtilsLName[6] = {"SYSTEM", "RIG", "QUICK", "UNDO", "REDO", "STORE"};
// right utilities: ON/OFF, LOCK, COPY, PASTE, < PAGE > -- the same 545..676 wing band, clear
// of the right FX boxes (x >= 1365), between the LCD (ends 1055) and the DELAY / REVERB panels.
const Rect kUtilsR[5] = {{1130, 556, 1178, 604}, {1186, 556, 1234, 604}, {1242, 556, 1290, 604}, {1298, 556, 1346, 604},
                         {1130, 616, 1346, 664}};
const char* const kUtilsRName[5] = {"ON/OFF", "LOCK", "COPY", "PASTE", "< PAGE >"};

// right FX boxes (guide 6.3): DELAY (y 350..500), REVERB (y 520..670) -- the knobs above sit inside.
// (v3.1 section 3.2) the classic dumbbell geometry: collar rings of radius 42 around each knob,
// joined by the bridge bar whose waist band carries the row name.
const Rect kDelayBox = {1365, 350, 1575, 500}, kReverbBox = {1365, 520, 1575, 670};
constexpr float kFxKnobX[2] = {1408.f, 1532.f};   // (v6 2.3) the two columns of both FX rows
constexpr float kFxKnobCy[2] = {425.f, 595.f};   // the two rows (DELAY, REVERB)

// (v6 3.2) the RIG D-pad: five identical 34 x 34 squares (4 px radius, 4 px gap) in a
// stepped cross-shaped #1E4332 bezel with a 1px #C8D6CE border; the centre cap carries
// crisp 9.5 px bold #ECEFED RIG text. TAP (78 x 66) right.
const Rect kRigPad = {1320, 747, 1450, 877};         // the cross bezel's box (130 x 130, centred 1385, 812)
const Rect kRigDirs[4] = {{1368, 749, 1402, 783}, {1368, 841, 1402, 875},   // N, S (34 x 34)
                          {1322, 795, 1356, 829}, {1414, 795, 1448, 829}};  // W, E
const Rect kRigHub = {1368, 795, 1402, 829};        // the 34 x 34 centre cap
const Rect kTap = {1495, 774, 1573, 840};           // 78 x 66, right of the D-pad

}  // namespace big

// -- Small Touchscreen geometry (guide 6.4; 1024 x 600, scaled by width / 1024) ----------------------
namespace compact {

constexpr float kGearX = 964.f, kGearY = 0.f, kGearW = 44.f, kGearH = 34.f;   // (v3.1 3.4) 16 px right margin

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
// DELAY / REVERB knobs are hidden; DLY / REV pads bring those parameters onto the LCD sliders).
// (v4) d is R_outer now, so each knob is sized to keep its whole collar inside its zone; the 4
// soft knobs (cy 534, R 39) leave an 11 px dark gap below the LCD bezel's bottom frame (476 +
// 5 + 3 = 484 to 495) -- the micro-fix's 8 px floor, so no top LED is ever clipped.
const LayoutKnob kKnobs[] = {
    {RackKnob::Gain, 860, 252, 74, "GAIN"},
    {RackKnob::MasterVolume, 954, 252, 74, "MASTER"},
    // (v7 2.2.1) the 2x2 right cluster: TYPE matches GAIN's exact 74 px diameter on the same
    // cx (860), so GAIN / MASTER / TYPE / TAP read as one aligned grid
    {RackKnob::Type, 860, 376, 74, "TYPE"},
    // (v6 3.5) BROWSE matches the 4 soft knobs: the same 78 px outer diameter on the same
    // centre line (cy 534), so all 5 bottom encoders sit on one horizontal axis
    {RackKnob::Browse, 100, 534, 78, "BROWSE"},
    {RackKnob::Soft1, 315, 534, 78, ""},
    {RackKnob::Soft2, 435, 534, 78, ""},
    {RackKnob::Soft3, 555, 534, 78, ""},
    {RackKnob::Soft4, 675, 534, 78, ""},
};
constexpr int kNumKnobs = (int)(sizeof kKnobs / sizeof kKnobs[0]);

const Rect kStore = {818, 448, 902, 502}, kExit = {912, 448, 996, 502};
const Rect kTools = {818, 518, 996, 576};
// (v4 4.2 point 2) TAP is a rounded rectangle matching STORE / EXIT below it, with a
// horizontal 24 x 5 pill beat-LED centred near its top edge.
// (v7 2.2.1) the 2x2 grid: 82 x 64, centred exactly under MASTER (cx 954) -- its centre row
// (cy 376) lines up with TYPE beside it, so the right column reads as a clean 2x2 cluster
const Rect kTap = {913, 344, 995, 408};

// the TOOLS drawer (guide 6.2, v6 2.4): x 512..1006, y 174..489, over the right half of the
// lower panel -- COMPACT, with zero unused bottom whitespace. The dedicated header: a 38 px
// forest-green bar (y 174..212) carrying "TOOLS & QUICK ACTIONS" left-aligned and the 28 x 28
// X close key at its right (5 px top/bottom inset, y 179..207 -- 100% inside the header bar),
// with a 1 px #C8D6CE bottom separator. The 4 x 4 grid starts 8 px below the header and the
// card's bottom border sits exactly 12 px below row 4 (477 + 12 = 489). The tiles are
// 112 x 58 (well above the 44 px touch minimum), 8 px gaps both axes.
const Rect kDrawer = {512, 174, 1006, 489};
constexpr float kDrawerHeaderH = 38.f;                       // the green header bar
constexpr float kDrawerKeyW = 112.f, kDrawerKeyH = 58.f, kDrawerGap = 8.f;
constexpr float kDrawerGridTop = kDrawerHeaderH + 1.f + 8.f;   // header + separator + 8 px
constexpr float kDrawerFloor = 5.f;                          // the floor below row 4
// the grid's cells, in design px (both hit-tests and the layer draw use these -- one source)
Rect DrawerCell(int row, int col) {
  return Rect{kDrawer.l + kDrawerGap + col * (kDrawerKeyW + kDrawerGap),
              kDrawer.t + kDrawerGridTop + row * (kDrawerKeyH + kDrawerGap),
              kDrawer.l + kDrawerGap + col * (kDrawerKeyW + kDrawerGap) + kDrawerKeyW,
              kDrawer.t + kDrawerGridTop + row * (kDrawerKeyH + kDrawerGap) + kDrawerKeyH};
}
// the X close key: 28 x 28, centred inside the 38 px header (5 px top/bottom inset)
Rect DrawerXRect() {
  return Rect{kDrawer.r - 5.f - 28.f, kDrawer.t + 5.f, kDrawer.r - 5.f, kDrawer.t + 5.f + 28.f};
}
const char* const kDrawerRows[4][4] = {
    {"ON/OFF", "LOCK", "COPY", "PASTE"},
    {"UNDO", "REDO", "QUICK", "EXIT"},
    {"SYSTEM", "RIG", "BANK -", "BANK +"},
    {"GATE -", "GATE +", "RIG VOL -", "RIG VOL +"},
};
// rows 0..2 fire their RackButton; row 3 steps the Noise Gate / Rig Volume knobs (DrawDrawerKey)
const RackButton kDrawerBtn[3][4] = {
    {RackButton::OnOff, RackButton::Lock, RackButton::Copy, RackButton::Paste},
    {RackButton::Undo, RackButton::Redo, RackButton::Quick, RackButton::Exit},
    {RackButton::System, RackButton::Rig, RackButton::RigUp, RackButton::RigDown},
};
// row 3: which knob a cell steps, and the sign (v3.1 4.1: +/-5% of range per tap)
const RackKnob kDrawerStepKnob[4] = {RackKnob::NoiseGate, RackKnob::NoiseGate, RackKnob::Volume, RackKnob::Volume};
const float kDrawerStepSign[4] = {-1.f, 1.f, -1.f, 1.f};

}  // namespace compact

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
  const Rect& L = mLayout == Layout::Big ? big::kLcd : compact::kLcd;
  return IRECT(X(L.l), Y(L.t), X(L.r), Y(L.b));
}

void TouchPanelControl::OnResize() {
  const Layout want = mRECT.W() >= kTouchBreakpointPx ? Layout::Big : Layout::Small;
  if (want != mLayout) mLayout = want;   // the plugin re-attaches on a crossing (ApplyLayout)
}

// ---- the TOOLS drawer's layer seam (v3.1 section 2.2) ------------------------------------------------
// The card and its grid, in canvas pixels, for the TouchDrawerLayer to draw; the geometry is the
// chassis's own (compact::kDrawer), so the layer cannot drift from the hit-test.

bool TouchPanelControl::DrawerHitKey(float x, float y, int& row, int& col) const {
  const Rect& D = compact::kDrawer;
  row = col = -1;
  if (mLayout != Layout::Small) return false;
  const float dx = DX(x), dy = DY(y);
  if (!(dx >= D.l && dx < D.r && dy >= D.t && dy < D.b)) return false;
  // (v5 2.1) the header band is its own zone: the X key closes (-2), the rest of the header is
  // swallowed (the label area must NOT dismiss the drawer)
  const Rect xr = compact::DrawerXRect();
  if (dx >= xr.l && dx < xr.r && dy >= xr.t && dy < xr.b) { row = -2; return true; }
  if (dy < D.t + compact::kDrawerGridTop) { row = -3; return true; }
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 4; ++c) {
      const Rect cell = compact::DrawerCell(r, c);
      if (dx >= cell.l && dx < cell.r && dy >= cell.t && dy < cell.b) {
        row = r; col = c;
        return true;
      }
    }
  return true;   // inside the card, off the grid: the caller dismisses
}

IRECT TouchPanelControl::DrawerCardRect() const {
  const Rect& D = compact::kDrawer;
  return IRECT(X(D.l), Y(D.t), X(D.r), Y(D.b));
}

// (v4 4.3 point 2) the latched state a drawer tile glows with: ON/OFF while the rig runs, LOCK
// while the rig is locked -- the same ButtonLight sources the classic's hardware keys read
float TouchPanelControl::DrawerKeyLatchedForDraw(int which) const {
  if (mLayout != Layout::Small) return 0.f;
  const RackButton b = which == 0 ? RackButton::OnOff : RackButton::Lock;
  return mRack->ButtonLight(b) > 0.f ? 1.f : 0.f;
}

bool TouchPanelControl::DrawerKeyDispatch(int row, int col) {  if (row < 3) {
    mRack->ButtonPressed(compact::kDrawerBtn[row][col]);
    // guide 6.2: a key that opens an LCD menu closes the drawer, so the menu is in view at once
    const RackButton b = compact::kDrawerBtn[row][col];
    const bool closes = b == RackButton::System || b == RackButton::Rig || b == RackButton::Quick || b == RackButton::Exit;
    if (closes) mToolsOpen = false;
    return !closes;   // true = the drawer stays open
  }
  // row 3 (v3.1 4.1): +/-5% of the knob's range through the same 40 Hz queue a drag uses, so the
  // step lands on the DSP exactly like a turn; the drawer stays open for more steps
  const RackKnob k = compact::kDrawerStepKnob[col];
  const double v = mRack->KnobValue(k);
  const double target = std::max(0.0, std::min(1.0, v + 0.05 * (double)compact::kDrawerStepSign[col]));
  mTouch->QueueKnobTurn(k, target - v);
  mTouch->FlushQueuedKnobTurns();
  return true;
}

// ---- hit testing (design units of the active layout; the classic panel re-runs KnobAt / ButtonAt) ----

TouchPanelControl::Hit TouchPanelControl::hitTest(float x, float y) const {
  Hit h;
  const bool big = mLayout == Layout::Big;
  auto in = [&](const Rect& r) { return x >= r.l && x < r.r && y >= r.t && y < r.b; };
  const Rect* const pads = big ? big::kPadsBig : compact::kPadsSmall;

  // the small layout's drawer, while open, takes the whole canvas (guide 6.2 / v3.1 2.2: the layer's
  // scrim consumes outside taps, the chassis resolves what they hit -- the card's grid, or a dismiss).
  // The TOOLS key itself sits under the card while the drawer is open, so it cannot be re-tapped:
  // the grid resolves first and the card's off-grid area (the key's zone included) dismisses.
  if (!big && mToolsOpen) {
    if (!in(compact::kDrawer)) { h.kind = kHitTools; h.index = -1; return h; }   // outside: dismiss (guide 6.2)
    // (v5 2.1) the header band: the X key closes (index -4); a tap on the header's label area
    // does nothing (index -5), so the drawer stays open while a finger reads its title
    const Rect xr = compact::DrawerXRect();
    if (in(xr)) { h.kind = kHitTools; h.index = -4; return h; }
    if (y < compact::kDrawer.t + compact::kDrawerGridTop) { h.kind = kHitTools; h.index = -5; return h; }
    for (int r = 0; r < 4; ++r)
      for (int c = 0; c < 4; ++c) {
        if (in(compact::DrawerCell(r, c))) { h.kind = kHitTools; h.index = r * 4 + c; return h; }
      }
    h.kind = kHitTools;   // a tap inside the card but off the grid: dismiss
    h.index = -3;
    return h;
  }

  // the gear (chrome)
  if (in(big ? Rect{big::kGearX, big::kGearY, big::kGearX + big::kGearW, big::kGearY + big::kGearH}
             : Rect{compact::kGearX, compact::kGearY, compact::kGearX + compact::kGearW, compact::kGearY + compact::kGearH})) {
    h.kind = kHitChrome;
    return h;
  }

  // knobs (a generous radius: touch targets are the collar, not the cap)
  {
    const LayoutKnob* K = big ? big::kKnobs : compact::kKnobs;
    const int n = big ? big::kNumKnobs : compact::kNumKnobs;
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
    if (in(big ? big::kGroupHeads[i] : compact::kGroupHeads[i])) {
      h.kind = kHitHeader;
      h.index = i;
      h.button = (int)(i == 0 ? RackButton::Stomps : i == 1 ? RackButton::Stack : RackButton::Effects);
      return h;
    }

  // group panel bodies (a miss inside a group's box lights nothing but must not fall through to the
  // chassis: swallow it so a finger that slides off a pad does not page the LCD below)
  for (int i = 0; i < 3; ++i)
    if (in(big ? big::kGroups[i] : compact::kGroups[i])) { h.kind = kHitNone; h.index = -1; return h; }

  // meters (tap -> the input / output pages)
  if (in(big ? big::kInputMeter : compact::kInMeter) || in(big ? big::kInputBtn : compact::kInBtn)) {
    h.kind = kHitLadder; h.index = 0; h.button = (int)RackButton::Input; return h;
  }
  if (in(big ? big::kOutputMeter : compact::kOutMeter) || in(big ? big::kOutputBtn : compact::kOutBtn)) {
    h.kind = kHitLadder; h.index = 1; h.button = (int)RackButton::Output; return h;
  }

  // page bars (small only; the big layout's < PAGE > utility does it)
  if (!big && in(compact::kPageL)) { h.kind = kHitPageBar; h.index = 74; h.button = (int)RackButton::PageLeft; return h; }
  if (!big && in(compact::kPageR)) { h.kind = kHitPageBar; h.index = 75; h.button = (int)RackButton::PageRight; return h; }

  // soft keys (above the LCD; the LCD control takes the LCD itself)
  for (int i = 0; i < 4; ++i)
    if (in(big ? big::kSoftKeys[i] : compact::kSoftKeys[i])) {
      h.kind = kHitPad; h.index = 20 + i;   // the soft keys ride the pad path (a plain press)
      h.button = asInt(softButton(i));
      return h;
    }

  // EXIT
  if (in(big ? big::kExit : compact::kExit)) { h.kind = kHitPad; h.index = 30; h.button = (int)RackButton::Exit; return h; }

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
    if (in(big ? big::kModes[i] : compact::kModes[i])) { h.kind = kHitPad; h.index = 60 + i; h.button = -1; return h; }

  // the small layout's rig steppers / STORE / TOOLS
  if (!big) {
    if (in(compact::kPrev)) { h.kind = kHitPad; h.index = 70; h.button = (int)RackButton::RigLeft; return h; }
    if (in(compact::kNext)) { h.kind = kHitPad; h.index = 71; h.button = (int)RackButton::RigRight; return h; }
    if (in(compact::kStore)) { h.kind = kHitPad; h.index = 72; h.button = (int)RackButton::Store; return h; }
    if (in(compact::kTools)) { h.kind = kHitTools; h.index = -2; return h; }
  }

  // TAP + the big layout's RIG D-pad
  if (in(big ? big::kTap : compact::kTap)) { h.kind = kHitPad; h.index = 80; h.button = (int)RackButton::Tap; return h; }
  if (big && in(big::kRigPad)) {
    // the stepped cross: which of the five elements (v3.1 3.3). The 4 direction pads first (they
    // sit inside the bezel's arms), then the hub; a press between them falls to the plate (none)
    for (int k = 0; k < 4; ++k)
      if (in(big::kRigDirs[k])) {
        h.kind = kHitPad; h.index = 81; h.dir = k;
        h.button = (int)(k == 0 ? RackButton::RigUp : k == 1 ? RackButton::RigDown
                       : k == 2 ? RackButton::RigLeft : RackButton::RigRight);
        return h;
      }
    if (in(big::kRigHub)) { h.kind = kHitNone; h.index = -1; return h; }   // the hub is silkscreen only
    h.kind = kHitNone; h.index = -1;   // the bezel plate between the pads: nothing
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

  // ---- chassis: the classic faceplate's powder coat on the touch base tone (#262928, guide 3):
  // a vertical gradient lit from the top, the classic's radial sheen from the upper left, the fine
  // isotropic speckle at the classic's strength, and its light-to-dark edge stroke ----
  nvgBeginPath(vg);
  nvgRoundedRect(vg, mRECT.L, mRECT.T, mRECT.W(), mRECT.H(), L(6));
  nvgFillPaint(vg, nvgLinearGradient(vg, 0, mRECT.T, 0, mRECT.B, rgba(0x303332), rgba(touch::kChassis)));
  nvgFill(vg);
  nvgBeginPath(vg);
  nvgRoundedRect(vg, mRECT.L, mRECT.T, mRECT.W(), mRECT.H(), L(6));
  nvgFillPaint(vg, nvgRadialGradient(vg, rx(120), ry(40), L(40), L(520), nvgRGBAf(1, 1, 1, 0.06f), nvgRGBAf(1, 1, 1, 0)));
  nvgFill(vg);
  nvgBeginPath(vg);
  nvgRoundedRect(vg, mRECT.L, mRECT.T, mRECT.W(), mRECT.H(), L(6));
  nvgFillPaint(vg, nvgImagePattern(vg, rx(0), ry(0), L(128), L(128), 0, grainImage(vg, mGrainImg), 0.9f));
  nvgFill(vg);
  nvgBeginPath(vg);
  nvgRoundedRect(vg, mRECT.L + 0.5f, mRECT.T + 0.5f, mRECT.W() - 1, mRECT.H() - 1, L(6));
  nvgStrokePaint(vg, nvgLinearGradient(vg, 0, mRECT.T, 0, mRECT.B, nvgRGBAf(1, 1, 1, 0.14f), nvgRGBAf(0, 0, 0, 0.6f)));
  nvgStrokeWidth(vg, 1.5f); nvgStroke(vg);

  // ---- top chrome: the wordmark + the gear ----
  {
    const float chromeH = big ? 42.f : 34.f;
    boldText(g, IText((big ? 19.f : 15.f) * s, IColor(255, 200, 214, 206), "Roboto-Regular", EAlign::Near, EVAlign::Middle),
             kChromeTitle, IRECT(X(16), Y(4), X(1000), Y(chromeH)), 0.35f * s);
    const Rect gear = big ? Rect{big::kGearX, big::kGearY, big::kGearX + big::kGearW, big::kGearY + big::kGearH}
                          : Rect{compact::kGearX, compact::kGearY, compact::kGearX + compact::kGearW, compact::kGearY + compact::kGearH};
    const IRECT gr = rect(gear);
    const float gcx = gr.MW(), gcy = gr.MH(), gr2 = std::min(gr.W(), gr.H()) * 0.26f;   // a 24 px icon of the 44 px key
    // (v5 2.4) the key plate: a rounded-square hardware key, not a circle -- a circular plate
    // behind the cog reads as a wheel rim at small sizes and turns the icon into a ship's wheel
    nvgBeginPath(vg); nvgRoundedRect(vg, gcx - gr2 * 1.62f, gcy - gr2 * 1.62f, gr2 * 3.24f, gr2 * 3.24f, gr2 * 0.55f);
    nvgFillColor(vg, rgba(touch::kGroupFill, mPressed >= 0 && mPressedKind == kHitChrome ? 1.f : 0.85f));
    nvgFill(vg);
    nvgStrokeColor(vg, rgba(touch::kSilk, 0.9f)); nvgStrokeWidth(vg, L(1.1f)); nvgStroke(vg);
    // (v5 2.4) the clean 8-tooth mechanical gear silhouette: one #C8D6CE filled cog path -- 8
    // wedge teeth fused onto the body, no outer enclosing ring (the old stroked circle read as a
    // ship's wheel) -- with the axle hole in the key's own #262928. The icon spans ~22 px of
    // the 44 px hit-box (rOut = gr2 * 1.38, and gr2 = 0.26 * min(W,H)).
    const float rOut = gr2 * 1.38f, rBody = gr2 * 0.92f, halfTooth = kPi / 16.f;
    nvgBeginPath(vg);
    for (int i = 0; i < 8; ++i) {
      const float a = (float)(i * kPi / 4);
      const float at0 = a - halfTooth, at1 = a + halfTooth;         // the tooth's flanks
      const float ab1 = a + 2.f * halfTooth, ab0 = a - 2.f * halfTooth;   // the body gap to each side
      if (i == 0) nvgMoveTo(vg, gcx + rBody * std::cos(ab0), gcy + rBody * std::sin(ab0));
      else nvgLineTo(vg, gcx + rBody * std::cos(ab0), gcy + rBody * std::sin(ab0));
      nvgLineTo(vg, gcx + rOut * std::cos(at0), gcy + rOut * std::sin(at0));   // out the flank
      nvgLineTo(vg, gcx + rOut * std::cos(at1), gcy + rOut * std::sin(at1));   // across the tooth's tip
      nvgLineTo(vg, gcx + rBody * std::cos(ab1), gcy + rBody * std::sin(ab1)); // back down to the body
    }
    nvgClosePath(vg);
    nvgFillColor(vg, rgba(touch::kSilk)); nvgFill(vg);
    nvgBeginPath(vg); nvgCircle(vg, gcx, gcy, gr2 * 0.34f);
    nvgFillColor(vg, rgba(touch::kChassis)); nvgFill(vg);
    // a lit rim when the engine is not configured yet: the settings hold the import
    if (!mTouch->EngineReady() && mTouch->FirmwareImported() == false) {
      nvgBeginPath(vg); nvgArc(vg, gcx, gcy, gr2 * 1.9f, 0, 2 * kPi, NVG_CW);
      nvgStrokeColor(vg, rgba(0xF5A524, 0.8f)); nvgStrokeWidth(vg, L(1.6f)); nvgStroke(vg);
    }
  }

  // ---- the inlaid group panels: the classic print's green (hue 156), STOMPS / STACK a shade
  // darker to the right and EFFECTS the lighter greyer green, with a black rim around each inlay
  // (the classic's printed-field margin), a top bevel and a bottom inner shadow (guide 3's tokens
  // #1E4332 / #244F3B land within a hair of the classic mixtures) ----
  for (int i = 0; i < 3; ++i) {
    const Rect& R = big ? big::kGroups[i] : compact::kGroups[i];
    const IRECT rr = rect(R);
    const bool muted = st.sectionMuted[(size_t)i];
    const float sat = i == 2 ? 0.28f : 0.33f;   // EFFECTS: the greyer green of the classic print
    const float dim = muted ? 0.45f : 1.f;
    shadow(vg, rr.L, rr.T, rr.W(), rr.H(), L(8), L(4), L(3), 0.5f);
    strokeRR(vg, rr.L - L(1.5f), rr.T - L(1.5f), rr.W() + L(3), rr.H() + L(3), L(9), rgba(0x060707, 0.9f), L(1.5f));
    fillRR(vg, rr.L, rr.T, rr.W(), rr.H(), L(8), nvgLinearGradient(vg, 0, rr.T, 0, rr.B,
             rgba(green(sat * dim, 0.30f * dim)), rgba(green(sat * dim, 0.20f * dim))));
    fillRR(vg, rr.L, rr.T, rr.W(), rr.H(), L(8), nvgBoxGradient(vg, rr.L, rr.T + L(3), rr.W(), rr.H(), L(8), L(5),
             nvgRGBAf(1, 1, 1, muted ? 0.04f : 0.10f), nvgRGBAf(1, 1, 1, 0)));
    fillRR(vg, rr.L, rr.T, rr.W(), rr.H(), L(8), nvgBoxGradient(vg, rr.L, rr.T - L(6), rr.W(), rr.H(), L(8), L(10),
             nvgRGBAf(0, 0, 0, 0), nvgRGBAf(0, 0, 0, 0.22f)));
    strokeRR(vg, rr.L + 0.5f, rr.T + 0.5f, rr.W() - 1, rr.H() - 1, L(8), rgba(touch::kSilk, 0.55f), 1.f);

    // the merged group-bypass header (guide section 4), as the classic group key: a translucent
    // cap with a light rim sitting on the print, its name printed across it, a backlit window band
    // under the name, and the bypass LED at its right
    const Rect& H = big ? big::kGroupHeads[i] : compact::kGroupHeads[i];
    const IRECT hr = rect(H);
    const bool headPressed = mPressed >= 0 && mPressedKind == kHitHeader && mPressed == i;
    const float hy = hr.T + (headPressed ? L(0.8f) : 0.f);
    if (!headPressed) shadow(vg, hr.L + L(4), hr.T + L(2), hr.W() - L(8), hr.H(), L(5), L(3), L(2), 0.6f);
    fillRR(vg, hr.L + L(3), hy + L(2), hr.W() - L(6), hr.H() - L(4), L(5), nvgLinearGradient(vg, 0, hy, 0, hy + hr.H(),
             rgba(green(sat * dim + 0.03f, 0.40f * dim)), rgba(green(sat * dim, 0.26f * dim))));
    nvgBeginPath(vg); nvgRoundedRect(vg, hr.L + L(3) + 0.5f, hy + L(2) + 0.5f, hr.W() - L(6) - 1, hr.H() - L(4) - 1, L(5));
    nvgStrokePaint(vg, nvgLinearGradient(vg, 0, hy, 0, hy + hr.H(), nvgRGBAf(1, 1, 1, 0.45f), nvgRGBAf(1, 1, 1, 0.12f)));
    nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
    // the name, and its state: lit print while the section is in the signal path
    boldText(g, IText((big ? 17.f : 13.f) * s, IColor(255, (int)(236 * dim), (int)(237 * dim), (int)(238 * dim)),
             "Roboto-Regular", EAlign::Center, EVAlign::Middle), big ? big::kGroupNames[i] : compact::kGroupNames[i],
             IRECT(hr.L, hy, hr.R, hy + hr.H()), 0.35f * s);
    led(vg, hr.R - L(16), hr.MH(), L(4), !muted, touch::kHalo);
  }

  // ---- the module pads + their category LEDs ----
  {
    const Rect* const pads = big ? big::kPadsBig : compact::kPadsSmall;
    const float ledY = big ? big::kLedY : compact::kLedY;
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
        // (v7 2.1.5) the three-state hierarchy: Off = #26292B dark slate with #B8C0BE text;
        // On (its category LED lit) = the #7E8482 brushed neutral grey at the FULL spec value --
        // the pulse no longer dims the base toward idle, it only adds a subtle sheen shimmer --
        // with the #B8C0BE top bevel and #FFFFFF bold label; Focused (its page open on the
        // LCD) = the luminous #ECEFED cool-white with the #141817 label.
        const bool focused = mTouch->OpenModuleId() == (int)m;
        if (focused) {
          DrawTouchPad(g, pr, kPads[(size_t)idx].label, 1.f, mPadGestures[(size_t)idx].pressed(), L(6),
                       (big ? 17.f : 12.5f) * s);
        } else {
          // engaged pads render AT the spec #7E8482 (lit 1.0, silverLit); a press pulse overlays
          // a transient darkening via the pressed flag, and the sheen shimmer carries the life
          DrawTouchPad(g, pr, kPads[(size_t)idx].label, ledOn ? 1.f : lit,
                       mPadGestures[(size_t)idx].pressed(), L(6), (big ? 17.f : 12.5f) * s, false,
                       (ledOn || pulse > 0) ? 1.f : 0.f);
        }
        // (v6 2.2) the FOCUS frame: a crisp pure-white outer frame around whichever pad is
        // currently selected on the LCD -- neutral monochrome, distinct from the pad's own
        // on/off state, so a player reads (a) which effects are ON from the category LED and
        // the brushed-grey cap, and (b) which slot is being edited from this frame
        if (mTouch->OpenModuleId() == (int)m) {
          nvgBeginPath(vg); nvgRoundedRect(vg, pr.L - L(2.5f), pr.T - L(2.5f), pr.W() + L(5), pr.H() + L(5), L(8));
          nvgStrokeColor(vg, nvgRGBAf(1, 1, 1, 0.95f)); nvgStrokeWidth(vg, L(1.5f)); nvgStroke(vg);
        }
        // the category LED above the pad
        led(vg, pr.MW(), Y(ledY), L(4.2f), ledOn || pulse > 0, ledRgb);
      }
    }
  }

  // ---- mode stack ----
  for (int i = 0; i < 4; ++i) {
    const IRECT mr = rect(big ? big::kModes[i] : compact::kModes[i]);
    const int mode = mRack->Mode();   // 0 off, 1 tuner, 2 browser, 3 perform, 4 profiler
    const bool active = mode == i + 1;
    DrawTouchPad(g, mr, big ? big::kModeNames[i] : compact::kModeNames[i], active ? 1.f : 0.f,
                 mPressed == 60 + i && mPressedKind == kHitPad, L(7), (big ? 16.f : 12.5f) * s);
  }

  // ---- (v3.1 section 3.1) the big layout's central sub-chassis: the classic panel's recessed
  // matte-black bay and forest-green framing around the centre controls, instead of controls
  // floating on the uniform chassis. Three tiers, all drawn before the controls that sit in them.
  if (big) {
    const auto poly = [&](const float* pts, int n, NVGcolor fill, NVGcolor stroke, float sw) {
      nvgBeginPath(vg);
      nvgMoveTo(vg, rx(pts[0]), ry(pts[1]));
      for (int i = 1; i < n; ++i) nvgLineTo(vg, rx(pts[i * 2]), ry(pts[i * 2 + 1]));
      nvgClosePath(vg);
      nvgFillColor(vg, fill); nvgFill(vg);
      if (sw > 0) { nvgStrokeColor(vg, stroke); nvgStrokeWidth(vg, sw); nvgStroke(vg); }
    };
    // 1. the upper trapezoid recess (#151716, 1px #3A403E bevel): TYPE, the 4 soft keys, BROWSE
    //    and EXIT sit in it; its edges slant inward going down (the reference's silhouette).
    //    (v6 3.1) both tiers share the SYMMETRICAL outer horizontal bounds x 396..1204, so the
    //    dark recess and the green Soft-Button band beneath mirror the classic console cleanly
    poly((const float[]){396, 413, 1204, 413, 1159, 499, 441, 499}, 4,
         rgba(0x151716), rgba(0x3A403E, 0.9f), 1.f);
    //    the forest-green upper bezel under the keys, with the 4 crisp pointer lines connecting
    //    each soft button down to its LCD column (guide 3.1: "vertical pointer lines", 1.5px silk)
    fillRR(vg, rx(396), ry(481), L(808), L(54), L(7), nvgLinearGradient(vg, 0, ry(481), 0, ry(535),
             rgba(green(0.33f, 0.28f)), rgba(green(0.30f, 0.22f))));
    nvgBeginPath(vg); nvgRoundedRect(vg, rx(396) + 0.5f, ry(481) + 0.5f, L(808) - 1, L(54) - 1, L(7));
    nvgStrokeColor(vg, rgba(touch::kSilk, 0.35f)); nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
    for (int i = 0; i < 4; ++i) {   // the pointer lines, key centre -> LCD top
      const float cx = (big::kSoftKeys[i].l + big::kSoftKeys[i].r) / 2;
      nvgBeginPath(vg); nvgMoveTo(vg, rx(cx), ry(479)); nvgLineTo(vg, rx(cx), ry(534));
      nvgStrokeColor(vg, rgba(touch::kSilk, 0.8f)); nvgStrokeWidth(vg, L(1.5f)); nvgLineCap(vg, NVG_BUTT); nvgStroke(vg);
    }
    // 2. the middle utility wing recesses (#151716), flush against the LCD bezel's left and right
    //    edges: the left 2x3 cluster and the right utility cluster sit in them.
    //    (v6 3.4) both wings share the exact same band y 545..676
    fillRR(vg, rx(243), ry(545), L(282), L(131), L(8), rgba(0x151716));
    strokeRR(vg, rx(243), ry(545), L(282), L(131), L(8), rgba(0x3A403E, 0.8f), 1.f);
    fillRR(vg, rx(1122), ry(545), L(236), L(131), L(8), rgba(0x151716));
    strokeRR(vg, rx(1122), ry(545), L(236), L(131), L(8), rgba(0x3A403E, 0.8f), 1.f);
    // 3. the lower soft-knob apron: a #151716 recess under the LCD, the forest-green apron inside
    //    it behind the 4 soft knobs, and the 4 angled pointer lines linking each knob up to its
    //    LCD parameter column
    fillRR(vg, rx(519), ry(713), L(542), L(168), L(9), rgba(0x151716));
    strokeRR(vg, rx(519), ry(713), L(542), L(168), L(9), rgba(0x3A403E, 0.8f), 1.f);
    fillRR(vg, rx(529), ry(721), L(522), L(152), L(7), nvgLinearGradient(vg, 0, ry(721), 0, ry(873),
             rgba(green(0.33f, 0.28f)), rgba(green(0.30f, 0.22f))));
    nvgBeginPath(vg); nvgRoundedRect(vg, rx(529) + 0.5f, ry(721) + 0.5f, L(522) - 1, L(152) - 1, L(7));
    nvgStrokeColor(vg, rgba(touch::kSilk, 0.35f)); nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
    for (int i = 0; i < 4; ++i) {   // LCD column centre (712) -> the knob's collar top (748)
      const float colCx = big::kLcd.l + (big::kLcd.r - big::kLcd.l) * (0.25f + 0.25f * i);
      const float kx = big::kKnobs[10 + i].cx;
      nvgBeginPath(vg); nvgMoveTo(vg, rx(colCx), ry(712)); nvgLineTo(vg, rx(kx), ry(748));
      nvgStrokeColor(vg, rgba(touch::kSilk, 0.8f)); nvgStrokeWidth(vg, L(1.5f)); nvgLineCap(vg, NVG_BUTT); nvgStroke(vg);
    }
  }

  // ---- input / output ladders + their buttons ----
  {
    const IRECT inb = rect(big ? big::kInputBtn : compact::kInBtn);
    const IRECT outb = rect(big ? big::kOutputBtn : compact::kOutBtn);
    const IRECT inm = rect(big ? big::kInputMeter : compact::kInMeter);
    const IRECT outm = rect(big ? big::kOutputMeter : compact::kOutMeter);
    // (v3.1 section 3.4) the big layout's ladders get the small layout's clean recessed housing:
    // a #141716 frame behind the ladder, its rim catching light, the label in the gap above --
    // never clipped against the button above (INPUT / OUTPUT print in full on the buttons)
    if (big) {
      for (const IRECT* m : {&inm, &outm}) {
        fillRR(vg, m->L - L(5), m->T - L(12), m->W() + L(10), m->H() + L(17), L(4), rgba(0x141716));
        nvgBeginPath(vg); nvgRoundedRect(vg, m->L - L(5) + 0.5f, m->T - L(12) + 0.5f, m->W() + L(10) - 1, m->H() + L(17) - 1, L(4));
        nvgStrokePaint(vg, nvgLinearGradient(vg, 0, m->T - L(12), 0, m->B + L(5), nvgRGBAf(1, 1, 1, 0.10f), nvgRGBAf(1, 1, 1, 0.22f)));
        nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
      }
    }
    DrawTouchPad(g, inb, big ? "INPUT" : "IN", mPressed == 0 && mPressedKind == kHitLadder ? 0.4f : 0.f,
                 mPressed == 0 && mPressedKind == kHitLadder, L(5), (big ? 13.f : 11.f) * s);
    DrawTouchPad(g, outb, big ? "OUTPUT" : "OUT", mPressed == 1 && mPressedKind == kHitLadder ? 0.4f : 0.f,
                 mPressed == 1 && mPressedKind == kHitLadder, L(5), (big ? 13.f : 11.f) * s);
    float pk; bool clip;
    mTouch->InLevelDb(pk, clip);
    drawMeterLadder(vg, inm.L, inm.T, inm.W(), inm.H(), pk, clip, true);
    mTouch->OutLevelDb(pk, clip);
    drawMeterLadder(vg, outm.L, outm.T, outm.W(), outm.H(), pk, clip, true);
    // clip labels, inside the housing's gap band. (v4 micro-fix 4) the big layout's IN gets its
    // full 14 px vertical line-height so the glyph never clips against the housing's rim; the
    // small layout keeps its 10 px gap band. (v4 4.1 point 3) only the INPUT ladder carries a
    // band label -- the OUTPUT ladder sits under its own labeled button, and the stray clipped
    // OUT text that used to print under the ON/OFF key is gone.
    // (v6 3.3) BOTH ladders carry their band label in a full 14 px line-height box with
    // symmetric 4 px padding: IN under INPUT, OUT under OUTPUT -- never clipped, never cramped
    if (big) {
      boldText(g, IText(14.f * s, IColor(255, 236, 239, 237), "Roboto-Regular", EAlign::Center, EVAlign::Middle),
               "IN", IRECT(inm.L - 2, inm.T - L(12), inm.R + 2, inm.T + L(2)), 0.f);
      boldText(g, IText(14.f * s, IColor(255, 236, 239, 237), "Roboto-Regular", EAlign::Center, EVAlign::Middle),
               "OUT", IRECT(outm.L - 2, outm.T - L(12), outm.R + 2, outm.T + L(2)), 0.f);
    } else {
      boldText(g, IText(8.5f * s, IColor(255, 236, 239, 237), "Roboto-Regular", EAlign::Center, EVAlign::Top),
               "IN", IRECT(inm.L - 2, inm.T - 9 * s, inm.R + 2, inm.T), 0.3f * s);
      boldText(g, IText(8.5f * s, IColor(255, 236, 239, 237), "Roboto-Regular", EAlign::Center, EVAlign::Top),
               "OUT", IRECT(outm.L - 2, outm.T - 9 * s, outm.R + 2, outm.T), 0.3f * s);
    }
  }

  // ---- the big layout's DELAY / REVERB fields (v6 2.3): the #1E4332 figure-eight collar
  // rings STRICTLY CONCENTRIC with the knob centres (kFxKnobX / kFxKnobCy, R 42 around the
  // 34 px knobs -- a uniform 8 px green ring through all 360°), joined by the 26 px-tall
  // bridge (seamlessly tangent to both circles), the row name centred in the clear span ----
  if (big) {
    for (int fx = 0; fx < 2; ++fx) {
      const float cy = big::kFxKnobCy[fx];
      const float kx[2] = {big::kFxKnobX[0], big::kFxKnobX[1]};
      auto shape = [&](float grow) {
        nvgBeginPath(vg);
        nvgCircle(vg, rx(kx[0]), ry(cy), L(42 + grow));
        nvgCircle(vg, rx(kx[1]), ry(cy), L(42 + grow));
        nvgRect(vg, rx(kx[0]), ry(cy - 13 - grow), L(kx[1] - kx[0]), L(26 + 2 * grow));
      };
      // the 1px #C8D6CE outer border of the whole field (the collar rings + the bridge)
      shape(1.0f);
      nvgStrokeColor(vg, rgba(touch::kSilk, 0.75f)); nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
      shape(0.f);
      nvgFillColor(vg, rgba(green(0.24f, 0.47f))); nvgFill(vg);
      shape(-0.5f);
      nvgFillPaint(vg, nvgLinearGradient(vg, 0, ry(cy - 42), 0, ry(cy + 42), rgba(green(0.28f, 0.30f)), rgba(green(0.28f, 0.24f))));
      nvgFill(vg);
      for (float k : kx) {   // the dark wells under the knobs
        nvgBeginPath(vg); nvgCircle(vg, rx(k), ry(cy), L(34));
        nvgFillPaint(vg, nvgRadialGradient(vg, rx(k), ry(cy), L(24), L(34), rgba(green(0.21f, 0.05f), 0.85f), rgba(green(0.21f, 0.05f), 0.f)));
        nvgFill(vg);
      }
      // (v6 2.3) the row name centred in the 40 px clear span between the two knob edges:
      // 9.5 px bold uppercase #ECEFED, centred between the rims (kx + 28 .. kx + 96)
      boldText(g, IText(9.5f * s, IColor(255, 236, 239, 237), "Roboto-Regular", EAlign::Center, EVAlign::Middle),
               fx == 0 ? "DELAY" : "REVERB", IRECT(rx(kx[0] + 28), ry(cy - 10), rx(kx[1] - 28), ry(cy + 10)), 0.3f * s);
    }
  }

  // ---- the knobs ----
  {
    const LayoutKnob* K = big ? big::kKnobs : compact::kKnobs;
    const int n = big ? big::kNumKnobs : compact::kNumKnobs;
    for (int i = 0; i < n; ++i) {
      const float cx = X(K[i].cx), cy = Y(K[i].cy), r = K[i].d / 2 * s;
      // (v3.1 2.2) the open TOOLS drawer is a translucent scrim on the layer control: knobs under
      // it stay drawn (dimmed by the scrim), exactly like the rest of the panel
      const bool soft = asInt(K[i].id) >= asInt(RackKnob::Soft1) && asInt(K[i].id) <= asInt(RackKnob::Soft4);
      const bool stepping = K[i].id == RackKnob::Type || K[i].id == RackKnob::Browse;
      const double v = mRack->KnobValue(K[i].id);
      // the label: the layout's silkscreen, or the page's soft-knob name (the LCD's own column)
      std::string label = K[i].label;
      if (soft) {
        const LcdState& Lc = st.lcd;
        label = Lc.knobLabel[(size_t)(asInt(K[i].id) - asInt(RackKnob::Soft1))];
        if (label.empty()) label = "-";
      }
      // the classic cap: (v4 2.2) one exact center, the ratio radii, the shadow on the cap only.
      // TYPE / BROWSE (stepping) render the classic's plain dark-bezel encoder -- no LED collar
      knobCap(vg, cx, cy, r, s, v, !stepping, !stepping);
      if (stepping) {
        // the printed scale of the classic's stepping knobs: 11 silk ticks around the collarless rim
        for (int t = 0; t < 11; ++t) {
          // (v6 2.1) the printed scale uses the unified frame too: ticks at 135° + t * 27°
          const float ta = knobThetaDeg(t / 10.0) * kPi / 180.f;
          nvgBeginPath(vg);
          nvgMoveTo(vg, cx + (r * 0.88f + L(1.5f)) * std::cos(ta), cy + (r * 0.88f + L(1.5f)) * std::sin(ta));
          nvgLineTo(vg, cx + (r * 1.02f) * std::cos(ta), cy + (r * 1.02f) * std::sin(ta));
          nvgStrokeColor(vg, rgba(0xE2E4E6, 0.92f)); nvgStrokeWidth(vg, std::max(1.f, 1.15f * s)); nvgLineCap(vg, NVG_BUTT); nvgStroke(vg);
        }
      } else {
        // (v6 2.1) the 13-LED collar: the unified sweep, the arc terminating at the needle.
        // The soft knobs carry the page's parameters (BASS, MIDDLE, TREBLE, PRESENCE, PANORAMA,
        // PICK...) and read as center-detent when their LCD label names a bipolar parameter --
        // lit from the 12:00 center index outward, the classic's read
        bool bipolar = false;
        if (soft) {
          // the kaos.bin page names its parameters in its own casing ("Bass", "Treble"...),
          // so match the bipolar set case-insensitively
          static const char* const kBipolarNames[] = {"BASS", "MIDDLE", "TREBLE", "PRESENCE", "PANORAMA", "PICK"};
          std::string up;
          up.reserve(label.size());
          for (char ch : label) up.push_back((char)std::toupper((unsigned char)ch));
          for (const char* n : kBipolarNames)
            if (up == n) { bipolar = true; break; }
        }
        collarRing(vg, cx, cy, r, v, bipolar);
      }
      // the fine-tune hint arc (guide 5.4): the 0.25x gear engaged
      if (mDragKnob == i && mKnobGesture.fine()) {
        nvgBeginPath(vg);
        nvgArc(vg, cx, cy, r * 1.45f, -kPi / 2, -kPi / 2 + kPi * 0.5f, NVG_CW);
        nvgStrokeColor(vg, rgba(0xF5A524, 0.85f)); nvgStrokeWidth(vg, L(1.8f)); nvgStroke(vg);
      }
      // the silkscreen label: (v7 2.1.3) 10 px bold UPPERCASE #ECEFED on the one shared baseline
      // -- the kaos.bin soft-knob names (Gain, Bass...) print exactly like NOISE GATE / GAIN /
      // VOLUME / MASTER VOLUME, same size, same y offset below R_outer
      if (!label.empty() && label != "-") {
        std::string upLabel;
        upLabel.reserve(label.size());
        for (char ch : label) upLabel.push_back((char)std::toupper((unsigned char)ch));
        boldText(g, IText(10.f * s, IColor(255, 236, 239, 237), "Roboto-Regular", EAlign::Center, EVAlign::Top),
                 upLabel.c_str(), IRECT(cx - 70 * s, cy + r + L(8), cx + 70 * s, cy + r + L(30)), 0.3f * s);
      }
    }
  }

  // ---- the soft keys above the LCD + EXIT (v3.1 section 2.4) ----
  // All 4 top soft keys are clean, unlabeled dark-slate tactile caps (#282C2E): their labels live
  // in the crisp LCD top row directly beneath them (the guide's explicit note against printing the
  // tab text on the keys). A key lights with the pale-mint glow + #27E89E border whenever its
  // kaos.bin top soft-label is active/selected (st.lcd.softButtonOn). The open drawer's scrim
  // (layer control) rides over them; they stay drawn beneath it.
  for (int i = 0; i < 4; ++i) {
    const IRECT skr = rect(big ? big::kSoftKeys[i] : compact::kSoftKeys[i]);
    const bool on = st.lcd.softButtonOn[(size_t)i];
    DrawTouchPad(g, skr, nullptr, on ? 0.85f : 0.f, mPressed == 20 + i && mPressedKind == kHitPad, L(5), 0.f, true);
  }
  DrawTouchPad(g, rect(big ? big::kExit : compact::kExit), "EXIT",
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
    // (v6 3.2) the RIG cross: five identical 34 x 34 squares (4 px radius, 4 px gap) in
    // the stepped cross-shaped #1E4332 bezel with its 1px #C8D6CE border. The four direction pads
    // are dark-slate caps with crisp #ECEFED arrows; the centre cap is the same hardware cap
    // with crisp 9.5 px bold #ECEFED RIG text. TAP (78 x 66) right of it: the beat-LED pill.
    {
      const IRECT bez = rect(big::kRigPad);
      // the stepped bezel: a cross silhouette built from two overlapping rounded rects (the
      // vertical bar spans the N/S pads, the horizontal bar the W/E pads), the classic's plate
      auto bezShape = [&](float g) {
        nvgBeginPath(vg);
        nvgRoundedRect(vg, bez.L + L(33 + g), bez.T - L(g), L(64 - 2 * g), bez.H() + L(2 * g), L(6 + g));
        nvgRoundedRect(vg, bez.L - L(g), bez.T + L(37 + g), bez.W() + L(2 * g), L(38 - 2 * g), L(6 + g));
      };
      bezShape(1.f);   // the 1px silk outer border, then the #1E4332 plate
      nvgStrokeColor(vg, rgba(touch::kSilk, 0.85f)); nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
      bezShape(0.f);
      nvgFillPaint(vg, nvgLinearGradient(vg, 0, bez.T, 0, bez.B, rgba(green(0.33f, 0.28f)), rgba(green(0.30f, 0.22f))));
      nvgFill(vg);
      bezShape(-1.5f);
      nvgStrokeColor(vg, rgba(0x060707, 0.55f)); nvgStrokeWidth(vg, L(1.2f)); nvgStroke(vg);
      // the four direction pads: 36 x 36 slate caps with the pressed depression
      for (int k = 0; k < 4; ++k) {
        const IRECT pr = rect(big::kRigDirs[k]);
        DrawTouchPad(g, pr, nullptr, 0.f, mPressed == 81 && mPressedKind == kHitPad && mPressedDir == k,
                     L(4), 0.f, true);
        // the crisp #ECEFED arrow on the cap
        const float ax = pr.MW(), ay = pr.MH(), aw = L(7.5f), ah = L(4.5f);
        nvgBeginPath(vg);
        if (k == 0) { nvgMoveTo(vg, ax, ay - ah); nvgLineTo(vg, ax - aw, ay + ah); nvgLineTo(vg, ax + aw, ay + ah); }
        else if (k == 1) { nvgMoveTo(vg, ax, ay + ah); nvgLineTo(vg, ax - aw, ay - ah); nvgLineTo(vg, ax + aw, ay - ah); }
        else if (k == 2) { nvgMoveTo(vg, ax - aw, ay); nvgLineTo(vg, ax + aw, ay - ah); nvgLineTo(vg, ax + aw, ay + ah); }
        else { nvgMoveTo(vg, ax + aw, ay); nvgLineTo(vg, ax - aw, ay - ah); nvgLineTo(vg, ax - aw, ay + ah); }
        nvgClosePath(vg);
        nvgFillColor(vg, rgba(0xECEFED)); nvgFill(vg);
      }
      // the centre cap: (v6 3.2) the full 34 x 34 hardware cap, RIG at crisp 9.5 px bold
      const IRECT hub = rect(big::kRigHub);
      DrawTouchPad(g, hub, nullptr, 0.f, false, L(4), 0.f, false);
      boldText(g, IText(9.5f * s, IColor(255, 236, 239, 237), "Roboto-Regular", EAlign::Center, EVAlign::Middle),
               "RIG", hub, 0.3f * s);
      // the TAP key: the guide's 78 x 66 slate cap with the emerald halo that blinks at the rig's
      // tempo (ButtonLight(Tap) is the blink the engine already drives for the classic key).
      // (v5 user-B) the same 24 x 5 pill beat-LED as the small layout's TAP, centred near the
      // cap's top edge -- both layouts read the live BPM flash identically
      {
        const IRECT tr = rect(big::kTap);
        const float lit = mRack->ButtonLight(RackButton::Tap);
        DrawTouchPad(g, tr, "TAP", lit * 0.9f, mPressed == 80 && mPressedKind == kHitPad, L(6), 15.f * s, true);
        if (lit > 0) {   // the live halo ring around the lit cap
          nvgBeginPath(vg); nvgRoundedRect(vg, tr.L - L(2), tr.T - L(2), tr.W() + L(4), tr.H() + L(4), L(8));
          nvgStrokeColor(vg, nvgRGBAf(1, 1, 1, 0.30f + 0.45f * lit)); nvgStrokeWidth(vg, 1.8f); nvgStroke(vg);   // (v6 2.2) neutral white
        }
        // the beat LED pill: a 24 x 5 slot across the cap's upper band, blinking with the tempo
        const float pw = L(24), ph = L(5);
        const float px = tr.MW() - pw / 2, py = tr.T + tr.H() * 0.16f - ph / 2;
        fillRR(vg, px - L(1), py - L(1), pw + L(2), ph + L(2), ph, rgba(0x060707));
        fillRR(vg, px, py, pw, ph, ph / 2, lit > 0 ? nvgLerpRGBA(rgba(0x27E89E), nvgRGBf(1, 1, 1), 0.35f)
                                                   : rgba(0x182A22));
        if (lit > 0) {   // the pill's bloom while the beat is on
          nvgBeginPath(vg); nvgRoundedRect(vg, px - L(3), py - L(2), pw + L(6), ph + L(4), ph);
          nvgFillPaint(vg, nvgRadialGradient(vg, tr.MW(), py + ph / 2, ph, pw * 0.7f, rgba(touch::kHalo, 0.45f * lit), rgba(touch::kHalo, 0)));
          nvgFill(vg);
        }
      }
    }
  }

  // ---- the small layout's page bars / steppers / STORE / TAP / TOOLS ----
  if (!big) {
    // the page bars: slim keys of the same rubber as the pads, with a silk chevron.
    // (v5 2.2) the chevrons print in crisp silkscreen off-white #ECEFED -- the dark #141817
    // triangles vanished against the v4 dark-slate caps
    for (int side = 0; side < 2; ++side) {
      const IRECT pb = rect(side == 0 ? compact::kPageL : compact::kPageR);
      DrawTouchPad(g, pb, nullptr, 0.f, mPressed == (side == 0 ? 74 : 75) && mPressedKind == kHitPageBar, L(4), 0.f);
      const float tipX = pb.MW() + (side == 0 ? -L(4) : L(4));   // the chevron's point
      nvgBeginPath(vg);
      nvgMoveTo(vg, tipX, pb.MH());
      nvgLineTo(vg, tipX + (side == 0 ? L(8) : -L(8)), pb.MH() - L(7));
      nvgLineTo(vg, tipX + (side == 0 ? L(8) : -L(8)), pb.MH() + L(7));
      nvgClosePath(vg);
      nvgFillColor(vg, rgba(0xECEFED)); nvgFill(vg);
    }
    DrawTouchPad(g, rect(compact::kPrev), "< PREV", mPressed == 70 && mPressedKind == kHitPad ? 0.5f : 0.f,
                 mPressed == 70 && mPressedKind == kHitPad, L(5), 11.f * s);
    DrawTouchPad(g, rect(compact::kNext), "NEXT >", mPressed == 71 && mPressedKind == kHitPad ? 0.5f : 0.f,
                 mPressed == 71 && mPressedKind == kHitPad, L(5), 11.f * s);
    DrawTouchPad(g, rect(compact::kStore), "STORE", mPressed == 72 && mPressedKind == kHitPad ? 0.5f : 0.f,
                 mPressed == 72 && mPressedKind == kHitPad, L(5), 11.f * s);
    // the TAP pad: (v4 4.2 point 2) a rounded rectangle matching STORE / EXIT, with a horizontal
    // 24 x 5 pill beat-LED centred near its top edge
    {
      const IRECT tr = rect(compact::kTap);
      const float lit = mRack->ButtonLight(RackButton::Tap);
      DrawTouchPad(g, tr, "TAP", lit * 0.9f, mPressed == 80 && mPressedKind == kHitPad, L(6), 12.f * s, true);
      // the beat LED pill: a 24 x 5 slot across the cap's upper band, blinking with the tempo
      const float pw = L(24), ph = L(5);
      const float px = tr.MW() - pw / 2, py = tr.T + tr.H() * 0.18f - ph / 2;
      fillRR(vg, px - L(1), py - L(1), pw + L(2), ph + L(2), ph, rgba(0x060707));
      fillRR(vg, px, py, pw, ph, ph / 2, lit > 0 ? nvgLerpRGBA(rgba(0x27E89E), nvgRGBf(1, 1, 1), 0.35f)
                                                 : rgba(0x182A22));
      if (lit > 0) {   // the pill's bloom while the beat is on
        nvgBeginPath(vg); nvgRoundedRect(vg, px - L(3), py - L(2), pw + L(6), ph + L(4), ph);
        nvgFillPaint(vg, nvgRadialGradient(vg, tr.MW(), py + ph / 2, ph, pw * 0.7f, rgba(touch::kHalo, 0.45f * lit), rgba(touch::kHalo, 0)));
        nvgFill(vg);
      }
    }
    // the LCD window's under-frame, the same bezel the LCD control draws while attached. (v3.1
    // section 2.2) while the TOOLS drawer is open the LCD stays visible under the layer's scrim
    // (it never turns black), so this recess now only matters for the closed state.
    {
      const IRECT lr = LcdRect();
      const float f = L(5), i2 = L(2);
      shadow(vg, lr.L - f, lr.T - f, lr.W() + 2 * f, lr.H() + 2 * f, L(6), L(5), L(3), 0.6f);
      fillRR(vg, lr.L - f, lr.T - f, lr.W() + 2 * f, lr.H() + 2 * f, L(6), nvgLinearGradient(vg, 0, lr.T - f, 0, lr.B + f, rgba(0xF2F6F8), rgba(0xA4ABAF)));
      nvgBeginPath(vg); nvgRoundedRect(vg, lr.L - f + 0.5f, lr.T - f + 0.5f, lr.W() + 2 * f - 1, lr.H() + 2 * f - 1, L(6));
      nvgStrokeColor(vg, nvgRGBAf(0, 0, 0, 0.45f)); nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
      fillRR(vg, lr.L - i2, lr.T - i2, lr.W() + 2 * i2, lr.H() + 2 * i2, L(4), nvgLinearGradient(vg, 0, lr.T - i2, 0, lr.B + i2, rgba(0x3A3E41), rgba(0x6E7478)));
      fillRR(vg, lr.L, lr.T, lr.W(), lr.H(), L(4), rgba(0x141716));
    }
    // the TOOLS key (guide 6.2): the green group-key material, a translucent cap on the print
    {
      const IRECT tr = rect(compact::kTools);
      shadow(vg, tr.L, tr.T, tr.W(), tr.H(), L(6), L(3), L(2), 0.6f);
      fillRR(vg, tr.L, tr.T, tr.W(), tr.H(), L(6), nvgLinearGradient(vg, 0, tr.T, 0, tr.B,
               rgba(mToolsOpen ? green(0.55f, 0.42f) : green(0.34f, 0.38f)), rgba(mToolsOpen ? green(0.50f, 0.30f) : green(0.30f, 0.24f))));
      nvgBeginPath(vg); nvgRoundedRect(vg, tr.L + 0.5f, tr.T + 0.5f, tr.W() - 1, tr.H() - 1, L(6));
      nvgStrokePaint(vg, nvgLinearGradient(vg, 0, tr.T, 0, tr.B, nvgRGBAf(1, 1, 1, 0.45f), nvgRGBAf(1, 1, 1, 0.12f)));
      nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
      // a glossy line along the top edge
      fillRR(vg, tr.L + tr.W() * 0.06f, tr.T + tr.H() * 0.05f, tr.W() * 0.88f, std::max(1.2f, tr.H() * 0.06f), L(2),
             nvgRGBAf(1, 1, 1, mToolsOpen ? 0.5f : 0.3f));
      boldText(g, IText(14.f * s, IColor(255, 236, 237, 238), "Roboto-Regular", EAlign::Center, EVAlign::Middle),
               "TOOLS", IRECT(tr.L, tr.T, tr.R, tr.B), 0.3f * s);
    }
    // the drawer card itself moved to the TouchDrawerLayer (v3.1 section 2.2): the layer draws the
    // scrim + the card over the live panel and LCD, so the exposed left half of the screen keeps
    // showing the kaos.bin page under rgba(12,15,14,0.45) instead of turning black. The layer is
    // attached above the LCD (KernAmp::AttachTouchFrontEnd) and routes its taps back here.
  }

  // ---- telemetry strip (the status line's live text): the top chrome's right, aligned to the
  // gear -- the bottom band belongs to the knob labels (guide 6.3/6.4 give the bottom row's y to
  // the tone / soft knobs and their silkscreen). (v6 3.8) 10 px in #A8B5AE so the DSP load and
  // the OS status read clearly on small touch displays ----
  {
    const std::string line = mTouch->StatusLine();
    if (!line.empty()) {
      const float gearL = big ? big::kGearX : compact::kGearX;
      const float chromeH = big ? 42.f : 34.f;
      nvgSave(vg);
      nvgScissor(vg, X(360), Y(2), X(gearL - 12) - X(360), L(chromeH));
      g.DrawText(IText((big ? 11.5f : 10.f) * s, IColor(255, 168, 181, 174), "Roboto-Regular", EAlign::Far, EVAlign::Middle),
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
  mPressedDir = h.dir;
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
      else if (h.index == -4) { mToolsOpen = false; mToolsPressed = -1; }     // (v5 2.1) the header's X: close
      else if (h.index == -5) { /* (v5 2.1) the header's label: swallow, the drawer stays open */ }
      else if (h.index >= 0) {
        const int r = h.index / 4, c = h.index % 4;
        mToolsPressed = h.index;
        // rows 0-2: their RackButton; row 3: the +/-5% knob step (v3.1 4.1). Both through the
        // shared dispatch so the layer control routes identically.
        if (!DrawerKeyDispatch(r, c)) mToolsPressed = -1;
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
        const LayoutKnob* K = mLayout == Layout::Big ? big::kKnobs : compact::kKnobs;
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
  mPressedDir = -1;
  SetDirty(false);
}

void TouchPanelControl::OnMouseDblClick(float x, float y, const IMouseMod& mod) {
  const float dx = DX(x), dy = DY(y);
  const Hit h = hitTest(dx, dy);
  if (h.kind == kHitKnob) {
    // guide 5.4: a double-tap resets to the rig's value; bipolar soft knobs go to centre
    const LayoutKnob* K = mLayout == Layout::Big ? big::kKnobs : compact::kKnobs;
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
  const LayoutKnob* K = mLayout == Layout::Big ? big::kKnobs : compact::kKnobs;
  mTouch->QueueKnobTurn(K[h.index].id, d * (mod.S ? 0.002 : 0.02));   // as the classic panel's wheel
  SetDirty(false);
}

// ---- TouchDrawerLayer (v3.1 section 2.2) ------------------------------------------------------------

TouchDrawerLayer::TouchDrawerLayer(const IRECT& bounds, TouchPanelControl* chassis)
: IControl(bounds), mChassis(chassis) {
  SetTooltip("KernAmp tools drawer");
}

void TouchDrawerLayer::Draw(IGraphics& g) {
  // hidden until the chassis opens the drawer (the plugin / harness keeps this control synced with
  // the chassis's toolsOpen(); when closed it is out of the z-order and the mouse passes through)
  if (IsHidden() || !mChassis->toolsOpen()) return;
  NVGcontext* vg = (NVGcontext*)g.GetDrawContext();
  if (!vg) return;
  const IRECT b = mChassis->DrawerCardRect();
  const float s = b.W() / (compact::kDrawer.r - compact::kDrawer.l);   // the chassis's own scale
  auto L = [&](float v) { return v * s; };

  // the translucent dark backdrop over the WHOLE canvas (guide 6.2 / v3.1 2.2: rgba(12,15,14,0.45)),
  // painted after the chassis and the LCD drew, before the card: the live kaos.bin page stays
  // visible under it on the exposed left half
  nvgBeginPath(vg);
  nvgRect(vg, mRECT.L, mRECT.T, mRECT.W(), mRECT.H());
  nvgFillColor(vg, nvgRGBAf(12.f / 255.f, 15.f / 255.f, 14.f / 255.f, 0.45f));
  nvgFill(vg);

  // the card: the drawer's own material (as the closed chassis drew it)
  shadow(vg, b.L, b.T, b.W(), b.H(), L(8), L(8), L(4), 0.7f);
  fillRR(vg, b.L, b.T, b.W(), b.H(), L(8), nvgLinearGradient(vg, 0, b.T, 0, b.B, rgba(0x232625), rgba(0x1D201F)));
  strokeRR(vg, b.L, b.T, b.W(), b.H(), L(8), rgba(touch::kSilk, 0.6f), L(1.2f));
  // (v5 2.1) the dedicated header bar: a 38 px forest-green band across the card's top with a
  // 1 px #C8D6CE bottom separator, "TOOLS & QUICK ACTIONS" left-aligned in 11 px bold #ECEFED,
  // and the 30 x 30 X close key vertically centred at its right (4 px top/bottom margin) -- the
  // X lives in its own bar now, clear of the PASTE tile below it
  {
    const float hh = L(compact::kDrawerHeaderH);
    fillRR(vg, b.L + L(1.2f), b.T + L(1.2f), b.W() - L(2.4f), hh, L(7), nvgLinearGradient(vg, 0, b.T, 0, b.T + hh,
             rgba(green(0.34f, 0.42f)), rgba(green(0.30f, 0.26f))));
    nvgBeginPath(vg); nvgMoveTo(vg, b.L + L(1.2f), b.T + hh + L(1.2f)); nvgLineTo(vg, b.R - L(1.2f), b.T + hh + L(1.2f));
    nvgStrokeColor(vg, rgba(touch::kSilk, 0.9f)); nvgStrokeWidth(vg, L(1.f)); nvgStroke(vg);
    boldText(g, IText(11.f * s, IColor(255, 236, 239, 237), "Roboto-Regular", EAlign::Near, EVAlign::Middle),
             "TOOLS & QUICK ACTIONS", IRECT(b.L + L(12), b.T, b.R - L(56), b.T + hh), 0.3f * s);
    // the X key: 30 x 30, centred in the header's 4 px margins. mPressed == -3 is the X held down
    const Rect xrd = compact::DrawerXRect();
    const IRECT xr(b.L + (xrd.l - compact::kDrawer.l) * s, b.T + (xrd.t - compact::kDrawer.t) * s,
                   b.L + (xrd.r - compact::kDrawer.l) * s, b.T + (xrd.b - compact::kDrawer.t) * s);
    DrawTouchPad(g, xr, nullptr, 0.f, mPressed == -3, L(5), 0.f, true);
    const float xcx = xr.MW(), xcy = xr.MH(), xa = L(8.5f);
    nvgBeginPath(vg);   // the X glyph, two crisp silk strokes
    nvgMoveTo(vg, xcx - xa, xcy - xa); nvgLineTo(vg, xcx + xa, xcy + xa);
    nvgMoveTo(vg, xcx + xa, xcy - xa); nvgLineTo(vg, xcx - xa, xcy + xa);
    nvgStrokeColor(vg, rgba(0xECEFED)); nvgStrokeWidth(vg, L(2.f)); nvgLineCap(vg, NVG_ROUND); nvgStroke(vg);
    mXRect = xr;
  }
  // the 4 x 4 grid, 8 px below the header: 104 x 80 cells, 6 px gaps (v5 2.1 + the row-height
  // micro-fix), every row inside the card
  for (int r = 0; r < 4; ++r)
    for (int c = 0; c < 4; ++c) {
      const Rect cd = compact::DrawerCell(r, c);
      const IRECT cell(b.L + (cd.l - compact::kDrawer.l) * s, b.T + (cd.t - compact::kDrawer.t) * s,
                       b.L + (cd.r - compact::kDrawer.l) * s, b.T + (cd.b - compact::kDrawer.t) * s);
      const int bi = r * 4 + c;
      // (v4 4.3 point 2) the latched keys glow: ON/OFF while the rig is on, LOCK while locked --
      // the same ButtonLight the classic's hardware keys read
      float lit = 0.f;
      if (r == 0 && c == 0) lit = mChassis->DrawerKeyLatchedForDraw(0);
      else if (r == 0 && c == 1) lit = mChassis->DrawerKeyLatchedForDraw(1);
      DrawTouchPad(g, cell, compact::kDrawerRows[r][c], lit, mPressed == bi, L(6), 11.f);
    }
}

void TouchDrawerLayer::OnMouseDown(float x, float y, const IMouseMod& mod) {
  if (IsHidden() || !mChassis->toolsOpen()) return;
  // (v5 2.1) the X key first -- it sits in the header bar now, above the grid
  if (mXRect.Contains(x, y)) {
    mPressed = -3;
    mChassis->CloseTools();
    SetDirty(false);
    return;
  }
  int row = -1, col = -1;
  const bool inCard = mChassis->DrawerHitKey(x, y, row, col);
  if (inCard && row == -3) {   // the header's label area: swallow, the drawer stays open
    SetDirty(false);
    return;
  }
  if (inCard && row >= 0) {
    mPressed = row * 4 + col;
    mChassis->DrawerKeyDispatch(row, col);   // the chassis's own dispatch (menu keys close it)
    SetDirty(false);
    return;
  }
  // outside the card, or on the card but off the grid: dismiss (guide 6.2), nothing dispatched.
  // The TOOLS key itself is under the scrim; a second tap must still close the drawer -- the
  // chassis's own kHitTools path does exactly that, so route the tap through it.
  mChassis->OnMouseDown(x, y, mod);
  mPressed = -2;
  SetDirty(false);
}

void TouchDrawerLayer::OnMouseUp(float x, float y, const IMouseMod& mod) {
  // the dispatch already went out on the down (a tap on a drawer key); the up only clears the
  // pressed highlight, so a key's pulse reads even on the fastest tap
  mPressed = -1;
  SetDirty(false);
}

bool TouchDrawerLayer::IsDirty() {
  if (IsHidden() || !mChassis->toolsOpen()) return false;
  return IControl::IsDirty();
}

}  // namespace kernamp
