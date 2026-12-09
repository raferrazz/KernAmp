/*
 ==============================================================================

 This file is part of the iPlug 2 library. Copyright (C) the iPlug 2 developers.

 See LICENSE.txt for  more info.

 ==============================================================================
*/

#include "IPlugPlatform.h"   // defines OS_WIN: the guard below (and the header's own) need it

#ifdef OS_WIN

#include "IPlugAPP_wasapi.h"

#include "IPlugUtilities.h"   // UTF16AsUTF8 / UTF8AsUTF16

#include <avrt.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ksmedia.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

// The GUIDs this file references (KSDATAFORMAT_SUBTYPE_*, IID_IAudio*, PKEY_Device_FriendlyName,
// CLSID_MMDeviceEnumerator) are instantiated in RtAudio.cpp, which defines INITGUID before its
// media headers. This file must NOT define INITGUID, or the GUIDs would be defined twice.

using namespace iplug;

namespace
{

std::wstring ToWide(const char* s)
{
  return std::wstring(UTF8AsUTF16(s).Get());
}

std::string ToUtf8(const wchar_t* s)
{
  return std::string(UTF16AsUTF8(s).Get());
}

bool SameName(const std::string& a, const char* b)
{
  if (!b)
    return a.empty();
  return _stricmp(a.c_str(), b) == 0;
}

struct DeviceSampleFormat
{
  int channels = 0;
  int bits = 0;         // container bits
  int validBits = 0;    // meaningful bits (24 valid in a 32-bit container for int24)
  bool isFloat = false;
};

DeviceSampleFormat AsDeviceFormat(const WasapiFormat& f)
{
  DeviceSampleFormat d;
  d.channels = f.channels;
  d.bits = f.bits;
  d.validBits = f.extensible.Format.wBitsPerSample ? f.extensible.Samples.wValidBitsPerSample : f.bits;
  if (d.validBits == 0)
    d.validBits = f.bits;
  d.isFloat = f.isFloat;
  return d;
}

void MakeExtensible(WAVEFORMATEXTENSIBLE& e, uint32_t sampleRate, int channels, int bits, bool isFloat, int validBits = 0)
{
  if (validBits == 0)
    validBits = bits;
  e.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
  e.Format.nChannels = (WORD)channels;
  e.Format.nSamplesPerSec = sampleRate;
  e.Format.wBitsPerSample = (WORD)bits;
  e.Format.nBlockAlign = (WORD)(channels * bits / 8);
  e.Format.nAvgBytesPerSec = sampleRate * e.Format.nBlockAlign;
  e.Format.cbSize = 22;
  e.Samples.wValidBitsPerSample = (WORD)validBits;
  e.dwChannelMask = channels >= 2 ? KSAUDIO_SPEAKER_STEREO : KSAUDIO_SPEAKER_MONO;
  e.SubFormat = isFloat ? KSDATAFORMAT_SUBTYPE_IEEE_FLOAT : KSDATAFORMAT_SUBTYPE_PCM;
}

REFERENCE_TIME FramesToHns(uint32_t frames, uint32_t sampleRate)
{
  return (REFERENCE_TIME)std::llround((double)frames * 1e7 / (double)sampleRate);
}

bool GetEndpointName(IMMDevice* pDevice, std::string& name)
{
  if (!pDevice)
    return false;

  IPropertyStore* pStore = nullptr;

  if (FAILED(pDevice->OpenPropertyStore(STGM_READ, &pStore)) || !pStore)
    return false;

  PROPVARIANT pv;
  PropVariantInit(&pv);
  bool ok = false;

  if (SUCCEEDED(pStore->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal)
  {
    name = ToUtf8(pv.pwszVal);
    ok = true;
  }

  PropVariantClear(&pv);
  pStore->Release();
  return ok;
}

bool CollectEndpoints(EDataFlow flow, std::vector<std::string>& names, std::string* pDefaultName,
                      IMMDeviceEnumerator* pEnum)
{
  names.clear();
  IMMDeviceCollection* pColl = nullptr;

  if (FAILED(pEnum->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &pColl)) || !pColl)
    return false;

  UINT n = 0;
  pColl->GetCount(&n);

  for (UINT i = 0; i < n; i++)
  {
    IMMDevice* pDev = nullptr;
    if (SUCCEEDED(pColl->Item(i, &pDev)) && pDev)
    {
      std::string nm;
      if (GetEndpointName(pDev, nm))
        names.push_back(nm);
      pDev->Release();
    }
  }
  pColl->Release();

  if (pDefaultName)
  {
    IMMDevice* pDef = nullptr;
    if (SUCCEEDED(pEnum->GetDefaultAudioEndpoint(flow, eConsole, &pDef)) && pDef)
    {
      GetEndpointName(pDef, *pDefaultName);
      pDef->Release();
    }
  }
  return true;
}

IMMDevice* FindDevice(IMMDeviceEnumerator* pEnum, EDataFlow flow, const char* wantedName)
{
  // friendly-name match (exact, case-insensitive); "Default Device"/empty -> the default endpoint
  if (wantedName && *wantedName && _stricmp(wantedName, "Default Device") != 0)
  {
    IMMDeviceCollection* pColl = nullptr;
    if (SUCCEEDED(pEnum->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &pColl)) && pColl)
    {
      UINT cnt = 0;
      pColl->GetCount(&cnt);
      for (UINT i = 0; i < cnt; i++)
      {
        IMMDevice* pIt = nullptr;
        if (SUCCEEDED(pColl->Item(i, &pIt)) && pIt)
        {
          std::string nm;
          GetEndpointName(pIt, nm);
          if (SameName(nm, wantedName))
          {
            pColl->Release();
            return pIt;   // released by the caller
          }
          pIt->Release();
        }
      }
      pColl->Release();
    }
  }

