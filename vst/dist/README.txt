KernAmp @VERSION@
=================

KernAmp runs a Kemper Profiler's own DSP firmware on your computer, as a VST3 or CLAP plug-in or as a standalone app
(no DAW or plug-in host needed). It emulates the Profiler's DSP56720 chip instruction by instruction, so the sound
comes from the firmware's own code, not from a model.

Source code, documentation and issues: https://github.com/HYP0x08/KernAmp
This build: commit @COMMIT@

KernAmp is an independent project. It is not affiliated with or endorsed by Kemper.


You need your own firmware
--------------------------

This package contains no Kemper firmware, DSP program, rigs or audio, and KernAmp downloads none. You need the
update file (kaos.bin) of Profiler OS 14.2.1 or 14.2.2, from an official Profiler OS update package. Other OS
versions are not expected to work.

The first time you open KernAmp, click "Import kaos.bin..." and choose that file. KernAmp unpacks it into its
settings folder, takes the DSP program and the panel resources from it and exports the factory rigs. After a
few seconds the status line reads "ready". You can also load your own .kipr / .krig rigs.

Settings and imported data are kept here, and every instance shares them:
  macOS:   ~/Library/Application Support/KernAmp/
  Windows: %LOCALAPPDATA%\KernAmp\


Installing on macOS (macOS 10.15 or newer; Apple silicon and Intel)
-------------------------------------------------------------------

1. Copy KernAmp.vst3 to ~/Library/Audio/Plug-Ins/VST3/ and KernAmp.clap to
   ~/Library/Audio/Plug-Ins/CLAP/ (or to /Library/Audio/... for all users).
2. Copy KernAmp.app to your Applications folder if you want the standalone app.
3. The builds are not signed with an Apple Developer ID and not notarized. macOS blocks files like these when
   they come from a download. To allow them, run this in Terminal (adjust the paths to where you put them):

     xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/VST3/KernAmp.vst3
     xattr -dr com.apple.quarantine /Applications/KernAmp.app

4. Restart your DAW, or let it rescan its plug-ins.

The standalone app picks its audio device under Preferences > Audio.


Installing on Windows (64-bit)
------------------------------

The standalone app (no DAW needed)
----------------------------------

1. Put KernAmp.exe anywhere you like (no installer, no dependencies) and double-click it.
2. On first start the status line reads "not configured": click "Import kaos.bin..." and choose your
   Profiler update file. After a few seconds it reads "ready".
3. Pick your audio devices under the gear key at the top right (or Ctrl+,): the preferences page is drawn
   like the front panel itself. Driver: WASAPI (shared mode), WASAPI (exclusive mode -- the device runs at
   its own format with no mixing, if you want the lowest latency and nothing else playing), DirectSound or
   ASIO. The WASAPI lists start with "Default Device" -- it follows whatever Windows has as the sound
   default, so switching your default headset needs no re-pick here. Pick the output and input device, the
   sample rate and the buffer size, then Apply (the key lights while a change is waiting); MIDI inputs take
   effect on click.

