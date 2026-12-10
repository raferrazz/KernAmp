/*
 ==============================================================================
 
 This file is part of the iPlug 2 library. Copyright (C) the iPlug 2 developers. 
 
 See LICENSE.txt for  more info.
 
 ==============================================================================
*/

#pragma once

/**
 
 IPlug plug-in -> Standalone app wrapper, using Cockos' SWELL
 
 Oli Larkin 2014-2025
 
 Notes:
 
 App settings are stored in a .ini (text) file. The location is as follows:
 
 Windows7: C:\Users\USERNAME\AppData\Local\BUNDLE_NAME\settings.ini
 Windows XP/Vista: C:\Documents and Settings\USERNAME\Local Settings\Application Data\BUNDLE_NAME\settings.ini
 macOS: /Users/USERNAME/Library/Application\ Support/BUNDLE_NAME/settings.ini
 OR
 /Users/USERNAME/Library/Containers/BUNDLE_ID/Data/Library/Application Support/BUNDLE_NAME/settings.ini
 
 */

#include <cstdlib>
#include <string>
#include <vector>
#include <limits>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>

#include "wdltypes.h"
#include "wdlstring.h"

#include "IPlugPlatform.h"
#include "IPlugConstants.h"

#include "IPlugAPP.h"

#include "config.h"

#ifdef OS_WIN
  #include <windowsx.h>
  #include <commctrl.h>
  #include <shlobj.h>
  // KernAmp addition (2026-12-09): exclusive-mode WASAPI engine
  #include "IPlugAPP_wasapi.h"
  #define DEFAULT_INPUT_DEV "Default Device"
  #define DEFAULT_OUTPUT_DEV "Default Device"
#elif defined(OS_MAC)
  #include "IPlugSWELL.h"
  #define SLEEP( milliseconds ) usleep( (unsigned long) (milliseconds * 1000.0) )
  #define DEFAULT_INPUT_DEV "Built-in Input"
  #define DEFAULT_OUTPUT_DEV "Built-in Output"
#elif defined(OS_LINUX)
  #include "IPlugSWELL.h"
#endif

#include "RtAudio.h"
#include "RtMidi.h"

#define OFF_TEXT "off"

extern HWND gHWND;
extern HINSTANCE gHINSTANCE;

BEGIN_IPLUG_NAMESPACE

const int kNumBufferSizeOptions = 11;
const std::string kBufferSizeOptions[kNumBufferSizeOptions] = {"32", "64", "96", "128", "192", "256", "512", "1024", "2048", "4096", "8192" };
const int kDeviceDS = 0; const int kDeviceCoreAudio = 0; const int kDeviceAlsa = 0;
const int kDeviceASIO = 1; const int kDeviceJack = 1;
// KernAmp addition (2026-12-09): RtAudio's WASAPI backend (shared mode) and the app's own
// exclusive-mode engine (IPlugAPP_wasapi.h). Windows only.
const int kDeviceWASAPI = 2;
const int kDeviceWASAPIEx = 3;
extern UINT gSCROLLMSG;

// custom-chrome helpers (IPlugAPP_host.cpp, Windows only): the modern frame attributes, and the
// window placement persisted in the app's settings.ini.
// (KernAmp fix, 2026-12-10) guarded: the implementations are OS_WIN-only (DWM, GetWindowPlacement
// -- not SWELL), and on the other platforms nothing may so much as see the names
#if defined(OS_WIN)
void ApplyModernFrame(HWND hwnd);
void RestoreAppWindowPlacement(HWND hwnd, const char* iniPath);
void SaveAppWindowPlacement(HWND hwnd, const char* iniPath);
#endif

class IPlugAPP;

/** A class that hosts an IPlug as a standalone app and provides Audio/Midi I/O */
class IPlugAPPHost
{
public:
  
  /** Used to manage changes to app I/O */
  struct AppState
  {
    WDL_String mAudioInDev;
    WDL_String mAudioOutDev;
    WDL_String mMidiInDev;
    WDL_String mMidiOutDev;
    uint32_t mAudioDriverType;
    uint32_t mAudioSR;
    uint32_t mBufferSize;
    uint32_t mMidiInChan;
    uint32_t mMidiOutChan;
    
    uint32_t mAudioInChanL;
    uint32_t mAudioInChanR;
    uint32_t mAudioOutChanL;
    uint32_t mAudioOutChanR;
    
