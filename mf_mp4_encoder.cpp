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
#include <string>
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

struct EncodeOptions {
    std::wstring videoCodec = L"h264";
    std::wstring audioCodec = L"aac";
    UINT32 videoBitrate = 5000000;
    UINT32 audioBitrate = 192000;
    UINT32 width = 0;
    UINT32 height = 0;
    UINT32 fpsNum = 0;
    UINT32 fpsDen = 1;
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

static HRESULT CreateVideoAttributes(const EncodeOptions &options, IMFAttributes **out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    const bool hevc = options.videoCodec == L"hevc" || options.videoCodec == L"hevc_hw";
    IMFAttributes *a = nullptr;
    HRESULT hr = MFCreateAttributes(&a, 6);
    if (SUCCEEDED(hr)) hr = a->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = a->SetGUID(MF_MT_SUBTYPE, hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264);
    const UINT32 profile = hevc
        ? static_cast<UINT32>(eAVEncH265VProfile_Main_420_8)
        : static_cast<UINT32>(eAVEncH264VProfile_Main);
    if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_MT_MPEG2_PROFILE, profile);
    if (SUCCEEDED(hr) && options.width && options.height)
        hr = MFSetAttributeSize(a, MF_MT_FRAME_SIZE, options.width, options.height);
    if (SUCCEEDED(hr) && options.fpsNum)
        hr = MFSetAttributeRatio(a, MF_MT_FRAME_RATE, options.fpsNum, options.fpsDen);
    if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_MT_AVG_BITRATE, options.videoBitrate);
    if (SUCCEEDED(hr)) { *out = a; a = nullptr; }
    SafeRelease(&a);
    return hr;
}

static HRESULT CreateAudioAttributes(const EncodeOptions &options, IMFAttributes **out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (options.audioCodec != L"aac") return MF_E_TOPO_CODEC_NOT_FOUND;
    IMFAttributes *a = nullptr;
    HRESULT hr = MFCreateAttributes(&a, 8);
    if (SUCCEEDED(hr)) hr = a->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    if (SUCCEEDED(hr)) hr = a->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
    if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
    if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
    if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, options.audioBitrate / 8);
    if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 1);
    if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29);
    if (SUCCEEDED(hr)) { *out = a; a = nullptr; }
    SafeRelease(&a);
    return hr;
}

