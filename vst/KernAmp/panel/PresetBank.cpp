// KernAmp -- a real-time DSP56720 emulator for the Kemper Profiler.
// Copyright (C) 2026 Zamphenom and KernAmp contributors. GPLv3 or later (see LICENSE).
//
// PresetBank -- see PresetBank.h. File IO only; the chunk format itself lives in
// KernAmp::SerializeState / UnserializeState (KernAmp.cpp, "project state").

#include "PresetBank.h"

#include "KernAmpConfig.h"   // GetConfigPath: the .kap folder sits next to the config
#include "IPlugStructs.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <fstream>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#endif

namespace kernamp {

// -- path helpers --------------------------------------------------------------

// The parent folder of GetConfigPath() + "Presets" (no trailing separator).
// GetConfigPath is <dir>/KernAmp/config.json on every platform, so this is
// <dir>/KernAmp/Presets -- the same folder the imported firmware lives in.
static std::string bankFolder() {
  std::string p = GetConfigPath();
  const size_t slash = p.find_last_of("/\\");
  if (slash == std::string::npos) return "Presets";
  return p.substr(0, slash) + "/Presets";
}

// A name is fit for a file if it is not empty, is not "." or "..", and has no path
// separators or NULs. Everything else (spaces, unicode, ..inside) is fine -- the OS
// handles the rest, and the browser shows the name as the preset name.
static bool validName(const std::string& name) {
  if (name.empty()) return false;
  if (name == "." || name == "..") return false;
  if (name.find('/') != std::string::npos) return false;
  if (name.find('\\') != std::string::npos) return false;
  if (name.find('\0') != std::string::npos) return false;
  return true;
}

static std::string presetPath(const std::string& name) {
  return bankFolder() + "/" + name + ".kap";
}

static bool readFileBytes(const std::string& path, std::vector<uint8_t>& out) {
  std::ifstream f(path, std::ios::binary);
  if (!f.good()) return false;
  f.seekg(0, std::ios::end);
  const std::streamoff n = f.tellg();
  if (n < 0 || n > kKapMaxBytes) return false;
  f.seekg(0);
  out.resize((size_t)n);
  if (n > 0) f.read(reinterpret_cast<char*>(out.data()), n);
  return f.good() || f.eof();
}
static bool writeFileBytes(const std::string& path, const uint8_t* data, size_t n) {
  std::ofstream f(path, std::ios::binary | std::ios::trunc);
  if (!f.good()) return false;
  if (n > 0) f.write(reinterpret_cast<const char*>(data), (std::streamsize)n);
  return f.good();
}
static bool fileExists(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  return f.good();
}
static bool removeFile(const std::string& path) { return std::remove(path.c_str()) == 0; }

// -- PresetBank ----------------------------------------------------------------

std::string PresetBank::Folder() { return bankFolder(); }

std::vector<PresetFile> PresetBank::Scan() {
  std::vector<PresetFile> out;
  const std::string dir = bankFolder();
  // readdir over the folder; POSIX dirent, Windows FindFirstFileA -- the same two
  // halves KernAmpConfig / RackEngine use for their folders (no <filesystem>: macOS
  // 10.15's std::filesystem is fine, but dirent keeps the pattern one way everywhere)
  std::vector<std::string> names;
#if defined(_WIN32)
  const std::string pattern = dir + "/*.kap";
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA(pattern.c_str(), &fd);
  if (h != INVALID_HANDLE_VALUE) {
    do {
      if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) names.push_back(fd.cFileName);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
  }
#else
  DIR* d = opendir(dir.c_str());
  if (d) {
    while (struct dirent* e = readdir(d)) {
      const std::string n = e->d_name;
      if (n.size() > 4 && n.compare(n.size() - 4, 4, ".kap") == 0) names.push_back(n);
    }
    closedir(d);
  }
#endif
  // sort case-insensitively by file name; .kap stripped into PresetFile::name
  std::sort(names.begin(), names.end(), [](const std::string& a, const std::string& b) {
    size_t i = 0;
    while (i < a.size() && i < b.size()) {
      const int ca = std::tolower((unsigned char)a[i]), cb = std::tolower((unsigned char)b[i]);
      if (ca != cb) return ca < cb;
      ++i;
    }
    return a.size() < b.size();
  });
  for (const std::string& fn : names) {
    PresetFile pf;
    pf.name = fn.substr(0, fn.size() - 4);
    pf.path = dir + "/" + fn;
    iplug::IByteChunk probe;
    if (!Read(pf.path, probe, pf.error)) {
      // keep it in the list with .error so the browser can show it as broken
      out.push_back(std::move(pf));
      continue;
    }
    out.push_back(std::move(pf));
  }
  return out;
}

bool PresetBank::Read(const std::string& path, iplug::IByteChunk& chunk, std::string& error) {
  error.clear();
  std::vector<uint8_t> bytes;
  if (!readFileBytes(path, bytes)) {
    error = "cannot read";
    return false;
  }
  if (bytes.empty()) {
    error = "empty file";
    return false;
  }
  if (bytes.size() > (size_t)kKapMaxBytes) {
    error = "too large";
    return false;
  }
  chunk.Clear();
  chunk.PutBytes(bytes.data(), (int)bytes.size());
  return true;
}

std::string PresetBank::Save(const std::string& name, const iplug::IByteChunk& chunk, std::string& error) {
  error.clear();
  if (!validName(name)) {
    error = "invalid name";
    return "";
  }
  const std::string dir = bankFolder();
  const std::string path = presetPath(name);
  // create the folder on first save (each level that is missing; ignore "already exists")
#if defined(_WIN32)
  CreateDirectoryA(dir.c_str(), nullptr);
#else
  mkdir(dir.c_str(), 0755);
#endif
  if (!writeFileBytes(path, chunk.GetData(), chunk.Size())) {
    error = "cannot write";
    return "";
  }
  return path;
}

bool PresetBank::Remove(const std::string& name, std::string& error) {
  error.clear();
  if (!validName(name)) {
    error = "invalid name";
    return false;
  }
  const std::string path = presetPath(name);
  if (!fileExists(path)) {
    error = "not found";
    return false;
  }
  if (!removeFile(path)) {
    error = "delete failed";
    return false;
  }
  return true;
}

bool PresetBank::Rename(const std::string& oldName, const std::string& newName, std::string& error) {
  error.clear();
  if (!validName(oldName) || !validName(newName)) {
    error = "invalid name";
    return false;
  }
  const std::string from = presetPath(oldName), to = presetPath(newName);
  if (!fileExists(from)) {
    error = "not found";
    return false;
  }
  if (fileExists(to)) {
    error = "a preset with that name exists";
    return false;
  }
  if (std::rename(from.c_str(), to.c_str()) != 0) {
    error = "rename failed";
    return false;
  }
  return true;
}

}  // namespace kernamp
