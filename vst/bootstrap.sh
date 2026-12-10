#!/usr/bin/env bash
# Bootstrap the VST prototype's external dependencies.
#
# iPlug2 and the Steinberg VST3 SDK are NOT vendored in this repo (they are gitignored).
# This script fetches them at PINNED versions so a clean checkout builds reproducibly.
#
# Recorded toolchain (the environment this was validated on, 2026-08-14):
#   - Windows x64, Visual Studio 2026 Community
#   - MSVC toolset 14.51.36231 (cl 19.51)
#   - CMake 4.3.1 (bundled with VS: Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin)
#   - CMake generator: "Visual Studio 18 2026", -A x64
#
# Pinned dependency versions:
readonly IPLUG2_COMMIT="5c2df9dce3f5258acfeff3846a6a9563f382212c"   # 2026-08-01
readonly IPLUG2_REPO="https://github.com/iPlug2/iPlug2.git"
readonly VST3_SDK_REPO="https://github.com/steinbergmedia/vst3sdk.git"
readonly VST3_SDK_TAG="v3.8.1_build_84"                             # commit 3cdf9ca5
# CLAP (0.1.9): the SDK (header-only, MIT) + the helpers (wrapper glue, MIT) that iPlug2's
# Scripts/cmake/CLAP.cmake expects at Dependencies/IPlug/{CLAP_SDK,CLAP_HELPERS}. Pinned
# like everything else, AND AS A PAIR: the helpers' master references draft extensions
# (param-hovered, mini-curve-display v2) that only exist in clap >= 1.2.11; SDK 1.2.5/1.2.9
# do NOT compile against it (verified locally: type errors in host-proxy.hh / plugin.hh).
#   SDK:       commit e0657772 "CLAP 1.2.11" (2026-12-02, the head of main; verified)
#   helpers:   commit a380c978 (master, 2026-10-18 "Skip the clapParamsValue range check
#              when paramsValue fails"; verified with git cat-file)
readonly CLAP_SDK_REPO="https://github.com/free-audio/clap.git"
readonly CLAP_SDK_COMMIT="e0657772aac32bb40ab383d9bc2e342ee77aab6a"   # CLAP 1.2.11
readonly CLAP_HELPERS_REPO="https://github.com/free-audio/clap-helpers.git"
readonly CLAP_HELPERS_COMMIT="a380c978f429103e08afc1d17e9efbf3e3c96ee2"

set -euo pipefail

# Paths derived from this script's location (project is relocatable).
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
IPLUG2_DIR="$HERE/iPlug2"
SDK_DIR="$IPLUG2_DIR/Dependencies/IPlug/VST3_SDK"

echo "== iPlug2 =="
if [ ! -d "$IPLUG2_DIR/.git" ]; then
  echo "Cloning iPlug2 -> $IPLUG2_DIR"
  git clone "$IPLUG2_REPO" "$IPLUG2_DIR"
  git -C "$IPLUG2_DIR" checkout "$IPLUG2_COMMIT"
else
  have="$(git -C "$IPLUG2_DIR" rev-parse HEAD)"
  echo "iPlug2 present at $have (pinned: $IPLUG2_COMMIT)"
fi

