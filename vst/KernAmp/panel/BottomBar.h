// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// BottomBar: the utility strip under the rack panel (Import kaos.bin..., Rig..., the status line),
// drawn in the panel's own design language (panel/RackPanel.cpp): powder-coat chassis rail, rubber
// keys in black sockets with silkscreen micro-labels, a recessed status window. The controls keep
// their iPlug2 roles (IVButtonControl / ITextControl), so the existing call sites -- action
// functions, SetLabelStr, SetStr -- work unchanged.
#pragma once

#include "IControl.h"
#include "IControls.h"

#include <chrono>
#include <string>

namespace kernamp {

// The chassis rail: the powder-coat strip the utility controls sit on, drawn as a continuation of
// the panel's faceplate (same gradient family, grain, border; a machined seam where they meet).
class ChassisBar final : public iplug::igraphics::IControl {
 public:
  explicit ChassisBar(const iplug::igraphics::IRECT& bounds);
  void Draw(iplug::igraphics::IGraphics& g) override;

 private:
  void* mVg = nullptr;   // NanoVG context the grain texture belongs to
  int mGrainImg = -1;
};

// A rack key (the panel's SYSTEM / RIG / QUICK look): a rubber face in a black socket, the group
// name printed above it like the panel's silkscreen. `lit` lights the key warm white (Live: On,
// RM Link: On); `emphasis` makes the backlight breathe slowly, for the first-run Import key.
class PanelButtonControl final : public iplug::igraphics::IVButtonControl {
 public:
  PanelButtonControl(const iplug::igraphics::IRECT& bounds, iplug::igraphics::IActionFunction aF,
                     const char* label, const char* group);
  void Draw(iplug::igraphics::IGraphics& g) override;
  bool IsHit(float x, float y) const override;
  bool IsDirty() override;
  void SetLit(bool lit) { mLit = lit; }
  void SetEmphasis(bool on);   // first run: the Import key breathes until the firmware is in

 private:
  iplug::igraphics::IRECT KeyRect() const;
  std::chrono::steady_clock::time_point mLastPulse{};
  std::string mGroup;   // the silkscreen micro-label above the key (the group it belongs to)
  bool mLit = false, mEmphasis = false;
};

// The status line as a recessed dark window (the LCD's dark glass, small): neutral warm-white text,
// green when the engine is ready, breathing amber while not configured, amber on failure.
class StatusDisplayControl final : public iplug::igraphics::ITextControl {
 public:
  enum class Tone { kNeutral, kReady, kAttention, kWarn };
  explicit StatusDisplayControl(const iplug::igraphics::IRECT& bounds);
  void Draw(iplug::igraphics::IGraphics& g) override;
  bool IsDirty() override;
  void SetTone(Tone t) { mTone = t; }

 private:
  std::chrono::steady_clock::time_point mLastPulse{};
  Tone mTone = Tone::kNeutral;
};

// Shared drawing, also used by EffectButtonsView: one rubber key, one domed LED and one silkscreen
// micro-label, in the panel's design language. `key` is the key FACE; the socket is drawn around it.
// `lit` is the backlight, 0..1 (fractional = the breathing first-run state).
void DrawRubberKey(iplug::igraphics::IGraphics& g, const iplug::igraphics::IRECT& key,
                   const char* label, float lit, bool pressed, float textSize);
void DrawKeyLed(iplug::igraphics::IGraphics& g, float cx, float cy, float r, bool on, uint32_t rgb);
void DrawSilkscreenLabel(iplug::igraphics::IGraphics& g, const char* text,
                         const iplug::igraphics::IRECT& band, float size);

}  // namespace kernamp