    AppState()
    : mAudioInDev(DEFAULT_INPUT_DEV)
    , mAudioOutDev(DEFAULT_OUTPUT_DEV)
    , mMidiInDev(OFF_TEXT)
    , mMidiOutDev(OFF_TEXT)
    , mAudioDriverType(0) // DirectSound / CoreAudio by default
    , mBufferSize(512)
    , mAudioSR(44100)
    , mMidiInChan(0)
    , mMidiOutChan(0)
    
    , mAudioInChanL(1)
    , mAudioInChanR(2)
    , mAudioOutChanL(1)
    , mAudioOutChanR(2)
    {
    }
    
    AppState (const AppState& obj)
    : mAudioInDev(obj.mAudioInDev.Get())
    , mAudioOutDev(obj.mAudioOutDev.Get())
    , mMidiInDev(obj.mMidiInDev.Get())
    , mMidiOutDev(obj.mMidiOutDev.Get())
    , mAudioDriverType(obj.mAudioDriverType)
    , mBufferSize(obj.mBufferSize)
    , mAudioSR(obj.mAudioSR)
    , mMidiInChan(obj.mMidiInChan)
    , mMidiOutChan(obj.mMidiOutChan)
    
    , mAudioInChanL(obj.mAudioInChanL)
    , mAudioInChanR(obj.mAudioInChanR)
    , mAudioOutChanL(obj.mAudioOutChanL)
    , mAudioOutChanR(obj.mAudioOutChanR)
    {
    }
    
    bool operator==(const AppState& rhs) const {
      return (rhs.mAudioDriverType == mAudioDriverType &&
              rhs.mBufferSize == mBufferSize &&
              rhs.mAudioSR == mAudioSR &&
              rhs.mMidiInChan == mMidiInChan &&
              rhs.mMidiOutChan == mMidiOutChan &&
              (std::string_view(rhs.mAudioInDev.Get()) == mAudioInDev.Get()) &&
              (std::string_view(rhs.mAudioOutDev.Get()) == mAudioOutDev.Get()) &&
              (std::string_view(rhs.mMidiInDev.Get()) == mMidiInDev.Get()) &&
              (std::string_view(rhs.mMidiOutDev.Get()) == mMidiOutDev.Get()) &&
              rhs.mAudioInChanL == mAudioInChanL &&
              rhs.mAudioInChanR == mAudioInChanR &&
              rhs.mAudioOutChanL == mAudioOutChanL &&
              rhs.mAudioOutChanR == mAudioOutChanR
      );
    }
    bool operator!=(const AppState& rhs) const { return !operator==(rhs); }
  };
  
  static IPlugAPPHost* Create();
  static std::unique_ptr<IPlugAPPHost> sInstance;
  /** The one host instance (the app has one); null before Create() / after the window closed */
  static IPlugAPPHost* Get() { return sInstance.get(); }

  // ---- modern settings surface (for a plug-in's own in-app preferences UI; no native dialogs) ----
  // UI thread only. The getters mirror what the native Preferences dialog listed; the apply
  // method reconfigures the stream (same flow the dialog's OK/Apply did) and persists the ini
  // file. Errors are reported as strings instead of message boxes.

  struct DriverName { uint32_t mId; const char* mName; };
  /** The drivers this build offers (Windows: DirectSound, WASAPI, WASAPI (exclusive), ASIO) */
  std::vector<DriverName> GetAudioDriverNames() const;
  struct AudioDeviceListEntry { std::string mName; bool mIsDefault = false; int mChannels = 0; std::vector<int> mSampleRates; };
  /** The current driver's input or output devices (WASAPI exclusive: endpoint friendly names) */
  std::vector<AudioDeviceListEntry> GetAudioDeviceList(bool input) const;
  /** Sample rates valid for the current input + output device pair (exclusive mode: the common candidates) */
  std::vector<int> GetSampleRateList() const;
  /** The standard buffer sizes the dialog offered */
  static std::vector<int> GetBufferSizeList();
  /** Swap the audio driver type (re-probes devices; picks the first ones, like the dialog did) */
  bool SetAudioDriverType(uint32_t driverType);
  /** Apply in/out device, sample rate and buffer size; re-opens the stream and saves the ini file */
  bool ApplyAudioSettings(const char* inDev, const char* outDev, uint32_t sampleRate, uint32_t bufferSize);
  /** The last audio failure as a user-readable string (empty when the stream is fine) */
  const char* GetLastAudioError() const { return mLastAudioError.Get(); }
  bool IsAudioRunning() const;
  /** The audio / MIDI state the app would persist (driver type, devices, rate, buffer) */
  const AppState& GetAppState() const { return mState; }
  /** The ASIO driver's own control panel (Windows); false when the current driver has none */
  bool ShowAudioDriverControlPanel();
  /** MIDI input port names, "off" first (re-probed) */
  std::vector<std::string> GetMidiInputDeviceNames() const;
  /** (2026-12-09, round 2) Factory reset of the app host's own state: stop audio, delete
   *  settings.ini (driver, devices, rate, buffer, MIDI, window placement) and rewrite it with
   *  the defaults, then re-open the default stream. The plug-in's config.json and the imported
   *  firmware are NOT touched here -- the plug-in's settings page owns those (its Reset All
   *  calls this AND clears its own config). Returns a user-readable status-line message. */
  std::string ResetAudioSettings();

