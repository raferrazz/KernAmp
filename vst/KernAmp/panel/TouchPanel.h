// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// TouchPanel: the touchscreen front ends (the "kernamp_touchscreen_ui_implementation_guide.md"
// spec, 2026-12-10). One self-drawing iPlug2 control per layout -- Big Touchscreen (1600 x 900
// reference, window >= 1150 px) and Small Touchscreen (1024 x 600, below that) -- that draw
// whatever PanelState says and turn touch events into RackHost / TouchHost calls, exactly like
// RackPanel does for the classic rack panel. The physical controls are the same devices: the
// module pads dispatch the same RackButton NRPN events, the knobs the same RackKnob turns, the
// LCD is the same LcdRaster framebuffer the kaos.bin resources drive, so no firmware path is
// touched and rack_e2e's expectations keep holding.
//
// The layouts' geometry follows guide sections 6.3 / 6.4 (scale = width / reference), the visual
// tokens section 3 (chassis #262928, inlaid groups #1E4332, silkscreen #C8D6CE, tactile pads
// #EAEFED idle / #D8F5EA + #27E89E halo lit, LCD #B8C7BC on #1C241F) and the gesture state
// machines sections 5.1 - 5.4 (deferred-focus module pads, axis-locked LCD scrub / swipe,
// hybrid touch knobs with a 0.25x horizontal fine-tune gear, 40 Hz NRPN coalescing).
//
// No iPlug2 drawing is done in the header; the .cpp holds all NanoVG drawing (as RackPanel.cpp
// does) so the tests and the engine stay linkable without a graphics backend.
#pragma once

#include "IControl.h"
#include "LcdRaster.h"
#include "RackControls.h"

#include <array>
#include <chrono>
#include <cmath>
#include <string>