  IMMDevice* pDef = nullptr;
  pEnum->GetDefaultAudioEndpoint(flow, eConsole, &pDef);
  return pDef;
}

// double (non-interleaved L/R) -> the device's interleaved format
void DoublesToDevice(uint8_t* pDst, uint32_t frames, const DeviceSampleFormat& f, const double* pL, const double* pR)
{
  const int bps = f.bits / 8;

  for (uint32_t i = 0; i < frames; i++)
  {
    const double s[2] = {pL[i], (f.channels > 1 && pR) ? pR[i] : 0.0};

    for (int c = 0; c < f.channels; c++)
    {
      const double v = std::max(-1.0, std::min(1.0, s[c]));
      uint8_t* q = pDst + ((size_t)i * f.channels + (size_t)c) * (size_t)bps;

      if (f.isFloat)
      {
        const float fv = (float)v;
        memcpy(q, &fv, 4);
      }
      else if (f.bits == 16)
      {
        const int16_t n = (int16_t)std::lround(v * 32767.0);
        memcpy(q, &n, 2);
      }
      else if (f.bits == 24)
      {
        int32_t n = (int32_t)std::lround(v * 8388607.0);
        q[0] = (uint8_t)(n & 0xFF);
        q[1] = (uint8_t)((n >> 8) & 0xFF);
        q[2] = (uint8_t)((n >> 16) & 0xFF);
      }
      else // 32-bit container
      {
        int32_t n;
        if (f.validBits == 24)   // 24 valid bits, left-aligned in the 32-bit container
          n = (int32_t)std::lround(v * 8388607.0) << 8;
        else
          n = (int32_t)std::llround(v * 2147483647.0);
        memcpy(q, &n, 4);
      }
    }
  }
}

// the device's interleaved format -> interleaved floats, appended
void DeviceToFloat(const uint8_t* pSrc, uint32_t frames, const DeviceSampleFormat& f, std::vector<float>& out)
{
  if (frames == 0)
    return;

  const int bps = f.bits / 8;
  const size_t base = out.size();
  out.resize(base + (size_t)frames * (size_t)f.channels);
  float* pOut = out.data() + base;

  for (uint32_t i = 0; i < frames; i++)
  {
    for (int c = 0; c < f.channels; c++)
    {
      const uint8_t* q = pSrc + ((size_t)i * f.channels + (size_t)c) * (size_t)bps;
      float v = 0.f;

      if (f.isFloat)
      {
        float fv;
        memcpy(&fv, q, 4);
        v = fv;
      }
      else if (f.bits == 16)
      {
        int16_t n;
        memcpy(&n, q, 2);
        v = n / 32768.f;
      }
      else if (f.bits == 24)
      {
        int32_t n = (int32_t)((uint32_t)q[0] | ((uint32_t)q[1] << 8) | ((uint32_t)q[2] << 16));
        if (n & 0x800000)
          n -= 0x1000000;
        v = n / 8388608.f;
      }
      else // 32-bit container
      {
        int32_t n;
        memcpy(&n, q, 4);
        if (f.validBits == 24)
          n >>= 8;
        v = n / 2147483648.f;
      }

      pOut[(size_t)i * f.channels + (size_t)c] = v;
    }
  }
}

}  // namespace