  // ---- custom window chrome (Windows) ----
  // When the plug-in draws its own title bar inside the IGraphics canvas, these metrics (logical
  // canvas units) tell the host's non-client hit testing where the strip and its buttons are, so
  // caption drag, edge resize, double-click maximize and Win+arrow snapping stay native. The
  // plug-in registers them from OnUIOpen(); pixels are recomputed at hit time from live rects.
  struct ChromeMetrics
  {
    bool mEnabled = false;
    float mCanvasW = 0.f, mCanvasH = 0.f, mTitleH = 0.f;
    float mBtnL[4] = {0.f, 0.f, 0.f, 0.f};   // button left edges, logical: min, max, close, extra
    float mBtnT = 0.f, mBtnW = 0.f, mBtnH = 0.f;
  };
  void SetChromeMetrics(const ChromeMetrics& m) { mChrome = m; }
  const ChromeMetrics& GetChromeMetrics() const { return mChrome; }
#if defined(OS_WIN)
  /** HT* hit code for a screen point, from the chrome metrics (HTCLIENT when not on the chrome) */
  int ChromeHitTest(int x, int y) const;
#endif
  HWND GetGraphicsWnd() const { return mGraphicsWnd; }

  /** Set screenshot path for CLI screenshot mode
   * @param path Path to save the screenshot to (empty to disable) */
  void SetScreenshotPath(const char* path) { mScreenshotPath.Set(path); }

  /** Get screenshot path (empty if not in screenshot mode)
   * @return The screenshot path or empty string */
  const char* GetScreenshotPath() const { return mScreenshotPath.Get(); }

  /** Check if in screenshot mode
   * @return true if a screenshot should be taken and app should exit */
  bool IsScreenshotMode() const { return mScreenshotPath.GetLength() > 0; }

  /** Set no-I/O mode (disables audio and MIDI initialization)
   * @param noIO true to disable I/O */
  void SetNoIO(bool noIO) { mNoIO = noIO; }

  /** Check if I/O is disabled
   * @return true if audio and MIDI I/O is disabled */
  bool IsNoIO() const { return mNoIO; }

  void PopulateSampleRateList(HWND hwndDlg, RtAudio::DeviceInfo* pInputDevInfo, RtAudio::DeviceInfo* pOutputDevInfo);
  void PopulateAudioInputList(HWND hwndDlg, RtAudio::DeviceInfo* pInfo);
  void PopulateAudioOutputList(HWND hwndDlg, RtAudio::DeviceInfo* pInfo);
  void PopulateDriverSpecificControls(HWND hwndDlg);
  void PopulateAudioDialogs(HWND hwndDlg);
  bool PopulateMidiDialogs(HWND hwndDlg);
  void PopulatePreferencesDialog(HWND hwndDlg);
  
  IPlugAPPHost();
  ~IPlugAPPHost();
  
  bool OpenWindow(HWND pParent);
  void CloseWindow();

  bool Init();
  bool InitState();
  void UpdateINI();
  
  /** Returns the name of the audio device with a given RTAudio device ID
   * @param deviceID The ID RTAudio has given the audio device
   * @return The device name. Core Audio device names are truncated. */
  std::string GetAudioDeviceName(uint32_t deviceID) const;
  
  /** Returns the a validated audio device ID linked to a particular name
  * @param name The name of the audio device to test
  * @return The ID RTAudio has given the audio device if found */
  std::optional<uint32_t> GetAudioDeviceID(const char* name) const;
  
  /** @param direction Either kInput or kOutput
   * @param name The name of the midi device
   * @return An integer specifying the output port number, where 0 means any */
  int GetMIDIPortNumber(ERoute direction, const char* name) const;
  
