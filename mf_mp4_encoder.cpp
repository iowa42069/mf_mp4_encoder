#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <propvarutil.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mferror.h>
#include <mftransform.h>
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

// Some MinGW-w64 header versions omit this Media Foundation attribute GUID.
// Value from the Windows SDK definition of MF_TOPOLOGY_HARDWARE_MODE.
static const GUID kMFTopologyHardwareModeAttribute = {
    0xd2d362fd, 0x4e4f, 0x4191,
    { 0xa5, 0x79, 0xc6, 0x18, 0xb6, 0x67, 0x06, 0xaf }
};

// Some MinGW-w64 headers omit MF_TRANSCODE_DONOT_INSERT_ENCODER.
static const GUID kMFTranscodeDoNotInsertEncoderAttribute = {
    0xf45aa7ce, 0xab24, 0x4012,
    { 0xa1, 0x1b, 0xdc, 0x82, 0x20, 0x20, 0x14, 0x10 }
};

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
static constexpr UINT32 kHevcHardwareBitrate = 1000000; // Match the known-good hevc_qsv test command.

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

static HRESULT GetSourceVideoMediaType(IMFMediaSource *source, IMFMediaType **out) {
    if (!source || !out) return E_POINTER;
    *out = nullptr;

    IMFPresentationDescriptor *presentation = nullptr;
    HRESULT hr = source->CreatePresentationDescriptor(&presentation);
    DWORD streamCount = 0;
    if (SUCCEEDED(hr)) hr = presentation->GetStreamDescriptorCount(&streamCount);

    for (DWORD i = 0; SUCCEEDED(hr) && i < streamCount && !*out; ++i) {
        BOOL selected = FALSE;
        IMFStreamDescriptor *stream = nullptr;
        IMFMediaTypeHandler *handler = nullptr;

        hr = presentation->GetStreamDescriptorByIndex(i, &selected, &stream);
        if (SUCCEEDED(hr) && selected)
            hr = stream->GetMediaTypeHandler(&handler);

        GUID majorType = GUID_NULL;
        if (SUCCEEDED(hr) && selected)
            hr = handler->GetMajorType(&majorType);

        if (SUCCEEDED(hr) && selected && majorType == MFMediaType_Video)
            hr = handler->GetCurrentMediaType(out);

        SafeRelease(&handler);
        SafeRelease(&stream);
    }

    if (SUCCEEDED(hr) && !*out) hr = MF_E_INVALIDMEDIATYPE;
    SafeRelease(&presentation);
    return hr;
}

static HRESULT CreateVideoTypeFromSource(
    IMFMediaType *sourceType,
    REFGUID subtype,
    IMFMediaType **out) {
    if (!sourceType || !out) return E_POINTER;
    *out = nullptr;

    UINT32 width = 0, height = 0, fpsNum = 0, fpsDen = 0;
    HRESULT hr = MFGetAttributeSize(sourceType, MF_MT_FRAME_SIZE, &width, &height);
    if (SUCCEEDED(hr))
        hr = MFGetAttributeRatio(sourceType, MF_MT_FRAME_RATE, &fpsNum, &fpsDen);

    IMFMediaType *type = nullptr;
    if (SUCCEEDED(hr)) hr = MFCreateMediaType(&type);
    if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = type->SetGUID(MF_MT_SUBTYPE, subtype);
    if (SUCCEEDED(hr)) hr = MFSetAttributeSize(type, MF_MT_FRAME_SIZE, width, height);
    if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(type, MF_MT_FRAME_RATE, fpsNum, fpsDen);

    UINT32 parNum = 1, parDen = 1;
    if (SUCCEEDED(MFGetAttributeRatio(sourceType, MF_MT_PIXEL_ASPECT_RATIO, &parNum, &parDen)))
        hr = MFSetAttributeRatio(type, MF_MT_PIXEL_ASPECT_RATIO, parNum, parDen);
    else if (SUCCEEDED(hr))
        hr = MFSetAttributeRatio(type, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);

    UINT32 interlaceMode = MFVideoInterlace_Progressive;
    if (SUCCEEDED(sourceType->GetUINT32(MF_MT_INTERLACE_MODE, &interlaceMode)) && SUCCEEDED(hr))
        hr = type->SetUINT32(MF_MT_INTERLACE_MODE, interlaceMode);
    else if (SUCCEEDED(hr))
        hr = type->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);

    if (SUCCEEDED(hr)) {
        *out = type;
        type = nullptr;
    }
    SafeRelease(&type);
    return hr;
}

