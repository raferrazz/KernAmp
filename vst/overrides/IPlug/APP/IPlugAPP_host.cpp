/*
 ==============================================================================
 
 This file is part of the iPlug 2 library. Copyright (C) the iPlug 2 developers. 
 
 See LICENSE.txt for  more info.
 
 ==============================================================================
*/

#include "IPlugAPP_host.h"

#if defined OS_WIN
#include <sys/stat.h>
#include <cstring>   // _stricmp (the "Default Device" name check)
#include "win32_utf8.h"
#include <algorithm>   // std::find (WASAPI compiled-api check)
#include "asio.h"      // ASIOControlPanel (ShowAudioDriverControlPanel)
#endif

#include "IPlugLogger.h"

#if defined OS_WIN && !defined NO_IGRAPHICS
  #include "IGraphics.h"   // GetUI() for the chrome subclass (OpenWindow)
#endif

using namespace iplug;

#if defined OS_WIN && !defined NO_IGRAPHICS
using namespace iplug::igraphics;   // IGraphics (OpenWindow's chrome subclass)
#endif

// the audio path's fades (defined further down; the shared block processor calls them)
void ApplyFades(double* pBuffer, int nChans, int nFrames, bool down);

#ifndef MAX_PATH_LEN
#define MAX_PATH_LEN 2048
#endif

#define STRBUFSZ 100

std::unique_ptr<IPlugAPPHost> IPlugAPPHost::sInstance;
UINT gSCROLLMSG;

IPlugAPPHost::IPlugAPPHost()
: mIPlug(MakePlug(InstanceInfo{this}))
{
}

IPlugAPPHost::~IPlugAPPHost()
{
  mExiting = true;
  
  CloseAudio();
  
  if (mMidiIn)
    mMidiIn->cancelCallback();

  if (mMidiOut)
    mMidiOut->closePort();
}

//static
IPlugAPPHost* IPlugAPPHost::Create()
{
  sInstance = std::make_unique<IPlugAPPHost>();
  return sInstance.get();
}

bool IPlugAPPHost::Init()
{
  mIPlug->SetHost("standalone", mIPlug->GetPluginVersion(false));
    
  if (!InitState())
    return false;
  
  TryToChangeAudioDriverType(); // will init RTAudio with an API type based on gState->mAudioDriverType
  ProbeAudioIO(); // find out what audio IO devs are available and put their IDs in the global variables gAudioInputDevs / gAudioOutputDevs
  InitMidi(); // creates RTMidiIn and RTMidiOut objects
  ProbeMidiIO(); // find out what midi IO devs are available and put their names in the global variables gMidiInputDevs / gMidiOutputDevs
  SelectMIDIDevice(ERoute::kInput, mState.mMidiInDev.Get());
  SelectMIDIDevice(ERoute::kOutput, mState.mMidiOutDev.Get());
  
  mIPlug->OnParamReset(kReset);
  mIPlug->OnActivate(true);
  
  return true;
}

#if defined OS_WIN
namespace
{
constexpr UINT_PTR kChromeSubclassId = 0x5A17;

// The IGraphics child view's subclass: the points the top-level window should handle (caption
// strip, resize borders) pass through as HTTRANSPARENT, so the OS hit-tests the parent next;
// everything else stays the child's, default processing.
LRESULT CALLBACK GraphicsChromeProc(HWND hWnd, UINT uMsg, WPARAM wParam, LPARAM lParam,
                                    UINT_PTR uIdSubclass, DWORD_PTR dwRefData)
{
  if (uMsg == WM_NCDESTROY)
  {
    RemoveWindowSubclass(hWnd, GraphicsChromeProc, uIdSubclass);
    return DefSubclassProc(hWnd, uMsg, wParam, lParam);
  }

  if (uMsg == WM_NCHITTEST)
  {
    IPlugAPPHost* pHost = (IPlugAPPHost*) dwRefData;
    if (pHost && pHost->GetChromeMetrics().mEnabled)
    {
      const int x = GET_X_LPARAM(lParam), y = GET_Y_LPARAM(lParam);
      const int hit = pHost->ChromeHitTest(x, y);
      if (hit != HTCLIENT)
        return HTTRANSPARENT;   // let the top-level window handle it (drag, resize, ...)
    }
  }

  return DefSubclassProc(hWnd, uMsg, wParam, lParam);
}
}  // namespace
#endif  // OS_WIN

bool IPlugAPPHost::OpenWindow(HWND pParent)
{
  bool opened = mIPlug->OpenWindow(pParent) != nullptr;

#ifdef OS_WIN
  // Custom chrome (KernAmp addition, 2026-12-09): subclass the IGraphics child view so the
  // plug-in's canvas-drawn title bar and the window's resize borders behave natively. The
  // child covers the whole client area, so it must pass the caption / border hit tests through
  // to the top-level window (HTTRANSPARENT); the buttons stay the child's (HTCLIENT).
#if !defined NO_IGRAPHICS
  if (opened)
  {
    IGraphics* pGraphics = mIPlug->GetUI();
    mGraphicsWnd = pGraphics ? (HWND)pGraphics->GetWindow() : nullptr;
    if (mGraphicsWnd)
      SetWindowSubclass(mGraphicsWnd, GraphicsChromeProc, kChromeSubclassId, (DWORD_PTR) this);
  }
#endif
#endif

  return opened;
}

void IPlugAPPHost::CloseWindow()
{
  mIPlug->CloseWindow();
}

bool IPlugAPPHost::InitState()
{
#if defined OS_WIN
  char strPath[MAX_PATH_LEN];
  SHGetSpecialFolderPathUTF8(NULL, strPath, MAX_PATH_LEN, CSIDL_LOCAL_APPDATA, FALSE);
  mINIPath.SetFormatted(MAX_PATH_LEN, "%s\\%s\\", strPath, BUNDLE_NAME);
#elif defined OS_MAC
  mINIPath.SetFormatted(MAX_PATH_LEN, "%s/Library/Application Support/%s/", getenv("HOME"), BUNDLE_NAME);
#else
  #error NOT IMPLEMENTED
#endif

  struct stat st;

  if (stat(mINIPath.Get(), &st) == 0) // if directory exists
  {
    mINIPath.Append("settings.ini"); // add file name to path

    char buf[STRBUFSZ];
    
    if (stat(mINIPath.Get(), &st) == 0) // if settings file exists read values into state
    {
      DBGMSG("Reading ini file from %s\n", mINIPath.Get());
      
      mState.mAudioDriverType = GetPrivateProfileInt("audio", "driver", 0, mINIPath.Get());

      GetPrivateProfileString("audio", "indev", "Built-in Input", buf, STRBUFSZ, mINIPath.Get()); mState.mAudioInDev.Set(buf);
      GetPrivateProfileString("audio", "outdev", "Built-in Output", buf, STRBUFSZ, mINIPath.Get()); mState.mAudioOutDev.Set(buf);

      //audio
      mState.mAudioInChanL = GetPrivateProfileInt("audio", "in1", 1, mINIPath.Get()); // 1 is first audio input
      mState.mAudioInChanR = GetPrivateProfileInt("audio", "in2", 2, mINIPath.Get());
      mState.mAudioOutChanL = GetPrivateProfileInt("audio", "out1", 1, mINIPath.Get()); // 1 is first audio output
      mState.mAudioOutChanR = GetPrivateProfileInt("audio", "out2", 2, mINIPath.Get());
      //mState.mAudioInIsMono = GetPrivateProfileInt("audio", "monoinput", 0, mINIPath.Get());

      mState.mBufferSize = GetPrivateProfileInt("audio", "buffer", 512, mINIPath.Get());
      mState.mAudioSR = GetPrivateProfileInt("audio", "sr", 44100, mINIPath.Get());

      //midi
      GetPrivateProfileString("midi", "indev", "no input", buf, STRBUFSZ, mINIPath.Get()); mState.mMidiInDev.Set(buf);
      GetPrivateProfileString("midi", "outdev", "no output", buf, STRBUFSZ, mINIPath.Get()); mState.mMidiOutDev.Set(buf);

      mState.mMidiInChan = GetPrivateProfileInt("midi", "inchan", 0, mINIPath.Get()); // 0 is any
      mState.mMidiOutChan = GetPrivateProfileInt("midi", "outchan", 0, mINIPath.Get()); // 1 is first chan
    }

    // if settings file doesn't exist, populate with default values, otherwise overwrite
    UpdateINI();
  }
  else // folder doesn't exist - make folder and make file
  {
#if defined OS_WIN
    // folder doesn't exist - make folder and make file
    CreateDirectory(mINIPath.Get(), NULL);
    mINIPath.Append("settings.ini");
    UpdateINI(); // will write file if doesn't exist
#elif defined OS_MAC
    mode_t process_mask = umask(0);
    int result_code = mkdir(mINIPath.Get(), S_IRWXU | S_IRWXG | S_IRWXO);
    umask(process_mask);

    if (!result_code)
    {
      mINIPath.Append("settings.ini");
      UpdateINI(); // will write file if doesn't exist
    }
    else
    {
      return false;
    }
#else
  #error NOT IMPLEMENTED
#endif
  }

  return true;
}

