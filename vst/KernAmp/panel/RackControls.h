// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// RackControls: the rack panel's physical controls and the interface the drawing control talks to.
// No iPlug2 dependency, so the plugin, RackEngine and the headless tests share it.
#pragma once

#include "PanelModel.h"

// (0.2.0) only a declaration: RackControls stays free of the iPlug2 dependency (the plugin, RackEngine
// and the headless tests share this file); TouchHost's size menu needs the control only as a pointer.
namespace iplug { namespace igraphics { class IControl; } }

namespace kernamp {

enum class RackKnob : int {
  NoiseGate, MasterVolume, Type, Browse, Gain, Volume, DelayFeedback, DelayMix, ReverbTime, ReverbMix,
  Soft1, Soft2, Soft3, Soft4, Count
};

enum class RackButton : int {
  Input, StompA, StompB, StompC, StompD, Stomps, Amp, Eq, Cab, Stack, X, Mod, Delay, Reverb, Effects, Output,
  Soft1, Soft2, Soft3, Soft4, System, Rig, Quick, Store, Undo, Redo, Exit, OnOff, Lock, Copy, Paste,
  PageLeft, PageRight, Tap, RigUp, RigDown, RigLeft, RigRight, Count
};

// What the panel needs from the plugin. UI thread only.
class RackHost {
 public:
  virtual ~RackHost() = default;
  virtual const PanelState& Panel() const = 0;
  virtual double KnobValue(RackKnob k) const = 0;          // 0..1 (endless knobs: ignored)
  virtual void KnobMoved(RackKnob k, double delta) = 0;    // delta in full-scale units
  virtual void KnobReset(RackKnob k) = 0;                   // double-click: back to the rig's value (RackEngine::ResetKnob)
  virtual void ButtonPressed(RackButton b) = 0;
  // Key backlight, 0 (dark) .. 1 (lit). On the device a key is lit when its function is available in
  // the current state; TAP flashes on the beat.
  virtual float ButtonLight(RackButton b) const = 0;
  virtual int Mode() const = 0;                            // 0 off,1 tuner,2 browser,3 perform,4 profiler
  virtual void SetMode(int mode) = 0;
};

// (0.2.0, the touch UI) What the touch layouts additionally need from the plugin, beyond RackHost:
// the actions that live outside the rack panel itself (they are the bottom bar's / the settings
// overlay's on the classic front end), the live telemetry the touch layouts draw inline, and the
// touch-panel side of the 40 Hz NRPN throttle (KernAmp flushes the coalesced queue in OnIdle).
// UI thread only. KernAmp implements this; the offscreen render harness supplies a demo source.
class TouchHost {
 public:
  virtual ~TouchHost() = default;
  // -- relocated bottom-bar actions (the gear overlay's sections / the TOOLS drawer) --
  virtual void ImportKaosClicked() = 0;      // "Import kaos.bin..."
  virtual void ChooseSegmentsClicked() = 0;  // "Segments..."
  virtual void LoadRigClicked() = 0;         // "Load Rig (.kipr/.krig)..."
  virtual void ToggleRigManager() = 0;        // the rig list over the panel
  virtual void TogglePresets() = 0;           // the preset browser over the panel
  virtual void ToggleDspInfo() = 0;           // the DSP info page over the panel
  virtual void ToggleLiveMode() = 0;          // Live mode (2.9 / 4.4 ms)
  virtual bool LiveModeOn() const = 0;
  virtual void ToggleRmLink() = 0;            // Rig Manager network device on / off (this instance)
  virtual bool RmLinkOn() const = 0;
  virtual void ToggleAB() = 0;                // A/B compare: swap the live slot
  virtual bool ABLiveIsA() const = 0;
  virtual void ShowSizeMenu(iplug::igraphics::IControl* caller) = 0;   // the window-size menu at the caller
  // -- the layout switch itself --
  // layout: -1 = the classic rack panel + bottom bar; 0 = touch, auto (>= 1150 px -> Big);
  // 1 = touch, Big; 2 = touch, Small. Persisted (config.json uiLayout + uiTouchLayout).
  virtual void SetTouchLayout(int layout) = 0;
  virtual int TouchLayout() const = 0;
  // -- the window-size presets (guide 6.1 section 3): resize the editor window, as the Size menu --
  virtual void ResizeWindow(int w, int h) = 0;
  // (v3.1 section 4.2) the window-size preset currently applied (0 x 0 = none / a manual resize):
  // the settings overlay lights the matching preset key
  virtual void CurrentWindowSize(int& w, int& h) const = 0;
  // -- the Remote's effect buttons (the classic bottom bar's I-IIII): press = true / false ----
  virtual void EffectButton(int index, bool press) = 0;
  // (v3.1 section 4.2) whether a Remote effect button's LED is on (its assignment is active) --
  // the settings overlay's virtual footswitches take the emerald active highlight from it
  virtual bool EffectButtonLit(int index) const = 0;
  // -- telemetry the touch chassis draws in its chrome / telemetry strip --
  virtual std::string StatusLine() const = 0;     // the classic status window's text, live
  virtual bool EngineReady() const = 0;
  // the module whose page is open on the LCD (kernamp::Module id; Module::Count = the home page):
  // the touch pads' steady "focused" glow
  virtual int OpenModuleId() const = 0;
  virtual bool FirmwareImported() const = 0;      // first run: the import key breathes
  // -- meters (audio thread -> atomics -> these read the UI copy) --
  virtual void InLevelDb(float& peak, bool& clip) const = 0;    // input, dBFS peak + clip since last read
  virtual void OutLevelDb(float& peak, bool& clip) const = 0;   // output, same
  // -- the 40 Hz NRPN coalescing (guide 5.1): the control updates visuals on every drag event, but
  // these queue the outbound turn at most every 25 ms (the plugin's OnIdle flushes) and push the
  // final value on mouse-up, so a 120 Hz touch drag cannot flood the DSP's write queue.
  virtual void QueueKnobTurn(RackKnob k, double delta) = 0;
  virtual void FlushQueuedKnobTurns() = 0;
  // -- the module pads' flick / double-tap (guide 5.2): toggle a slot's bypass without opening it.
  // `padLabel` is the pad's own name ("A", "AMP", ...) for the value popup.
  virtual void ToggleModuleBypass(Module m, const char* padLabel) = 0;
  // -- the gear (the touch chrome): the settings overlay, the touch counterpart of Ctrl+,
  virtual void OpenSettings() = 0;
};

}  // namespace kernamp