static HRESULT CreateHevcHardwareVideoAttributes(
    IMFMediaType *sourceType,
    IMFAttributes **out) {
    if (!out) return E_POINTER;
    *out = nullptr;

    IMFMediaType *type = nullptr;
    HRESULT hr = CreateVideoTypeFromSource(sourceType, MFVideoFormat_HEVC, &type);
    if (SUCCEEDED(hr)) hr = type->SetUINT32(MF_MT_AVG_BITRATE, kHevcHardwareBitrate);
    if (SUCCEEDED(hr)) hr = type->SetUINT32(
        kMFTranscodeDoNotInsertEncoderAttribute, TRUE);

    if (SUCCEEDED(hr)) {
        *out = type;
        type = nullptr;
    }
    SafeRelease(&type);
    return hr;
}

static HRESULT CreateVideoAttributes(unsigned index, IMFAttributes **out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (index >= ARRAYSIZE(kVideoProfiles)) return E_INVALIDARG;
    const VideoProfile &p = kVideoProfiles[index];
    IMFAttributes *a = nullptr;
    HRESULT hr = MFCreateAttributes(&a, 5);
    if (SUCCEEDED(hr)) hr = a->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
    if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_MT_MPEG2_PROFILE, p.profile);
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

static HRESULT CreateTranscodeProfile(unsigned audioIndex, unsigned videoIndex,
                                        bool hardwareHevc, IMFMediaType *sourceVideoType,
                                        IMFTranscodeProfile **out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    IMFTranscodeProfile *profile = nullptr;
    IMFAttributes *audio = nullptr, *video = nullptr, *container = nullptr;
    HRESULT hr = MFCreateTranscodeProfile(&profile);
    if (SUCCEEDED(hr)) hr = CreateAudioAttributes(audioIndex, &audio);
    if (SUCCEEDED(hr)) hr = profile->SetAudioAttributes(audio);
    if (SUCCEEDED(hr)) {
        hr = hardwareHevc
            ? CreateHevcHardwareVideoAttributes(sourceVideoType, &video)
            : CreateVideoAttributes(videoIndex, &video);
    }
    if (SUCCEEDED(hr)) hr = profile->SetVideoAttributes(video);
    if (SUCCEEDED(hr)) hr = MFCreateAttributes(&container, 2);
    if (SUCCEEDED(hr)) hr = container->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
    // Allow Media Foundation to use hardware transforms when a compatible MFT is available.
    // The topology loader may still fall back to software transforms.
    if (SUCCEEDED(hr)) hr = container->SetUINT32(
        MF_TRANSCODE_TOPOLOGYMODE,
        MF_TRANSCODE_TOPOLOGYMODE_HARDWARE_ALLOWED);
    if (SUCCEEDED(hr)) hr = profile->SetContainerAttributes(container);
    if (SUCCEEDED(hr)) { *out = profile; profile = nullptr; }
    SafeRelease(&container); SafeRelease(&video); SafeRelease(&audio); SafeRelease(&profile);
    return hr;
}