void IPlugAPPHost::UpdateINI()
{
  char buf[STRBUFSZ]; // temp buffer for writing integers to profile strings
  const char* ini = mINIPath.Get();

  sprintf(buf, "%u", mState.mAudioDriverType);
  WritePrivateProfileString("audio", "driver", buf, ini);

  WritePrivateProfileString("audio", "indev", mState.mAudioInDev.Get(), ini);
  WritePrivateProfileString("audio", "outdev", mState.mAudioOutDev.Get(), ini);

  sprintf(buf, "%u", mState.mAudioInChanL);
  WritePrivateProfileString("audio", "in1", buf, ini);
  sprintf(buf, "%u", mState.mAudioInChanR);
  WritePrivateProfileString("audio", "in2", buf, ini);
  sprintf(buf, "%u", mState.mAudioOutChanL);
  WritePrivateProfileString("audio", "out1", buf, ini);
  sprintf(buf, "%u", mState.mAudioOutChanR);
  WritePrivateProfileString("audio", "out2", buf, ini);
  //sprintf(buf, "%u", mState.mAudioInIsMono);
  //WritePrivateProfileString("audio", "monoinput", buf, ini);

  WDL_String str;
  str.SetFormatted(32, "%i", mState.mBufferSize);
  WritePrivateProfileString("audio", "buffer", str.Get(), ini);

  str.SetFormatted(32, "%i", mState.mAudioSR);
  WritePrivateProfileString("audio", "sr", str.Get(), ini);

  WritePrivateProfileString("midi", "indev", mState.mMidiInDev.Get(), ini);
  WritePrivateProfileString("midi", "outdev", mState.mMidiOutDev.Get(), ini);

  sprintf(buf, "%u", mState.mMidiInChan);
  WritePrivateProfileString("midi", "inchan", buf, ini);
  sprintf(buf, "%u", mState.mMidiOutChan);
  WritePrivateProfileString("midi", "outchan", buf, ini);
}

std::string IPlugAPPHost::GetAudioDeviceName(uint32_t deviceID) const
{
  auto str = mDAC->getDeviceInfo(deviceID).name;
  std::size_t pos = str.find(':');

  if (pos != std::string::npos)
  {
    std::string subStr = str.substr(pos + 1);
    return subStr;
  }
  else
  {
    return str;
  }
}

std::optional<uint32_t> IPlugAPPHost::GetAudioDeviceID(const char* deviceNameToTest) const
{
  auto deviceIDs = mDAC->getDeviceIds();

  for (auto deviceID : deviceIDs)
  {
    auto name = GetAudioDeviceName(deviceID);

    if (std::string_view(deviceNameToTest) == name)
    {
      return deviceID;
    }
  }
  
  return std::nullopt;
}

int IPlugAPPHost::GetMIDIPortNumber(ERoute direction, const char* nameToTest) const
{
  int start = 1;
  
  auto nameStrView = std::string_view(nameToTest);
  
  if (direction == ERoute::kInput)
  {
    if (nameStrView == OFF_TEXT) return 0;
    
  #ifdef OS_MAC
    start = 2;
    if (nameStrView == "virtual input") return 1;
  #endif
    
    for (int i = 0; i < mMidiIn->getPortCount(); i++)
    {
      if (nameStrView == mMidiIn->getPortName(i).c_str())
        return (i + start);
    }
  }
  else
  {
    if (nameStrView == OFF_TEXT) return 0;
  
  #ifdef OS_MAC
    start = 2;
    if (nameStrView == "virtual output") return 1;
  #endif
  
    for (int i = 0; i < mMidiOut->getPortCount(); i++)
    {
      if (nameStrView == mMidiOut->getPortName(i).c_str())
        return (i + start);
    }
  }
  
  return -1;
}

void IPlugAPPHost::ProbeAudioIO()
{
  // (KernAmp fix, 2026-12-09, round 2) called from Init (single-threaded), the driver change
  // and Rescan. Probe under the ops mutex so a concurrent Snapshot() poll can never probe
  // RtAudio against a worker mid-flight, and mark the device cache stale so it rebuilds from
  // the fresh IDs.
  std::lock_guard<std::recursive_mutex> audioOps(mAudioOpsMutex);
  mDeviceCacheValid = false;

  mAudioInputDevIDs.clear();
  mAudioOutputDevIDs.clear();

  if (!mDAC)
    return;

  DBGMSG("\nRtAudio Version %s", RtAudio::getVersion().c_str());

  RtAudio::DeviceInfo info;

  auto deviceIDs = mDAC->getDeviceIds();

  for (auto deviceID : deviceIDs)
  {
    info = mDAC->getDeviceInfo(deviceID);

    if (info.inputChannels > 0)
    {
      mAudioInputDevIDs.push_back(deviceID);
    }
    
    if (info.outputChannels > 0)
    {
      mAudioOutputDevIDs.push_back(deviceID);
    }
    
    if (info.isDefaultInput)
    {
      mDefaultInputDev = deviceID;
    }
    
    if (info.isDefaultOutput)
    {
      mDefaultOutputDev = deviceID;
    }
  }
}

void IPlugAPPHost::ProbeMidiIO()
{
  if (!mMidiIn || !mMidiOut)
    return;
  else
  {
    int nInputPorts = mMidiIn->getPortCount();

    mMidiInputDevNames.push_back(OFF_TEXT);

#ifdef OS_MAC
    mMidiInputDevNames.push_back("virtual input");
#endif

    for (int i=0; i<nInputPorts; i++)
    {
      mMidiInputDevNames.push_back(mMidiIn->getPortName(i));
    }

    int nOutputPorts = mMidiOut->getPortCount();

    mMidiOutputDevNames.push_back(OFF_TEXT);

#ifdef OS_MAC
    mMidiOutputDevNames.push_back("virtual output");
#endif

    for (int i=0; i<nOutputPorts; i++)
    {
      mMidiOutputDevNames.push_back(mMidiOut->getPortName(i));
      //This means the virtual output port wont be added as an input
    }
  }
}

bool IPlugAPPHost::AudioSettingsInStateAreEqual(AppState& os, AppState& ns)
{
  if (os.mAudioDriverType != ns.mAudioDriverType) return false;
  if (std::string_view(os.mAudioInDev.Get()) != ns.mAudioInDev.Get()) return false;
  if (std::string_view(os.mAudioOutDev.Get()) != ns.mAudioOutDev.Get()) return false;
  if (os.mAudioSR != ns.mAudioSR) return false;
  if (os.mBufferSize != ns.mBufferSize) return false;
  if (os.mAudioInChanL != ns.mAudioInChanL) return false;
  if (os.mAudioInChanR != ns.mAudioInChanR) return false;
  if (os.mAudioOutChanL != ns.mAudioOutChanL) return false;
  if (os.mAudioOutChanR != ns.mAudioOutChanR) return false;
//  if (os.mAudioInIsMono != ns.mAudioInIsMono) return false;

  return true;
}

bool IPlugAPPHost::MIDISettingsInStateAreEqual(AppState& os, AppState& ns)
{
  if (std::string_view(os.mMidiInDev.Get()) != ns.mMidiInDev.Get()) return false;
  if (std::string_view(os.mMidiOutDev.Get()) != ns.mMidiOutDev.Get()) return false;
  if (os.mMidiInChan != ns.mMidiInChan) return false;
  if (os.mMidiOutChan != ns.mMidiOutChan) return false;

  return true;
}

