#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <propvarutil.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <wmcodecdsp.h>
#include <codecapi.h>
#include <cstdio>
#include <cwchar>
#include <cstdlib>
#include <new>
#include <cstdint>

// MinGW-w64 currently forward-declares IMFTranscodeProfile in mfidl.h
// without providing its C++ interface definition. The interface IID and
// vtable order below match the Windows Media Foundation definition.
#ifndef __IMFTranscodeProfile_INTERFACE_DEFINED__
#define __IMFTranscodeProfile_INTERFACE_DEFINED__
struct IMFTranscodeProfile : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE SetAudioAttributes(IMFAttributes *attrs) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetAudioAttributes(IMFAttributes **attrs) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetVideoAttributes(IMFAttributes *attrs) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetVideoAttributes(IMFAttributes **attrs) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetContainerAttributes(IMFAttributes *attrs) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetContainerAttributes(IMFAttributes **attrs) = 0;
};
#endif

#ifdef _MSC_VER
#pragma comment(lib, "mfplat")
#pragma comment(lib, "mf")
#pragma comment(lib, "mfuuid")
#pragma comment(lib, "shlwapi")
#pragma comment(lib, "ole32")
#pragma comment(lib, "propsys")
#endif

#ifndef ARRAYSIZE
#define ARRAYSIZE(a) (sizeof(a) / sizeof((a)[0]))
#endif

template<class T> static void SafeRelease(T **p) { if (p && *p) { (*p)->Release(); *p = nullptr; } }

struct VideoProfile { UINT32 profile, fpsNum, fpsDen, width, height, bitrate; };
struct AudioProfile { UINT32 rate, channels, bits, bytesPerSec, aacProfile; };

static const VideoProfile kVideoProfiles[] = {
    { eAVEncH264VProfile_Base, 15, 1, 176, 144, 128000 },
    { eAVEncH264VProfile_Base, 15, 1, 352, 288, 384000 },
    { eAVEncH264VProfile_Base, 30, 1, 352, 288, 384000 },
    { eAVEncH264VProfile_Base, 29970, 1000, 320, 240, 528560 },
    { eAVEncH264VProfile_Base, 15, 1, 720, 576, 4000000 },
    { eAVEncH264VProfile_Main, 25, 1, 720, 576, 10000000 },
    { eAVEncH264VProfile_Main, 30, 1, 352, 288, 10000000 },
};
static const AudioProfile kAudioProfiles[] = {
    { 96000, 2, 16, 24000, 0x29 },
    { 48000, 2, 16, 24000, 0x29 },
    { 44100, 2, 16, 16000, 0x29 },
    { 44100, 2, 16, 12000, 0x29 },
};

static HRESULT CreateMediaSource(PCWSTR path, IMFMediaSource **out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    IMFSourceResolver *resolver = nullptr;
    IUnknown *object = nullptr;
    MF_OBJECT_TYPE type = MF_OBJECT_INVALID;
    HRESULT hr = MFCreateSourceResolver(&resolver);
    if (SUCCEEDED(hr)) hr = resolver->CreateObjectFromURL(path, MF_RESOLUTION_MEDIASOURCE, nullptr, &type, &object);
    if (SUCCEEDED(hr)) hr = object->QueryInterface(IID_PPV_ARGS(out));
    SafeRelease(&object);
    SafeRelease(&resolver);
    return hr;
}

static HRESULT GetSourceDuration(IMFMediaSource *source, MFTIME *duration) {
    if (!source || !duration) return E_POINTER;
    *duration = 0;
    IMFPresentationDescriptor *pd = nullptr;
    HRESULT hr = source->CreatePresentationDescriptor(&pd);
    if (SUCCEEDED(hr)) hr = pd->GetUINT64(MF_PD_DURATION, reinterpret_cast<UINT64 *>(duration));
    SafeRelease(&pd);
    return hr;
}

static HRESULT CreateVideoAttributes(unsigned index, bool hevc, IMFAttributes **out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (index >= ARRAYSIZE(kVideoProfiles)) return E_INVALIDARG;
    const VideoProfile &p = kVideoProfiles[index];
    IMFAttributes *a = nullptr;
    HRESULT hr = MFCreateAttributes(&a, 5);
    if (SUCCEEDED(hr)) hr = a->SetGUID(MF_MT_SUBTYPE, hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264);
    if (SUCCEEDED(hr)) hr = a->SetUINT32(hevc ? MF_MT_VIDEO_PROFILE : MF_MT_MPEG2_PROFILE,
        hevc ? eAVEncH265VProfile_Main_420_8 : p.profile);
    if (SUCCEEDED(hr)) hr = MFSetAttributeSize(a, MF_MT_FRAME_SIZE, p.width, p.height);
    if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(a, MF_MT_FRAME_RATE, p.fpsNum, p.fpsDen);
    if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_MT_AVG_BITRATE, p.bitrate);
    if (SUCCEEDED(hr)) { *out = a; a = nullptr; }
    SafeRelease(&a);
    return hr;
}

