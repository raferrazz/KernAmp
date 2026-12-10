// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// PresetBrowserView: the DAW-style preset browser, drawn over the rack panel in the same
// design language as RigManagerView (the panel's dark glass list: header, search, rows,
// rubber-key actions). It shows the .kap files of the shared preset folder (PresetBank),
// one click loads a preset, and the keys along the header save the current state as a new
// preset, rename or delete the selected one.
//
// A/B compare: the two keys top right. A is the state as it was when the browser opened
// (the plugin keeps it, see KernAmp::ToggleAB); B is whatever is live now. Clicking a key
// swaps the live state for that slot's snapshot -- the same code path a project recall
// takes (UnserializeState), so what you hear is exactly what the slot holds. B is saved
// into the folder as "A-B (auto).kap" on the first swap (PresetBank::IsAutoSlot) so a
// crash between swaps cannot lose it; deleting that file from the list also works.
//
// Keys: up/down move and load, Esc closes. Shown over the rack panel.
//
// Threading: UI thread only.
#pragma once

#include "PresetBank.h"

#include "IControl.h"

#include <functional>
#include <string>
#include <vector>

namespace kernamp {

class PresetBrowserView final : public iplug::igraphics::IControl {
 public:
  // onSaveCurrent: the plugin serializes its state (SerializeState) and hands the chunk
  // over; the view does not need the plugin for loading either (onLoadPreset gets the
  // chunk and calls UnserializeState). Split out this way, the view has no plugin
  // dependency and can be unit-tested against PresetBank alone.
  using LoadFn = std::function<bool(const std::string& path)>;   // load a .kap file; true = applied
  using SaveFn = std::function<bool(std::string& name)>;          // save live state as <name>; may change name (see .cpp); true = saved

  PresetBrowserView(const iplug::igraphics::IRECT& bounds, LoadFn onLoad, SaveFn onSave,
                    std::function<void()> onClose);

  void Open(const std::string& currentPreset);   // rescans and shows; currentPreset: "" = none
  void Draw(iplug::igraphics::IGraphics& g) override;
  void OnMouseDown(float x, float y, const iplug::igraphics::IMouseMod& mod) override;
  void OnMouseWheel(float x, float y, const iplug::igraphics::IMouseMod& mod, float d) override;
  bool OnKeyDown(float x, float y, const iplug::IKeyPress& key) override;
  void OnTextEntryCompletion(const char* str, int valIdx) override;

 private:
  void refresh();
  void load(int row);
  void ensureVisible(int row);
  int visibleRows() const;
  iplug::igraphics::IRECT listRect() const;
  iplug::igraphics::IRECT searchRect() const;
  iplug::igraphics::IRECT closeRect() const;
  iplug::igraphics::IRECT saveRect() const;
  iplug::igraphics::IRECT renameRect() const;
  iplug::igraphics::IRECT deleteRect() const;
  void doSave();        // Save key: text entry, then SaveFn
  void doRename();      // Rename key: text entry, then PresetBank::Rename + rescan
  void doDelete();      // Delete key: no confirm (the file is not a rig; undo = save again)
  void promptText(const iplug::igraphics::IRECT& r, const char* current, int purpose);

  LoadFn m_onLoad;
  SaveFn m_onSave;
  std::function<void()> m_onClose;
  std::vector<PresetFile> m_rows;   // the .kap files, name order (broken files carry .error)
  std::string m_search;
  std::string m_current;            // the preset the plugin says is loaded ("" = none)
  std::string m_note;               // result of the last action, in the header
  int m_scroll = 0, m_sel = -1;
  int m_textPurpose = 0;            // 1 = search, 2 = save name, 3 = rename
  std::string m_lastDrawnCurrent;   // redraw when the loaded preset changed outside (A/B swap)
};

}  // namespace kernamp