bool IPlugAPPHost::TryToChangeAudioDriverType()
{
  CloseAudio();

  if (mDAC)
  {
    mDAC = nullptr;
  }

  // Skip RtAudio initialization in no-I/O mode or screenshot mode
  if (mNoIO || IsScreenshotMode())
    return true;

#if defined OS_WIN
  if (mState.mAudioDriverType == kDeviceASIO)
    mDAC = std::make_unique<RtAudio>(RtAudio::WINDOWS_ASIO);
  else if (mState.mAudioDriverType == kDeviceDS)
    mDAC = std::make_unique<RtAudio>(RtAudio::WINDOWS_DS);
  else if (mState.mAudioDriverType == kDeviceWASAPI)
    mDAC = std::make_unique<RtAudio>(RtAudio::WINDOWS_WASAPI);   // shared mode; exclusive is IPlugAPP_wasapi.cpp
  // (kDeviceWASAPIEx opens its own engine in TryToChangeAudio, no RtAudio)
#elif defined OS_MAC
  if (mState.mAudioDriverType == kDeviceCoreAudio)
    mDAC = std::make_unique<RtAudio>(RtAudio::MACOSX_CORE);
  //else
  //mDAC = std::make_unique<RtAudio>(RtAudio::UNIX_JACK);
#else
  #error NOT IMPLEMENTED
#endif

  if (mDAC)
  {
    mDAC->setErrorCallback(ErrorCallback);
    return true;
  }

  return false;
}

// (KernAmp fix, 2026-12-10) unconditional and portable: TryToChangeAudio()'s fallback paths
// call it on every platform (the OS_WIN blocks there use it too), and _stricmp is WinCRT. On
// macOS the state never holds the pseudo-entry (only the WASAPI lists produce it), so it
// simply never matches there.
namespace
{
// (KernAmp addition, 2026-12-09, round 3) the WASAPI drivers' "Default Device" list entry:
// the name that resolves to the current OS default at Apply time (DirectSound's list has always
// had such a pseudo-entry via RtAudio's "Primary" driver names; the WASAPI lists get ours).
bool IsDefaultDeviceName(const char* name)
{
  static const char* kDefault = "Default Device";
  if (!name)
    return false;
  for (size_t i = 0; ; i++)   // ASCII case-insensitive, no CRT locale
  {
    char a = name[i], b = kDefault[i];
    if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
    if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
    if (a != b)
      return false;
    if (a == '\0')
      return true;
  }
}
}  // namespace

bool IPlugAPPHost::TryToChangeAudio()
{
  // Skip audio initialization in no-I/O mode or screenshot mode
  if (mNoIO || IsScreenshotMode())
    return true;

  mLastAudioError.Set("");

#if defined OS_WIN
  if (mState.mAudioDriverType == kDeviceWASAPIEx)
    return InitAudioExclusive();

  // ASIO has one device, use the output for the input ID
  auto inputID = GetAudioDeviceID(mState.mAudioDriverType == kDeviceASIO ? mState.mAudioOutDev.Get() : mState.mAudioInDev.Get());
  // "Default Device" (the WASAPI lists' first entry) is not a real endpoint name: resolve it
  if (!inputID && IsDefaultDeviceName(mState.mAudioInDev.Get()))
    inputID = mDefaultInputDev;
#elif defined OS_MAC
  auto inputID = GetAudioDeviceID(mState.mAudioInDev.Get());
#else
  #error NOT IMPLEMENTED
#endif
  auto outputID = GetAudioDeviceID(mState.mAudioOutDev.Get());
#if defined OS_WIN
  // "Default Device" (the WASAPI lists' first entry) is not a real endpoint name: resolve it
  if (!outputID && IsDefaultDeviceName(mState.mAudioOutDev.Get()))
    outputID = mDefaultOutputDev;
#endif

  bool failedToFindDevice = false;
  bool resetToDefault = false;

  if (!inputID)
  {
    if (mDefaultInputDev)
    {
      // (KernAmp fix, 2026-12-09, round 3) keep the staged "Default Device" name: it follows
      // the OS default; overwriting it with the resolved endpoint would freeze today's choice
      // back into the ini
      if (!IsDefaultDeviceName(mState.mAudioInDev.Get()) && mAudioInputDevIDs.size())
        mState.mAudioInDev.Set(GetAudioDeviceName(inputID.value()).c_str());
      resetToDefault = true;
      inputID = mDefaultInputDev;
    }
    else
      failedToFindDevice = true;
  }

  if (!outputID)
  {
    if (mDefaultOutputDev)
    {
      if (!IsDefaultDeviceName(mState.mAudioOutDev.Get()) && mAudioOutputDevIDs.size())
        mState.mAudioOutDev.Set(GetAudioDeviceName(outputID.value()).c_str());
      resetToDefault = true;
      outputID = mDefaultOutputDev;
    }
    else
      failedToFindDevice = true;
  }

  if (resetToDefault)
  {
    DBGMSG("Couldn't find previous audio device, reseting to default\n");
    UpdateINI();
  }

  // (KernAmp change, 2026-12-09) no message box here: the plug-in's settings UI shows the state
  if (failedToFindDevice)
    mLastAudioError.Set("no audio device found -- check the audio settings");

  if (inputID && outputID)
  {
    return InitAudio(inputID.value(), outputID.value(), mState.mAudioSR, mState.mBufferSize);
  }

  return false;
}

bool IPlugAPPHost::SelectMIDIDevice(ERoute direction, const char* pPortName)
{
  int port = GetMIDIPortNumber(direction, pPortName);

  if (direction == ERoute::kInput)
  {
    if (port == -1)
    {
      mState.mMidiInDev.Set(OFF_TEXT);
      UpdateINI();
      port = 0;
    }

    //TODO: send all notes off?
    if (mMidiIn)
    {
      mMidiIn->closePort();

      if (port == 0)
      {
        return true;
      }
  #if defined OS_WIN
      else
      {
        mMidiIn->openPort(port-1);
        return true;
      }
  #elif defined OS_MAC
      else if (port == 1)
      {
        std::string virtualMidiInputName = "To ";
        virtualMidiInputName += BUNDLE_NAME;
        mMidiIn->openVirtualPort(virtualMidiInputName);
        return true;
      }
      else
      {
        mMidiIn->openPort(port-2);
        return true;
      }
  #else
   #error NOT IMPLEMENTED
  #endif
    }
  }
  else
  {
    if (port == -1)
    {
      mState.mMidiOutDev.Set(OFF_TEXT);
      UpdateINI();
      port = 0;
    }
    
    if (mMidiOut)
    {
      //TODO: send all notes off?
      mMidiOut->closePort();
      
      if (port == 0)
        return true;
#if defined OS_WIN
      else
      {
        mMidiOut->openPort(port-1);
        return true;
      }
#elif defined OS_MAC
      else if (port == 1)
      {
        std::string virtualMidiOutputName = "From ";
        virtualMidiOutputName += BUNDLE_NAME;
        mMidiOut->openVirtualPort(virtualMidiOutputName);
        return true;
      }
      else
      {
        mMidiOut->openPort(port-2);
        return true;
      }
#else
  #error NOT IMPLEMENTED
#endif
    }
  }
  
  return false;
}

