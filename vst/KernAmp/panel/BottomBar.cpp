// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// The utility strip under the rack panel, in the panel's own design language (panel/RackPanel.cpp):
// the chassis rail (powder coat, grain, machined seam), rubber keys in black sockets with the group
// name printed above them like the panel's silkscreen, and the status line as a recessed dark window.
// The drawing primitives are the panel's (shadow / fillRR / led, the same gradients and colours);
// they are kept local to this file so RackPanel.cpp stays untouched.
#include "BottomBar.h"

#include "nanovg.h"

#include <cmath>
#include <cstring>
#include <string>
#include <vector>

using namespace iplug;
using namespace iplug::igraphics;

namespace kernamp {

namespace {

constexpr float kPi = 3.14159265358979f;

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

// soft drop shadow under a rounded rect (NanoVG box gradient), as on the panel
void shadow(NVGcontext* vg, float x, float y, float w, float h, float r, float blur, float dy, float alpha) {
  NVGpaint p = nvgBoxGradient(vg, x, y + dy, w, h, r, blur, nvgRGBAf(0, 0, 0, alpha), nvgRGBAf(0, 0, 0, 0));
  nvgBeginPath(vg);
  nvgRect(vg, x - blur * 2, y - blur * 2 + dy, w + blur * 4, h + blur * 4);
  nvgFillPaint(vg, p);
  nvgFill(vg);
}

// an LED: a small domed lens, off milky grey, lit with a white-hot core and a soft bloom (the panel's led())
void led(NVGcontext* vg, float cx, float cy, float r, bool on, uint32_t rgb) {
  if (on) {
    NVGpaint glow = nvgRadialGradient(vg, cx, cy, r * 0.6f, r * 3.2f, rgba(rgb, 0.5f), rgba(rgb, 0.f));
    nvgBeginPath(vg); nvgCircle(vg, cx, cy, r * 3.2f); nvgFillPaint(vg, glow); nvgFill(vg);
    const NVGcolor base = nvgLerpRGBA(rgba(rgb), nvgRGBf(0, 0, 0), 0.45f);
    const NVGcolor hot = nvgLerpRGBA(base, nvgRGBf(1, 1, 1), 0.6f);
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

// the panel's faux bold: three passes with a small horizontal offset (only Roboto Regular is loaded)
void boldText(IGraphics& g, const IText& t, const char* s, const IRECT& r, float off) {
  g.DrawText(t, s, r.GetTranslated(-off, 0));
  g.DrawText(t, s, r.GetTranslated(off, 0));
  g.DrawText(t, s, r);
}

// the slow breathing of the first-run Import key / the "not configured" status text. 0..1, 2.6 s period
float breath() {
  static const auto t0 = std::chrono::steady_clock::now();
  const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  return 0.5f + 0.5f * (float)std::sin(2 * kPi * t / 2.6);
}

}  // namespace

// ---- shared drawing (also used by EffectButtonsView) ----------------------------------------------

void DrawSilkscreenLabel(IGraphics& g, const char* text, const IRECT& band, float size) {
  // tracked caps, centred in the band -- the panel's silkscreen print, small
  const IColor ink(232, 230, 231, 232);   // kPrint, only a little calmer
  const IText t(size, ink, "Roboto-Regular", EAlign::Center, EVAlign::Middle);
  const size_t n = strlen(text);
  if (!n) return;
  const float track = size * 0.14f;
  std::vector<float> w(n);
  float total = 0;
  for (size_t i = 0; i < n; ++i) {
    char ch[2] = {text[i], 0};
    if (text[i] == ' ') {
      w[i] = size * 0.4f;
    } else {
      IRECT m;
      g.MeasureText(t, ch, m);
      w[i] = m.W();
    }
    total += w[i] + track;
  }
  total -= track;
  float x = band.MW() - total / 2;
  for (size_t i = 0; i < n; ++i) {
    char ch[2] = {text[i], 0};
    if (ch[0] != ' ') g.DrawText(t, ch, IRECT(x, band.T, x + w[i] + track, band.B));
    x += w[i] + track;
  }
}

void DrawRubberKey(IGraphics& g, const IRECT& key, const char* label, float lit, bool pressed, float textSize) {
  NVGcontext* vg = (NVGcontext*)g.GetDrawContext();
  if (!vg) return;
  // design: a 21-unit-tall key face; every other measure is in those units
  const float s = key.H() / 21.f;
  const float x0 = key.L, y0 = key.T, w = key.W(), h = key.H();
  const float dy = pressed ? 0.8f * s : 0;   // the rubber key travels a little into its socket
  auto mix = [](uint32_t a, uint32_t c, float t) { return nvgLerpRGBA(rgba(a), rgba(c), t); };
  auto darken = [&](NVGcolor c) { return pressed ? nvgLerpRGBA(c, nvgRGBf(0, 0, 0), 0.14f) : c; };
  const float k = std::max(0.f, std::min(1.f, lit));

  // Socket: a black well a few units larger than the key, its rim catching a little light
  const float m = 3.6f * s, rs = 4.2f * s;
  shadow(vg, x0 - m, y0 - m, w + 2 * m, h + 2 * m, rs, 3 * s, 2 * s, 0.6f);
  fillRR(vg, x0 - m, y0 - m, w + 2 * m, h + 2 * m, rs, rgba(0x040404));
  nvgBeginPath(vg); nvgRoundedRect(vg, x0 - m + 0.5f, y0 - m + 0.5f, w + 2 * m - 1, h + 2 * m - 1, rs);
  nvgStrokePaint(vg, nvgLinearGradient(vg, 0, y0 - m, 0, y0 + h + m, nvgRGBAf(1, 1, 1, 0.10f), nvgRGBAf(1, 1, 1, 0.20f)));
  nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
  // backlight spilling into the gap between key and socket
  if (k > 0) {
    nvgBeginPath(vg); nvgRoundedRect(vg, x0 - m + 1, y0 - m + 1, w + 2 * m - 2, h + 2 * m - 2, rs);
    nvgFillPaint(vg, nvgBoxGradient(vg, x0, y0, w, h, 2.5f * s, 4 * s, nvgRGBAf(1, 1, 0.96f, 0.30f * k), nvgRGBAf(1, 1, 0.96f, 0)));
    nvgFill(vg);
  }
  const float x = x0, y = y0 + dy, r = 2.6f * s;
  // face: milky grey rubber when dark, near-white when the light behind it is on
  fillRR(vg, x, y, w, h, r, nvgLinearGradient(vg, 0, y, 0, y + h, darken(mix(0x8C908E, 0xFFFFFF, k)), darken(mix(0x6B6F6D, 0xF6F7F4, k))));
  // the rubber's rounded sides: darker towards the edge, most at the bottom
  fillRR(vg, x, y, w, h, r, nvgBoxGradient(vg, x + 1.8f * s, y + 1.4f * s, w - 3.6f * s, h - 3.8f * s, 2 * s, 3 * s,
                                           nvgRGBAf(0, 0, 0, 0), nvgRGBAf(0.05f, 0.06f, 0.06f, 0.22f + 0.2f * (1 - k))));
  // a glossy line along the top edge
  fillRR(vg, x + 1.5f * s, y + 0.7f * s, w - 3 * s, 1.6f * s, 0.8f * s, nvgRGBAf(1, 1, 1, 0.30f + 0.3f * k));
  nvgBeginPath(vg); nvgRoundedRect(vg, x + 0.5f, y + 0.5f, w - 1, h - 1, r);
  nvgStrokeColor(vg, nvgRGBAf(0, 0, 0, 0.6f)); nvgStrokeWidth(vg, 1.f); nvgStroke(vg);

  if (label)
    boldText(g, IText(textSize, IColor(255, 30, 32, 33), "Roboto-Regular", EAlign::Center, EVAlign::Middle),
             label, key, 0.35f * s);
}

void DrawKeyLed(IGraphics& g, float cx, float cy, float r, bool on, uint32_t rgb) {
  if (NVGcontext* vg = (NVGcontext*)g.GetDrawContext()) led(vg, cx, cy, r, on, rgb);
}

// ---- the chassis rail ------------------------------------------------------------------------------

ChassisBar::ChassisBar(const IRECT& bounds) : IControl(bounds) {}

void ChassisBar::Draw(IGraphics& g) {
  NVGcontext* vg = (NVGcontext*)g.GetDrawContext();
  if (!vg) return;
  if (vg != mVg) { mVg = vg; mGrainImg = -1; }
  const float s = mRECT.H() / 48.f;   // design: a 48-unit rail under the 392-unit panel

  // powder-coat texture, made once (the panel's fine isotropic speckle)
  if (mGrainImg < 0) {
    const int W = 256, H = 256;
    std::vector<uint8_t> px((size_t)W * H * 4);
    uint32_t seed = 0x7654321u;
    auto rnd = [&]() { seed = seed * 1664525u + 1013904223u; return (seed >> 8) / 16777216.f; };
    for (size_t i = 0; i < (size_t)W * H; ++i) {
      const float v = rnd();
      uint8_t* q = &px[i * 4];
      q[0] = q[1] = q[2] = v > 0.5f ? 255 : 0;
      q[3] = (uint8_t)(std::fabs(v - 0.5f) * 2 * 22.f);
    }
    mGrainImg = nvgCreateImageRGBA(vg, W, H, NVG_IMAGE_REPEATX | NVG_IMAGE_REPEATY | NVG_IMAGE_NEAREST, px.data());
  }

  // the rail: the panel's powder coat carried on below it, slightly darker (the chassis under the plate)
  nvgBeginPath(vg);
  nvgRoundedRectVarying(vg, mRECT.L, mRECT.T, mRECT.W(), mRECT.H(), 0, 0, 5 * s, 5 * s);
  nvgFillPaint(vg, nvgLinearGradient(vg, 0, mRECT.T, 0, mRECT.B, rgba(0x2C2D2F), rgba(0x232425)));
  nvgFill(vg);
  nvgBeginPath(vg);
  nvgRoundedRectVarying(vg, mRECT.L, mRECT.T, mRECT.W(), mRECT.H(), 0, 0, 5 * s, 5 * s);
  nvgFillPaint(vg, nvgImagePattern(vg, mRECT.L, mRECT.T, 128 * s, 128 * s, 0, mGrainImg, 1.f));
  nvgFill(vg);

  // the seam where the rail meets the faceplate: a dark joint, then a machined edge catching light,
  // then the plate's shadow softening onto the rail
  nvgBeginPath(vg); nvgRect(vg, mRECT.L, mRECT.T, mRECT.W(), 1.f);
  nvgFillColor(vg, nvgRGBAf(0, 0, 0, 0.55f)); nvgFill(vg);
  nvgBeginPath(vg); nvgRect(vg, mRECT.L, mRECT.T + 1.f, mRECT.W(), 1.4f * s);
  nvgFillPaint(vg, nvgLinearGradient(vg, 0, mRECT.T + 1.f, 0, mRECT.T + 1.f + 1.4f * s, nvgRGBAf(1, 1, 1, 0.12f), nvgRGBAf(1, 1, 1, 0)));
  nvgFill(vg);
  nvgBeginPath(vg);
  nvgRoundedRectVarying(vg, mRECT.L, mRECT.T, mRECT.W(), mRECT.H(), 0, 0, 5 * s, 5 * s);
  nvgFillPaint(vg, nvgBoxGradient(vg, mRECT.L, mRECT.T + 6 * s, mRECT.W(), mRECT.H(), 0, 7 * s, nvgRGBAf(0, 0, 0, 0.16f), nvgRGBAf(0, 0, 0, 0)));
  nvgFill(vg);
  // outer border, like the panel's plate
  nvgBeginPath(vg);
  nvgRoundedRectVarying(vg, mRECT.L + 0.5f, mRECT.T + 0.5f, mRECT.W() - 1, mRECT.H() - 1, 0, 0, 5 * s, 5 * s);
  nvgStrokePaint(vg, nvgLinearGradient(vg, 0, mRECT.T, 0, mRECT.B, nvgRGBAf(1, 1, 1, 0.10f), nvgRGBAf(0, 0, 0, 0.6f)));
  nvgStrokeWidth(vg, 1.5f);
  nvgStroke(vg);
}

// ---- a rack key ------------------------------------------------------------------------------------

PanelButtonControl::PanelButtonControl(const IRECT& bounds, IActionFunction aF, const char* label, const char* group)
: IVButtonControl(bounds, aF, label, DEFAULT_STYLE.WithShowLabel(false).WithShowValue(false)), mGroup(group ? group : "") {}

IRECT PanelButtonControl::KeyRect() const {
  // the key face: the lower 21 units of the cell, 2 up from the bottom so the socket stays inside the window
  return IRECT(mRECT.L, mRECT.B - 23.f, mRECT.R, mRECT.B - 2.f);
}

void PanelButtonControl::Draw(IGraphics& g) {
  const bool pressed = (bool)GetValue();
  // the backlight: steady when on, breathing when the key asks for attention (first run: the import)
  const float lit = mLit ? 1.f : (mEmphasis ? 0.30f + 0.55f * breath() : 0.f);
  DrawRubberKey(g, KeyRect(), GetLabelStr(), lit, pressed, 10.5f);
  if (!mGroup.empty())
    DrawSilkscreenLabel(g, mGroup.c_str(), IRECT(mRECT.L, mRECT.T, mRECT.R, mRECT.T + 13.f), 8.5f);
}

bool PanelButtonControl::IsHit(float x, float y) const { return KeyRect().GetPadded(3.f).Contains(x, y); }

bool PanelButtonControl::IsDirty() {
  if (mEmphasis) {
    const auto now = std::chrono::steady_clock::now();
    if (now - mLastPulse >= std::chrono::milliseconds(80)) { mLastPulse = now; SetDirty(false); }
  }
  return IVButtonControl::IsDirty();
}

void PanelButtonControl::SetEmphasis(bool on) { mEmphasis = on; }

// ---- the status window -----------------------------------------------------------------------------

StatusDisplayControl::StatusDisplayControl(const IRECT& bounds)
: ITextControl(bounds, "not configured",
               IText(12.f, IColor(255, 198, 205, 208), "Roboto-Regular", EAlign::Near, EVAlign::Middle)) {}

void StatusDisplayControl::Draw(IGraphics& g) {
  NVGcontext* vg = (NVGcontext*)g.GetDrawContext();
  if (!vg) return;
  const float s = mRECT.H() / 30.f;   // design: a 30-unit-tall window
  const float x = mRECT.L, y = mRECT.T, w = mRECT.W(), h = mRECT.H(), r = 4.f * s;

  // a dark recess in the rail, like the LCD's: shadowed from the top, a thin lit bottom rim
  shadow(vg, x, y, w, h, r, 3 * s, 2 * s, 0.55f);
  fillRR(vg, x, y, w, h, r, nvgLinearGradient(vg, 0, y, 0, y + h, rgba(0x101215), rgba(0x1A1D20)));
  fillRR(vg, x, y, w, h, r, nvgBoxGradient(vg, x, y, w, h, r, 6 * s, nvgRGBAf(0, 0, 0, 0), nvgRGBAf(0, 0, 0, 0.35f)));
  nvgBeginPath(vg); nvgRoundedRect(vg, x + 0.5f, y + 0.5f, w - 1, h - 1, r);
  nvgStrokePaint(vg, nvgLinearGradient(vg, 0, y, 0, y + h, nvgRGBAf(0, 0, 0, 0.7f), nvgRGBAf(1, 1, 1, 0.10f)));
  nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
  // a faint glass reflection over the top, as the LCD's
  nvgBeginPath(vg); nvgRect(vg, x, y, w, h * 0.45f);
  nvgFillPaint(vg, nvgLinearGradient(vg, 0, y, 0, y + h * 0.45f, nvgRGBAf(1, 1, 1, 0.05f), nvgRGBAf(1, 1, 1, 0)));
  nvgFill(vg);

  // the text: warm white; green when ready; breathing amber while not configured; amber on failure
  IText t = mText;
  float pulse = 1.f;
  switch (mTone) {
    case Tone::kReady:     t.mFGColor = IColor(255, 158, 212, 176); break;   // the panel's green, light enough to read
    case Tone::kAttention: t.mFGColor = IColor(255, 224, 186, 128); pulse = 0.72f + 0.28f * breath(); break;
    case Tone::kWarn:      t.mFGColor = IColor(255, 224, 168, 96); break;
    default: break;
  }
  if (pulse < 1.f) t.mFGColor = IColor((int)(255 * pulse), t.mFGColor.R, t.mFGColor.G, t.mFGColor.B);
  nvgSave(vg);
  nvgScissor(vg, x + 5.f, y, w - 9.f, h);   // long status lines clip to the window, like the LCD
  g.DrawText(t, mStr.Get(), IRECT(x + 6.f, y, x + w - 4.f, y + h));
  nvgRestore(vg);
}

bool StatusDisplayControl::IsDirty() {
  if (mTone == Tone::kAttention) {
    const auto now = std::chrono::steady_clock::now();
    if (now - mLastPulse >= std::chrono::milliseconds(80)) { mLastPulse = now; SetDirty(false); }
  }
  return ITextControl::IsDirty();
}

}  // namespace kernamp