static HRESULT CreateAudioAttributes(unsigned index, IMFAttributes **out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (index >= ARRAYSIZE(kAudioProfiles)) return E_INVALIDARG;
    const AudioProfile &p = kAudioProfiles[index];
    IMFAttributes *a = nullptr;
    HRESULT hr = MFCreateAttributes(&a, 7);
    if (SUCCEEDED(hr)) hr = a->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, p.bits);
    if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, p.rate);
    if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, p.channels);
    if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, p.bytesPerSec);
    if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 1);
    if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, p.aacProfile);
    if (SUCCEEDED(hr)) { *out = a; a = nullptr; }
    SafeRelease(&a);
    return hr;
}

static HRESULT CreateTranscodeProfile(unsigned audioIndex, unsigned videoIndex, bool hevc, IMFTranscodeProfile **out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    IMFTranscodeProfile *profile = nullptr;
    IMFAttributes *audio = nullptr, *video = nullptr, *container = nullptr;
    HRESULT hr = MFCreateTranscodeProfile(&profile);
    if (SUCCEEDED(hr)) hr = CreateAudioAttributes(audioIndex, &audio);
    if (SUCCEEDED(hr)) hr = profile->SetAudioAttributes(audio);
    if (SUCCEEDED(hr)) hr = CreateVideoAttributes(videoIndex, hevc, &video);
    if (SUCCEEDED(hr)) hr = profile->SetVideoAttributes(video);
    if (SUCCEEDED(hr)) hr = MFCreateAttributes(&container, 1);
    if (SUCCEEDED(hr)) hr = container->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
    if (SUCCEEDED(hr)) hr = profile->SetContainerAttributes(container);
    if (SUCCEEDED(hr)) { *out = profile; profile = nullptr; }
    SafeRelease(&container); SafeRelease(&video); SafeRelease(&audio); SafeRelease(&profile);
    return hr;
}

class Session final : public IMFAsyncCallback {
public:
    Session() : refs_(1), session_(nullptr), clock_(nullptr), event_(nullptr), status_(S_OK), closed_(false) {}
    ~Session() {
        if (session_) session_->Shutdown();
        SafeRelease(&clock_); SafeRelease(&session_);
        if (event_) CloseHandle(event_);
    }
    static HRESULT Create(Session **out) {
        if (!out) return E_POINTER;
        *out = nullptr;
        Session *s = new (std::nothrow) Session();
        if (!s) return E_OUTOFMEMORY;
        HRESULT hr = s->Initialize();
        if (FAILED(hr)) { s->Release(); return hr; }
        *out = s;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void **out) override {
        if (!out) return E_POINTER;
        *out = nullptr;
        if (riid == IID_IUnknown || riid == IID_IMFAsyncCallback) { *out = static_cast<IMFAsyncCallback *>(this); AddRef(); return S_OK; }
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs_)); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG n = InterlockedDecrement(&refs_);
        if (!n) delete this;
        return static_cast<ULONG>(n);
    }
    HRESULT STDMETHODCALLTYPE GetParameters(DWORD *, DWORD *) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE Invoke(IMFAsyncResult *result) override {
        IMFMediaEvent *ev = nullptr;
        MediaEventType type = MEUnknown;
        HRESULT hr = session_->EndGetEvent(result, &ev);
        if (SUCCEEDED(hr)) hr = ev->GetType(&type);
        HRESULT eventStatus = S_OK;
        if (SUCCEEDED(hr)) hr = ev->GetStatus(&eventStatus);
        if (SUCCEEDED(hr) && FAILED(eventStatus)) hr = eventStatus;
        if (SUCCEEDED(hr)) {
            if (type == MESessionEnded) hr = session_->Close();
            else if (type == MESessionClosed) { InterlockedExchange(&closed_, 1); SetEvent(event_); }
        }
        if (SUCCEEDED(hr) && type != MESessionClosed) hr = session_->BeginGetEvent(this, nullptr);
        if (FAILED(hr)) {
            InterlockedExchange(reinterpret_cast<volatile LONG *>(&status_), hr);
            if (session_) session_->Close();
            if (event_) SetEvent(event_);
        }
        SafeRelease(&ev);
        return hr;
    }
    HRESULT Start(IMFTopology *topology) {
        HRESULT hr = session_->SetTopology(0, topology);
        if (SUCCEEDED(hr)) {
            PROPVARIANT start;
            PropVariantInit(&start);
            hr = session_->Start(&GUID_NULL, &start);
            PropVariantClear(&start);
        }
        return hr;
    }
    HRESULT Position(MFTIME *time) { return clock_->GetTime(time); }
    HRESULT Wait(DWORD ms) {
        DWORD r = WaitForSingleObject(event_, ms);
        if (r == WAIT_OBJECT_0) return status_;
        if (r == WAIT_TIMEOUT) return E_PENDING;
        return HRESULT_FROM_WIN32(GetLastError());
    }