static HRESULT CreateTranscodeProfile(const EncodeOptions &options, IMFTranscodeProfile **out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    IMFTranscodeProfile *profile = nullptr;
    IMFAttributes *audio = nullptr, *video = nullptr, *container = nullptr;
    HRESULT hr = MFCreateTranscodeProfile(&profile);
    if (SUCCEEDED(hr)) hr = CreateAudioAttributes(options, &audio);
    if (SUCCEEDED(hr)) hr = profile->SetAudioAttributes(audio);
    if (SUCCEEDED(hr)) hr = CreateVideoAttributes(options, &video);
    if (SUCCEEDED(hr)) hr = profile->SetVideoAttributes(video);
    if (SUCCEEDED(hr)) hr = MFCreateAttributes(&container, 1);
    if (SUCCEEDED(hr)) hr = container->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
    // Fill unspecified stream attributes (frame size, frame rate, pixel aspect ratio, etc.)
    // from the input. Explicit -s and -r values above remain in effect.
    if (SUCCEEDED(hr)) hr = container->SetUINT32(MF_TRANSCODE_ADJUST_PROFILE, 1);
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
    if (FAILED(hr)) {
        std::fwprintf(stderr, L"  Encoder enumeration failed: HRESULT 0x%08lX\n",
                      static_cast<unsigned long>(hr));
        return hr;
    }
    std::fwprintf(stderr, L"  Matching %ls encoder activations found: %u\n",
                  hardware ? L"hardware" : L"software", count);
    if (count == 0) {
        CoTaskMemFree(activations);
        std::fwprintf(stderr, L"  No registered encoder matches the requested output subtype.\n");
        return MF_E_TOPO_CODEC_NOT_FOUND;
    }

    GUID activationClsid = GUID_NULL;
    HRESULT clsidHr = activations[0]->GetGUID(MFT_TRANSFORM_CLSID_Attribute, &activationClsid);
    std::fwprintf(stderr, L"  Selected activation CLSID query: 0x%08lX\\n",
                  static_cast<unsigned long>(clsidHr));

    IMFTopologyNode *videoEncoderNode = nullptr;
    WORD nodeCount = 0;
    hr = topology->GetNodeCount(&nodeCount);
    std::fwprintf(stderr, L"  Transcode topology nodes: %u\\n", nodeCount);
    for (WORD i = 0; SUCCEEDED(hr) && i < nodeCount; ++i) {
        IMFTopologyNode *node = nullptr;
        MF_TOPOLOGY_TYPE nodeType = MF_TOPOLOGY_MAX;
        hr = topology->GetNode(i, &node);
        if (SUCCEEDED(hr)) hr = node->GetNodeType(&nodeType);
        if (SUCCEEDED(hr) && nodeType == MF_TOPOLOGY_TRANSFORM_NODE) {
            GUID nodeClsid = GUID_NULL;
            HRESULT nodeClsidHr = node->GetGUID(MF_TOPONODE_TRANSFORM_OBJECTID, &nodeClsid);
            std::fwprintf(stderr,
                L"  Transform node %u: transform CLSID query=0x%08lX",
                i, static_cast<unsigned long>(nodeClsidHr));
            if (SUCCEEDED(nodeClsidHr)) {
                std::fwprintf(stderr, L", matches selected activation=%ls",
                    (SUCCEEDED(clsidHr) && nodeClsid == activationClsid) ? L"yes" : L"no");
            }
            std::fwprintf(stderr, L"\\n");

            IMFTopologyNode *upstream = nullptr;
            DWORD upstreamOutput = 0;
            HRESULT inputHr = node->GetInput(0, &upstream, &upstreamOutput);
            if (SUCCEEDED(inputHr)) {
                MF_TOPOLOGY_TYPE upstreamType = MF_TOPOLOGY_MAX;
                HRESULT upstreamTypeHr = upstream->GetNodeType(&upstreamType);
                std::fwprintf(stderr,
                    L"    Input 0 upstream node query=0x%08lX, type query=0x%08lX, type=%u, output=%u\\n",
                    static_cast<unsigned long>(inputHr),
                    static_cast<unsigned long>(upstreamTypeHr),
                    static_cast<unsigned>(upstreamType), upstreamOutput);
                if (SUCCEEDED(upstreamTypeHr) && upstreamType == MF_TOPOLOGY_SOURCESTREAM_NODE) {
                    IMFStreamDescriptor *streamDesc = nullptr;
                    IMFMediaTypeHandler *handler = nullptr;
                    HRESULT streamHr = upstream->GetUnknown(
                        MF_TOPONODE_STREAM_DESCRIPTOR, IID_PPV_ARGS(&streamDesc));
                    if (SUCCEEDED(streamHr)) streamHr = streamDesc->GetMediaTypeHandler(&handler);
                    GUID inputMajor = GUID_NULL;
                    if (SUCCEEDED(streamHr)) streamHr = handler->GetMajorType(&inputMajor);
                    std::fwprintf(stderr,
                        L"    Source stream major type query=0x%08lX, video=%ls\\n",
                        static_cast<unsigned long>(streamHr),
                        (SUCCEEDED(streamHr) && inputMajor == MFMediaType_Video) ? L"yes" : L"no");
                    SafeRelease(&handler);
                    SafeRelease(&streamDesc);
                }
            } else {
                std::fwprintf(stderr, L"    GetInput(0) failed: 0x%08lX\\n",
                              static_cast<unsigned long>(inputHr));
            }
            SafeRelease(&upstream);

            IUnknown *nodeObject = nullptr;
            HRESULT objectHr = node->GetObject(&nodeObject);
            std::fwprintf(stderr, L"    GetObject query=0x%08lX\\n",
                          static_cast<unsigned long>(objectHr));
            SafeRelease(&nodeObject);
        }
        SafeRelease(&node);
    }

    if (SUCCEEDED(hr) && !videoEncoderNode) {
        std::fwprintf(stderr,
            L"  No transform node exposed the requested video output type; encoder activation was not assigned.\n");
        hr = MF_E_TOPO_CODEC_NOT_FOUND;
    }
    if (SUCCEEDED(hr)) {
        WCHAR *name = nullptr;
        UINT32 length = 0;
        if (SUCCEEDED(activations[0]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &name, &length)) && name) {
            std::fwprintf(stderr, L"  Assigning encoder: %ls\n", name);
            CoTaskMemFree(name);
        }
        hr = videoEncoderNode->SetObject(activations[0]);
    }

    SafeRelease(&videoEncoderNode);
    for (UINT32 i = 0; i < count; ++i) activations[i]->Release();
    CoTaskMemFree(activations);
    return hr;
}