The window has its own title bar (drawn in the panel's design): drag it to move, its edges to resize,
double-click to maximize; the close key turns red on hover. The app and the plug-in share their settings
(the imported firmware and rigs) under %LOCALAPPDATA%\KernAmp\. The executable is not code-signed; SmartScreen
may warn on the first start ("More info" > "Run anyway").

The VST3 plug-in (for your DAW)
-------------------------------

1. Copy the KernAmp.vst3 folder to C:\Program Files\Common Files\VST3\
2. Restart your DAW, or let it rescan its plug-ins.

The DLL is not code-signed.

The CLAP plug-in (for hosts that load CLAP)
-------------------------------------------

Copy KernAmp.clap to C:\Program Files\Common Files\CLAP\ (make the folder if it is missing), then
restart your host or make it rescan. The file is not code-signed either.


Good to know
------------

- Each instance runs a full emulation of the DSP. One instance uses about 15% of one core of an Apple M4. The
  DSP Info page shows the live load.
- The firmware adds 4.4 ms of latency (2.9 ms with Live mode on). At sample rates other than 44.1 kHz the
  resampler adds about 2.3 ms. This latency is not reported to the host.
- KernAmp is a working prototype. It has not been compared systematically with a real Profiler. Classic
  Profiling and the Rig Manager link are experimental. Creating profiles with Profiling 2.0 is not supported,
  but rigs made with it play.


License
-------

KernAmp is free software under the GNU General Public License, version 3 or later (LICENSE.txt). The source
code of this build is the commit named above. KernAmp is a fork of Zamphenom by Andre Zaiats and uses the
dsp56300 emulator, iPlug2 and the Steinberg VST3 SDK. VST is a trademark of Steinberg Media Technologies GmbH.

The touchscreen front end (new in 0.2.0)
----------------------------------------

KernAmp 0.2.0 adds a second front end made for touchscreens (but it works with the
mouse too), next to the classic rack panel. You choose between them in the settings:

- On the touch panel, the gear key at the top right opens its own settings overlay.
  "Touchscreen Display" -> AUTO / BIG / SMALL picks the touch layout (AUTO switches
  at a 1150 px window width, with hysteresis), "Classic front panel (rack)" goes back
  to the rack panel. The same switch is in the classic panel's Size... menu
  ("Front panel: ...") and in the standalone app's preferences page (Ctrl+,,
  FRONT PANEL row). The choice is remembered (config.json), and the default stays
  the classic panel.

- Big layout (window 1150 px or wider): the full 3U panel with enlarged touch
  targets -- a mode stack (TUNER / BROWSER / PERFORM / PROFILER) on the left,
  the STOMPS / STACK / EFFECTS group panels with their module pads (A..REV),
  the central LCD with the 4 soft buttons and 4 soft knobs, the tone and FX knobs
  (NOISE GATE, GAIN, VOLUME, MASTER VOLUME, DELAY, REVERB) and the utilities on
  both flanks of the LCD. Tapping a group header (STOMPS, STACK, EFFECTS) toggles
  that whole section's bypass; the status line and the host keys moved into the
  gear's settings overlay.

- Small layout (below 1150 px, made for 7-8" panels): the mode stack and oversized
  rig steppers (< PREV / NEXT >) on the left, full-width signal-chain strip on top
  with IN / OUT dB-clip LED ladders, vertical touch-drag sliders drawn inside the
  LCD's four parameter columns, tall flanking page bars, and a green TOOLS key that
  slides a drawer with the utilities over the right half.

Touch gestures (both layouts):

- A module pad (A..REV): tap = open that module's parameters on the LCD;
  double-tap or a vertical flick = toggle that module's on/off without changing
  the LCD page (the pad's LED pulses).
- A knob: drag up/down to turn (200 px = the full range); drag sideways while
  holding = fine tuning (0.25x); double-tap = reset to the rig's value.
- The LCD: tap the four top tabs (the soft buttons); drag a parameter column
  vertically to scrub that value (the bar is the control); swipe left/right
  across the LCD to page the soft knobs. The sliders only appear on real
  parameter pages -- never over rig lists, the tuner or menus.
- Everything sends the same events the physical panel keys and knobs send, at a
  coalesced 40 Hz rate, so the DSP's queue is never flooded; the visual always
  follows the finger instantly.

Presets and the browser (new in 0.1.9)
---------------------------------------

The Presets key opens a browser over the rack panel. Save keeps the complete current sound
(rig, panel edits, all parameters) as a .kap file under the settings folder (see above), and
every instance shares that folder -- what you save in one, the others see. The A/B key next to
Presets holds two full states and swaps them instantly, so you can compare two sounds without
losing either. Hosts that show a plug-in preset menu list the same files, plus an "Init" slot.

Known limits: the host-side preset list is read when the plug-in is created; a preset saved in
one instance appears in another instance's host menu after that instance is recreated (the
browser always shows the live folder). The in-plugin browser never asks before overwriting a
preset with the same name -- Save means save. The CLAP build is new: it is built and its entry
point checked by CI on both platforms, but it has not been tried in every CLAP host yet.