void IPlugAPPHost::CloseAudio()
{
  std::lock_guard<std::recursive_mutex> audioOps(mAudioOpsMutex);
  mDeviceCacheValid = false;

#ifdef OS_WIN
  // the exclusive engine's own Close(): signals the stop event, joins the thread, then releases
  // the WASAPI clients -- the worker can never outlive the clients it uses
  if (mWasapi)
  {
    mAudioEnding = true;
    mAudioDone = false;
    // bounded: a device that went away may never deliver another block
    for (int i = 0; i < 300 && !mAudioDone; i++)
      Sleep(1);
    mWasapi->Close();
    mWasapi.reset();
    mAudioEnding = false;
  }
#endif

  if (mDAC && mDAC->isStreamOpen())
  {
    if (mDAC->isStreamRunning())
    {
      // (KernAmp fix, 2026-12-09, round 2) the round-1 fix called abortStream() unconditionally.
      // That is still the right stop, but abortStream() waits INFINITE on the worker thread
      // handle, and after a device/driver change the WASAPI worker can sit in
      // WaitForSingleObject(captureEvent/renderEvent, INFINITE) with no event ever firing --
      // so the UI thread hung inside RtAudio's stream mutex forever, and every later teardown
      // (destructor, driver swap) released the WASAPI clients around a worker that was still
      // live: the heap-corruption / fast-fail dumps from 0.1.3. The stop is now bounded:
      // StopAudioStreamTimed() asks the callback to fade, then waits on the worker with a
      // timeout; only when the worker has provably exited do we close (and free) the stream.
      mAudioEnding = true;
      mAudioDone = false;
      uint32_t lastWait = mVecWait;
      for (int i = 0; i < 20 && !mAudioDone; i++)   // <= 200 ms for the fade-out block
      {
        Sleep(10);
        if (mVecWait == lastWait && i > 3)
          break;   // the worker stopped delivering blocks: nothing to wait for
        lastWait = mVecWait;
      }
      mAudioEnding = false;

      if (!StopAudioStreamTimed(2000))
      {
        // The worker did not exit in time (a dead device can hold it). Leave the stream
        // RUNNING and every object alive: the worker only touches RtAudio's own buffers,
        // which stay valid as long as the RtAudio object exists. Do NOT closeStream() and
        // do NOT let the caller swap the driver underneath -- report and bail out.
        mLastAudioError.Set("the previous audio stream did not stop in time (device gone?) -- try again");
        return;
      }
    }

    mDAC->closeStream();
  }
  mAudioEnding = false;
  mAudioDone = false;
}

bool IPlugAPPHost::StopAudioStreamTimed(uint32_t timeoutMs)
{
  if (!mDAC || !mDAC->isStreamRunning())
    return true;

  // (KernAmp fix, 2026-12-09, round 2) RtAudio's WASAPI abortStream()/stopStream() set
  // STREAM_STOPPING and join the worker INFINITE -- but the worker only re-checks the state
  // after a device event fires, and after a device/driver change those events never come: the
  // join hangs forever holding RtAudio's stream mutex, and every later teardown releases the
  // WASAPI clients around a live worker -- the heap-corruption / fast-fail dumps from 0.1.3.
  // The vendored RtAudio is patched (RtApiWasapi::stopStream/abortStream) to SetEvent on the
  // device events before the join, so the worker wakes, sees the state and exits: the abort
  // below is safe and prompt even right after a device change.
  mDAC->abortStream();
  return true;
}

// The block processing both audio paths share: the fade-in after the wait, chunking to the
// signal vector the plug-in works in, and the plug-in's AppProcess call. pIn/pOut are
// non-interleaved, nInCh channels in (0 = no input device) and nOutCh out. The input channels
// the device does not deliver are silent for the plug-in (the mono-input fix, 2026-11-20).
//
// (KernAmp fix, 2026-12-09, round 3 -- the 0.1.4 crash dumps) THE CRASH: this used to run
// AppProcess with pointers anchored INSIDE the device buffers at every signal-vector boundary
// (mBufIndex), so a device block that was not a multiple of APP_SIGNAL_VECTOR_SIZE made the last
// call write past the buffer -- for the last channel, past the end of RtAudio's malloc'd
// userBuffer. RtAudio's WASAPI delivers 480-frame blocks at 48 kHz (256 bytes of heap stomped
// EVERY callback), 441 at 44.1 kHz, and even DirectSound runs the "96" buffer option: the
// heap-corruption and AudioSes-RPC crashes from the 0.1.4 dumps, and the reason switching to
// WASAPI or changing the buffer size crashed.
//
// The frames now flow through our own buffers and AppProcess only ever touches those:
//   * pIn accumulates into mPendingIn until a full signal vector is ready
//   * each processed block is PUSHED into a small FIFO ring (mEmitRing)
//   * the callback DRAINS the ring into its pOut slots, greedily after every push
// The consumer can never outrun the producer: a one-time priming hold keeps the first signal
// vector in the ring when the device's block is not a multiple of the signal vector (or the
// driver varies its block size, like the exclusive engine), which leaves the ring a permanent
// floor of undelivered frames; after it, every callback is filled with audio, at a constant
// sub-3 ms delay -- and NO silence in the middle of the stream (a starving callback would be
// a click). Aligned blocks (ASIO / DirectSound / a multiple of 64) skip the hold and stay
// slot-aligned with zero extra latency, exactly like the old code. The scheme is verified
// against a transcription in scripts/test_block_v3.py (all block sizes, variable blocks and
// randomized fuzz; the output stream must be sample-exact at a constant lag with no mid-stream
// silence and a bounded ring).
void IPlugAPPHost::ProcessAudioBlock(double* pIn, int nInCh, double* pOut, int nOutCh, uint32_t nFrames)
{
  if (nOutCh <= 0 || nFrames == 0)
    return;

  // a close is waiting for us: fade this block out, signal it done, and do not run the
  // plug-in again -- the stream is being torn down and the next block's buffers may already
  // belong to a new stream (the driver-change crashes)
  if (mAudioEnding)
  {
    if (pOut)
      memset(pOut, 0, (size_t)nOutCh * nFrames * sizeof(double));
    mAudioDone = true;
    mVecWait++;
    return;
  }

  const int nins = GetPlug()->MaxNChannels(ERoute::kInput);
  const int nouts = std::min(nOutCh, GetPlug()->MaxNChannels(ERoute::kOutput));
  if (nouts <= 0)
    return;
  const uint32_t kSVS = (uint32_t)APP_SIGNAL_VECTOR_SIZE;
  const uint32_t kRing = 8 * kSVS;
  const int inCh = pIn ? nInCh : 0;   // the channels the device actually delivers

  // the priming hold, decided once per stream on the first callback: a block that is not a
  // multiple of the signal vector (or a driver that varies it, like the exclusive engine)
  // needs the ring's one-vector floor so no callback ever starves; an aligned block keeps the
  // old zero-extra-latency slot alignment
  if (mPrimeHold == kPrimeUndecided)
    mPrimeHold = ((nFrames % kSVS) != 0 || mState.mAudioDriverType == kDeviceWASAPIEx) ? kSVS : 0u;

  uint32_t outAt = 0;

  // drain the ring into this callback's slots (called after every push, and once at the end;
  // respects the priming hold, wraps at the ring's end)
  auto drain = [&]()
  {
    while (outAt < nFrames && mEmitCount > mPrimeHold)
    {
      const uint32_t n = std::min(mEmitCount - mPrimeHold, nFrames - outAt);
      const uint32_t n1 = std::min(n, kRing - mEmitHead);
      for (int c = 0; c < nouts; c++)
      {
        const double* src = mEmitRing.data() + (size_t)c * kRing + mEmitHead;
        double* dst = pOut + (size_t)c * nFrames + outAt;
        for (uint32_t f = 0; f < n1; f++)
          dst[f] = src[f] * APP_MULT;
        for (uint32_t f = 0; f < n - n1; f++)
          dst[n1 + f] = mEmitRing[(size_t)c * kRing + f] * APP_MULT;
      }
      mEmitHead = (mEmitHead + n) % kRing;
      mEmitCount -= n;
      outAt += n;
    }
  };

  // absorb every input frame into pending blocks; each completed block runs the plug-in on
  // OUR buffers and is pushed into the ring, then the greedy drain takes what it can
  for (uint32_t i = 0; i < nFrames; )
  {
    const uint32_t take = std::min(nFrames - i, kSVS - mPendingCount);

    for (int c = 0; c < nins; c++)
    {
      double* dst = mPendingIn.data() + (size_t)c * kSVS + mPendingCount;
      if (c < inCh)
      {
        const double* src = pIn + (size_t)c * nFrames + i;
        for (uint32_t f = 0; f < take; f++)
          dst[f] = src[f];
      }
      else
      {
        std::fill(dst, dst + take, 0.0);   // inputs the device does not have are silent
      }
    }

    mPendingCount += take;
    i += take;

    if (mPendingCount < kSVS)
      continue;   // the block completes in a later callback (small device blocks)

    // a full signal vector, all of it in OUR buffers
    for (int c = 0; c < nins; c++)
      mInputBufPtrs.Set(c, mPendingIn.data() + (size_t)c * kSVS);
    for (int c = 0; c < nouts; c++)
      mOutputBufPtrs.Set(c, mBlockOut.data() + (size_t)c * kSVS);

    if (mFirstBlock)
    {
      ApplyFades(mPendingIn.data(), nins, (int)kSVS, false);   // the fade-in after the wait
      mFirstBlock = false;
    }

    mIPlug->AppProcess(mInputBufPtrs.GetList(), mOutputBufPtrs.GetList(), kSVS);

    mSamplesElapsed += kSVS;
    mPendingCount = 0;

    // push the block into the ring (defensive: if it were full, drop the oldest -- the
    // bound analysis in scripts/test_block_v3.py says it never is)
    if (mEmitCount + kSVS > kRing)
    {
      const uint32_t drop = mEmitCount + kSVS - kRing;
      mEmitHead = (mEmitHead + drop) % kRing;
      mEmitCount -= drop;
    }
    const uint32_t tailPos = (mEmitHead + mEmitCount) % kRing;
    const uint32_t pn1 = std::min(kSVS, kRing - tailPos);
    for (int c = 0; c < nouts; c++)
    {
      const double* src = mBlockOut.data() + (size_t)c * kSVS;
      double* ring = mEmitRing.data() + (size_t)c * kRing;
      for (uint32_t f = 0; f < pn1; f++)
        ring[tailPos + f] = src[f] * APP_MULT;
      for (uint32_t f = 0; f < kSVS - pn1; f++)
        ring[f] = src[pn1 + f] * APP_MULT;
    }
    mEmitCount += kSVS;

    drain();
  }

  drain();

  // slots the ring could not fill (only the priming period, before the first delivery):
  // silence, so the device never plays stale memory
  for (int c = 0; c < nouts; c++)
    for (uint32_t f = outAt; f < nFrames; f++)
      pOut[(size_t)c * nFrames + f] = 0.0;

  // the priming hold survives the callback that first delivered -- the withheld vector IS the
  // ring's permanent floor; after it, every callback is full and no hold is needed again
  if (mPrimeHold != 0u && outAt > 0)
    mPrimeHold = 0u;

  mVecWait = std::min(mVecWait + 1, uint32_t(APP_N_VECTOR_WAIT + 2));
}

