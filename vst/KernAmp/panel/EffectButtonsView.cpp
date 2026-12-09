// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
#include "EffectButtonsView.h"

#include "BottomBar.h"
#include "IGraphics.h"

namespace kernamp {

using namespace iplug;
using namespace iplug::igraphics;

namespace {
const char* const kRoman[4] = {"I", "II", "III", "IIII"};
constexpr float kGap = 4.f;
}  // namespace

EffectButtonsView::EffectButtonsView(const IRECT& bounds, RackEngine& engine, std::function<void()> changed)
    : IControl(bounds), m_engine(engine), m_changed(std::move(changed)) {
  SetTooltip("Effect buttons I-IIII (CC 75-78). Right-click / Alt-click: assign (LCD: soft knobs pick targets, "
             "soft buttons Thru / Toggle, module keys add / remove a module, EXIT closes)");
}

IRECT EffectButtonsView::keyRect(int i) const {
  const float w = (mRECT.W() - 3 * kGap) / 4.f;
  const float l = mRECT.L + (float)i * (w + kGap);
  return IRECT(l, mRECT.T, l + w, mRECT.B);
}

int EffectButtonsView::keyAt(float x, float y) const {
  for (int i = 0; i < 4; ++i) if (keyRect(i).Contains(x, y)) return i;
  return -1;
}

void EffectButtonsView::Draw(IGraphics& g) {
  const int page = m_engine.EffectButtonPage();
  // the group's silkscreen label, like the other bottom-bar groups
  DrawSilkscreenLabel(g, "REMOTE", IRECT(mRECT.L, mRECT.T, mRECT.R, mRECT.T + 13.f), 8.5f);
  for (int i = 0; i < 4; ++i) {
    const IRECT cell = keyRect(i);
    // the key face: the lower part of the cell, as PanelButtonControl lays it out
    const IRECT face(cell.L, cell.B - 23.f, cell.R, cell.B - 2.f);
    const bool editing = page == i, down = m_down == i;
    DrawRubberKey(g, face, nullptr, editing ? 1.f : 0.f, down, 10.5f);
    const RackEngine::FxLed led = m_engine.EffectButtonLed(i);
    m_drawn[(size_t)i] = led;
    // a domed LED in the key face, like the panel's, with the target module's colour
    DrawKeyLed(g, face.L + 9.5f, face.MH(), 3.4f, led.on, led.rgb);
    g.DrawText(IText(10.5f, IColor(255, 30, 32, 33), "Roboto-Regular", EAlign::Center, EVAlign::Middle), kRoman[i],
               IRECT(face.L + 14.f, face.T, face.R - 3.f, face.B));
  }
  m_drawnPage = page;
}

bool EffectButtonsView::IsDirty() {
  if (IControl::IsDirty()) return true;
  if (m_engine.EffectButtonPage() != m_drawnPage) return true;
  for (int i = 0; i < 4; ++i) {
    const RackEngine::FxLed l = m_engine.EffectButtonLed(i);
    if (l.on != m_drawn[(size_t)i].on || l.rgb != m_drawn[(size_t)i].rgb) return true;
  }
  return false;
}

void EffectButtonsView::OnMouseDown(float x, float y, const IMouseMod& mod) {
  const int i = keyAt(x, y);
  if (i < 0) return;
  if (mod.R || mod.A || mod.C) {   // assignment page
    m_engine.OpenEffectButtonPage(i);
  } else {
    m_down = i;
    m_engine.EffectButton(i, true);
  }
  if (m_changed) m_changed();
  SetDirty(false);
}

void EffectButtonsView::OnMouseUp(float, float, const IMouseMod&) {
  if (m_down < 0) return;
  m_engine.EffectButton(m_down, false);
  m_down = -1;
  if (m_changed) m_changed();
  SetDirty(false);
}

}  // namespace kernamp