static HRESULT EncodeFile(PCWSTR input, PCWSTR output, const EncodeOptions &options) {
    IMFMediaSource *source = nullptr;
    IMFTranscodeProfile *profile = nullptr;
    IMFTopology *topology = nullptr;
    Session *session = nullptr;
    MFTIME duration = 0;
    const wchar_t *stage = L"opening input";
    HRESULT hr = CreateMediaSource(input, &source);
    if (SUCCEEDED(hr)) {
        stage = L"reading source duration";
        hr = GetSourceDuration(source, &duration);
    }
    const bool hevc = IsHevcAlias(options.videoCodec.c_str());
    if (SUCCEEDED(hr)) {
        stage = L"creating transcode profile";
        hr = CreateTranscodeProfile(options, &profile);
    }
    if (SUCCEEDED(hr)) {
        stage = L"building transcode topology";
        hr = MFCreateTranscodeTopology(source, output, profile, &topology);
    }
    if (SUCCEEDED(hr)) {
        stage = L"selecting video encoder";
        hr = SelectVideoEncoder(topology, options.videoCodec.c_str(),
                                hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264);
    }
    if (SUCCEEDED(hr)) {
        stage = L"creating media session";
        hr = Session::Create(&session);
    }
    if (SUCCEEDED(hr)) {
        stage = L"starting topology";
        hr = session->Start(topology);
    }
    if (SUCCEEDED(hr)) {
        stage = L"encoding";
        hr = RunSession(session, duration);
    }
    if (FAILED(hr))
        std::fwprintf(stderr, L"Failed while %ls (HRESULT 0x%08lX)\n",
                      stage, static_cast<unsigned long>(hr));
    if (source) source->Shutdown();
    if (session) session->Release();
    SafeRelease(&topology); SafeRelease(&profile); SafeRelease(&source);
    return hr;
}