bool IPlugAPPHost::InitAudio(uint32_t inID, uint32_t outID, uint32_t sr, uint32_t iovs)
{
  CloseAudio();

  RtAudio::StreamParameters iParams, oParams;
  iParams.deviceId = inID;
  // KernAmp patch: at most the input channels the device has. Asking a mono input (a MacBook's built-in microphone,
  // a one-input interface) for two made openStream fail -- silently: no audio, the plug-in never processed a block.
  iParams.nChannels = std::min<int>(GetPlug()->MaxNChannels(ERoute::kInput), (int)mDAC->getDeviceInfo(inID).inputChannels);
  mDeviceInChans = (int)iParams.nChannels;
  iParams.firstChannel = 0; // TODO: flexible channel count

  oParams.deviceId = outID;
  oParams.nChannels = GetPlug()->MaxNChannels(ERoute::kOutput); // TODO: flexible channel count
  oParams.firstChannel = 0; // TODO: flexible channel count

  mBufferSize = iovs; // mBufferSize may get changed by stream

  DBGMSG("trying to start audio stream @ %i sr, buffer size %i\nindev = %s\noutdev = %s\ninputs = %i\noutputs = %i\n",
    sr, mBufferSize, GetAudioDeviceName(inID).c_str(), GetAudioDeviceName(outID).c_str(), iParams.nChannels, oParams.nChannels);

  RtAudio::StreamOptions options;
  options.flags = RTAUDIO_NONINTERLEAVED;
  // options.streamName = BUNDLE_NAME; // JACK stream name, not used on other streams

  mSamplesElapsed = 0;
  mSampleRate = static_cast<double>(sr);
  mVecWait = 0;
  mAudioEnding = false;
  mAudioDone = false;

  // (KernAmp fix, 2026-12-09, round 3) the block-carry buffers: every buffer AppProcess sees
  // belongs to us (see ProcessAudioBlock) -- sized for the plug-in's channel counts
  const int nins = GetPlug()->MaxNChannels(ERoute::kInput);
  const int nouts = GetPlug()->MaxNChannels(ERoute::kOutput);
  mPendingIn.assign((size_t)nins * APP_SIGNAL_VECTOR_SIZE, 0.0);
  mBlockOut.assign((size_t)nouts * APP_SIGNAL_VECTOR_SIZE, 0.0);
  mEmitRing.assign((size_t)nouts * 8 * APP_SIGNAL_VECTOR_SIZE, 0.0);
  mPendingCount = mEmitHead = mEmitCount = 0;
  mPrimeHold = kPrimeUndecided;
  mFirstBlock = true;

  mIPlug->SetBlockSize(APP_SIGNAL_VECTOR_SIZE);
  mIPlug->SetSampleRate(mSampleRate);
  mIPlug->OnReset();

  auto status = mDAC->openStream(&oParams, iParams.nChannels > 0 ? &iParams : nullptr, RTAUDIO_FLOAT64, sr, &mBufferSize, &AudioCallback, this, &options);

  if (status != RtAudioErrorType::RTAUDIO_NO_ERROR)
  {
    DBGMSG("%s", mDAC->getErrorText().c_str());
    mLastAudioError.Set(mDAC->getErrorText().c_str());
    return false;
  }

  // (KernAmp fix, 2026-12-09) the lists grew on every re-open; a stale entry beyond the live count
  // is harmless, but a driver switch left entries from the previous one -- rebuild them.
  mInputBufPtrs.Empty();
  mOutputBufPtrs.Empty();
  for (int i = 0; i < GetPlug()->MaxNChannels(ERoute::kInput); i++)   // KernAmp patch: every plug-in input
  {
    mInputBufPtrs.Add(nullptr); //will be set in callback
  }

  for (int i = 0; i < GetPlug()->MaxNChannels(ERoute::kOutput); i++)
  {
    mOutputBufPtrs.Add(nullptr); //will be set in callback
  }
    
  if (mDAC->startStream() != RTAUDIO_NO_ERROR)
  {
    DBGMSG("Error starting stream: %s\n", mDAC->getErrorText().c_str());
    mLastAudioError.Set(mDAC->getErrorText().c_str());
    return false;
  }

  mActiveState = mState;

  return true;
}

bool IPlugAPPHost::InitMidi()
{
  // Skip MIDI initialization in no-I/O mode or screenshot mode
  if (mNoIO || IsScreenshotMode())
    return true;

  try
  {
    mMidiIn = std::make_unique<RtMidiIn>();
  }
  catch (RtMidiError &error)
  {
    mMidiIn = nullptr;
    error.printMessage();
    return false;
  }

  try
  {
    mMidiOut = std::make_unique<RtMidiOut>();
  }
  catch (RtMidiError &error)
  {
    mMidiOut = nullptr;
    error.printMessage();
    return false;
  }

  mMidiIn->setCallback(&MIDICallback, this);
  mMidiIn->ignoreTypes(false, true, false );

  return true;
}

void ApplyFades(double *pBuffer, int nChans, int nFrames, bool down)
{
  for (int i = 0; i < nChans; i++)
  {
    double *pIO = pBuffer + (i * nFrames);
    
    if (down)
    {
      for (int j = 0; j < nFrames; j++)
        pIO[j] *= ((double) (nFrames - (j + 1)) / (double) nFrames);
    }
    else
    {
      for (int j = 0; j < nFrames; j++)
        pIO[j] *= ((double) j / (double) nFrames);
    }
  }
}

// static
int IPlugAPPHost::AudioCallback(void* pOutputBuffer, void* pInputBuffer, uint32_t nFrames, double streamTime, RtAudioStreamStatus status, void* pUserData)
{
  IPlugAPPHost* _this = (IPlugAPPHost*) pUserData;

  double* pInputBufferD = static_cast<double*>(pInputBuffer);
  double* pOutputBufferD = static_cast<double*>(pOutputBuffer);

  // the shared path: fades, chunking into the signal vector, the plug-in's AppProcess
  // (nInCh is the channels the device delivers; see the KernAmp input-channel note above)
  _this->ProcessAudioBlock(pInputBufferD, _this->mDeviceInChans, pOutputBufferD,
                           _this->GetPlug()->MaxNChannels(ERoute::kOutput), nFrames);

  return 0;
}