private:
    HRESULT Initialize() {
        HRESULT hr = MFCreateMediaSession(nullptr, &session_);
        IMFClock *baseClock = nullptr;
        if (SUCCEEDED(hr)) hr = session_->GetClock(&baseClock);
        if (SUCCEEDED(hr)) hr = baseClock->QueryInterface(IID_PPV_ARGS(&clock_));
        SafeRelease(&baseClock);
        if (SUCCEEDED(hr)) {
            event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!event_) hr = HRESULT_FROM_WIN32(GetLastError());
        }
        if (SUCCEEDED(hr)) hr = session_->BeginGetEvent(this, nullptr);
        return hr;
    }
    volatile LONG refs_;
    IMFMediaSession *session_;
    IMFPresentationClock *clock_;
    HANDLE event_;
    volatile HRESULT status_;
    volatile LONG closed_;
};

static HRESULT RunSession(Session *session, MFTIME duration) {
    unsigned last = 0;
    for (;;) {
        HRESULT hr = session->Wait(500);
        if (hr != E_PENDING) return hr;
        if (duration > 0) {
            MFTIME pos = 0;
            if (SUCCEEDED(session->Position(&pos))) {
                unsigned pct = static_cast<unsigned>((100.0L * pos) / duration);
                if (pct > 100) pct = 100;
                if (pct >= last + 2) { std::printf("\rEncoding: %u%%", pct); std::fflush(stdout); last = pct; }
            }
        }
    }
}


static bool IsHevcAlias(PCWSTR alias) {
    return alias && (_wcsicmp(alias, L"hevc") == 0 || _wcsicmp(alias, L"hevc_hw") == 0);
}

static HRESULT EnumerateVideoEncoders(const GUID &subtype, bool hardware,
                                      IMFActivate ***out, UINT32 *count) {
    if (!out || !count) return E_POINTER;
    *out = nullptr;
    *count = 0;
    MFT_REGISTER_TYPE_INFO outputType = { MFMediaType_Video, subtype };
    DWORD flags = hardware
        ? MFT_ENUM_FLAG_HARDWARE
        : (MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT | MFT_ENUM_FLAG_LOCALMFT);
    return MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flags, nullptr, &outputType, out, count);
}

static HRESULT SelectVideoEncoder(IMFTopology *topology, PCWSTR alias, const GUID &subtype) {
    if (!topology || !alias) return E_POINTER;
    bool hardware = false;
    if (_wcsicmp(alias, L"h264_hw") == 0 || _wcsicmp(alias, L"hevc_hw") == 0)
        hardware = true;
    else if (_wcsicmp(alias, L"h264") != 0 && _wcsicmp(alias, L"hevc") != 0)
        return E_INVALIDARG;

    IMFActivate **activations = nullptr;
    UINT32 count = 0;
    HRESULT hr = EnumerateVideoEncoders(subtype, hardware, &activations, &count);
    if (FAILED(hr)) return hr;
    if (count == 0) {
        CoTaskMemFree(activations);
        return MF_E_TOPO_CODEC_NOT_FOUND;
    }

    IMFTopologyNode *videoEncoderNode = nullptr;
    WORD nodeCount = 0;
    hr = topology->GetNodeCount(&nodeCount);
    for (WORD i = 0; SUCCEEDED(hr) && i < nodeCount; ++i) {
        IMFTopologyNode *node = nullptr;
        MF_TOPOLOGY_TYPE nodeType = MF_TOPOLOGY_MAX;
        hr = topology->GetNode(i, &node);
        if (SUCCEEDED(hr)) hr = node->GetNodeType(&nodeType);
        if (SUCCEEDED(hr) && nodeType == MF_TOPOLOGY_TRANSFORM_NODE) {
            IMFMediaType *outputType = nullptr;
            HRESULT typeHr = node->GetOutputPrefType(0, &outputType);
            if (SUCCEEDED(typeHr)) {
                GUID major = GUID_NULL, nodeSubtype = GUID_NULL;
                typeHr = outputType->GetGUID(MF_MT_MAJOR_TYPE, &major);
                if (SUCCEEDED(typeHr)) typeHr = outputType->GetGUID(MF_MT_SUBTYPE, &nodeSubtype);
                if (SUCCEEDED(typeHr) && major == MFMediaType_Video && nodeSubtype == subtype) {
                    videoEncoderNode = node;
                    videoEncoderNode->AddRef();
                }
            }
            SafeRelease(&outputType);
        }
        SafeRelease(&node);
        if (videoEncoderNode) break;
    }

    if (SUCCEEDED(hr) && !videoEncoderNode) hr = MF_E_TOPO_CODEC_NOT_FOUND;
    if (SUCCEEDED(hr)) hr = videoEncoderNode->SetObject(activations[0]);

    SafeRelease(&videoEncoderNode);
    for (UINT32 i = 0; i < count; ++i) activations[i]->Release();
    CoTaskMemFree(activations);
    return hr;
}