echo "== iPlug2 patches (vst/patches/iplug2-*.patch) =="
# Local fixes to the pinned iPlug2, applied once (a patch that already applies in reverse is in place).
#   iplug2-app-input-channels.patch (2026-11-20): the standalone app opened every input device with 2 channels; on a
#   mono input (a MacBook's built-in microphone, one-input interfaces) RtAudio refused the stream, silently -- no audio,
#   and the plug-in sat at "loading engine..." forever.
#   iplug2-nanovg-mtl-mipmap-nowait.patch (2026-11-20): NanoVG's Metal backend waited for the GPU after generating the
#   mipmaps of every new texture (~2.3 ms on the UI thread); the panel re-creates its LCD texture on most frames while a
#   long rig name scrolls. One command queue runs its buffers in order, so later draws see the mipmaps anyway.
for p in "$HERE"/patches/iplug2-*.patch; do
  [ -e "$p" ] || continue
  if git -C "$IPLUG2_DIR" apply --reverse --check "$p" 2>/dev/null; then
    echo "already applied: $(basename "$p")"
  elif git -C "$IPLUG2_DIR" apply --check "$p" 2>/dev/null; then
    git -C "$IPLUG2_DIR" apply "$p"
    echo "applied: $(basename "$p")"
  else
    # Neither direction applies: the override files (copied from a tree that already carried the
    # patch) hold the same change with different context. Accept that state when the patch's
    # marker is in place, so re-running bootstrap on a prepared tree is a no-op.
    marker=""
    case "$(basename "$p")" in
      iplug2-app-input-channels.patch)        marker="IPlug/APP/IPlugAPP_host.h:mDeviceInChans" ;;
      iplug2-nanovg-mtl-mipmap-nowait.patch)  marker="Dependencies/IGraphics/MetalNanoVG/src/nanovg_mtl.m:no waitUntilCompleted" ;;
    esac
    if [ -n "$marker" ] && grep -qF "${marker#*:}" "$IPLUG2_DIR/${marker%%:*}" 2>/dev/null; then
      echo "already applied (present via the overrides): $(basename "$p")"
    else
      echo "ERROR: $(basename "$p") does not apply and its change is not in the tree" >&2
      exit 1
    fi
  fi
done

echo "== iPlug2 file overrides (vst/overrides/) =="
# Full-file replacements for the pinned iPlug2 (safer than patches for large changes: no diff
# format, byte-exact copies). Applied after the patches; files that don't exist yet in the
# checkout are new (the WASAPI engine).
if [ -d "$HERE/overrides" ]; then
  # shellcheck disable=SC2044
  for f in $(cd "$HERE/overrides" && find . -type f | sed 's|^\./||'); do
    target="$IPLUG2_DIR/$f"
    mkdir -p "$(dirname "$target")"
    cp "$HERE/overrides/$f" "$target"
    echo "overridden: $f"
  done
else
  echo "no overrides directory"
fi

echo "== VST3 SDK =="
# iPlug2's Scripts/cmake/VST3.cmake expects the SDK unpacked at:
#   Dependencies/IPlug/VST3_SDK/{base,pluginterfaces,public.sdk}/...
# A fresh iPlug2 checkout ships only a README stub there. NOTE: VST3.cmake only checks that
# the DIRECTORY exists (not its contents), so an empty stub silently disables VST3 — we must
# ensure the sources are actually present (validated below).
if [ ! -f "$SDK_DIR/base/source/fstring.cpp" ]; then
  echo "Fetching Steinberg VST3 SDK ($VST3_SDK_TAG) -> $SDK_DIR"
  tmp="$SDK_DIR.clone"
  rm -rf "$tmp"
  git clone --recursive --depth 1 --branch "$VST3_SDK_TAG" "$VST3_SDK_REPO" "$tmp"
  rm -rf "$SDK_DIR"
  mv "$tmp" "$SDK_DIR"
else
  echo "VST3 SDK already present at $SDK_DIR"
fi

echo "== Validating the source files VST3.cmake references =="
missing=0
for f in \
  base/source/baseiids.cpp base/source/fdebug.cpp base/source/fobject.cpp \
  base/source/fstring.cpp base/source/updatehandler.cpp base/thread/source/flock.cpp \
  pluginterfaces/base/funknown.cpp pluginterfaces/base/ustring.cpp pluginterfaces/base/coreiids.cpp \
  public.sdk/source/common/pluginview.cpp public.sdk/source/common/commoniids.cpp \
  public.sdk/source/vst/vstbus.cpp public.sdk/source/vst/vstcomponent.cpp \
  public.sdk/source/vst/vstcomponentbase.cpp public.sdk/source/vst/vstinitiids.cpp \
  public.sdk/source/vst/vstparameters.cpp public.sdk/source/vst/vstsinglecomponenteffect.cpp \
  public.sdk/source/main/pluginfactory.cpp public.sdk/source/main/dllmain.cpp ; do
  if [ ! -f "$SDK_DIR/$f" ]; then echo "  MISSING: $f"; missing=$((missing+1)); fi