  void ProbeAudioIO();
  void ProbeMidiIO();
  bool InitMidi();
  void CloseAudio();
  /** Stop the running stream and wait until its worker thread has provably exited, with a
   *  timeout: a WASAPI worker blocked on a dead device may never deliver another event, and
   * RtAudio's stopStream()/abortStream() wait INFINITE on the thread handle. Returns false if
   * the worker did not exit in time (the stream is then left RUNNING -- nothing is released,
   * so the worker stays safe; a later close can try again). UI thread only. */
  bool StopAudioStreamTimed(uint32_t timeoutMs);
  /** Rebuild the cached device/rate lists (mAudioOpsMutex held by the caller) */
  void RefreshDeviceCache();
  /** The rate list for the current device pair, no locking (mAudioOpsMutex held by the caller) */
  std::vector<int> GetSampleRateListLocked() const;
  bool InitAudio(uint32_t inId, uint32_t outId, uint32_t sr, uint32_t iovs);
  bool AudioSettingsInStateAreEqual(AppState& os, AppState& ns);
  bool MIDISettingsInStateAreEqual(AppState& os, AppState& ns);

  bool TryToChangeAudioDriverType();
  bool TryToChangeAudio();
  bool SelectMIDIDevice(ERoute direction, const char* portName);
  
  static int AudioCallback(void* pOutputBuffer, void* pInputBuffer, uint32_t nFrames, double streamTime, RtAudioStreamStatus status, void* pUserData);
  static void MIDICallback(double deltatime, std::vector<uint8_t>* pMsg, void* pUserData);
  static void ErrorCallback(RtAudioErrorType type, const std::string& errorText);

  // the block processing both audio paths share (RtAudio's callback and the WASAPI exclusive
  // engine's thread): fades, signal-vector chunking, the plug-in's AppProcess call
  void ProcessAudioBlock(double* pIn, int nInCh, double* pOut, int nOutCh, uint32_t nFrames);
#if defined(OS_WIN)
  // WasapiExclusiveStream::ProcessFn (Windows only -- the exclusive engine, IPlugAPP_host.cpp)
  static void WasapiProcess(double* pIn, int nInCh, double* pOut, int nOutCh, uint32_t nFrames, void* pUserData);
  // exclusive-mode open (resolves devices by name, negotiates, starts); sets mLastAudioError on
  // failure (Windows only -- reached from the OS_WIN branch of TryToChangeAudio)
  bool InitAudioExclusive();
#endif

  static WDL_DLGRET PreferencesDlgProc(HWND hwndDlg, UINT uMsg, WPARAM wParam, LPARAM lParam);
  static WDL_DLGRET MainDlgProc(HWND hwndDlg, UINT uMsg, WPARAM wParam, LPARAM lParam);

  IPlugAPP* GetPlug() { return mIPlug.get(); }
private:
  std::unique_ptr<IPlugAPP> mIPlug = nullptr;
  std::unique_ptr<RtAudio> mDAC = nullptr;
  std::unique_ptr<RtMidiIn> mMidiIn = nullptr;
  std::unique_ptr<RtMidiOut> mMidiOut = nullptr;
  int mMidiOutChannel = -1;
  int mMidiInChannel = -1;

  // WASAPI exclusive mode (kDeviceWASAPIEx): the app's own stream, not RtAudio.
  // (KernAmp fix, 2026-12-10) Windows only: WasapiExclusiveStream (IPlugAPP_wasapi.h, included
  // under OS_WIN above) exists on no other platform, and this unguarded member was the macOS CI
  // failure of 2026-12-09 -- "use of undeclared identifier 'WasapiExclusiveStream'" at exactly
  // this line (IPlugAPP_host.h:331). Everything touching it is behind OS_WIN as well
  // (IPlugAPP_host.cpp: InitAudioExclusive / WasapiProcess / CloseAudio).
#if defined(OS_WIN)
  std::unique_ptr<WasapiExclusiveStream> mWasapi;
#endif
  // the last audio failure, shown by the plug-in's settings UI instead of a message box
  WDL_String mLastAudioError;
  // custom window chrome metrics (registered by the plug-in; see ChromeMetrics)
  ChromeMetrics mChrome;
  HWND mGraphicsWnd = nullptr;   // the IGraphics child view of gHWND

  AppState mState;
  /** When the preferences dialog is opened the existing state is cached here, and restored if cancel is pressed */
  AppState mTempState;
  /** When the audio driver is started the current state is copied here so that if OK is pressed after APPLY nothing is changed */
  AppState mActiveState;

