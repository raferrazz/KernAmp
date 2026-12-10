// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// PresetBank: the plugin's own preset files (.kap), the DAW-style preset browser's backend.
//
// A .kap file is EXACTLY a project state chunk (KernAmp::SerializeState, the "ZPH2" v4 layout:
// magic, version, rig path, panel edits, the parameters). One format everywhere: what a host
// saves with the project, what the browser saves to disk, and what the A/B slots hold -- so a
// preset that loads in a project also loads as a preset, with no conversion layer to drift.
//
// The files live next to the plugin's config (KernAmpConfig::GetConfigPath's folder):
//   .../KernAmp/Presets/<name>.kap
// Every instance shares the folder (like the config and the imported firmware). The bank is
// re-scanned from disk on each browser open, so two instances see each other's saves.
//
// Host integration: the plugin's IPluginBase preset bank (what a VST3/CLAP host shows in its
// preset menu) is built from the same folder at startup -- MakePresetFromChunk per .kap file,
// in name order, plus the empty "Init" slot. kNumPresets in KernAmp.h sizes that bank.
//
// Threading: UI thread only (file IO + the plugin's SerializeState/UnserializeState, which are
// UI-thread calls in every wrapper: VST3 setState and CLAP stateLoad run before the UI opens or
// on the main thread; nothing here is called from ProcessBlock).
#pragma once

#include <string>
#include <vector>

namespace iplug {
class IByteChunk;
}

namespace kernamp {

// The largest .kap we read (the rig path is a few hundred chars, 11 params, the edit list is
// capped below). A preset larger than this is corrupt or hostile; the bank skips it.
constexpr int kKapMaxBytes = 64 * 1024;

// A preset as the browser sees it: the file's name (without .kap) and its bytes.
struct PresetFile {
  std::string name;   // "Clean Lead" (the file "Clean Lead.kap")
  std::string path;   // .../KernAmp/Presets/Clean Lead.kap
  std::string error;  // "" when the file read fine; otherwise why it was skipped
};

class PresetBank {
 public:
  // The folder the .kap files live in (created on first Save; scanning does not create it).
  static std::string Folder();

  // All .kap files in the folder, sorted by name (case-insensitive) then by byte order, with a
  // stable tiebreak. Files that cannot be read (or fail the size cap) are listed with .error
  // set, so the browser can show them as broken instead of hiding them.
  static std::vector<PresetFile> Scan();

  // Read one .kap into `chunk`. False (and .error set) if it does not exist, cannot be read,
  // is empty or is larger than kKapMaxBytes. The chunk is only filled on success.
  static bool Read(const std::string& path, iplug::IByteChunk& chunk, std::string& error);

  // Write `chunk` as <folder>/<name>.kap. Returns the written path, "" on failure (error set).
  // Refuses names that are empty, contain path separators or are just dots, so a preset name
  // can never escape the folder (the browser's text entry feeds this directly).
  static std::string Save(const std::string& name, const iplug::IByteChunk& chunk, std::string& error);

  // Delete / rename a .kap file. False (error set) when the file does not exist or the OS
  // refuses; rename refuses target names like Save does and refuses to overwrite an existing
  // preset (the browser asks first, so a silent clobber cannot happen behind its back).
  static bool Remove(const std::string& name, std::string& error);
  static bool Rename(const std::string& oldName, const std::string& newName, std::string& error);

  // The name of the .kap the A/B compare feature auto-saves into when the user switches to B
  // with an unsaved state (see KernAmp::ToggleAB); kept here so the browser can style it.
  static bool IsAutoSlot(const std::string& name) { return name == "A-B (auto)"; }
};

}  // namespace kernamp