// static
std::vector<std::string> WasapiExclusiveStream::EnumDeviceNames(bool input, std::string* pDefaultName)
{
  std::vector<std::string> names;
  HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  const bool ownCom = (hr == S_OK || hr == S_FALSE);   // RPC_E_CHANGED_MODE: already initialized (e.g. STA)

  {
    IMMDeviceEnumerator* pEnum = nullptr;
    hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&pEnum);

    if (SUCCEEDED(hr) && pEnum)
    {
      CollectEndpoints(input ? eCapture : eRender, names, pDefaultName, pEnum);
      pEnum->Release();
    }
  }

  if (ownCom)
    CoUninitialize();

  return names;
}

IAudioClient* WasapiExclusiveStream::ActivateClient(IMMDevice* pDevice)
{
  IAudioClient* pClient = nullptr;
  if (FAILED(pDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)&pClient)))
    return nullptr;
  return pClient;
}

bool WasapiExclusiveStream::NegotiateExclusive(IMMDevice* pDevice, uint32_t& ioSampleRate, int wantChannels, WasapiFormat& fmt)
{
  // the device's current rate first among the fallbacks (most likely to be accepted)
  uint32_t mixRate = 0;
  if (IAudioClient* pProbe = ActivateClient(pDevice))
  {
    WAVEFORMATEX* pMix = nullptr;
    if (SUCCEEDED(pProbe->GetMixFormat(&pMix)) && pMix)
    {
      mixRate = pMix->nSamplesPerSec;
      CoTaskMemFree(pMix);
    }
    pProbe->Release();
  }

  std::vector<uint32_t> rates;
  for (uint32_t r : {ioSampleRate, mixRate, 48000u, 44100u})
    if (r && std::find(rates.begin(), rates.end(), r) == rates.end())
      rates.push_back(r);

  struct Cand { int bits; bool isFloat; };
  static const Cand cands[] = {{32, true}, {32, false}, {24, false}, {16, false}};

  IAudioClient* pClient = ActivateClient(pDevice);
  if (!pClient)
    return false;

  bool found = false;

  for (uint32_t sr : rates)
  {
    for (int ch = wantChannels; ch >= 1 && !found; ch--)
    {
      for (const Cand& cand : cands)
      {
        WasapiFormat f;
        const int validBits = (cand.bits == 24) ? 24 : cand.bits;
        MakeExtensible(f.extensible, sr, ch, cand.bits, cand.isFloat, validBits);

        if (pClient->IsFormatSupported(AUDCLNT_SHAREMODE_EXCLUSIVE, &f.extensible.Format, nullptr) == S_OK)
        {
          f.sampleRate = sr;
          f.channels = ch;
          f.bits = cand.bits;
          f.isFloat = cand.isFloat;
          f.valid = true;
          fmt = f;
          ioSampleRate = sr;
          found = true;
          break;
        }
      }
    }
    if (found)
      break;
  }

  pClient->Release();
  return found;
}