static HRESULT EncodeFile(PCWSTR input, PCWSTR output, unsigned audioIndex, unsigned videoIndex, PCWSTR encoderAlias) {
    IMFMediaSource *source = nullptr;
    IMFTranscodeProfile *profile = nullptr;
    IMFTopology *topology = nullptr;
    Session *session = nullptr;
    MFTIME duration = 0;
    HRESULT hr = CreateMediaSource(input, &source);
    if (SUCCEEDED(hr)) hr = GetSourceDuration(source, &duration);
    bool hevc = IsHevcAlias(encoderAlias);
    if (SUCCEEDED(hr)) hr = CreateTranscodeProfile(audioIndex, videoIndex, hevc, &profile);
    if (SUCCEEDED(hr)) hr = MFCreateTranscodeTopology(source, output, profile, &topology);
    if (SUCCEEDED(hr) && encoderAlias && *encoderAlias)
        hr = SelectVideoEncoder(topology, encoderAlias, hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264);
    if (SUCCEEDED(hr)) hr = Session::Create(&session);
    if (SUCCEEDED(hr)) hr = session->Start(topology);
    if (SUCCEEDED(hr)) hr = RunSession(session, duration);
    if (source) source->Shutdown();
    if (session) session->Release();
    SafeRelease(&topology); SafeRelease(&profile); SafeRelease(&source);
    return hr;
}


static HRESULT ListEncoderGroup(DWORD flags, const wchar_t *label) {
    IMFActivate **activations = nullptr;
    UINT32 count = 0;
    HRESULT hr = MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flags, nullptr, nullptr,
                           &activations, &count);
    if (FAILED(hr)) {
        std::wprintf(L"\n%ls: enumeration failed (HRESULT 0x%08lX)\n",
                     label, static_cast<unsigned long>(hr));
        return hr;
    }

    std::wprintf(L"\n%ls (%u):\n", label, count);
    for (UINT32 i = 0; i < count; ++i) {
        WCHAR *name = nullptr;
        UINT32 length = 0;
        HRESULT nameHr = activations[i]->GetAllocatedString(
            MFT_FRIENDLY_NAME_Attribute, &name, &length);
        if (SUCCEEDED(nameHr) && name) {
            std::wprintf(L"  %ls\n", name);
            CoTaskMemFree(name);
        } else {
            std::wprintf(L"  (unnamed encoder)\n");
        }
        activations[i]->Release();
    }
    CoTaskMemFree(activations);
    return S_OK;
}

static HRESULT ListEncoders() {
    const struct { const GUID *subtype; bool hardware; const wchar_t *alias; const wchar_t *description; } groups[] = {
        { &MFVideoFormat_H264, false, L"h264", L"H.264 software" },
        { &MFVideoFormat_H264, true,  L"h264_hw", L"H.264 hardware" },
        { &MFVideoFormat_HEVC, false, L"hevc", L"HEVC software" },
        { &MFVideoFormat_HEVC, true,  L"hevc_hw", L"HEVC hardware" }
    };
    std::wprintf(L"Selectable Media Foundation video encoder aliases (pass one as the final argument):\n");
    for (const auto &group : groups) {
        IMFActivate **activations = nullptr;
        UINT32 count = 0;
        HRESULT hr = EnumerateVideoEncoders(*group.subtype, group.hardware, &activations, &count);
        if (FAILED(hr)) return hr;
        std::wprintf(L"\n%ls (%ls): %u found\n", group.alias, group.description, count);
        for (UINT32 i = 0; i < count; ++i) {
            WCHAR *name = nullptr;
            UINT32 length = 0;
            if (SUCCEEDED(activations[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &name, &length)) && name) {
                std::wprintf(L"  %ls\n", name);
                CoTaskMemFree(name);
            } else {
                std::wprintf(L"  (unnamed encoder)\n");
            }
            activations[i]->Release();
        }
        CoTaskMemFree(activations);
    }
    return S_OK;
}