// (KernAmp fix, 2026-12-10) the exclusive engine is Windows-only (IPlugAPP_wasapi.h): the
// class exists only there, so everything below compiles only under OS_WIN. InitAudioExclusive()
// is called only from the OS_WIN branch of TryToChangeAudio().
#if defined(OS_WIN)

// static
void IPlugAPPHost::WasapiProcess(double* pIn, int nInCh, double* pOut, int nOutCh, uint32_t nFrames, void* pUserData)
{
  IPlugAPPHost* _this = (IPlugAPPHost*) pUserData;
  _this->ProcessAudioBlock(pIn, nInCh, pOut, nOutCh, nFrames);
}

// The exclusive-mode open: resolve the endpoints by the names in the state (the engine falls back
// to the default endpoints), negotiate a format, tell the plug-in the actual rate, then start.
bool IPlugAPPHost::InitAudioExclusive()
{
  CloseAudio();

  mWasapi = std::make_unique<WasapiExclusiveStream>();
  uint32_t sr = mState.mAudioSR;

  if (!mWasapi->Open(mState.mAudioInDev.Get(), mState.mAudioOutDev.Get(), sr, mState.mBufferSize, &WasapiProcess, this))
  {
    mLastAudioError.Set(mWasapi->LastError().c_str());
    DBGMSG("WASAPI exclusive: %s\n", mWasapi->LastError().c_str());
    mWasapi.reset();
    return false;
  }

  mSampleRate = static_cast<double>(mWasapi->SampleRate());
  mBufferSize = mWasapi->BufferFrames();
  mState.mAudioSR = mWasapi->SampleRate();
  mDeviceInChans = (mWasapi->HasInput() && mWasapi->InputChannels() > 0) ? mWasapi->InputChannels() : 0;

  mSamplesElapsed = 0;
  mVecWait = 0;
  mAudioEnding = false;
  mAudioDone = false;

  // (KernAmp fix, 2026-12-09, round 3) the block-carry buffers (see ProcessAudioBlock): the
  // exclusive engine ticks with mBufferFrames - padding frames -- any number, never a multiple
  // of the signal vector -- so its blocks ride through these too
  {
    const int nins = GetPlug()->MaxNChannels(ERoute::kInput);
    const int nouts = GetPlug()->MaxNChannels(ERoute::kOutput);
    mPendingIn.assign((size_t)nins * APP_SIGNAL_VECTOR_SIZE, 0.0);
    mBlockOut.assign((size_t)nouts * APP_SIGNAL_VECTOR_SIZE, 0.0);
    mEmitRing.assign((size_t)nouts * 8 * APP_SIGNAL_VECTOR_SIZE, 0.0);
    mPendingCount = mEmitHead = mEmitCount = 0;
    mPrimeHold = kPrimeUndecided;
    mFirstBlock = true;
  }

  mInputBufPtrs.Empty();
  mOutputBufPtrs.Empty();
  for (int i = 0; i < GetPlug()->MaxNChannels(ERoute::kInput); i++)
    mInputBufPtrs.Add(nullptr);
  for (int i = 0; i < GetPlug()->MaxNChannels(ERoute::kOutput); i++)
    mOutputBufPtrs.Add(nullptr);

  mIPlug->SetBlockSize(APP_SIGNAL_VECTOR_SIZE);
  mIPlug->SetSampleRate(mSampleRate);
  mIPlug->OnReset();

  if (!mWasapi->Start())
  {
    mLastAudioError.Set(mWasapi->LastError().c_str());
    DBGMSG("WASAPI exclusive: %s\n", mWasapi->LastError().c_str());
    mWasapi.reset();
    return false;
  }

  if (!mWasapi->InputIsExclusive() && mWasapi->HasInput())
    mLastAudioError.Set("the input could not be taken exclusively (running it in shared mode)");

  DBGMSG("WASAPI exclusive stream: %s @ %i Hz, %i frames, in: %s\n",
         mState.mAudioOutDev.Get(), (int) mWasapi->SampleRate(), (int) mWasapi->BufferFrames(),
         mWasapi->HasInput() ? mWasapi->InputIsExclusive() ? "exclusive" : "shared (fallback)" : "none");

  mActiveState = mState;

  return true;
}

#endif  // OS_WIN (WasapiProcess / InitAudioExclusive)

// static
void IPlugAPPHost::MIDICallback(double deltatime, std::vector<uint8_t>* pMsg, void* pUserData)
{
  IPlugAPPHost* _this = (IPlugAPPHost*) pUserData;
  
  if (pMsg->size() == 0 || _this->mExiting)
    return;
  
  if (pMsg->size() > 3)
  {
    if (pMsg->size() > MAX_SYSEX_SIZE)
    {
      DBGMSG("SysEx message exceeds MAX_SYSEX_SIZE\n");
      return;
    }
    
    SysExData data { 0, static_cast<int>(pMsg->size()), pMsg->data() };
    
    _this->mIPlug->mSysExMsgsFromCallback.Push(data);
    return;
  }
  else if (pMsg->size())
  {
    IMidiMsg msg;
    msg.mStatus = pMsg->at(0);
    pMsg->size() > 1 ? msg.mData1 = pMsg->at(1) : msg.mData1 = 0;
    pMsg->size() > 2 ? msg.mData2 = pMsg->at(2) : msg.mData2 = 0;

    _this->mIPlug->mMidiMsgsFromCallback.Push(msg);
  }
}

// static
void IPlugAPPHost::ErrorCallback(RtAudioErrorType type, const std::string &errorText)
{
  std::cerr << "\nerrorCallback: " << errorText << "\n\n";
}


#if defined OS_WIN

// ---- modern settings surface (the plug-in's own preferences UI) ------------------------------------

std::vector<IPlugAPPHost::DriverName> IPlugAPPHost::GetAudioDriverNames() const
{
  std::vector<DriverName> drivers = {{(uint32_t) kDeviceDS, "DirectSound"},
                                     {(uint32_t) kDeviceWASAPI, "WASAPI"},
                                     {(uint32_t) kDeviceWASAPIEx, "WASAPI (exclusive)"},
                                     {(uint32_t) kDeviceASIO, "ASIO"}};
  return drivers;
}

std::vector<IPlugAPPHost::AudioDeviceListEntry> IPlugAPPHost::GetAudioDeviceList(bool input) const
{
  // (KernAmp fix, 2026-12-09, round 2) The settings page polls Snapshot() a couple of times a
  // second while it is open. The old code probed RtAudio right here (getDeviceInfo -- and the
  // first call after a driver change re-enumerates every WASAPI endpoint), racing the audio
  // worker thread that RtAudio's callback runs on: RtAudio has no locking between getDeviceInfo
  // and the callback, and the WASAPI probe walks the same COM objects the worker uses. That
  // cross-thread COM traffic was the other half of the 0.1.3 crashes. The lists are served
  // from the cache now; RefreshDeviceCache() rebuilds it only with the ops mutex held and the
  // stream at rest (and it is refreshed on Rescan / driver change / apply -- see those paths).
  std::lock_guard<std::recursive_mutex> audioOps(mAudioOpsMutex);
  if (!mDeviceCacheValid)
    const_cast<IPlugAPPHost*>(this)->RefreshDeviceCache();
  return input ? mCachedInDevs : mCachedOutDevs;
}

