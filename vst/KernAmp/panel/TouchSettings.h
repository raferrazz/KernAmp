// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// TouchSettings: the touch layouts' settings overlay (guide section 6.1), full-screen modal opened
// by the top-right gear. It carries every control the classic bottom bar held (Import kaos.bin...,
// Segments..., Rig..., Rig Manager, Presets, DSP Info, Size, Live, RM Link, A/B, the Remote's
// effect buttons) plus the touch layout switch itself (Auto / Big / Small), arranged as guide 6.1
// sections: Firmware & Rig Storage / Audio Engine & Link / Touchscreen Display / Virtual Remote
// Footswitches / Status Telemetry. Backdrop: rgba(12,15,14,0.78) scrim, dismissed by an outside
// tap; the card is the chassis tone with a green header bar and a 1px silkscreen border.
//
// All buttons are >= 48 px tall (12 px gaps) for fingers; actions arrive as TouchHost calls, so
// the overlay holds no plugin state of its own.
#pragma once

#include "IControl.h"
#include "RackControls.h"

#include <algorithm>
#include <string>
#include <vector>

namespace kernamp {

class TouchSettingsOverlay final : public iplug::igraphics::IControl {
 public:
  // `bounds`: the whole canvas (the scrim covers it; the card centres in it)
  TouchSettingsOverlay(const iplug::igraphics::IRECT& bounds, TouchHost* host);
  ~TouchSettingsOverlay() override;

  void Open();
  void Close();
  bool IsOpen() const { return !IsHidden(); }

  void Draw(iplug::igraphics::IGraphics& g) override;
  void OnMouseDown(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  bool OnKeyDown(float x, float y, const iplug::IKeyPress& key) override;
  bool IsDirty() override;

 private:
  struct Section { std::string title; float y; float h; };
  struct Key { iplug::igraphics::IRECT r; int id; };   // hit rows built in Draw (RigManagerView's way)

  iplug::igraphics::IRECT cardRect() const;
  iplug::igraphics::IRECT closeRect() const;
  // a key row's geometry: section-local x, width, top
  iplug::igraphics::IRECT keyRect(float x, float w, float top) const;
  // the card's unit scale: the 680 x 460 reference shrinks proportionally on a small canvas, and
  // every internal metric (header 44, keys 48, gaps 12, pads 56, text sizes) scales with it, so
  // the five sections always fit inside the card (guide 6.1: "scaled proportionally")
  float UnitScale() const {
    const float uw = mRECT.W() * 0.94f / 680.f, uh = mRECT.H() * 0.92f / 460.f;
    return std::min(1.f, std::min(uw, uh));
  }

  TouchHost* mHost;
  bool mOpen = false;
  int mPressed = -1;   // key id while pressed
  std::vector<Key> mHits;
  // telemetry snapshot taken in IsDirty (the status line + DSP load string)
  std::string mTelemetry;
  // window-size presets (guide 6.1 section 3): w x h, dispatch = the host's Resize
  static constexpr int kNumSizes = 4;
};

}  // namespace kernamp