static void Usage() {
    std::fwprintf(stderr,
        L"MF MP4 Encoder (Media Foundation)\n\n"
        L"Usage: mfmp4.exe input-file output.mp4 [audio-profile] [video-profile] [h264|h264_hw|hevc|hevc_hw]\n"
        L"       mfmp4.exe -encoders\n\n"
        L"Encoder selection (optional; default is automatic):\n"
        L"  h264     H.264 software encoder\n"
        L"  h264_hw  H.264 hardware encoder\n"
        L"  hevc     HEVC software encoder (Main profile)\n"
        L"  hevc_hw  HEVC hardware encoder (Main profile)\n\n"
        L"Audio profiles (default 1):\n"
        L"  0  96 kHz stereo AAC, 192 kb/s\n"
        L"  1  48 kHz stereo AAC, 192 kb/s\n"
        L"  2  44.1 kHz stereo AAC, 128 kb/s\n"
        L"  3  44.1 kHz stereo AAC,  96 kb/s\n\n"
        L"Video profiles (default 5):\n"
        L"  0  H.264 Baseline, 176x144, 15 fps, 128 kb/s\n"
        L"  1  H.264 Baseline, 352x288, 15 fps, 384 kb/s\n"
        L"  2  H.264 Baseline, 352x288, 30 fps, 384 kb/s\n"
        L"  3  H.264 Baseline, 320x240, 29.97 fps, 529 kb/s\n"
        L"  4  H.264 Baseline, 720x576, 15 fps, 4 Mb/s\n"
        L"  5  H.264 Main, 720x576, 25 fps, 10 Mb/s\n"
        L"  6  H.264 Main, 352x288, 30 fps, 10 Mb/s\n");
}

int wmain(int argc, wchar_t **argv) {
    if (argc == 2 && _wcsicmp(argv[1], L"-encoders") == 0) {
        HRESULT listHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        bool comInitialized = SUCCEEDED(listHr);
        if (listHr == RPC_E_CHANGED_MODE) listHr = S_OK;
        if (SUCCEEDED(listHr)) listHr = MFStartup(MF_VERSION);
        if (SUCCEEDED(listHr)) {
            listHr = ListEncoders();
            MFShutdown();
        }
        if (comInitialized) CoUninitialize();
        if (FAILED(listHr)) {
            std::fwprintf(stderr, L"\nEncoder enumeration failed: HRESULT 0x%08lX\n",
                          static_cast<unsigned long>(listHr));
            return 1;
        }
        return 0;
    }

    if (argc < 3 || argc > 6) { Usage(); return 2; }
    unsigned audio = 1, video = 5;
    if (argc >= 4) audio = static_cast<unsigned>(wcstoul(argv[3], nullptr, 10));
    if (argc >= 5) video = static_cast<unsigned>(wcstoul(argv[4], nullptr, 10));
    if (audio >= ARRAYSIZE(kAudioProfiles) || video >= ARRAYSIZE(kVideoProfiles)) { Usage(); return 2; }

    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool comInitialized = SUCCEEDED(hr);
    if (hr == RPC_E_CHANGED_MODE) hr = S_OK;
    if (SUCCEEDED(hr)) hr = MFStartup(MF_VERSION);
    if (SUCCEEDED(hr)) {
        std::wprintf(L"Input : %ls\nOutput: %ls\n", argv[1], argv[2]);
        hr = EncodeFile(argv[1], argv[2], audio, video, argc >= 6 ? argv[5] : nullptr);
        MFShutdown();
    }
    if (comInitialized) CoUninitialize();
    if (FAILED(hr)) {
        std::fwprintf(stderr, L"\nEncoding failed: HRESULT 0x%08lX\n", static_cast<unsigned long>(hr));
        return 1;
    }
    std::wprintf(L"\nEncoding completed successfully.\n");
    return 0;
}