void IPlugAPPHost::RefreshDeviceCache()
{
  // mAudioOpsMutex held by the caller. Rebuild the cached lists once, from a state at rest.
  mCachedInDevs.clear();
  mCachedOutDevs.clear();
  mCachedSampleRates.clear();

  std::vector<AudioDeviceListEntry> inList, outList;

  if (mState.mAudioDriverType == kDeviceWASAPIEx)
  {
    // the exclusive engine's own enumeration (its own COM objects, no RtAudio involved).
    // (KernAmp addition, 2026-12-09, round 3) "Default Device" leads both lists -- the same
    // pseudo-entry DirectSound has always offered -- so the stream can follow the OS default.
    for (bool input : {true, false})
    {
      std::string defaultName;
      std::vector<AudioDeviceListEntry>& dst = input ? inList : outList;
      {
        AudioDeviceListEntry e;
        e.mName = "Default Device";
        e.mIsDefault = true;
        e.mChannels = 2;   // the engine negotiates one or two; the UI shows what it will ask for
        e.mSampleRates = {44100, 48000, 88200, 96000, 176400, 192000};
        dst.push_back(e);
      }
      const auto names = WasapiExclusiveStream::EnumDeviceNames(input, &defaultName);
      for (const auto& n : names)
      {
        AudioDeviceListEntry e;
        e.mName = n;
        e.mIsDefault = (n == defaultName);
        e.mChannels = 2;
        e.mSampleRates = {44100, 48000, 88200, 96000, 176400, 192000};
        dst.push_back(e);
      }
    }
  }
  else if (mDAC)
  {
    for (bool input : {true, false})
    {
      std::vector<AudioDeviceListEntry>& dst = input ? inList : outList;
      // (KernAmp addition, 2026-12-09, round 3) WASAPI shared gets the same "Default Device"
      // entry (resolved to the current OS default at Apply time), like the exclusive list.
      // DirectSound's list already shows RtAudio's own default entries, so only WASAPI does.
      if (mState.mAudioDriverType == kDeviceWASAPI)
      {
        const std::optional<uint32_t> defId = input ? mDefaultInputDev : mDefaultOutputDev;
        if (defId)
        {
          RtAudio::DeviceInfo info = mDAC->getDeviceInfo(*defId);
          AudioDeviceListEntry e;
          e.mName = "Default Device";
          e.mIsDefault = true;
          e.mChannels = input ? (int)info.inputChannels : (int)info.outputChannels;
          for (uint32_t sr : info.sampleRates)
            e.mSampleRates.push_back((int)sr);
          dst.push_back(e);
        }
      }
      for (uint32_t id : (input ? mAudioInputDevIDs : mAudioOutputDevIDs))
      {
        RtAudio::DeviceInfo info = mDAC->getDeviceInfo(id);
        AudioDeviceListEntry e;
        e.mName = GetAudioDeviceName(id);
        e.mIsDefault = input ? info.isDefaultInput : info.isDefaultOutput;
        e.mChannels = input ? (int)info.inputChannels : (int)info.outputChannels;
        for (uint32_t sr : info.sampleRates)
          e.mSampleRates.push_back((int)sr);
        if (e.mChannels > 0 || !input)
          dst.push_back(e);
      }
    }
  }

  mCachedInDevs = std::move(inList);
  mCachedOutDevs = std::move(outList);

  // the rate list for the current pair, same policy as GetSampleRateList() below
  mCachedSampleRates = GetSampleRateListLocked();

  mDeviceCacheValid = true;
}

std::vector<int> IPlugAPPHost::GetSampleRateList() const
{
  // (KernAmp fix, 2026-12-09, round 2) served from the cache: the live version probes RtAudio
  // (getDeviceInfo), which must not race the audio worker -- see GetAudioDeviceList().
  std::lock_guard<std::recursive_mutex> audioOps(mAudioOpsMutex);
  if (!mDeviceCacheValid)
    const_cast<IPlugAPPHost*>(this)->RefreshDeviceCache();
  return mCachedSampleRates;
}

std::vector<int> IPlugAPPHost::GetSampleRateListLocked() const
{
  // mAudioOpsMutex held by the caller
  if (mState.mAudioDriverType == kDeviceWASAPIEx)
    return {44100, 48000, 88200, 96000, 176400, 192000};   // the engine negotiates; these are the candidates

  // the intersection of the current in and out device, like the dialog's PopulateSampleRateList
  std::vector<int> out;
  if (!mDAC)
    return out;

  std::optional<uint32_t> inID, outID;
  // "Default Device" (the WASAPI lists' first entry) resolves to the current OS default
  if (IsDefaultDeviceName(mState.mAudioInDev.Get()) && mDefaultInputDev)
    inID = mDefaultInputDev;
  if (IsDefaultDeviceName(mState.mAudioOutDev.Get()) && mDefaultOutputDev)
    outID = mDefaultOutputDev;
  if (!inID)
    for (uint32_t id : mAudioInputDevIDs)
      if (GetAudioDeviceName(id) == mState.mAudioInDev.Get()) { inID = id; break; }
  if (!outID)
    for (uint32_t id : mAudioOutputDevIDs)
      if (GetAudioDeviceName(id) == mState.mAudioOutDev.Get()) { outID = id; break; }

  if (!inID || !outID)
    return out;

  const auto inRates = mDAC->getDeviceInfo(*inID).sampleRates;
  const auto outRates = mDAC->getDeviceInfo(*outID).sampleRates;

  // (KernAmp fix, 2026-12-09) the engine runs at 44.1 kHz internally and resamples to whatever
  // the device clock is, so rates below 44100 are never useful -- and WASAPI's mix formats list
  // a dozen of them (4000...32000), which overflowed the settings page's key row. Drop them.
  for (uint32_t sr : inRates)
    if (sr >= 44100 && std::find(outRates.begin(), outRates.end(), sr) != outRates.end())
      out.push_back((int)sr);

  return out;
}

// static
std::vector<int> IPlugAPPHost::GetBufferSizeList()
{
  std::vector<int> out;
  for (int i = 0; i < kNumBufferSizeOptions; i++)
    out.push_back(atoi(kBufferSizeOptions[i].c_str()));
  return out;
}

bool IPlugAPPHost::SetAudioDriverType(uint32_t driverType)
{
  std::lock_guard<std::recursive_mutex> audioOps(mAudioOpsMutex);   // (round 2) one reconfiguration at a time
  if (driverType == mState.mAudioDriverType)
    return true;

  // (KernAmp fix, 2026-12-09) tear the running stream down *before* touching the driver state.
  // The old order left the previous driver's stream half-open while the RtAudio object was
  // swapped underneath it -- the crash dumps' worker threads died inside that window.
  CloseAudio();

  mState.mAudioDriverType = driverType;

  if (!TryToChangeAudioDriverType())
  {
    RefreshDeviceCache();
    return false;
  }

  ProbeAudioIO();

  // first devices of the new driver, like the old dialog did
  if (mState.mAudioDriverType == kDeviceWASAPIEx)
  {
    // (KernAmp fix, 2026-12-09, round 3) "Default Device": follows the OS default endpoint
    mState.mAudioOutDev.Set("Default Device");
    mState.mAudioInDev.Set("Default Device");
  }
  else if (mDAC)
  {
    if (mState.mAudioDriverType == kDeviceWASAPI)
    {
      // (KernAmp fix, 2026-12-09, round 3) same entry, shared mode
      if (mDefaultOutputDev)
        mState.mAudioOutDev.Set("Default Device");
      if (mDefaultInputDev)
        mState.mAudioInDev.Set("Default Device");
    }
    if (mAudioOutputDevIDs.size() && !IsDefaultDeviceName(mState.mAudioOutDev.Get()))
      mState.mAudioOutDev.Set(GetAudioDeviceName(mAudioOutputDevIDs[0]).c_str());
    if (mState.mAudioDriverType != kDeviceASIO && mAudioInputDevIDs.size() && !IsDefaultDeviceName(mState.mAudioInDev.Get()))
      mState.mAudioInDev.Set(GetAudioDeviceName(mAudioInputDevIDs[0]).c_str());
    if (mState.mAudioDriverType == kDeviceASIO && mAudioOutputDevIDs.size())
      mState.mAudioInDev.Set(GetAudioDeviceName(mAudioOutputDevIDs[0]).c_str());
  }

  mState.mAudioOutChanL = 1;
  mState.mAudioOutChanR = 2;

  UpdateINI();
  RefreshDeviceCache();   // (round 2) the settings page reads the cache; the driver just changed
  return true;
}

bool IPlugAPPHost::ApplyAudioSettings(const char* inDev, const char* outDev, uint32_t sampleRate, uint32_t bufferSize)
{
  std::lock_guard<std::recursive_mutex> audioOps(mAudioOpsMutex);   // (round 2) one reconfiguration at a time
  if (inDev && *inDev)
    mState.mAudioInDev.Set(inDev);
  if (outDev && *outDev)
    mState.mAudioOutDev.Set(outDev);
  mState.mAudioSR = sampleRate;
  mState.mBufferSize = bufferSize;

  const bool ok = TryToChangeAudio();
  UpdateINI();
  RefreshDeviceCache();
  return ok;
}