static HRESULT ListEncoders() {
    const struct { const GUID *subtype; bool hardware; const wchar_t *alias; const wchar_t *description; } groups[] = {
        { &MFVideoFormat_H264, false, L"h264", L"H.264 software" },
        { &MFVideoFormat_H264, true,  L"h264_hw", L"H.264 hardware" },
        { &MFVideoFormat_HEVC, false, L"hevc", L"HEVC software" },
        { &MFVideoFormat_HEVC, true,  L"hevc_hw", L"HEVC hardware" }
    };
    std::wprintf(L"Available Media Foundation video encoder aliases:\n");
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

static bool ParseBitrate(PCWSTR text, UINT32 *value) {
    if (!text || !*text || !value) return false;
    wchar_t *end = nullptr;
    unsigned long long number = wcstoull(text, &end, 10);
    if (end == text || number == 0) return false;
    if (*end == L'k' || *end == L'K') { number *= 1000; ++end; }
    else if (*end == L'm' || *end == L'M') { number *= 1000000; ++end; }
    if (*end != L'\0' || number > 0xFFFFFFFFull) return false;
    *value = static_cast<UINT32>(number);
    return true;
}

static bool ParseResolution(PCWSTR text, UINT32 *width, UINT32 *height) {
    if (!text || !width || !height) return false;
    wchar_t *end = nullptr;
    unsigned long w = wcstoul(text, &end, 10);
    if (end == text || (*end != L'x' && *end != L'X')) return false;
    PCWSTR htext = end + 1;
    unsigned long h = wcstoul(htext, &end, 10);
    if (*end != L'\0' || !w || !h || w > 16384 || h > 16384) return false;
    *width = static_cast<UINT32>(w);
    *height = static_cast<UINT32>(h);
    return true;
}

static bool ParseFrameRate(PCWSTR text, UINT32 *num, UINT32 *den) {
    if (!text || !num || !den) return false;
    wchar_t *end = nullptr;
    double fps = wcstod(text, &end);
    if (end == text || *end != L'\0' || fps <= 0.0 || fps > 240.0) return false;
    *num = static_cast<UINT32>(fps * 1000.0 + 0.5);
    *den = 1000;
    return *num != 0;
}

static void Usage() {
    std::fwprintf(stderr,
        L"MF MP4 Encoder (Media Foundation)\n\n"
        L"Usage: mfmp4.exe input-file output.mp4 [options]\n"
        L"       mfmp4.exe -encoders\n\n"
        L"Options:\n"
        L"  -c:v CODEC   Video encoder (h264, h264_hw, hevc, hevc_hw)\n"
        L"  -c:a CODEC   Audio encoder (aac)\n"
        L"  -b:v RATE    Video bitrate (e.g. 5M, 2500k)\n"
        L"  -b:a RATE    Audio bitrate (e.g. 192k, 128k)\n"
        L"  -s WxH       Output resolution (e.g. 1920x1080)\n"
        L"  -r FPS       Output frame rate (e.g. 30, 29.97)\n"
        L"  -h, --help   Show this help\n\n"
        L"Defaults: -c:v h264 -c:a aac -b:v 5M -b:a 192k\n"
        L"If -s or -r is omitted, the source value is retained where supported.\n");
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

    if (argc == 2 && (_wcsicmp(argv[1], L"-h") == 0 || _wcsicmp(argv[1], L"--help") == 0)) {
        Usage();
        return 0;
    }
    if (argc < 3) { Usage(); return 2; }

    EncodeOptions options;
    for (int i = 3; i < argc; ++i) {
        if (i + 1 >= argc) { Usage(); return 2; }
        PCWSTR key = argv[i++];
        PCWSTR value = argv[i];
        if (_wcsicmp(key, L"-c:v") == 0) {
            options.videoCodec = value;
            if (options.videoCodec != L"h264" && options.videoCodec != L"h264_hw" &&
                options.videoCodec != L"hevc" && options.videoCodec != L"hevc_hw") {
                std::fwprintf(stderr, L"Unsupported video encoder alias: %ls\n", value);
                return 2;
            }
        } else if (_wcsicmp(key, L"-c:a") == 0) {
            options.audioCodec = value;
            if (options.audioCodec != L"aac") {
                std::fwprintf(stderr, L"Unsupported audio encoder alias: %ls (currently supported: aac)\n", value);
                return 2;
            }
        } else if (_wcsicmp(key, L"-b:v") == 0) {
            if (!ParseBitrate(value, &options.videoBitrate)) {
                std::fwprintf(stderr, L"Invalid video bitrate: %ls\n", value);
                return 2;
            }
        } else if (_wcsicmp(key, L"-b:a") == 0) {
            if (!ParseBitrate(value, &options.audioBitrate)) {
                std::fwprintf(stderr, L"Invalid audio bitrate: %ls\n", value);
                return 2;
            }
        } else if (_wcsicmp(key, L"-s") == 0) {
            if (!ParseResolution(value, &options.width, &options.height)) {
                std::fwprintf(stderr, L"Invalid resolution: %ls\n", value);
                return 2;
            }
        } else if (_wcsicmp(key, L"-r") == 0) {
            if (!ParseFrameRate(value, &options.fpsNum, &options.fpsDen)) {
                std::fwprintf(stderr, L"Invalid frame rate: %ls\n", value);
                return 2;
            }
        } else {
            std::fwprintf(stderr, L"Unknown option: %ls\n", key);
            Usage();
            return 2;
        }
    }

    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool comInitialized = SUCCEEDED(hr);
    if (hr == RPC_E_CHANGED_MODE) hr = S_OK;
    if (SUCCEEDED(hr)) hr = MFStartup(MF_VERSION);
    if (SUCCEEDED(hr)) {
        std::wprintf(L"Input : %ls\nOutput: %ls\n", argv[1], argv[2]);
        hr = EncodeFile(argv[1], argv[2], options);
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