namespace kernamp {

// The window-width breakpoint between the two touch layouts (guide section 4: "Auto" layout mode).
inline constexpr float kTouchBreakpointPx = 1150.f;

// Big layout's reference canvas; all its coordinates scale by width / 1600 (guide 6.3).
inline constexpr float kBigW = 1600.f, kBigH = 900.f;
// Small layout's reference canvas; scales by width / 1024 (guide 6.4).
inline constexpr float kSmallW = 1024.f, kSmallH = 600.f;

// Visual tokens (guide section 3), one place for both layouts.
namespace touch {
inline constexpr uint32_t kChassis = 0x262928;       // base + procedural fine grain
inline constexpr uint32_t kGroupFill = 0x1E4332;    // STOMPS / STACK / EFFECTS / TOOLS panels
inline constexpr uint32_t kGroupBevel = 0x244F3B;   // subtle bevel of the inlaid panels
inline constexpr uint32_t kSilk = 0xC8D6CE;          // silkscreen borders, labels, tick marks
// (v6 2.2) the three-tier neutral monochrome hierarchy -- the classic rack's industrial grey /
// white hardware caps, zero green hue on any button face or border:
//   Tier 1 inactive:      #26292B recessed slate, #2E3235 top bevel -> #202325 bottom, #C8CECC label
//   Tier 2 engaged (ON):  #6E7372 brushed neutral grey, 1px #A8AEAC metallic rim, #FFFFFF label
//   Tier 3 focused/latch: #ECEFED crisp backlit cool-white, 1.5px #FFFFFF border + soft white halo,
//                         #141817 deep charcoal label
// Kemper forest-green #1E4332 stays ONLY on inlaid chassis panels / bezels and the TOOLS +
// Settings headers -- never on a button face or border.
inline constexpr uint32_t kPadIdle = 0x26292B;       // tactile pads, idle (neutral recessed slate)
inline constexpr uint32_t kPadIdleHi = 0x2E3235;     // the slate gradient's top end
inline constexpr uint32_t kPadIdleLo = 0x202325;     // the slate gradient's bottom end
inline constexpr uint32_t kPadBevel = 0x121414;      // the idle cap's recessed slot edge
inline constexpr uint32_t kPadSlot = 0x121414;       // the recessed 1px slot around the cap
inline constexpr uint32_t kPadInk = 0xB8C0BE;        // crisp neutral off-white pad text (v7 2.1.5)
inline constexpr uint32_t kPadLit = 0xECEFED;       // focused: crisp backlit cool-white
inline constexpr uint32_t kPadLitInk = 0x141817;    // focused: deep charcoal bold text
inline constexpr uint32_t kPadOn = 0x7E8482;       // engaged (ON): brighter neutral grey (v7 2.1.5)
inline constexpr uint32_t kPadOnHi = 0x868C8A;      // engaged cap gradient top
inline constexpr uint32_t kPadOnLo = 0x747977;      // engaged cap gradient bottom
inline constexpr uint32_t kPadOnBevel = 0xB8C0BE;  // engaged: the subtle top bevel (v7 2.1.5)
inline constexpr uint32_t kPadOnRim = 0xA8AEAC;     // engaged: 1px crisp metallic rim
inline constexpr uint32_t kHalo = 0x27E89E;         // lit collar LEDs / category LEDs (never a border)
inline constexpr uint32_t kKnobLo = 0x7C8280;        // radial brushed silver, dark end
inline constexpr uint32_t kKnobHi = 0xB4BAB8;       // radial brushed silver, light end
inline constexpr uint32_t kLedOff = 0x18221E;        // collar LED, unlit
inline constexpr uint32_t kLcdBack = 0xB8C7BC;      // monochrome LCD backlight
inline constexpr uint32_t kLcdInk = 0x1C241F;       // LCD "ink" (slider track outline / fill)
inline constexpr uint32_t kLcdBezel = 0x141716;     // recessed bezel around the LCD
inline constexpr uint32_t kLedDead = 0x3A403E;      // a module LED with no state
// (v3.1 sections 2.1 / 2.4 / 3.3) the dark-slate tactile cap: the unlabeled soft keys, the big TAP
// key and the RIG cross's direction pads -- the guide's #282C2E "dark-slate beveled tactile cap"
inline constexpr uint32_t kCapSlate = 0x282C2E;
}  // namespace touch

// (v6 2.1) The knob's unified sweep math -- ONE frame shared by the pointer needle and the 13
// LED dots so they can never disagree. In screen coordinates (+X right, +Y down):
//   theta_deg(normVal) = 135 + 270 * normVal
// which sweeps 7:30 o'clock (135deg, normVal 0) clockwise through 12:00 (270deg, 0.5) to
// 4:30 (405deg == 45deg, 1.0) -- exactly the classic's -135..+135 dial in a wrap-free range.
// The LED dots sit at theta_deg(i / 12) for i = 0..12 (i.e. 135 + i * 22.5), so dot 6 is
// 12:00 top-dead-center. Illumination span:
//   unipolar:  i = 0 .. litIdx,      litIdx = round(normVal * 12)  (the arc ends at the needle)
//   bipolar:   i = min(6, litIdx) .. max(6, litIdx)  (0.0 lights only the 12:00 dot)
inline float knobThetaDeg(double normVal) { return 135.f + 270.f * (float)normVal; }
inline int knobLitIdx(double normVal) {
  const double vv = std::max(0.0, std::min(1.0, normVal));
  return (int)std::lround(vv * 12.0);
}
inline bool knobLedLit(int i, double normVal, bool bipolar) {
  const int litIdx = knobLitIdx(normVal);
  if (bipolar) return i >= std::min(6, litIdx) && i <= std::max(6, litIdx);
  return i <= litIdx && normVal > 0.001;
}

// The touch LCD window: the same LcdRaster framebuffer as RackPanel's, at the touch layouts' own
// placement and scale, plus the touch overlay (top soft buttons, vertical slider bay over bound
// parameters, flanking page bars) and the axis-locked gesture handling of guide 5.3.
// (v3.1 section 2.3) the slider bay is the SMALL layout's only: the big one has the 94 px rotary
// soft knobs directly below the LCD, so its bay is suppressed outright.
class TouchLcdControl final : public iplug::igraphics::IControl {
 public:
  // `big`: geometry family of the parent layout (the LCD's own box comes in `bounds` already scaled).
  TouchLcdControl(const iplug::igraphics::IRECT& bounds, RackHost* rack, TouchHost* touch, bool big);
  ~TouchLcdControl() override;