static void ReportResolvedTopologyHardware(IMFMediaEvent *event);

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
            if (type == MESessionTopologyStatus) ReportResolvedTopologyHardware(ev);
            if (type == MESessionEnded) hr = session_->Close();
            else if (type == MESessionClosed) { InterlockedExchange(&closed_, 1); SetEvent(event_); }
        }
        if (FAILED(eventStatus)) {
            const wchar_t *eventName =
                (type == MESessionTopologySet) ? L"MESessionTopologySet" :
                (type == MESessionTopologyStatus) ? L"MESessionTopologyStatus" :
                (type == MESourceSeeked) ? L"MESourceSeeked" :
                L"Media Foundation event";
            std::fwprintf(stderr,
                L"%ls (event %u) failed: HRESULT 0x%08lX\n",
                eventName, static_cast<unsigned>(type),
                static_cast<unsigned long>(eventStatus));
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

static bool IsVideoEncoderNode(IMFTopologyNode *node) {
    IMFMediaType *inputType = nullptr;
    IMFMediaType *outputType = nullptr;
    bool isEncoder = false;

    HRESULT hr = MFGetTopoNodeCurrentType(node, 0, FALSE, &inputType);
    if (SUCCEEDED(hr)) hr = MFGetTopoNodeCurrentType(node, 0, TRUE, &outputType);

    if (SUCCEEDED(hr)) {
        GUID inputMajor = GUID_NULL;
        GUID outputMajor = GUID_NULL;
        BOOL inputCompressed = TRUE;
        BOOL outputCompressed = FALSE;

        hr = inputType->GetMajorType(&inputMajor);
        if (SUCCEEDED(hr)) hr = outputType->GetMajorType(&outputMajor);
        if (SUCCEEDED(hr)) hr = inputType->IsCompressedFormat(&inputCompressed);
        if (SUCCEEDED(hr)) hr = outputType->IsCompressedFormat(&outputCompressed);

        isEncoder = SUCCEEDED(hr) &&
                    inputMajor == MFMediaType_Video &&
                    outputMajor == MFMediaType_Video &&
                    !inputCompressed &&
                    outputCompressed;
    }

    SafeRelease(&outputType);
    SafeRelease(&inputType);
    return isEncoder;
}

static void ReportResolvedTopologyHardware(IMFMediaEvent *event) {
    UINT32 topologyStatus = MF_TOPOSTATUS_INVALID;
    if (FAILED(event->GetUINT32(MF_EVENT_TOPOLOGY_STATUS, &topologyStatus)) ||
        topologyStatus != MF_TOPOSTATUS_READY) {
        return;
    }

    PROPVARIANT value;
    PropVariantInit(&value);
    IMFTopology *topology = nullptr;
    HRESULT hr = event->GetValue(&value);
    if (SUCCEEDED(hr) && value.vt == VT_UNKNOWN && value.punkVal) {
        hr = value.punkVal->QueryInterface(IID_PPV_ARGS(&topology));
    } else if (SUCCEEDED(hr)) {
        hr = E_UNEXPECTED;
    }
    PropVariantClear(&value);

    if (FAILED(hr) || !topology) {
        std::printf("\nResolved topology: could not inspect hardware transforms.\n");
        SafeRelease(&topology);
        return;
    }

    WORD nodeCount = 0;
    hr = topology->GetNodeCount(&nodeCount);
    UINT32 hardwareMfts = 0;
    UINT32 videoEncoders = 0;
    UINT32 hardwareVideoEncoders = 0;

    for (WORD i = 0; SUCCEEDED(hr) && i < nodeCount; ++i) {
        IMFTopologyNode *node = nullptr;
        MF_TOPOLOGY_TYPE nodeType = MF_TOPOLOGY_MAX;

        hr = topology->GetNode(i, &node);
        if (SUCCEEDED(hr)) hr = node->GetNodeType(&nodeType);

        if (SUCCEEDED(hr) && nodeType == MF_TOPOLOGY_TRANSFORM_NODE) {
            UINT32 urlLength = 0;
            const bool isHardwareMft =
                SUCCEEDED(node->GetStringLength(MFT_ENUM_HARDWARE_URL_Attribute, &urlLength));

            if (isHardwareMft) ++hardwareMfts;

            if (IsVideoEncoderNode(node)) {
                ++videoEncoders;
                if (isHardwareMft) ++hardwareVideoEncoders;
            }
        }

        SafeRelease(&node);
    }

    if (SUCCEEDED(hr)) {
        std::printf("\nResolved topology: %u hardware MFT(s).\n", hardwareMfts);
        if (videoEncoders == 0) {
            std::printf("Video encoder transform: not identified.\n");
        } else {
            std::printf("Video encoder transform(s): %u (hardware: %u).\n",
                        videoEncoders, hardwareVideoEncoders);
        }
    } else {
        std::printf("\nResolved topology: inspection failed (HRESULT 0x%08lX).\n",
                    static_cast<unsigned long>(hr));
    }

    SafeRelease(&topology);
}

static void ReportHardwareVideoEncoders(REFGUID outputSubtype, PCWSTR codecName) {
    // Match the common hardware encoder input surface format and requested bitstream format.
    // This avoids listing MFTs that advertise the output codec but cannot accept NV12 input.
    MFT_REGISTER_TYPE_INFO inputType = { MFMediaType_Video, MFVideoFormat_NV12 };
    MFT_REGISTER_TYPE_INFO outputType = { MFMediaType_Video, outputSubtype };
    IMFActivate **activations = nullptr;
    UINT32 count = 0;

    HRESULT hr = MFTEnumEx(
        MFT_CATEGORY_VIDEO_ENCODER,
        MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
        &inputType,
        &outputType,
        &activations,
        &count);

    if (FAILED(hr)) {
        std::wprintf(L"Hardware %ls encoders: enumeration failed (HRESULT 0x%08lX).\n",
                     codecName, static_cast<unsigned long>(hr));
    } else if (count == 0) {
        std::wprintf(L"Hardware %ls encoders: none registered with Media Foundation.\n",
                     codecName);
    } else {
        std::wprintf(L"Hardware %ls encoders accepting NV12 input: %u\n",
                     codecName, count);

        for (UINT32 i = 0; i < count; ++i) {
            LPWSTR name = nullptr;
            UINT32 nameLength = 0;
            GUID clsid = GUID_NULL;
            WCHAR clsidText[64] = {};

            HRESULT nameHr = activations[i]->GetAllocatedString(
                MFT_FRIENDLY_NAME_Attribute, &name, &nameLength);
            HRESULT clsidHr = activations[i]->GetGUID(
                MFT_TRANSFORM_CLSID_Attribute, &clsid);

            std::wprintf(L"  - %ls", SUCCEEDED(nameHr) && name ? name : L"(unnamed encoder)");

            if (SUCCEEDED(clsidHr) && StringFromGUID2(clsid, clsidText, ARRAYSIZE(clsidText)) > 0) {
                std::wprintf(L"  CLSID: %ls", clsidText);
            }
            std::wprintf(L"\n");

            if (name) CoTaskMemFree(name);
            SafeRelease(&activations[i]);
        }
    }

    if (activations) {
        for (UINT32 i = 0; i < count; ++i) SafeRelease(&activations[i]);
        CoTaskMemFree(activations);
    }
}

static HRESULT IsVideoSourceNode(IMFTopologyNode *node, bool *isVideo) {
    if (!node || !isVideo) return E_POINTER;
    *isVideo = false;

    IMFStreamDescriptor *streamDescriptor = nullptr;
    IMFMediaTypeHandler *handler = nullptr;
    HRESULT hr = node->GetUnknown(
        MF_TOPONODE_STREAM_DESCRIPTOR,
        IID_PPV_ARGS(&streamDescriptor));
    if (SUCCEEDED(hr)) hr = streamDescriptor->GetMediaTypeHandler(&handler);

    GUID majorType = GUID_NULL;
    if (SUCCEEDED(hr)) hr = handler->GetMajorType(&majorType);
    if (SUCCEEDED(hr)) *isVideo = (majorType == MFMediaType_Video);

    SafeRelease(&handler);
    SafeRelease(&streamDescriptor);
    return hr;
}

static HRESULT CreateHevcEncoderPreferredTypes(
    IMFMediaType *sourceType,
    IMFMediaType **inputType,
    IMFMediaType **outputType) {
    if (!sourceType || !inputType || !outputType) return E_POINTER;
    *inputType = nullptr;
    *outputType = nullptr;

    IMFMediaType *input = nullptr;
    IMFMediaType *output = nullptr;
    HRESULT hr = CreateVideoTypeFromSource(sourceType, MFVideoFormat_NV12, &input);
    if (SUCCEEDED(hr))
        hr = CreateVideoTypeFromSource(sourceType, MFVideoFormat_HEVC, &output);
    if (SUCCEEDED(hr))
        hr = output->SetUINT32(MF_MT_AVG_BITRATE, kHevcHardwareBitrate);

    if (SUCCEEDED(hr)) {
        *inputType = input;
        input = nullptr;
        *outputType = output;
        output = nullptr;
    }

    SafeRelease(&output);
    SafeRelease(&input);
    return hr;
}

static HRESULT InsertHardwareHevcEncoder(
    IMFTopology *topology,
    IMFMediaType *sourceVideoType) {
    if (!topology || !sourceVideoType) return E_POINTER;

    MFT_REGISTER_TYPE_INFO inputType = { MFMediaType_Video, MFVideoFormat_NV12 };
    MFT_REGISTER_TYPE_INFO outputType = { MFMediaType_Video, MFVideoFormat_HEVC };
    IMFActivate **activations = nullptr;
    UINT32 activationCount = 0;

    HRESULT hr = MFTEnumEx(
        MFT_CATEGORY_VIDEO_ENCODER,
        MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
        &inputType,
        &outputType,
        &activations,
        &activationCount);

    if (FAILED(hr)) return hr;
    if (activationCount == 0) {
        CoTaskMemFree(activations);
        return MF_E_TOPO_CODEC_NOT_FOUND;
    }

    IMFActivate **decoderActivations = nullptr;
    UINT32 decoderCount = 0;
    bool hardwareDecoder = false;
    BOOL sourceCompressed = FALSE;
    hr = sourceVideoType->IsCompressedFormat(&sourceCompressed);

    GUID sourceSubtype = GUID_NULL;
    if (SUCCEEDED(hr)) hr = sourceVideoType->GetGUID(MF_MT_SUBTYPE, &sourceSubtype);

    if (SUCCEEDED(hr) && sourceCompressed) {
        MFT_REGISTER_TYPE_INFO decoderInput = { MFMediaType_Video, sourceSubtype };
        MFT_REGISTER_TYPE_INFO decoderOutput = { MFMediaType_Video, MFVideoFormat_NV12 };

        hr = MFTEnumEx(
            MFT_CATEGORY_VIDEO_DECODER,
            MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER,
            &decoderInput,
            &decoderOutput,
            &decoderActivations,
            &decoderCount);

        if (SUCCEEDED(hr) && decoderCount > 0) {
            hardwareDecoder = true;
        } else {
            // Some DXVA-capable Microsoft decoders are registered as local MFTs,
            // not as hardware MFTs. Fall back to a normal decoder if necessary.
            if (decoderActivations) {
                for (UINT32 i = 0; i < decoderCount; ++i) SafeRelease(&decoderActivations[i]);
                CoTaskMemFree(decoderActivations);
                decoderActivations = nullptr;
                decoderCount = 0;
            }
            hr = MFTEnumEx(
                MFT_CATEGORY_VIDEO_DECODER,
                MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_ASYNCMFT |
                    MFT_ENUM_FLAG_LOCALMFT | MFT_ENUM_FLAG_SORTANDFILTER,
                &decoderInput,
                &decoderOutput,
                &decoderActivations,
                &decoderCount);
        }

        if (SUCCEEDED(hr) && decoderCount == 0)
            hr = MF_E_TOPO_CODEC_NOT_FOUND;
    }

    if (FAILED(hr)) {
        for (UINT32 i = 0; i < activationCount; ++i) SafeRelease(&activations[i]);
        CoTaskMemFree(activations);
        if (decoderActivations) CoTaskMemFree(decoderActivations);
        return hr;
    }

    LPWSTR encoderName = nullptr;
    UINT32 encoderNameLength = 0;
    if (SUCCEEDED(activations[0]->GetAllocatedString(
            MFT_FRIENDLY_NAME_Attribute, &encoderName, &encoderNameLength)) &&
        encoderName) {
        std::wprintf(L"Selected hardware video encoder: %ls\n", encoderName);
        CoTaskMemFree(encoderName);
    }

    if (sourceCompressed && decoderCount > 0) {
        LPWSTR decoderName = nullptr;
        UINT32 decoderNameLength = 0;
        if (SUCCEEDED(decoderActivations[0]->GetAllocatedString(
                MFT_FRIENDLY_NAME_Attribute, &decoderName, &decoderNameLength)) &&
            decoderName) {
            std::wprintf(L"Selected %ls video decoder: %ls\n",
                         hardwareDecoder ? L"hardware" : L"non-hardware-registered",
                         decoderName);
            CoTaskMemFree(decoderName);
        }
    } else if (!sourceCompressed) {
        std::wprintf(L"Input video is already uncompressed; no decoder node is needed.\n");
    }

    IMFTopologyNode *videoSourceNode = nullptr;
    IMFTopologyNode *downstreamNode = nullptr;
    IMFTopologyNode *decoderNode = nullptr;
    IMFTopologyNode *encoderNode = nullptr;
    IMFMediaType *decoderOutputType = nullptr;
    IMFMediaType *encoderInputType = nullptr;
    IMFMediaType *encoderOutputType = nullptr;
    DWORD sourceOutputIndex = 0;
    DWORD downstreamInputIndex = 0;

    WORD nodeCount = 0;
    hr = topology->GetNodeCount(&nodeCount);
    for (WORD i = 0; SUCCEEDED(hr) && i < nodeCount && !videoSourceNode; ++i) {
        IMFTopologyNode *node = nullptr;
        MF_TOPOLOGY_TYPE nodeType = MF_TOPOLOGY_MAX;
        hr = topology->GetNode(i, &node);
        if (SUCCEEDED(hr)) hr = node->GetNodeType(&nodeType);

        if (SUCCEEDED(hr) && nodeType == MF_TOPOLOGY_SOURCESTREAM_NODE) {
            bool isVideo = false;
            HRESULT streamHr = IsVideoSourceNode(node, &isVideo);
            if (SUCCEEDED(streamHr) && isVideo) {
                DWORD outputCount = 0;
                streamHr = node->GetOutputCount(&outputCount);
                for (DWORD outputIndex = 0;
                     SUCCEEDED(streamHr) && outputIndex < outputCount;
                     ++outputIndex) {
                    IMFTopologyNode *candidateDownstream = nullptr;
                    DWORD candidateInputIndex = 0;
                    HRESULT linkHr = node->GetOutput(
                        outputIndex, &candidateDownstream, &candidateInputIndex);
                    if (SUCCEEDED(linkHr)) {
                        videoSourceNode = node;
                        videoSourceNode->AddRef();
                        downstreamNode = candidateDownstream;
                        sourceOutputIndex = outputIndex;
                        downstreamInputIndex = candidateInputIndex;
                        break;
                    }
                    SafeRelease(&candidateDownstream);
                }
            }
        }
        SafeRelease(&node);
    }

    if (SUCCEEDED(hr) && (!videoSourceNode || !downstreamNode))
        hr = MF_E_NOT_FOUND;

    IMFMediaType *decoderInputType = sourceVideoType;
    if (decoderInputType) decoderInputType->AddRef();

    if (SUCCEEDED(hr))
        hr = CreateVideoTypeFromSource(sourceVideoType, MFVideoFormat_NV12, &decoderOutputType);
    if (SUCCEEDED(hr))
        hr = CreateHevcEncoderPreferredTypes(sourceVideoType, &encoderInputType, &encoderOutputType);

    if (SUCCEEDED(hr) && sourceCompressed)
        hr = MFCreateTopologyNode(MF_TOPOLOGY_TRANSFORM_NODE, &decoderNode);
    if (SUCCEEDED(hr) && sourceCompressed)
        hr = decoderNode->SetObject(decoderActivations[0]);
    if (SUCCEEDED(hr) && sourceCompressed)
        hr = decoderNode->SetInputPrefType(0, decoderInputType);
    if (SUCCEEDED(hr) && sourceCompressed)
        hr = decoderNode->SetOutputPrefType(0, decoderOutputType);

    if (SUCCEEDED(hr))
        hr = MFCreateTopologyNode(MF_TOPOLOGY_TRANSFORM_NODE, &encoderNode);
    if (SUCCEEDED(hr))
        hr = encoderNode->SetObject(activations[0]);
    // Advertise the encoded output and uncompressed NV12 input before negotiation.
    if (SUCCEEDED(hr))
        hr = encoderNode->SetOutputPrefType(0, encoderOutputType);
    if (SUCCEEDED(hr))
        hr = encoderNode->SetInputPrefType(0, encoderInputType);

    if (SUCCEEDED(hr) && decoderNode) hr = topology->AddNode(decoderNode);
    if (SUCCEEDED(hr)) hr = topology->AddNode(encoderNode);

    bool disconnected = false;
    bool sourceToDecoderConnected = false;
    bool decoderToEncoderConnected = false;
    bool encoderToSinkConnected = false;
    if (SUCCEEDED(hr)) {
        hr = videoSourceNode->DisconnectOutput(sourceOutputIndex);
        disconnected = SUCCEEDED(hr);
    }
    if (SUCCEEDED(hr)) {
        hr = videoSourceNode->ConnectOutput(
            sourceOutputIndex, decoderNode ? decoderNode : encoderNode, 0);
        sourceToDecoderConnected = SUCCEEDED(hr);
    }
    if (SUCCEEDED(hr) && decoderNode) {
        hr = decoderNode->ConnectOutput(0, encoderNode, 0);
        decoderToEncoderConnected = SUCCEEDED(hr);
    }
    if (SUCCEEDED(hr)) {
        hr = encoderNode->ConnectOutput(0, downstreamNode, downstreamInputIndex);
        encoderToSinkConnected = SUCCEEDED(hr);
    }

    // Roll back partial wiring if any connection step fails.
    if (FAILED(hr)) {
        if (encoderToSinkConnected) encoderNode->DisconnectOutput(0);
        if (decoderToEncoderConnected) decoderNode->DisconnectOutput(0);
        if (sourceToDecoderConnected)
            videoSourceNode->DisconnectOutput(sourceOutputIndex);
        if (disconnected)
            videoSourceNode->ConnectOutput(
                sourceOutputIndex, downstreamNode, downstreamInputIndex);
    }

    if (decoderInputType) decoderInputType->Release();
    SafeRelease(&encoderNode);
    SafeRelease(&decoderNode);
    SafeRelease(&encoderOutputType);
    SafeRelease(&encoderInputType);
    SafeRelease(&decoderOutputType);
    SafeRelease(&downstreamNode);
    SafeRelease(&videoSourceNode);

    if (decoderActivations) {
        for (UINT32 i = 0; i < decoderCount; ++i) SafeRelease(&decoderActivations[i]);
        CoTaskMemFree(decoderActivations);
    }
    for (UINT32 i = 0; i < activationCount; ++i) SafeRelease(&activations[i]);
    CoTaskMemFree(activations);

    return hr;
}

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

static HRESULT EncodeFile(PCWSTR input, PCWSTR output,
                          unsigned audioIndex, unsigned videoIndex,
                          bool hardwareHevc) {
    IMFMediaSource *source = nullptr;
    IMFMediaType *sourceVideoType = nullptr;
    IMFTranscodeProfile *profile = nullptr;
    IMFTopology *topology = nullptr;
    Session *session = nullptr;
    MFTIME duration = 0;
    HRESULT hr = CreateMediaSource(input, &source);
    if (SUCCEEDED(hr)) hr = GetSourceDuration(source, &duration);
    if (SUCCEEDED(hr) && hardwareHevc)
        hr = GetSourceVideoMediaType(source, &sourceVideoType);
    if (SUCCEEDED(hr)) hr = CreateTranscodeProfile(
        audioIndex, videoIndex, hardwareHevc, sourceVideoType, &profile);
    if (SUCCEEDED(hr)) hr = MFCreateTranscodeTopology(source, output, profile, &topology);
    if (SUCCEEDED(hr) && hardwareHevc)
        hr = InsertHardwareHevcEncoder(topology, sourceVideoType);
    // Explicitly enable hardware MFTs on the topology before passing it to the Media Session.
    if (SUCCEEDED(hr)) hr = topology->SetUINT32(
        kMFTopologyHardwareModeAttribute,
        MFTOPOLOGY_HWMODE_USE_HARDWARE);
    if (SUCCEEDED(hr)) hr = Session::Create(&session);
    if (SUCCEEDED(hr)) hr = session->Start(topology);
    if (SUCCEEDED(hr)) hr = RunSession(session, duration);
    if (source) source->Shutdown();
    if (session) session->Release();
    SafeRelease(&topology);
    SafeRelease(&profile);
    SafeRelease(&sourceVideoType);
    SafeRelease(&source);
    return hr;
}

static void Usage() {
    std::fwprintf(stderr,
        L"MF MP4 Encoder (Media Foundation)\n\n"
        L"Usage: mfmp4.exe input-file output.mp4 [options]\n\n"
        L"Codec options (currently supported):\n"
        L"  -c:v h264       H.264 video (default, automatic encoder)\n"
        L"  -c:v hevc_hw    HEVC video using Intel hardware encoder\n"
        L"  -c:a aac        AAC audio (default)\n"
        L"  -h, --help      Show this help\n");
}

int wmain(int argc, wchar_t **argv) {
    if (argc == 2 && (_wcsicmp(argv[1], L"-h") == 0 ||
                      _wcsicmp(argv[1], L"--help") == 0)) {
        Usage();
        return 0;
    }
    if (argc < 3) { Usage(); return 2; }

    bool hardwareHevc = false;
    for (int i = 3; i < argc; ++i) {
        if (i + 1 >= argc) {
            std::fwprintf(stderr, L"Missing value for option: %ls\n", argv[i]);
            Usage();
            return 2;
        }
        PCWSTR option = argv[i++];
        PCWSTR value = argv[i];

        if (_wcsicmp(option, L"-c:v") == 0) {
            if (_wcsicmp(value, L"h264") == 0) {
                hardwareHevc = false;
            } else if (_wcsicmp(value, L"hevc_hw") == 0) {
                hardwareHevc = true;
            } else {
                std::fwprintf(stderr,
                    L"Unsupported video codec: %ls (currently supported: h264, hevc_hw)\n", value);
                return 2;
            }
        } else if (_wcsicmp(option, L"-c:a") == 0) {
            if (_wcsicmp(value, L"aac") != 0) {
                std::fwprintf(stderr,
                    L"Unsupported audio codec: %ls (currently supported: aac)\n", value);
                return 2;
            }
        } else {
            std::fwprintf(stderr, L"Unknown option: %ls\n", option);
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
        ReportHardwareVideoEncoders(MFVideoFormat_HEVC, L"HEVC");
        ReportHardwareVideoEncoders(MFVideoFormat_H264, L"H.264");
        hr = EncodeFile(argv[1], argv[2], 1, 5, hardwareHevc);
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