bool WasapiExclusiveStream::OpenRender(IMMDevice* pDevice, uint32_t& ioSampleRate, uint32_t requestedBufferFrames)
{
  WasapiFormat fmt;
  if (!NegotiateExclusive(pDevice, ioSampleRate, 2, fmt))
  {
    SetError("no exclusive format the output device accepts", E_INVALIDARG);
    return false;
  }

  mRenderFormat = fmt;
  mSampleRate = fmt.sampleRate;

  IAudioClient* pClient = ActivateClient(pDevice);
  if (!pClient)
  {
    SetError("activate the output device's audio client", E_FAIL);
    return false;
  }

  REFERENCE_TIME hns = FramesToHns(std::max(16u, requestedBufferFrames), mSampleRate);
  HRESULT hr = pClient->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                   hns, hns, &fmt.extensible.Format, nullptr);

  // exclusive event-driven streams demand an aligned buffer: re-align and retry once
  if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED)
  {
    UINT32 aligned = 0;
    if (SUCCEEDED(pClient->GetBufferSize(&aligned)) && aligned)
    {
      hns = FramesToHns(aligned, mSampleRate);
      pClient->Release();
      pClient = ActivateClient(pDevice);
      if (!pClient)
      {
        SetError("re-activate the output device's audio client", E_FAIL);
        return false;
      }
      hr = pClient->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                               hns, hns, &fmt.extensible.Format, nullptr);
    }
  }

  if (FAILED(hr))
  {
    pClient->Release();
    if (hr == AUDCLNT_E_DEVICE_IN_USE)
      SetError("the output device is in use (another exclusive app?)", hr);
    else
      SetError("open the output device exclusively", hr);
    return false;
  }

  UINT32 bufferFrames = 0;
  pClient->GetBufferSize(&bufferFrames);
  mBufferFrames = bufferFrames ? bufferFrames : std::max(16u, requestedBufferFrames);

  mRenderEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
  if (!mRenderEvent || FAILED(pClient->SetEventHandle(mRenderEvent)))
  {
    SetError("set the render event", E_FAIL);
    if (mRenderEvent) { CloseHandle(mRenderEvent); mRenderEvent = nullptr; }
    pClient->Release();
    return false;
  }

  if (FAILED(pClient->GetService(__uuidof(IAudioRenderClient), (void**)&mRender)) || !mRender)
  {
    SetError("get the render service", E_FAIL);
    pClient->Release();
    return false;
  }

  // one period of silence queued before Start, so the first event finds the clock running
  BYTE* pSilence = nullptr;
  if (SUCCEEDED(mRender->GetBuffer(mBufferFrames, &pSilence)) && pSilence)
  {
    memset(pSilence, 0, (size_t)mBufferFrames * fmt.extensible.Format.nBlockAlign);
    mRender->ReleaseBuffer(mBufferFrames, 0);
  }

  mRenderClient = pClient;   // owns it now
  return true;
}

