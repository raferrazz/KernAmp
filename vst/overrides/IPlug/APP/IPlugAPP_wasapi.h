/*
 ==============================================================================

 This file is part of the iPlug 2 library. Copyright (C) the iPlug 2 developers.

 See LICENSE.txt for  more info.

 ==============================================================================
*/

#pragma once

#if defined OS_WIN

#include <windows.h>
#include <audioclient.h>   // IAudioClient / IAudioRenderClient / IAudioCaptureClient
#include <mmdeviceapi.h>   // IMMDevice, IMMDeviceEnumerator
#include <mmreg.h>         // WAVEFORMATEXTENSIBLE

#include "IPlugConstants.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

// The GUIDs this file references (KSDATAFORMAT_SUBTYPE_*, IID_IAudio*, CLSID_MMDeviceEnumerator,
// PKEY_Device_FriendlyName) are instantiated in RtAudio.cpp, which defines INITGUID before its
// media headers. Including them here WITHOUT INITGUID sees extern declarations only.

BEGIN_IPLUG_NAMESPACE

/** A negotiated exclusive-mode stream format (WAVEFORMATEXTENSIBLE, 16/24/32-bit int or 32-bit float). */
struct WasapiFormat
{
  uint32_t sampleRate = 0;
  int channels = 0;
  int bits = 0;        // container bits: 16, 24 or 32
  bool isFloat = false;
  bool valid = false;
  WAVEFORMATEXTENSIBLE extensible = {};
};

/** Exclusive-mode WASAPI audio I/O for the standalone app.

 RtAudio's WASAPI backend (which the app host uses for the "WASAPI" driver) opens every
 stream in shared mode: the system's mix format, the shared engine's buffering, other
 apps mixed in. This class is the app's own driver for the mode Windows exposes directly:
 the render endpoint (and, when possible, the capture endpoint) is opened with
 AUDCLNT_SHAREMODE_EXCLUSIVE and event-driven buffering, the device runs at the negotiated
 format with no conversion, and one dedicated audio thread serves both directions.

 The plug-in processes at whatever rate the device actually runs (the engine resamples
 to the DSP's fixed 44.1 kHz itself). Formats are negotiated float32 -> int32 -> int24 ->
 int16, at the requested rate first, then the device's current rate. The capture endpoint
 falls back to shared mode (at the render rate) when it cannot be taken exclusively --
 typical when in and out are different physical devices, or another app holds the input;
 the stream then still runs (playback without input).

 All methods run on the controller (UI) thread; the processing callback runs on the
 internal audio thread and receives non-interleaved doubles, like the host's RtAudio
 callback. */
class WasapiExclusiveStream
{
public:
  /** Non-interleaved block processor: pIn holds nInCh*nFrames doubles (may be null),
   *  pOut must be filled with nOutCh*nFrames doubles. Runs on the audio thread. */
  using ProcessFn = void (*)(double* pIn, int nInCh, double* pOut, int nOutCh, uint32_t nFrames, void* pUserData);

  WasapiExclusiveStream() = default;
  ~WasapiExclusiveStream() { Close(); }
  WasapiExclusiveStream(const WasapiExclusiveStream&) = delete;
  WasapiExclusiveStream& operator=(const WasapiExclusiveStream&) = delete;

  /** Resolve the endpoints by friendly name (empty or "Default Device" -> the default
   *  endpoint) and negotiate an exclusive format. ioSampleRate is the wanted rate in,
   *  the negotiated rate out. Does not start audio; call Start(). */
  bool Open(const char* inputDeviceName, const char* outputDeviceName, uint32_t& ioSampleRate,
            uint32_t requestedBufferFrames, ProcessFn fn, void* pUserData);

  /** Start the audio thread and the device clocks. */
  bool Start();

  /** Stop and release everything (idempotent). */
  void Close();

  bool IsRunning() const { return mThread.joinable() && !mStop; }

  /** The last failure as a user-readable string (empty when the last call succeeded). */
  const std::string& LastError() const { return mLastError; }

  uint32_t SampleRate() const { return mSampleRate; }
  uint32_t BufferFrames() const { return mBufferFrames; }
  bool HasInput() const { return mHasInput; }
  /** false when the capture endpoint fell back to shared mode (still works, a little more latency) */
  bool InputIsExclusive() const { return mCaptureExclusive; }
  int InputChannels() const { return mCaptureChannels; }

  /** Endpoint friendly names in UTF-8, for the settings UI. pDefaultName (optional) gets
   *  the default endpoint's name. Empty when enumeration failed. */
  static std::vector<std::string> EnumDeviceNames(bool input, std::string* pDefaultName = nullptr);

private:
  // endpoint handling (Open/Close on the controller thread)
  bool OpenRender(IMMDevice* pDevice, uint32_t& ioSampleRate, uint32_t requestedBufferFrames);
  bool OpenCapture(IMMDevice* pDevice, uint32_t renderSampleRate, uint32_t renderFrames);
  bool NegotiateExclusive(IMMDevice* pDevice, uint32_t& ioSampleRate, int wantChannels, WasapiFormat& fmt);
  IAudioClient* ActivateClient(IMMDevice* pDevice);

  // audio thread
  void ThreadProc();
  void DrainCapture();
  void RenderTick();
  void Render(uint32_t frames);
  void SetError(const char* what, HRESULT hr);

  // ---- device / COM ----
  IAudioClient* mRenderClient = nullptr;
  IAudioRenderClient* mRender = nullptr;
  IAudioClient* mCaptureClient = nullptr;
  IAudioCaptureClient* mCapture = nullptr;
  WasapiFormat mRenderFormat, mCaptureFormat;
  bool mCaptureExclusive = false;
  bool mHasInput = false;
  int mCaptureChannels = 0;
  bool mComInitialized = false;
  std::string mRenderName, mCaptureName;

  // ---- runtime ----
  ProcessFn mFn = nullptr;
  void* mUserData = nullptr;
  uint32_t mSampleRate = 0;
  uint32_t mBufferFrames = 0;
  HANDLE mRenderEvent = nullptr;
  HANDLE mCaptureEvent = nullptr;
  HANDLE mStopEvent = nullptr;
  std::thread mThread;
  std::atomic<bool> mStop { true };
  std::string mLastError;

  // capture -> render handoff, all on the audio thread: the freshest frames, bounded.
  // mCaptureRing holds interleaved frames; mRingHead counts consumed frames at the front.
  std::vector<float> mCaptureRing;
  size_t mRingHead = 0;
  size_t mCaptureChannelsRing = 0;
  size_t RingFrames() const;
  void DropOldest(size_t frames);
  void CompactRing();

  std::vector<double> mProcIn, mProcOut;   // non-interleaved scratch for the callback
};

END_IPLUG_NAMESPACE

#endif // OS_WIN
