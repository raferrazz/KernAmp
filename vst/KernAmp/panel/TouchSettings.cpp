// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// The settings overlay's drawing and dispatch (see TouchSettings.h). Geometry per guide 6.1: a
// 680 x 460 card (scaled down proportionally on a small canvas), every key >= 48 px tall, 12 px
// gaps, the sections stacked with their silkscreen titles.
#include "TouchSettings.h"

#include "nanovg.h"

#include <algorithm>
#include <cmath>
#include <cstring>

using namespace iplug;
using namespace iplug::igraphics;

namespace kernamp {
namespace {

constexpr float kPi = 3.14159265358979f;

NVGcolor rgba(uint32_t rgb, float a = 1.f) {
  return nvgRGBAf(((rgb >> 16) & 255) / 255.f, ((rgb >> 8) & 255) / 255.f, (rgb & 255) / 255.f, a);
}

void fillRR(NVGcontext* vg, float x, float y, float w, float h, float r, NVGcolor c) {
  nvgBeginPath(vg); nvgRoundedRect(vg, x, y, w, h, r); nvgFillColor(vg, c); nvgFill(vg);
}

void fillRR(NVGcontext* vg, float x, float y, float w, float h, float r, NVGpaint p) {
  nvgBeginPath(vg); nvgRoundedRect(vg, x, y, w, h, r); nvgFillPaint(vg, p); nvgFill(vg);
}

void strokeRR(NVGcontext* vg, float x, float y, float w, float h, float r, NVGcolor c, float width) {
  nvgBeginPath(vg); nvgRoundedRect(vg, x, y, w, h, r); nvgStrokeColor(vg, c); nvgStrokeWidth(vg, width); nvgStroke(vg);
}

void boldText(IGraphics& g, const IText& t, const char* s, const IRECT& r, float off) {
  g.DrawText(t, s, r.GetTranslated(-off, 0));
  g.DrawText(t, s, r.GetTranslated(off, 0));
  g.DrawText(t, s, r);
}

// The key ids (hit rows built in Draw, consumed in OnMouseDown)
enum {
  kKeyClose = 1,
  // Firmware & Rig Storage
  kKeyImport, kKeySegments, kKeyLoadRig, kKeyRigMgr, kKeyPresets,
  // Audio Engine & Link
  kKeyLive, kKeyRmLink, kKeyDspInfo,
  // Touchscreen Display
  kKeyLayoutAuto, kKeyLayoutBig, kKeyLayoutSmall,
  kKeySize1600, kKeySize1280, kKeySize1024, kKeySize800,
  // Virtual Remote Footswitches: 4 pads (kKeyFxBase + 0..3; the gap keeps them clear of the
  // other ids, which sit below 100)
  kKeyFxBase = 100,
  // (classic switch)
  kKeyClassic = 200,
};

const char* const kLayoutNames[3] = {"AUTO", "BIG TOUCH", "SMALL TOUCH"};
const char* const kFxRoman[4] = {"I", "II", "III", "IIII"};

}  // namespace

TouchSettingsOverlay::TouchSettingsOverlay(const IRECT& bounds, TouchHost* host)
: IControl(bounds), mHost(host) {
  Hide(true);
  SetTooltip("KernAmp host & engine settings");
}

TouchSettingsOverlay::~TouchSettingsOverlay() = default;

void TouchSettingsOverlay::Open() {
  Hide(false);
  mTelemetry = mHost->StatusLine();
  SetDirty(false);
}

void TouchSettingsOverlay::Close() {
  Hide(true);
  SetDirty(false);
}

IRECT TouchSettingsOverlay::cardRect() const {
  // guide 6.1: 680 x 460, centred; scaled down proportionally when the canvas is smaller. All
  // internal metrics (header, keys, pads, text sizes) scale by the same unit, so the card always
  // holds its five sections whatever the window size (guide 6.1: "scaled proportionally").
  const float u = UnitScale();
  const float cw = 680.f * u, ch = 460.f * u;
  return IRECT(mRECT.MW() - cw / 2, mRECT.MH() - ch / 2, mRECT.MW() + cw / 2, mRECT.MH() + ch / 2);
}

IRECT TouchSettingsOverlay::closeRect() const {
  const IRECT c = cardRect();
  const float u = UnitScale();
  // (v4 4.3) the 36 x 36 close key centred inside the 52 px green header (y 8..44), flush with
  // the card's right inset
  return IRECT(c.R - 12.f * u - 36.f * u, c.T + 8.f * u, c.R - 12.f * u, c.T + 44.f * u);
}

IRECT TouchSettingsOverlay::keyRect(float x, float w, float top) const {
  const IRECT c = cardRect();
  const float u = UnitScale();
  const float keyH = 48.f * u;   // guide 6.1: every key >= 48 px (scaled with the card)
  return IRECT(c.L + 14.f * u + x, top, c.L + 14.f * u + x + w, top + keyH);
}

void TouchSettingsOverlay::Draw(IGraphics& g) {
  if (IsHidden()) return;   // hidden controls are not asked to draw either, but be explicit
  NVGcontext* vg = (NVGcontext*)g.GetDrawContext();
  if (!vg) return;
  mHits.clear();

  // ---- scrim: rgba(12, 15, 14, 0.78), full canvas (guide 6.1) ----
  nvgBeginPath(vg);
  nvgRect(vg, mRECT.L, mRECT.T, mRECT.W(), mRECT.H());
  nvgFillColor(vg, rgba(0x0C0F0E, 0.78f));
  nvgFill(vg);

  const IRECT c = cardRect();
  const float u = UnitScale();
  // (v6 3.7) the left column's vertical gaps trimmed from 12 px to 9 px so DSP Info (row 5)
  // keeps a clean 8 px margin above the bottom telemetry strip, matching the right column's
  // bottom margin under the Remote footswitches
  const float keyH = 48.f * u, gap = 9.f * u, margin = 14.f * u;
  const float headerH = 52.f * u;   // (v4 4.3) the 36 px X + 8 px headroom, centred: y 8..44
  auto rowY = [&](int row) { return c.T + headerH + 20.f * u + row * (keyH + gap); };

  // ---- the card: chassis tone + grain-quiet fill, green header, silkscreen border ----
  {
    NVGpaint card = nvgLinearGradient(vg, 0, c.T, 0, c.B, rgba(0x2A2D2C), rgba(0x222524));
    fillRR(vg, c.L, c.T, c.W(), c.H(), 10.f * u, card);
    strokeRR(vg, c.L + 0.5f, c.T + 0.5f, c.W() - 1, c.H() - 1, 10.f * u, rgba(0xC8D6CE, 0.9f), 1.f);
    // header bar (guide 6.1: #1E4332; v4 4.3: 52 px tall so the 36 px X never overhangs it)
    fillRR(vg, c.L, c.T, c.W(), headerH, 10.f * u, rgba(0x1E4332));
    fillRR(vg, c.L, c.T + headerH / 2, c.W(), headerH / 2, 0.f, rgba(0x1E4332));   // square off the header's bottom
    strokeRR(vg, c.L, c.T + headerH - 0.5f, c.W(), 1.f, 0.f, rgba(0x27E89E, 0.35f), 1.f);
    boldText(g, IText(15.f * u, IColor(255, 220, 240, 228), "Roboto-Regular", EAlign::Center, EVAlign::Middle),
             "KERNAMP HOST & ENGINE SETTINGS", IRECT(c.L, c.T, c.R, c.T + headerH), 0.4f * u);
    // the close key: 36 x 36 (v4 4.3), centred inside the 52 px header's right (y 8..44)
    const IRECT x = closeRect();
    fillRR(vg, x.L, x.T, x.W(), x.H(), 7.f * u, rgba(mPressed == kKeyClose ? 0xECEFED : 0x181C1B, 0.92f));   // (v6 2.2) neutral press
    strokeRR(vg, x.L, x.T, x.W(), x.H(), 7.f * u, rgba(0xC8D6CE, 0.8f), 1.f);
    boldText(g, IText(14.f * u, IColor(255, 234, 239, 237), "Roboto-Regular", EAlign::Center, EVAlign::Middle),
             "X", x, 0.4f * u);
    mHits.push_back({x, kKeyClose});
  }

  // a key: the touch panel's hardware cap, with the pressed state and an optional lit state.
  // (v6 2.2) the three-tier neutral monochrome hierarchy: the dark-slate cap with #C8CECC
  // silkscreen idle; the engaged key takes the brushed neutral grey #6E7372 with its 1px
  // #A8AEAC metallic rim; the ACTIVE latch (the lit toggle: layout segment, size preset,
  // engine on, Remote pad) takes the crisp backlit #ECEFED with the 1.5px #FFFFFF border and
  // the soft white halo -- deep-charcoal bold text. Zero green on any face or border.
  auto key = [&](const IRECT& r, const char* label, int id, float lit, float textOverride = -1.f) {
    float ts = textOverride > 0 ? textOverride : 12.5f * u;
    const bool pressed = mPressed == id;
    if (lit > 0.f) {
      nvgBeginPath(vg); nvgRoundedRect(vg, r.L - 2.f * u, r.T - 2.f * u, r.W() + 4.f * u, r.H() + 4.f * u, 7.f * u);
      nvgFillPaint(vg, nvgBoxGradient(vg, r.L - 2.f * u, r.T - 2.f * u, r.W() + 4.f * u, r.H() + 4.f * u, 7.f * u, 4.f * u,
               nvgRGBAf(235.f / 255.f, 242.f / 255.f, 239.f / 255.f, 0.45f), nvgRGBAf(235.f / 255.f, 242.f / 255.f, 239.f / 255.f, 0)));
      nvgFill(vg);
      fillRR(vg, r.L, r.T, r.W(), r.H(), 6.f * u, rgba(0xECEFED, 0.97f));
      strokeRR(vg, r.L, r.T, r.W(), r.H(), 6.f * u, nvgRGBAf(1, 1, 1, 0.9f), 1.5f * u);
    } else {
      // the dark-slate cap: #2E3235 -> #202325 gradient, recessed #121414 slot
      fillRR(vg, r.L - 1.f * u, r.T - 1.f * u, r.W() + 2.f * u, r.H() + 2.f * u, 7.f * u, rgba(0x121414));
      fillRR(vg, r.L, r.T, r.W(), r.H(), 6.f * u, nvgLinearGradient(vg, 0, r.T, 0, r.B,
               rgba(pressed ? 0x3A4044 : 0x2E3235), rgba(pressed ? 0x2C3033 : 0x202325)));
      nvgBeginPath(vg); nvgRoundedRect(vg, r.L + 0.75f, r.T + 0.75f, r.W() - 1.5f, r.H() - 1.5f, 5.5f * u);
      nvgStrokePaint(vg, nvgLinearGradient(vg, 0, r.T, 0, r.T + r.H() * 0.45f, rgba(0x121414, 0.9f), rgba(0x121414, 0.f)));
      nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
    }
    boldText(g, IText(ts, lit > 0.f ? IColor(255, 20, 24, 23) : IColor(255, 200, 206, 204),
             "Roboto-Regular", EAlign::Center, EVAlign::Middle),
             label, r, 0.3f * u);
    mHits.push_back({r, id});
  };
  auto sectionTitle = [&](const char* t, float leftX, float top) {
    // single-pass (the 3-pass faux bold ghosts at this size); `leftX` is the column's left edge --
    // the label must start there, not at the card's edge, or the right column's title overprints
    // the left column's (same y, same EAlign::Near)
    g.DrawText(IText(11.5f * u, IColor(255, 175, 212, 186), "Roboto-Regular", EAlign::Near, EVAlign::Top),
               t, IRECT(leftX, top, c.R - margin, top + 18.f * u));
  };

  // ---- the sections (guide 6.1), two columns ----
  const float colW = (c.W() - 3 * margin) / 2.f;
  const float col1 = 0.f, col2 = colW + margin;
  const float lh = 30.f * u;   // a layout toggle row's height (the 3-way segmented control)

  // 1. Firmware & Rig Storage (left column): rows 0..3
  {
    sectionTitle("FIRMWARE & RIG STORAGE", c.L + margin, c.T + headerH + 5.f * u);
    key(keyRect(col1, colW, rowY(0)), "Import kaos.bin...", kKeyImport, mHost->FirmwareImported() ? 0.f : 0.35f);
    key(keyRect(col1, colW, rowY(1)), "Segments...", kKeySegments, 0.f);
    key(keyRect(col1, colW, rowY(2)), "Load Rig (.kipr/.krig)...", kKeyLoadRig, 0.f);
    key(keyRect(col1, colW * 0.48f, rowY(3)), "Rig Manager", kKeyRigMgr, 0.f);
    key(keyRect(col1 + colW * 0.52f, colW * 0.48f, rowY(3)), "Presets", kKeyPresets, 0.f);
  }

  // 2. Audio Engine & Link (left column, below): rows 4..5
  {
    key(keyRect(col1, colW * 0.48f, rowY(4)), mHost->LiveModeOn() ? "Live: ON" : "Live: OFF", kKeyLive, mHost->LiveModeOn() ? 1.f : 0.f);
    key(keyRect(col1 + colW * 0.52f, colW * 0.48f, rowY(4)), mHost->RmLinkOn() ? "RM Link: ON" : "RM Link: OFF", kKeyRmLink, mHost->RmLinkOn() ? 1.f : 0.f);
    key(keyRect(col1, colW, rowY(5)), "DSP Info", kKeyDspInfo, 0.f);
  }

  // 3. Touchscreen Display (right column): the layout switch (3 segments) + size presets + the
  // classic switch. Laid out top-down with its own cursor so nothing reaches the remote section
  // (the rowY() grid above belongs to the left column's six rows).
  {
    const float sx = c.L + margin + col2;
    float y = c.T + headerH + 5.f * u;   // the section title band, clear of the header's edge
    sectionTitle("TOUCHSCREEN DISPLAY", sx, y);
    y += 20.f * u;                  // the 3-way layout switch
    const int layout = mHost->TouchLayout();
    const char* const names[3] = {"AUTO", "BIG", "SMALL"};
    const float segW = colW / 3.f;
    for (int i = 0; i < 3; ++i) {
      const IRECT r(sx + i * segW, y, sx + (i + 1) * segW, y + lh);
      const bool on = layout == i;
      // (v6 2.2) the active segment: the Tier 3 neutral latch -- crisp backlit #ECEFED with the
      // 1.5 px pure-white border and the soft white halo; the idle segments: the neutral
      // recessed-slate cap -- one hardware family with every other key
      if (on) {
        nvgBeginPath(vg); nvgRoundedRect(vg, r.L - 2.f * u, r.T - 2.f * u, r.W() + 4.f * u, r.H() + 4.f * u, 7.f * u);
        nvgFillPaint(vg, nvgBoxGradient(vg, r.L - 2.f * u, r.T - 2.f * u, r.W() + 4.f * u, r.H() + 4.f * u, 7.f * u, 4.f * u,
                 nvgRGBAf(235.f / 255.f, 242.f / 255.f, 239.f / 255.f, 0.45f), nvgRGBAf(235.f / 255.f, 242.f / 255.f, 239.f / 255.f, 0)));
        nvgFill(vg);
        fillRR(vg, r.L, r.T, r.W(), r.H(), 6.f * u, rgba(0xECEFED, 0.97f));
        strokeRR(vg, r.L, r.T, r.W(), r.H(), 6.f * u, nvgRGBAf(1, 1, 1, 0.9f), 1.5f * u);
      } else {
        fillRR(vg, r.L - 1.f * u, r.T - 1.f * u, r.W() + 2.f * u, r.H() + 2.f * u, 7.f * u, rgba(0x121414));
        fillRR(vg, r.L, r.T, r.W(), r.H(), 6.f * u, nvgLinearGradient(vg, 0, r.T, 0, r.B,
                 rgba(mPressed == kKeyLayoutAuto + i ? 0x3A4044 : 0x2E3235), rgba(0x202325)));
        nvgBeginPath(vg); nvgRoundedRect(vg, r.L + 0.75f, r.T + 0.75f, r.W() - 1.5f, r.H() - 1.5f, 5.5f * u);
        nvgStrokePaint(vg, nvgLinearGradient(vg, 0, r.T, 0, r.T + r.H() * 0.45f, rgba(0x121414, 0.9f), rgba(0x121414, 0.f)));
        nvgStrokeWidth(vg, 1.f); nvgStroke(vg);
      }
      boldText(g, IText(11.5f * u, on ? IColor(255, 20, 24, 23) : IColor(255, 236, 239, 237),
               "Roboto-Regular", EAlign::Center, EVAlign::Middle),
               names[i], r, 0.3f * u);
      mHits.push_back({r, kKeyLayoutAuto + i});
    }
    y += lh + 2.f * u;
    g.DrawText(IText(9.f * u, IColor(255, 160, 200, 175), "Roboto-Regular", EAlign::Near, EVAlign::Middle),
               "Auto: big >= 1150 px window width, small below", IRECT(sx, y, sx + colW, y + 14.f * u));
    y += 14.f * u + 8.f * u;
    // Window Size presets (guide 6.1 section 3): 1600x900, 1280x800, 1024x600, 800x480.
    // (v5 2.3) the preset the window currently carries takes the active highlight -- compared
    // with a +/-4 px tolerance, so a window the host rounds a hair still reads its preset
    const char* const sizes[kNumSizes] = {"1600 x 900", "1280 x 800", "1024 x 600", "800 x 480"};
    const int sizeWh[kNumSizes] = {1600, 1280, 1024, 800};
    const int sizeHh[kNumSizes] = {900, 800, 600, 480};
    int curW = 0, curH = 0;
    mHost->CurrentWindowSize(curW, curH);
    for (int i = 0; i < kNumSizes; ++i) {
      const IRECT r(sx + (i % 2) * (colW / 2.f), y + (i / 2) * (lh + 6.f * u),
                    sx + (i % 2 + 1) * (colW / 2.f), y + (i / 2) * (lh + 6.f * u) + lh);
      const bool active = std::abs(curW - sizeWh[i]) <= 4 && std::abs(curH - sizeHh[i]) <= 4;
      key(r, sizes[i], kKeySize1600 + i, active ? 1.f : 0.f, 11.5f * u);
    }
    y += 2 * lh + 6.f * u + 10.f * u;
    // the classic switch: how to get the rack panel back
    key(keyRect(col2, colW, y), "Classic front panel (rack)", kKeyClassic, 0.f);
    y += keyH + 2.f * u;
    g.DrawText(IText(9.f * u, IColor(255, 160, 200, 175), "Roboto-Regular", EAlign::Near, EVAlign::Top),
               "Switch back to the classic rack panel + bottom bar; the settings and sizes stay.",
               IRECT(sx, y, sx + colW, y + 16.f * u));
  }

  // 4. Virtual Remote Footswitches (right column, above the telemetry): 4 square pads.
  // (v7 2.3.1, self-check iter 1) the pads now land on the SAME bottom baseline as DSP Info in
  // the left column: their bottom edge sits 12 px above the telemetry strip (the strip's own
  // inner margin), within 1 px of DSP Info's bottom -- both columns read as one balanced card
  {
    const float pw = 56.f * u, pg = 10.f * u;
    const float sx = c.L + margin + col2;
    const float totalW = 4 * pw + 3 * pg;
    const float startX = sx + (colW - totalW) / 2.f;
    const float rowTop = c.B - 44.f * u - 12.f * u - pw;   // pads bottom = strip top - 12u
    sectionTitle("VIRTUAL REMOTE FOOTSWITCHES", sx, rowTop - 18.f * u);
    for (int i = 0; i < 4; ++i) {
      const IRECT r(startX + i * (pw + pg), rowTop, startX + i * (pw + pg) + pw, rowTop + pw);
      // (v3.1 4.2) the engaged footswitch takes the emerald active highlight (its LED is on)
      key(r, kFxRoman[i], kKeyFxBase + i, mHost->EffectButtonLit(i) ? 1.f : 0.f, 15.f * u);
    }
  }

  // 5. Status Telemetry (bottom strip): live text
  {
    const IRECT strip(c.L + margin, c.B - 44.f * u, c.R - margin, c.B - 12.f * u);
    fillRR(vg, strip.L, strip.T, strip.W(), strip.H(), 6.f * u, rgba(0x101312));
    strokeRR(vg, strip.L, strip.T, strip.W(), strip.H(), 6.f * u, rgba(0xC8D6CE, 0.45f), 1.f);
    if (mTelemetry.empty()) mTelemetry = mHost->StatusLine();
    nvgSave(vg);
    nvgScissor(vg, strip.L + 8.f * u, strip.T, strip.W() - 16.f * u, strip.H());
    g.DrawText(IText(12.f * u, mHost->EngineReady() ? IColor(255, 158, 212, 176) : IColor(255, 224, 186, 128),
               "Roboto-Regular", EAlign::Near, EVAlign::Middle),
               mTelemetry.c_str(), IRECT(strip.L + 10.f * u, strip.T, strip.R - 10.f * u, strip.B));
    nvgRestore(vg);
  }
}

void TouchSettingsOverlay::OnMouseDown(float x, float y, const IMouseMod& mod) {
  // the scrim: an outside-the-card tap dismisses (guide 6.1)
  if (!cardRect().Contains(x, y)) {
    Close();
    SetDirty(false);
    return;
  }
  for (const Key& k : mHits)
    if (k.r.Contains(x, y)) {
      mPressed = k.id;
      switch (k.id) {
        case kKeyClose:      Close(); break;
        case kKeyImport:     mHost->ImportKaosClicked(); break;
        case kKeySegments:   mHost->ChooseSegmentsClicked(); break;
        case kKeyLoadRig:    mHost->LoadRigClicked(); break;
        case kKeyRigMgr:     mHost->ToggleRigManager(); Close(); break;
        case kKeyPresets:    mHost->TogglePresets(); Close(); break;
        case kKeyDspInfo:    mHost->ToggleDspInfo(); Close(); break;
        case kKeyLive:       mHost->ToggleLiveMode(); break;
        case kKeyRmLink:     mHost->ToggleRmLink(); break;
        case kKeyLayoutAuto: case kKeyLayoutBig: case kKeyLayoutSmall:
          mHost->SetTouchLayout(k.id - kKeyLayoutAuto); break;
        case kKeySize1600:   mHost->ResizeWindow(1600, 900); break;
        case kKeySize1280:   mHost->ResizeWindow(1280, 800); break;
        case kKeySize1024:   mHost->ResizeWindow(1024, 600); break;
        case kKeySize800:    mHost->ResizeWindow(800, 480); break;
        case kKeyFxBase + 0: case kKeyFxBase + 1: case kKeyFxBase + 2: case kKeyFxBase + 3:
          mHost->EffectButton(k.id - kKeyFxBase, true); break;
        case kKeyClassic:    mHost->SetTouchLayout(-1); break;   // -1 = the classic front end
        default: break;
      }
      SetDirty(false);
      return;
    }
  mPressed = -1;
  SetDirty(false);
}

bool TouchSettingsOverlay::OnKeyDown(float x, float y, const IKeyPress& key) {
  if (key.VK == kVK_ESCAPE) {
    Close();
    SetDirty(false);
    return true;
  }
  return false;
}

bool TouchSettingsOverlay::IsDirty() {
  if (IsHidden()) return false;   // a hidden control is never drawn
  // live telemetry: refresh the strip a couple of times a second (AppSettingsView's cadence)
  const std::string t = mHost->StatusLine();
  if (t != mTelemetry) { mTelemetry = t; return true; }
  return IControl::IsDirty();
}

}  // namespace kernamp