bool WasapiExclusiveStream::OpenCapture(IMMDevice* pDevice, uint32_t renderSampleRate, uint32_t renderFrames)
{
  mHasInput = false;
  mCaptureExclusive = false;

  // exclusive first, at the render's rate, the plug-in's two inputs (mono devices -> 1)
  {
    uint32_t sr = renderSampleRate;
    WasapiFormat fmt;
    if (NegotiateExclusive(pDevice, sr, 2, fmt) && sr == renderSampleRate)
    {
      IAudioClient* pClient = ActivateClient(pDevice);
      if (pClient)
      {
        REFERENCE_TIME hns = FramesToHns(std::max(16u, renderFrames), sr);
        HRESULT hr = pClient->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                         hns, hns, &fmt.extensible.Format, nullptr);
        if (hr == AUDCLNT_E_BUFFER_SIZE_NOT_ALIGNED)
        {
          UINT32 aligned = 0;
          if (SUCCEEDED(pClient->GetBufferSize(&aligned)) && aligned)
          {
            hns = FramesToHns(aligned, sr);
            pClient->Release();
            pClient = ActivateClient(pDevice);
          }
          if (pClient)
            hr = pClient->Initialize(AUDCLNT_SHAREMODE_EXCLUSIVE, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                     hns, hns, &fmt.extensible.Format, nullptr);
        }

        if (SUCCEEDED(hr))
        {
          mCaptureEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
          if (mCaptureEvent && SUCCEEDED(pClient->SetEventHandle(mCaptureEvent))
              && SUCCEEDED(pClient->GetService(__uuidof(IAudioCaptureClient), (void**)&mCapture)) && mCapture)
          {
            mCaptureClient = pClient;
            mCaptureFormat = fmt;
            mCaptureChannels = fmt.channels;
            mCaptureExclusive = true;
            mHasInput = true;
            return true;
          }
          if (mCaptureEvent) { CloseHandle(mCaptureEvent); mCaptureEvent = nullptr; }
        }
        pClient->Release();
      }
    }
  }

  // shared fallback at the render rate (the shared engine converts): works while the output
  // endpoint holds the device exclusively on another physical device, and for shared-style inputs
  {
    IAudioClient* pClient = ActivateClient(pDevice);
    if (pClient)
    {
      WasapiFormat fmt;
      MakeExtensible(fmt.extensible, renderSampleRate, 2, 32, true);
      fmt.sampleRate = renderSampleRate;
      fmt.channels = 2;
      fmt.bits = 32;
      fmt.isFloat = true;
      fmt.valid = true;

      if (SUCCEEDED(pClient->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                        0, 0, &fmt.extensible.Format, nullptr)))
      {
        mCaptureEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
        if (mCaptureEvent && SUCCEEDED(pClient->SetEventHandle(mCaptureEvent))
            && SUCCEEDED(pClient->GetService(__uuidof(IAudioCaptureClient), (void**)&mCapture)) && mCapture)
        {
          mCaptureClient = pClient;
          mCaptureFormat = fmt;
          mCaptureChannels = 2;
          mCaptureExclusive = false;
          mHasInput = true;
          return true;
        }
        if (mCaptureEvent) { CloseHandle(mCaptureEvent); mCaptureEvent = nullptr; }
      }
      pClient->Release();
    }
  }

  // soft failure: playback runs without input
  mLastError = "WASAPI: the input device could not be opened exclusively (playing without it)";
  return false;
}

bool WasapiExclusiveStream::Open(const char* inputDeviceName, const char* outputDeviceName,
                                 uint32_t& ioSampleRate, uint32_t requestedBufferFrames,
                                 ProcessFn fn, void* pUserData)
{
  Close();
  mFn = fn;
  mUserData = pUserData;
  mLastError.clear();

  HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
  if (FAILED(hr) && hr != RPC_E_CHANGED_MODE)
  {
    SetError("initialize COM", hr);
    return false;
  }
  mComInitialized = SUCCEEDED(hr);   // S_OK, or S_FALSE for already-initialized

  IMMDeviceEnumerator* pEnum = nullptr;
  hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator), (void**)&pEnum);
  if (FAILED(hr) || !pEnum)
  {
    SetError("create the device enumerator", hr);
    Close();
    return false;
  }

  bool ok = false;
  {
    IMMDevice* pOut = FindDevice(pEnum, eRender, outputDeviceName);
    // "off" is the settings dialog's way of saying "no input"
    IMMDevice* pIn = (inputDeviceName && *inputDeviceName && strcmp(inputDeviceName, "off") != 0)
                       ? FindDevice(pEnum, eCapture, inputDeviceName) : nullptr;
    GetEndpointName(pOut, mRenderName);
    GetEndpointName(pIn, mCaptureName);

    ok = pOut && OpenRender(pOut, ioSampleRate, requestedBufferFrames);
    if (pOut)
      pOut->Release();

    if (ok && pIn)
      OpenCapture(pIn, mSampleRate, mBufferFrames);   // failures are soft
    if (pIn)
      pIn->Release();
  }
  pEnum->Release();

  if (!ok)
    Close();

  return ok;
}

bool WasapiExclusiveStream::Start()
{
  if (!mRenderClient)
  {
    mLastError = "WASAPI: Start() before Open()";
    return false;
  }

  if (mStopEvent)
    CloseHandle(mStopEvent);
  mStopEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr);   // manual reset: a stop latch
  mStop = false;

  if (mCaptureClient)
  {
    if (FAILED(mCaptureClient->Start()))
    {
      // input not playable -> drop it, the output still runs
      if (mCapture) { mCapture->Release(); mCapture = nullptr; }
      mCaptureClient->Release();
      mCaptureClient = nullptr;
      mHasInput = false;
      mCaptureExclusive = false;
    }
  }

  HRESULT hr = mRenderClient->Start();
  if (FAILED(hr))
  {
    SetError("start the output stream", hr);
    mStop = true;
    CloseHandle(mStopEvent);
    mStopEvent = nullptr;
    return false;
  }

  mRingHead = 0;
  mCaptureRing.clear();
  mCaptureChannelsRing = mHasInput ? (size_t)mCaptureChannels : 0;

  mThread = std::thread(&WasapiExclusiveStream::ThreadProc, this);
  return true;
}