  void Draw(iplug::igraphics::IGraphics& g) override;
  void OnMouseDown(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseDrag(float x, float y, float dX, float dY, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseUp(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseDblClick(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  bool IsDirty() override;

 public:
  // the 4 vertical slider tracks' geometry inside the LCD, in this control's pixels; the top
  // soft-key band's box, same units (the touch dispatch and the harness both use them). Both
  // follow the 416 x 96 framebuffer's own bands (LcdRaster::kH rows), so they scale with the LCD
  // box on either layout and never cross the page title.
  struct Track { float cx, top, bottom; };
  Track track(int col) const;
  iplug::igraphics::IRECT softKeyRect(int i) const;
  // (harness) whether the slider bay is suppressed for the current screen: the offscreen render
  // harness asserts the guide's rule (never over lists / the tuner / dialogs / the home page)
  bool slidersHiddenForNonParameterScreenForTest() const { return !slidersActive(); }
  // (harness, v3.1 section 2.3) the big layout never draws the bay at all
  bool slidersSuppressedForBigLayoutForTest() const { return mBig; }

 private:

 private:
  // guide 5.3: which bottom column a point is in (-1 = none), in this control's pixels
  int columnAt(float x) const;
  // guide 5.3 point 1: the current page has bound parameters (never lists / tuner / dialogs)
  bool slidersActive() const;
  // the slider fill level of a column (0..1): the soft knob's live value
  float sliderLevel(int col) const;

  RackHost* mRack;
  TouchHost* mTouch;
  bool mBig;

  void* mVg = nullptr;          // NanoVG context the textures belong to
  int mLcdImg = -1;
  uint32_t mLcdRev = 0xFFFFFFFF;
  LcdRaster mLcd;
  std::vector<uint8_t> mLcdTex;
  bool mGrainReady = false;

  // guide 5.3 axis-lock state
  enum class Axis { None, VerticalScrub, HorizontalSwipe };
  Axis mAxis = Axis::None;
  int mDownPos[2] = {0, 0};
  int mScrubCol = -1;
  // the value at scrub start, for relative turns through QueueKnobTurn (absolute mapping on the bar)
  double mScrubStart = 0.0;
  // the bar's visual while scrubbing (guide 5.1: 0 ms visual latency; the NRPN rides the 40 Hz queue):
  // >= 0 only while a column is being scrubbed, Draw prefers it over the model's value
  double mScrubVisual = -1.0;
};

// One tactile pad (the guide's "tactile pads"): mode keys, STORE, EXIT, the module pads. Idle it is
// #EAEFED with #181C1B bold text; the active mode / focused module glows #D8F5EA with a #27E89E halo.
// Drawing is shared with the group headers and the tools drawer (Draw functions below).
// (v3.1 section 2.4) `slate = true` tunes the sheen depth of the shared hardware cap.
// (v5 2.5) `silverLit = 1.f` renders a lit pad as the ENGAGED-module cap instead of the mint
// fill: brighter brushed silver #8C9692, the #27E89E border glow, dark #141817 label -- the
// three-state hierarchy Off #2A2E30 / On #8C9692 / Focused #DCF7EA on one recipe.
void DrawTouchPad(iplug::igraphics::IGraphics& g, const iplug::igraphics::IRECT& r,
                  const char* label, float lit, bool pressed, float radius, float textSize,
                  bool slate = false, float silverLit = 0.f);

// The module pad's dual-gesture state machine of guide 5.2, as a small reusable object: the module
// pads of both layouts hold one. Deferred focus: OnMouseDown records and sends nothing; a vertical
// flick >= 14 px or a double-tap toggles the module's ON/OFF without changing the LCD page; a plain
// tap (up within 14 px) focuses the module. A 120 ms LED pulse follows a bypass toggle.
class ModulePadGestures {
 public:
  // returns 0 = nothing, 1 = focus the module, 2 = toggle its on/off (the caller plays the pulse)
  int Down(float x, float y);
  int Drag(float x, float y);
  int DblClick(float x, float y);
  int Up(float x, float y);
  bool pressed() const { return mPressed; }
  // the 120 ms post-toggle pulse, 1 -> 0; the caller feeds now() and draws the LED at this level
  float pulse(std::chrono::steady_clock::time_point now) const;

 private:
  int mDownPos[2] = {0, 0};
  bool mGestureHandled = false, mPressed = false;
  std::chrono::steady_clock::time_point mDownTime{}, mPulseUntil{};
};

// The hybrid touch knob of guide 5.4: vertical drag = value (200 px = 0..1), > 45 px of horizontal
// offset engages the 0.25x fine gear, double-tap = reset (bipolar params to the rig's value via
// KnobReset). Visuals update on every drag event; outbound turns go through QueueKnobTurn (40 Hz).
class TouchKnobGestures {
 public:
  // returns true while dragging (the caller redraws the collar each event)
  bool Down(float x, float y);
  bool Drag(float x, float y, float& delta01);   // delta01 out: the turn to queue / apply
  bool Up(float x, float y);
  // fine-tune state for the collar's hint arc
  float horizOffset() const { return mHoriz; }
  bool fine() const { return mHoriz > 45.f; }

 private:
  float mDownX = 0.f, mLastY = 0.f, mHoriz = 0.f, mScale = 1.f;
  bool mDown = false;
};

// The touch chassis: one control drawing both layouts. Everything on it -- the mode stack, the
// signal-chain pads, the group headers, the knobs, the utilities, the meters, the TOOLS drawer, the
// telemetry strip -- is hit-tested and drawn here, in the layout's design space. Attach with
// kCtrlTouchPanel; the plugin hides it when the classic layout is on (and vice versa).
class TouchPanelControl final : public iplug::igraphics::IControl {
 public:
  enum class Layout { Big, Small };

  TouchPanelControl(const iplug::igraphics::IRECT& bounds, RackHost* rack, TouchHost* touch);
  ~TouchPanelControl() override;

  void Draw(iplug::igraphics::IGraphics& g) override;
  void OnMouseDown(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseDrag(float x, float y, float dX, float dY, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseUp(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseDblClick(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseWheel(float x, float y, const iplug::igraphics::IMouseMod& mod, float d) override;
  bool IsDirty() override;
  void OnResize() override;

  // the LCD sub-control sits on top of this panel's LCD window (the plugin attaches it separately
  // with kCtrlTouchLcd so both controls receive their own events)
  iplug::igraphics::IRECT LcdRect() const;
  // (0.2.0, guide 6.2) while the small layout's TOOLS drawer is open it is modal: the plugin asks
  // this in OnIdle and makes the LCD window ignore mouse, so the taps that close the drawer (it
  // covers part of the LCD) fall through to this control instead of the LCD's
  bool toolsOpen() const { return mToolsOpen; }
  // (v3.1 section 2.2) the drawer rides a layer control of its own (TouchDrawerLayer, attached on
  // top of the LCD): the chassis keeps the drawer's state and hit-test, the layer draws the scrim +
  // the card over the live panel and eats every tap. These are the layer's seam: the card's
  // geometry and the dispatch of one of its 16 keys.
  struct DrawerKey { iplug::igraphics::IRECT r; int row; int col; };
  bool DrawerHitKey(float x, float y, int& row, int& col) const;   // canvas pixels -> grid cell
  iplug::igraphics::IRECT DrawerCardRect() const;                  // the card, canvas pixels
  // the dispatch of a drawer key (true when the drawer closes with it). Rows 0-2 fire their
  // RackButton; row 3 steps Noise Gate / Rig Volume by +/-5% through QueueKnobTurn (v3.1 4.1).
  bool DrawerKeyDispatch(int row, int col);
  // (v4 4.3) the latched state a drawer tile shows: index 0 = ON/OFF (the rig running), 1 = LOCK
  float DrawerKeyLatchedForDraw(int which) const;
  // (v4 micro-fix 4) close the drawer programmatically (the layer's X key)
  void CloseTools() { mToolsOpen = false; mToolsPressed = -1; }

 private:
  // -- layout tables (design units of the owning reference; see the .cpp) --
  struct PadDef { float x, y, w, h; const char* label; };
  struct KnobDef { float cx, cy, d; const char* label; };

  // A hit, resolved in the active layout's design space (see the .cpp for the order). `kind` is the
  // HitKind of the .cpp: pad / knob / ladder / page bar / header / tools / chrome.
  struct Hit { int kind = 0; int index = -1; int knob = 0; int button = 0; int dir = -1; };
  Hit hitTest(float x, float y) const;   // takes design units (X()/Y() already inverted)

  float S() const { return mRECT.W() / (mLayout == Layout::Big ? kBigW : kSmallW); }
  // design (x, y) of the active reference (1600 x 900 / 1024 x 600) -> canvas pixels. The layout
  // scales by width only (guide 6.3/6.4: "Scale all coordinates linearly by width / reference");
  // the window's height follows the reference's aspect (KernAmp constrains the editor to it).
  float X(float x) const { return mRECT.L + x * S(); }
  float Y(float y) const { return mRECT.T + y * S(); }
  // canvas pixels -> design units (the inverse, for hit testing)
  float DX(float px) const { return (px - mRECT.L) / S(); }
  float DY(float py) const { return (py - mRECT.T) / S(); }

  Layout mLayout = Layout::Small;
  RackHost* mRack;
  TouchHost* mTouch;
  int mPressed = -1;             // hit-test index being pressed
  int mPressedKind = 0;          // 1 pad, 2 knob, 3 meter ladder, 4 page bar
  int mPressedDir = -1;          // (the RIG cross) which direction pad, 0 N .. 3 E
  // the drag targets
  int mDragKnob = -1;
  TouchKnobGestures mKnobGesture;
  // module pads (11) and their gesture state
  std::array<ModulePadGestures, 11> mPadGestures;
  std::array<float, 11> mPadLitDraw{};
  // flick bookkeeping
  float mWheelAccum = 0.f;
  // TOOLS drawer (small layout only, guide 6.2): the state stays here (the chassis keeps the TOOLS
  // key and its own outside-tap dismissal), the card is drawn by the TouchDrawerLayer above
  bool mToolsOpen = false;
  int mToolsPressed = -1;        // row * 4 + col while a drawer key is pressed
  // meters: the peak-hold copy the host's atomics fed (IsDirty polls at the UI rate)
  float mInPeakDb = -120.f, mOutPeakDb = -120.f;
  bool mInClip = false, mOutClip = false;
  bool mGrainReady = false;
  void* mVg = nullptr;
  int mGrainImg = -1;
};

// (v3.1 section 2.2) The TOOLS drawer's modal layer: a full-canvas control the plugin attaches on
// top of the LCD (after it, so above it in the z-order), which turns the drawer from "the chassis
// hides the LCD and draws a dark recess" into the guide's model -- the panel and the live
// kaos.bin framebuffer stay visible under a translucent scrim, the card slides over the right half,
// and every tap on the layer either hits a drawer key or dismisses the drawer (guide 6.2: an
// outside tap closes). The chassis keeps the drawer's state (mToolsOpen) and its hit-test, so the
// layer is drawing + event routing only, and the harness can drive it exactly like the plugin.
class TouchDrawerLayer final : public iplug::igraphics::IControl {
 public:
  // `bounds`: the whole canvas; `chassis` owns the drawer's state and geometry
  TouchDrawerLayer(const iplug::igraphics::IRECT& bounds, TouchPanelControl* chassis);

  void Draw(iplug::igraphics::IGraphics& g) override;
  void OnMouseDown(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseUp(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  bool IsDirty() override;

 private:
  TouchPanelControl* mChassis;
  int mPressed = -1;   // row * 4 + col while a key is pressed (-2 = outside, -3 = the X key)
  iplug::igraphics::IRECT mXRect;   // (v4) the X close key's hit rect, canvas pixels
};

}  // namespace kernamp