  // (KernAmp fix, 2026-12-09, round 2) Every audio reconfiguration -- CloseAudio, InitAudio /
  // InitAudioExclusive, driver swap, ProbeAudioIO, ApplyAudioSettings -- runs on the UI thread,
  // but the settings page polls a Snapshot() a couple of times a second while the audio worker
  // runs. RtAudio's getDeviceInfo() / probeDevices() are NOT thread-safe against the callback
  // thread (probeDevices() re-enumerates the WASAPI endpoints while the worker uses them), and
  // two Snapshot() calls could race an Apply. This mutex serializes all of it; the audio
  // callback itself never takes it (it only reads atomics), so the audio path can't deadlock
  // the UI -- the close path joins the worker BEFORE the lock is taken again.
  mutable std::recursive_mutex mAudioOpsMutex;
  /** The device lists / sample-rate lists the settings UI reads, refreshed only inside the
   *  mutex when the audio state is at rest (never re-probed from a poll against a live worker) */
  std::vector<AudioDeviceListEntry> mCachedInDevs, mCachedOutDevs;
  std::vector<int> mCachedSampleRates;
  bool mDeviceCacheValid = false;
  
  double mSampleRate = 44100.;
  uint32_t mSamplesElapsed = 0;
  std::atomic<uint32_t> mVecWait {0};   // (KernAmp fix, 2026-12-09) read by CloseAudio while the audio thread writes it
  uint32_t mBufferSize = 512;
  bool mExiting = false;
  std::atomic<bool> mAudioEnding {false};   // set by the UI thread, read in the audio callback
  std::atomic<bool> mAudioDone {false};     // set by the audio callback, read by CloseAudio
  bool mNoIO = false;

  /** The ID of the operating system's default input device if detected */
  std::optional<uint32_t> mDefaultInputDev;
  /** The ID of the operating system's default output device if detected */
  std::optional<uint32_t> mDefaultOutputDev;
    
  WDL_String mINIPath;
  WDL_String mScreenshotPath;

  std::vector<uint32_t> mAudioInputDevIDs;
  std::vector<uint32_t> mAudioOutputDevIDs;
  std::vector<std::string> mMidiInputDevNames;
  std::vector<std::string> mMidiOutputDevNames;
  
  WDL_PtrList<double> mInputBufPtrs;
  WDL_PtrList<double> mOutputBufPtrs;
  // KernAmp patch (vst/patches/iplug2-app-input-channels.patch): the input channels opened on
  // the device (at most the plug-in's) -- the plug-in's inputs beyond them are zero-filled
  int mDeviceInChans = 0;

  // (KernAmp fix, 2026-12-09, round 3 -- the 0.1.4 crash dumps) The plug-in processes
  // APP_SIGNAL_VECTOR_SIZE (64) frames at a time, but the device delivers whatever it likes:
  // RtAudio's WASAPI worker calls back with the negotiated period (480 at 48 kHz, 441 at
  // 44.1 kHz -- NOT a multiple of 64), the exclusive engine ticks with mBufferFrames - padding,
  // and even DirectSound runs the "96" buffer option. The old chunking ran AppProcess with
  // pointers anchored INSIDE the device buffer at every 64-frame boundary; when 64 did not
  // divide the block, the last call wrote up to 63 frames past the buffer -- for the last
  // channel, past the end of RtAudio's malloc'd userBuffer. A 480-frame WASAPI block stomped
  // 256 bytes of heap EVERY callback: the heap-corruption / AudioSes-RPC crash dumps.
  // The frames now flow through internal buffers, and AppProcess only ever sees buffers that
  // belong to us:
  //   pIn  -> mPendingIn (assembled until a 64-frame block is complete)
  //   block -> AppProcess -> mBlockOut -> the device pOut, the tail via mEmitRing (a small
  //   FIFO the next callback drains first -- when the block did not fit, e.g. blocks smaller
  //   than 64).
  std::vector<double> mPendingIn;    // nins * APP_SIGNAL_VECTOR_SIZE, the block being assembled
  std::vector<double> mBlockOut;     // nouts * APP_SIGNAL_VECTOR_SIZE, the block just processed
  std::vector<double> mEmitRing;     // nouts * 8 * APP_SIGNAL_VECTOR_SIZE, produced -> device FIFO
  uint32_t mPendingCount = 0;        // frames assembled in mPendingIn
  uint32_t mEmitHead = 0;            // ring read position (frames)
  uint32_t mEmitCount = 0;           // frames in the ring
  bool mFirstBlock = true;           // fade the first produced block in
  // the one-time priming hold (see ProcessAudioBlock): kPrimeUndecided until the first
  // callback decides it; then one signal vector while the device blocks are not multiples of
  // the signal vector, released after the first delivered callback
  static constexpr uint32_t kPrimeUndecided = 0xFFFFFFFFu;
  uint32_t mPrimeHold = kPrimeUndecided;
  
  friend class IPlugAPP;
};

END_IPLUG_NAMESPACE