void WasapiExclusiveStream::Close()
{
  if (mThread.joinable())
  {
    mStop = true;
    if (mStopEvent)
      SetEvent(mStopEvent);
    mThread.join();
  }
  mThread = std::thread();

  if (mRenderClient)
    mRenderClient->Stop();
  if (mCaptureClient)
    mCaptureClient->Stop();

  if (mCapture) { mCapture->Release(); mCapture = nullptr; }
  if (mCaptureClient) { mCaptureClient->Release(); mCaptureClient = nullptr; }
  if (mRender) { mRender->Release(); mRender = nullptr; }
  if (mRenderClient) { mRenderClient->Release(); mRenderClient = nullptr; }

  if (mRenderEvent) { CloseHandle(mRenderEvent); mRenderEvent = nullptr; }
  if (mCaptureEvent) { CloseHandle(mCaptureEvent); mCaptureEvent = nullptr; }
  if (mStopEvent) { CloseHandle(mStopEvent); mStopEvent = nullptr; }

  mHasInput = false;
  mCaptureExclusive = false;
  mCaptureChannels = 0;
  mBufferFrames = 0;
  mSampleRate = 0;
  mCaptureRing.clear();
  mRingHead = 0;
  mProcIn.clear();
  mProcOut.clear();

  if (mComInitialized)
  {
    CoUninitialize();
    mComInitialized = false;
  }
}

size_t WasapiExclusiveStream::RingFrames() const
{
  if (mCaptureChannelsRing == 0)
    return 0;
  return mCaptureRing.size() / mCaptureChannelsRing - mRingHead;
}

void WasapiExclusiveStream::DropOldest(size_t frames)
{
  const size_t have = RingFrames();
  mRingHead += std::min(frames, have);
}

void WasapiExclusiveStream::CompactRing()
{
  if (mRingHead > 65536 && mCaptureChannelsRing > 0)
  {
    mCaptureRing.erase(mCaptureRing.begin(), mCaptureRing.begin() + (ptrdiff_t)(mRingHead * mCaptureChannelsRing));
    mRingHead = 0;
  }
}

void WasapiExclusiveStream::ThreadProc()
{
  // "Pro Audio" scheduling, like RtAudio does; avrt.dll is always present, loaded dynamically
  HANDLE mmTask = nullptr;
  if (HMODULE avrt = LoadLibraryA("avrt.dll"))
  {
    typedef HANDLE(WINAPI * TAvSet)(LPCWSTR, LPDWORD);
    if (auto f = reinterpret_cast<TAvSet>(reinterpret_cast<void*>(GetProcAddress(avrt, "AvSetMmThreadCharacteristicsW"))))
    {
      DWORD idx = 0;
      mmTask = f(L"Pro Audio", &idx);
    }
  }

  const bool hasCapture = mCaptureClient != nullptr;
  HANDLE handles[3];
  int n = 0;
  handles[n++] = mStopEvent;
  int capIdx = -1, renIdx = -1;
  if (hasCapture)
  {
    capIdx = n;
    handles[n++] = mCaptureEvent;
  }
  renIdx = n;
  handles[n++] = mRenderEvent;

  while (!mStop.load(std::memory_order_relaxed))
  {
    const DWORD w = WaitForMultipleObjectsEx((DWORD)n, handles, FALSE, 100, FALSE);   // 100 ms watchdog

    if (mStop.load(std::memory_order_relaxed))
      break;

    if (w == WAIT_OBJECT_0)
      break;

    if (capIdx >= 0 && w == (DWORD)(WAIT_OBJECT_0 + capIdx))
      DrainCapture();

    // the render event, or the watchdog (a device that went away stops signalling)
    if (w == (DWORD)(WAIT_OBJECT_0 + renIdx) || w == WAIT_TIMEOUT)
      RenderTick();
  }

  if (mmTask)
  {
    if (HMODULE avrt = GetModuleHandleA("avrt.dll"))
    {
      typedef BOOL(WINAPI * TRevert)(HANDLE);
      if (auto f = reinterpret_cast<TRevert>(reinterpret_cast<void*>(GetProcAddress(avrt, "AvRevertMmThreadCharacteristics"))))
        f(mmTask);
    }
  }
}