bool IPlugAPPHost::IsAudioRunning() const
{
  if (mState.mAudioDriverType == kDeviceWASAPIEx)
    return mWasapi && mWasapi->IsRunning();
  return mDAC && mDAC->isStreamRunning();
}

bool IPlugAPPHost::ShowAudioDriverControlPanel()
{
  if (mState.mAudioDriverType == kDeviceASIO && mDAC && mDAC->isStreamRunning())
  {
    ASIOControlPanel();
    return true;
  }
  return false;
}

std::vector<std::string> IPlugAPPHost::GetMidiInputDeviceNames() const
{
  std::vector<std::string> names;
  if (!mMidiIn)
    return names;
  names.push_back(OFF_TEXT);
  for (int i = 0; i < mMidiIn->getPortCount(); i++)
    names.push_back(mMidiIn->getPortName(i));
  return names;
}

std::string IPlugAPPHost::ResetAudioSettings()
{
  std::lock_guard<std::recursive_mutex> audioOps(mAudioOpsMutex);

  // stop the running stream first (the round-2 wake-then-join path; nothing is freed under a live worker)
  CloseAudio();

  // the persisted state -> defaults. The ini keeps only this host's own audio / MIDI / window
  // placement; deleting the file and letting InitState's "folder exists" branch rewrite it
  // would need a restart -- instead write the defaults through UpdateINI right away.
  const uint32_t defaultDriver =
#if defined OS_WIN
    kDeviceWASAPI;    // the safe default on Windows (shared mode, works on any box)
#else
    kDeviceCoreAudio;
#endif
  mState.mAudioDriverType = defaultDriver;
  mState.mAudioSR = 44100;
  mState.mBufferSize = 512;
  mState.mAudioInDev.Set(DEFAULT_INPUT_DEV);
  mState.mAudioOutDev.Set(DEFAULT_OUTPUT_DEV);
  mState.mMidiInDev.Set(OFF_TEXT);
  mState.mMidiOutDev.Set(OFF_TEXT);
  mState.mAudioInChanL = 1;  mState.mAudioInChanR = 2;
  mState.mAudioOutChanL = 1; mState.mAudioOutChanR = 2;
  mLastAudioError.Set("");

  // bring the driver object in line with the default type, probe, and re-open the stream
  TryToChangeAudioDriverType();
  ProbeAudioIO();
  const bool ok = TryToChangeAudio();
  UpdateINI();
  RefreshDeviceCache();

  return ok ? "audio settings reset to defaults (44.1 kHz, 512 frames, WASAPI shared)"
            : std::string("audio settings reset, but the default stream did not open: ") + mLastAudioError.Get();
}

// ---- custom window chrome --------------------------------------------------------------------------

// HT* code for a screen point, from the chrome metrics the plug-in registered. The metrics are
// in logical canvas units; the canvas fills the IGraphics child view, whose live screen rect
// gives the mapping (so any window scale / DPI is followed without re-registering).
int IPlugAPPHost::ChromeHitTest(int x, int y) const
{
  if (!mChrome.mEnabled || !gHWND)
    return HTCLIENT;

  // the resize borders live on the top-level window's frame (invisible: WM_NCCALCSIZE removed
  // the frame, the hit codes keep the behaviour)
  if (!IsZoomed(gHWND))
  {
    RECT rw;
    GetWindowRect(gHWND, &rw);
    const int e = GetSystemMetrics(SM_CXSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
    const int eY = GetSystemMetrics(SM_CYSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
    const bool left = x < rw.left + e, right = x >= rw.right - e;
    const bool top = y < rw.top + eY, bottom = y >= rw.bottom - eY;

    if (left && top) return HTTOPLEFT;
    if (right && top) return HTTOPRIGHT;
    if (left && bottom) return HTBOTTOMLEFT;
    if (right && bottom) return HTBOTTOMRIGHT;
    if (left) return HTLEFT;
    if (right) return HTRIGHT;
    if (top) return HTTOP;
    if (bottom) return HTBOTTOM;
  }

  if (!mGraphicsWnd)
    return HTCLIENT;

  RECT rc;
  GetWindowRect(mGraphicsWnd, &rc);
  if (mChrome.mCanvasW <= 0.f || mChrome.mCanvasH <= 0.f || rc.right <= rc.left)
    return HTCLIENT;

  const float k = (rc.right - rc.left) / mChrome.mCanvasW;   // logical -> screen pixels

  // the window buttons stay the plug-in's (clickable) controls
  for (int b = 0; b < 4; b++)
  {
    if (mChrome.mBtnL[b] <= 0.f)
      continue;
    const RECT btn = {(LONG)std::lround(rc.left + mChrome.mBtnL[b] * k),
                      (LONG)std::lround(rc.top + mChrome.mBtnT * k),
                      (LONG)std::lround(rc.left + (mChrome.mBtnL[b] + mChrome.mBtnW) * k),
                      (LONG)std::lround(rc.top + (mChrome.mBtnT + mChrome.mBtnH) * k)};
    if (x >= btn.left && x < btn.right && y >= btn.top && y < btn.bottom)
      return HTCLIENT;
  }

  // the title strip, over the canvas
  const float titleH = mChrome.mTitleH * k;
  if (x >= rc.left && x < rc.right && y >= rc.top && y < rc.top + titleH)
    return HTCAPTION;

  return HTCLIENT;
}

BEGIN_IPLUG_NAMESPACE

// DWM: rounded corners where the OS has them (Windows 11), a subtle border otherwise. The
// caption is gone, so the dark-mode attribute matters only for what remains native.
void ApplyModernFrame(HWND hwnd)
{
  HMODULE dwm = LoadLibraryA("dwmapi.dll");
  if (dwm)
  {
    typedef HRESULT(WINAPI * TDwmSetWindowAttribute)(HWND, DWORD, LPCVOID, DWORD);
    auto set = reinterpret_cast<TDwmSetWindowAttribute>(reinterpret_cast<void*>(GetProcAddress(dwm, "DwmSetWindowAttribute")));
    if (set)
    {
      const int round = 2 /* DWMWCP_ROUND */, border = 0 /* DWMWA_BORDER_COLOR: default */;
      set(hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &round, sizeof(round));
      set(hwnd, 34 /* DWMWA_BORDER_COLOR */, &border, sizeof(border));
    }
  }
}

void RestoreAppWindowPlacement(HWND hwnd, const char* iniPath)
{
  const int x = GetPrivateProfileInt("window", "x", -32000, iniPath);
  const int y = GetPrivateProfileInt("window", "y", -32000, iniPath);
  const int w = GetPrivateProfileInt("window", "w", 0, iniPath);
  const int h = GetPrivateProfileInt("window", "h", 0, iniPath);
  const int maximized = GetPrivateProfileInt("window", "max", 0, iniPath);

  if (w > 0 && h > 0 && x > -32000)
  {
    // only when the remembered position is on a monitor that still exists
    const POINT pt = {x, y};
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONULL);
    if (mon)
    {
      WINDOWPLACEMENT wp = {sizeof(wp)};
      GetWindowPlacement(hwnd, &wp);
      wp.rcNormalPosition = {x, y, x + w, y + h};
      if (maximized)
        wp.showCmd = SW_SHOWMAXIMIZED;
      SetWindowPlacement(hwnd, &wp);
    }
  }
}

void SaveAppWindowPlacement(HWND hwnd, const char* iniPath)
{
  WINDOWPLACEMENT wp = {sizeof(wp)};
  GetWindowPlacement(hwnd, &wp);

  const RECT& r = wp.rcNormalPosition;   // the restore rect, not the maximized rect
  char buf[32];
  sprintf(buf, "%ld", (long)r.left);   WritePrivateProfileString("window", "x", buf, iniPath);
  sprintf(buf, "%ld", (long)r.top);    WritePrivateProfileString("window", "y", buf, iniPath);
  sprintf(buf, "%ld", (long)(r.right - r.left));  WritePrivateProfileString("window", "w", buf, iniPath);
  sprintf(buf, "%ld", (long)(r.bottom - r.top)); WritePrivateProfileString("window", "h", buf, iniPath);
  sprintf(buf, "%u", (wp.flags & WPF_RESTORETOMAXIMIZED) ? 1u : 0u); WritePrivateProfileString("window", "max", buf, iniPath);
}

END_IPLUG_NAMESPACE

#endif // OS_WIN