done
if [ "$missing" -ne 0 ]; then
  echo "ERROR: $missing SDK source file(s) missing — SDK/iPlug2 version mismatch." >&2
  exit 1
fi

echo "== CLAP SDK =="
# iPlug2's Scripts/cmake/CLAP.cmake expects (like VST3.cmake, it only checks for the include
# DIRECTORY, so an empty stub would silently disable CLAP — validated below):
#   Dependencies/IPlug/CLAP_SDK/include/clap/clap.h  (the header-only SDK)
#   Dependencies/IPlug/CLAP_HELPERS/include/clap/helpers/...  (the wrapper glue IPlugCLAP builds on)
CLAP_DIR="$IPLUG2_DIR/Dependencies/IPlug/CLAP_SDK"
CLAP_HELPERS_DIR="$IPLUG2_DIR/Dependencies/IPlug/CLAP_HELPERS"
if [ ! -f "$CLAP_DIR/include/clap/clap.h" ]; then
  echo "Fetching CLAP SDK ($CLAP_SDK_COMMIT) -> $CLAP_DIR"
  tmp="$CLAP_DIR.clone"
  rm -rf "$tmp"
  git clone "$CLAP_SDK_REPO" "$tmp"
  git -C "$tmp" checkout "$CLAP_SDK_COMMIT"
  rm -rf "$CLAP_DIR"
  mkdir -p "$CLAP_DIR"
  cp -R "$tmp/include" "$CLAP_DIR/"
  cp "$tmp/LICENSE" "$CLAP_DIR/" 2>/dev/null || true
  rm -rf "$tmp"
else
  echo "CLAP SDK already present at $CLAP_DIR"
fi
if [ ! -d "$CLAP_HELPERS_DIR/include/clap/helpers" ]; then
  echo "Fetching CLAP helpers (commit $CLAP_HELPERS_COMMIT) -> $CLAP_HELPERS_DIR"
  tmp="$CLAP_HELPERS_DIR.clone"
  rm -rf "$tmp"
  git clone "$CLAP_HELPERS_REPO" "$tmp"
  git -C "$tmp" checkout "$CLAP_HELPERS_COMMIT"
  rm -rf "$CLAP_HELPERS_DIR"
  mkdir -p "$CLAP_HELPERS_DIR"
  cp -R "$tmp/include" "$CLAP_HELPERS_DIR/"
  cp "$tmp/LICENSE" "$CLAP_HELPERS_DIR/" 2>/dev/null || true
  rm -rf "$tmp"
else
  echo "CLAP helpers already present at $CLAP_HELPERS_DIR"
fi

echo "== Validating the source files CLAP.cmake references =="
# the SDK headers IPlugCLAP and the helpers pull (the include dirs CLAP.cmake adds);
# the helpers' own includes resolve inside include/clap/helpers (it is also an include dir)
for f in \
  include/clap/clap.h include/clap/entry.h include/clap/plugin.h include/clap/plugin-features.h \
  include/clap/stream.h include/clap/events.h include/clap/id.h include/clap/ext/params.h \
  include/clap/ext/state.h include/clap/ext/gui.h include/clap/ext/audio-ports.h include/clap/ext/latency.h ; do
  if [ ! -f "$CLAP_DIR/$f" ]; then echo "  MISSING: $CLAP_DIR/$f"; missing=$((missing+1)); fi
done
for f in \
  include/clap/helpers/plugin.hh include/clap/helpers/plugin.hxx \
  include/clap/helpers/host.hh include/clap/helpers/host.hxx \
  include/clap/helpers/event-list.hh include/clap/helpers/param-queue.hh \
  include/clap/helpers/macros.hh include/clap/helpers/checking-level.hh ; do
  if [ ! -f "$CLAP_HELPERS_DIR/$f" ]; then echo "  MISSING: $CLAP_HELPERS_DIR/$f"; missing=$((missing+1)); fi
done
if [ "$missing" -ne 0 ]; then
  echo "ERROR: CLAP SDK file(s) missing — SDK/iPlug2 version mismatch." >&2
  exit 1
fi

echo "OK — dependencies ready. Build the plugin with CMake + the 'Visual Studio 18 2026' generator."