void WasapiExclusiveStream::DrainCapture()
{
  if (!mCapture)
    return;

  const DeviceSampleFormat devFmt = AsDeviceFormat(mCaptureFormat);

  for (;;)
  {
    UINT32 packet = 0;
    if (FAILED(mCapture->GetNextPacketSize(&packet)) || packet == 0)
      break;

    BYTE* pSrc = nullptr;
    UINT32 frames = 0;
    DWORD flags = 0;

    if (FAILED(mCapture->GetBuffer(&pSrc, &frames, &flags, nullptr, nullptr)))
      break;

    if (frames)
    {
      if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) || !pSrc)
      {
        const size_t base = mCaptureRing.size();
        mCaptureRing.resize(base + (size_t)frames * (size_t)mCaptureChannelsRing, 0.f);
      }
      else
      {
        DeviceToFloat(pSrc, frames, devFmt, mCaptureRing);
      }
    }
    mCapture->ReleaseBuffer(frames);
  }

  // bounded: keep at most 8 periods; on overflow drop to 2 (clock drift between endpoints)
  const size_t maxFrames = (size_t)mBufferFrames * 8 + 4096;
  if (RingFrames() > maxFrames)
    DropOldest(RingFrames() - (size_t)mBufferFrames * 2);

  CompactRing();
}

void WasapiExclusiveStream::RenderTick()
{
  UINT32 padding = 0;
  if (!mRenderClient || FAILED(mRenderClient->GetCurrentPadding(&padding)))
    return;

  const UINT32 frames = (mBufferFrames > padding) ? mBufferFrames - padding : 0;
  if (frames > 0)
    Render(frames);
}

void WasapiExclusiveStream::Render(uint32_t frames)
{
  const int nIn = mHasInput ? mCaptureChannels : 0;
  const int nOut = 2;   // the plug-in's outputs

  if (mProcIn.size() < (size_t)frames * (size_t)std::max(1, nIn))
    mProcIn.assign((size_t)frames * (size_t)std::max(1, nIn), 0.0);
  if (mProcOut.size() < (size_t)frames * (size_t)nOut)
    mProcOut.assign((size_t)frames * (size_t)nOut, 0.0);

  // the freshest captured frames, silence until they arrive
  std::fill(mProcIn.begin(), mProcIn.begin() + (size_t)frames * (size_t)std::max(1, nIn), 0.0);
  if (nIn > 0 && mCaptureChannelsRing > 0)
  {
    const size_t available = std::min(RingFrames(), (size_t)frames);

    if (available > 0)
    {
      const float* pRing = mCaptureRing.data() + mRingHead * mCaptureChannelsRing;
      for (size_t i = 0; i < available; i++)
        for (int c = 0; c < nIn && c < (int)mCaptureChannelsRing; c++)
          mProcIn[(size_t)c * frames + i] = pRing[i * mCaptureChannelsRing + (size_t)c];
      mRingHead += available;
    }
  }

  mFn(mProcIn.data(), nIn, mProcOut.data(), nOut, frames, mUserData);

  BYTE* pDst = nullptr;
  if (FAILED(mRender->GetBuffer(frames, &pDst)) || !pDst)
    return;

  DoublesToDevice(pDst, frames, AsDeviceFormat(mRenderFormat), mProcOut.data(), mProcOut.data() + frames);
  mRender->ReleaseBuffer(frames, 0);
}

void WasapiExclusiveStream::SetError(const char* what, HRESULT hr)
{
  char buf[256];
  snprintf(buf, sizeof(buf), "WASAPI: %s (0x%08lX)", what, (unsigned long)hr);
  mLastError = buf;
}

#endif  // OS_WIN
