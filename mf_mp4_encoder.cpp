#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <propvarutil.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mftransform.h>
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

static HRESULT GetSourceVideoFormat(IMFMediaSource *source,
                                      UINT32 *width, UINT32 *height,
                                      UINT32 *fpsNum, UINT32 *fpsDen,
                                      UINT32 *parNum, UINT32 *parDen,
                                      UINT32 *interlaceMode) {
    if (!source || !width || !height || !fpsNum || !fpsDen ||
        !parNum || !parDen || !interlaceMode) return E_POINTER;

    *width = *height = *fpsNum = 0;
    *fpsDen = *parNum = *parDen = 1;
    *interlaceMode = MFVideoInterlace_Progressive;

    IMFPresentationDescriptor *pd = nullptr;
    HRESULT hr = source->CreatePresentationDescriptor(&pd);
    DWORD streamCount = 0;
    if (SUCCEEDED(hr)) hr = pd->GetStreamDescriptorCount(&streamCount);

    HRESULT result = FAILED(hr) ? hr : MF_E_INVALIDMEDIATYPE;
    for (DWORD i = 0; SUCCEEDED(hr) && i < streamCount; ++i) {
        BOOL selected = FALSE;
        IMFStreamDescriptor *sd = nullptr;
        IMFMediaTypeHandler *handler = nullptr;
        IMFMediaType *type = nullptr;
        GUID major = GUID_NULL;

        HRESULT streamHr = pd->GetStreamDescriptorByIndex(i, &selected, &sd);
        if (SUCCEEDED(streamHr) && selected)
            streamHr = sd->GetMediaTypeHandler(&handler);
        if (SUCCEEDED(streamHr) && selected)
            streamHr = handler->GetMajorType(&major);

        if (SUCCEEDED(streamHr) && selected && major == MFMediaType_Video) {
            streamHr = handler->GetCurrentMediaType(&type);
            if (SUCCEEDED(streamHr))
                streamHr = MFGetAttributeSize(type, MF_MT_FRAME_SIZE, width, height);
            if (SUCCEEDED(streamHr))
                streamHr = MFGetAttributeRatio(type, MF_MT_FRAME_RATE, fpsNum, fpsDen);

            if (SUCCEEDED(streamHr)) {
                // Pixel aspect ratio is optional; use square pixels when absent.
                if (FAILED(MFGetAttributeRatio(type, MF_MT_PIXEL_ASPECT_RATIO,
                                               parNum, parDen))) {
                    *parNum = 1;
                    *parDen = 1;
                }
                // Interlace mode is optional for some sources.
                if (FAILED(type->GetUINT32(MF_MT_INTERLACE_MODE, interlaceMode)))
                    *interlaceMode = MFVideoInterlace_Progressive;
                result = S_OK;
            } else {
                result = streamHr;
            }
        }

        SafeRelease(&type);
        SafeRelease(&handler);
        SafeRelease(&sd);
        if (SUCCEEDED(result)) break;
    }

    SafeRelease(&pd);
    return result;
}

static HRESULT CreateVideoAttributes(const EncodeOptions &options,
                                     IMFMediaSource *source,
                                     IMFAttributes **out) {
    if (!out) return E_POINTER;
    *out = nullptr;

    UINT32 sourceWidth = 0, sourceHeight = 0;
    UINT32 sourceFpsNum = 0, sourceFpsDen = 1;
    UINT32 parNum = 1, parDen = 1;
    UINT32 interlaceMode = MFVideoInterlace_Progressive;
    HRESULT hr = GetSourceVideoFormat(
        source, &sourceWidth, &sourceHeight,
        &sourceFpsNum, &sourceFpsDen, &parNum, &parDen, &interlaceMode);
    if (FAILED(hr)) return hr;

    const UINT32 outputWidth = options.width ? options.width : sourceWidth;
    const UINT32 outputHeight = options.height ? options.height : sourceHeight;
    const UINT32 outputFpsNum = options.fpsNum ? options.fpsNum : sourceFpsNum;
    const UINT32 outputFpsDen = options.fpsNum ? options.fpsDen : sourceFpsDen;

    const bool hevc = options.videoCodec == L"hevc" || options.videoCodec == L"hevc_hw";
    IMFAttributes *a = nullptr;
    hr = MFCreateAttributes(&a, 10);
    if (SUCCEEDED(hr)) hr = a->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    if (SUCCEEDED(hr)) hr = a->SetGUID(MF_MT_SUBTYPE, hevc ? MFVideoFormat_HEVC : MFVideoFormat_H264);

    const UINT32 profile = hevc
        ? static_cast<UINT32>(eAVEncH265VProfile_Main_420_8)
        : static_cast<UINT32>(eAVEncH264VProfile_Main);
    if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_MT_MPEG2_PROFILE, profile);
    if (SUCCEEDED(hr)) hr = MFSetAttributeSize(a, MF_MT_FRAME_SIZE, outputWidth, outputHeight);
    if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(a, MF_MT_FRAME_RATE, outputFpsNum, outputFpsDen);
    if (SUCCEEDED(hr)) hr = MFSetAttributeRatio(a, MF_MT_PIXEL_ASPECT_RATIO, parNum, parDen);
    if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_MT_INTERLACE_MODE, interlaceMode);
    if (SUCCEEDED(hr)) hr = a->SetUINT32(MF_MT_AVG_BITRATE, options.videoBitrate);

    if (SUCCEEDED(hr)) {
        std::fwprintf(stderr,
            L"Selected video output type: %ux%u, %u/%u fps, PAR %u:%u, interlace mode %u.\n",
            outputWidth, outputHeight, outputFpsNum, outputFpsDen,
            parNum, parDen, interlaceMode);
        *out = a;
        a = nullptr;
    }
    SafeRelease(&a);
    return hr;
}

static HRESULT GetSourceAudioFormat(IMFMediaSource *source,
                                      UINT32 *sampleRate, UINT32 *channels) {
    if (!source || !sampleRate || !channels) return E_POINTER;
    *sampleRate = 0;
    *channels = 0;

    IMFPresentationDescriptor *pd = nullptr;
    HRESULT hr = source->CreatePresentationDescriptor(&pd);
    DWORD streamCount = 0;
    if (SUCCEEDED(hr)) hr = pd->GetStreamDescriptorCount(&streamCount);

    HRESULT lastError = MF_E_INVALIDMEDIATYPE;
    bool foundAudio = false;
    for (DWORD i = 0; SUCCEEDED(hr) && i < streamCount; ++i) {
        BOOL selected = FALSE;
        IMFStreamDescriptor *sd = nullptr;
        IMFMediaTypeHandler *handler = nullptr;
        IMFMediaType *type = nullptr;
        GUID major = GUID_NULL;

        HRESULT streamHr = pd->GetStreamDescriptorByIndex(i, &selected, &sd);
        if (SUCCEEDED(streamHr)) streamHr = sd->GetMediaTypeHandler(&handler);
        if (SUCCEEDED(streamHr)) streamHr = handler->GetMajorType(&major);
        if (SUCCEEDED(streamHr) && major == MFMediaType_Audio && selected) {
            foundAudio = true;
            streamHr = handler->GetCurrentMediaType(&type);
            if (SUCCEEDED(streamHr))
                streamHr = type->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, sampleRate);
            if (SUCCEEDED(streamHr))
                streamHr = type->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, channels);
            if (SUCCEEDED(streamHr) && *sampleRate && *channels) {
                SafeRelease(&type);
                SafeRelease(&handler);
                SafeRelease(&sd);
                break;
            }
            lastError = FAILED(streamHr) ? streamHr : MF_E_INVALIDMEDIATYPE;
        }
        SafeRelease(&type);
        SafeRelease(&handler);
        SafeRelease(&sd);
    }

    SafeRelease(&pd);
    if (FAILED(hr)) return hr;
    if (!foundAudio) return MF_E_INVALIDMEDIATYPE;
    if (!*sampleRate || !*channels) return lastError;
    return S_OK;
}

static HRESULT CreateAudioAttributes(const EncodeOptions &options,
                                     IMFMediaSource *source,
                                     IMFAttributes **out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    if (options.audioCodec != L"aac") return MF_E_TOPO_CODEC_NOT_FOUND;

    UINT32 sourceRate = 0;
    UINT32 sourceChannels = 0;
    HRESULT hr = GetSourceAudioFormat(source, &sourceRate, &sourceChannels);
    if (FAILED(hr)) return hr;

    IMFCollection *availableTypes = nullptr;
    hr = MFTranscodeGetAudioOutputAvailableTypes(
        MFAudioFormat_AAC, MFT_ENUM_FLAG_ALL, nullptr, &availableTypes);

    DWORD count = 0;
    if (SUCCEEDED(hr)) hr = availableTypes->GetElementCount(&count);

    IMFMediaType *bestType = nullptr;
    UINT64 bestDifference = UINT64_MAX;
    const UINT32 targetBytesPerSecond = (options.audioBitrate + 4) / 8;

    for (DWORD i = 0; SUCCEEDED(hr) && i < count; ++i) {
        IUnknown *unknown = nullptr;
        IMFMediaType *candidate = nullptr;
        UINT32 rate = 0, channels = 0, bytesPerSecond = 0;

        HRESULT typeHr = availableTypes->GetElement(i, &unknown);
        if (SUCCEEDED(typeHr)) typeHr = unknown->QueryInterface(IID_PPV_ARGS(&candidate));
        if (SUCCEEDED(typeHr)) typeHr = candidate->GetUINT32(
            MF_MT_AUDIO_SAMPLES_PER_SECOND, &rate);
        if (SUCCEEDED(typeHr)) typeHr = candidate->GetUINT32(
            MF_MT_AUDIO_NUM_CHANNELS, &channels);
        if (SUCCEEDED(typeHr)) typeHr = candidate->GetUINT32(
            MF_MT_AUDIO_AVG_BYTES_PER_SECOND, &bytesPerSecond);

        if (SUCCEEDED(typeHr) && rate == sourceRate && channels == sourceChannels) {
            const UINT64 difference = bytesPerSecond > targetBytesPerSecond
                ? static_cast<UINT64>(bytesPerSecond - targetBytesPerSecond)
                : static_cast<UINT64>(targetBytesPerSecond - bytesPerSecond);
            if (!bestType || difference < bestDifference) {
                SafeRelease(&bestType);
                bestType = candidate;
                candidate = nullptr;
                bestDifference = difference;
            }
        }

        SafeRelease(&candidate);
        SafeRelease(&unknown);
    }

    IMFAttributes *attributes = nullptr;
    if (SUCCEEDED(hr) && !bestType) hr = MF_E_INVALIDMEDIATYPE;
    if (SUCCEEDED(hr)) hr = MFCreateAttributes(&attributes, 12);
    if (SUCCEEDED(hr)) hr = bestType->CopyAllItems(attributes);

    if (SUCCEEDED(hr)) {
        UINT32 selectedRate = 0, selectedChannels = 0, selectedBytesPerSecond = 0;
        bestType->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &selectedRate);
        bestType->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &selectedChannels);
        bestType->GetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, &selectedBytesPerSecond);
        std::fwprintf(stderr,
            L"Selected AAC output type: %u Hz, %u channel(s), %u bit/s.\n",
            selectedRate, selectedChannels, selectedBytesPerSecond * 8);
        *out = attributes;
        attributes = nullptr;
    }

    SafeRelease(&attributes);
    SafeRelease(&bestType);
    SafeRelease(&availableTypes);
    return hr;
}

static HRESULT CreateTranscodeProfile(const EncodeOptions &options, IMFMediaSource *source, IMFTranscodeProfile **out) {
    if (!out) return E_POINTER;
    *out = nullptr;
    IMFTranscodeProfile *profile = nullptr;
    IMFAttributes *audio = nullptr, *video = nullptr, *container = nullptr;
    HRESULT hr = MFCreateTranscodeProfile(&profile);
    if (SUCCEEDED(hr)) hr = CreateAudioAttributes(options, source, &audio);
    if (SUCCEEDED(hr)) hr = profile->SetAudioAttributes(audio);
    if (SUCCEEDED(hr)) hr = CreateVideoAttributes(options, source, &video);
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

static const wchar_t *TopologyNodeTypeName(MF_TOPOLOGY_TYPE type) {
    switch (type) {
    case MF_TOPOLOGY_OUTPUT_NODE: return L"output";
    case MF_TOPOLOGY_SOURCESTREAM_NODE: return L"source-stream";
    case MF_TOPOLOGY_TRANSFORM_NODE: return L"transform";
    default: return L"unknown";
    }
}

static void DumpMediaTypeDetails(const wchar_t *label, IMFMediaType *type) {
    if (!type) return;

    GUID major = GUID_NULL, subtype = GUID_NULL;
    UINT32 width = 0, height = 0, fpsNum = 0, fpsDen = 0;
    UINT32 interlace = 0, bitrate = 0;
    const HRESULT majorHr = type->GetGUID(MF_MT_MAJOR_TYPE, &major);
    const HRESULT subtypeHr = type->GetGUID(MF_MT_SUBTYPE, &subtype);
    WCHAR majorText[40] = L"(missing)", subtypeText[40] = L"(missing)";
    if (SUCCEEDED(majorHr)) StringFromGUID2(major, majorText, ARRAYSIZE(majorText));
    if (SUCCEEDED(subtypeHr)) StringFromGUID2(subtype, subtypeText, ARRAYSIZE(subtypeText));

    std::fwprintf(stderr, L"      %ls: major=%ls subtype=%ls",
                  label, majorText, subtypeText);
    if (SUCCEEDED(MFGetAttributeSize(type, MF_MT_FRAME_SIZE, &width, &height)))
        std::fwprintf(stderr, L", size=%ux%u", width, height);
    if (SUCCEEDED(MFGetAttributeRatio(type, MF_MT_FRAME_RATE, &fpsNum, &fpsDen)))
        std::fwprintf(stderr, L", fps=%u/%u", fpsNum, fpsDen);
    if (SUCCEEDED(type->GetUINT32(MF_MT_INTERLACE_MODE, &interlace)))
        std::fwprintf(stderr, L", interlace=%u", interlace);
    if (SUCCEEDED(type->GetUINT32(MF_MT_AVG_BITRATE, &bitrate)))
        std::fwprintf(stderr, L", bitrate=%u", bitrate);

    if (SUCCEEDED(majorHr) && major == MFMediaType_Video) {
        UINT32 profile = 0, stride = 0, range = 0;
        UINT32 parNum = 0, parDen = 0;
        HRESULT profileHr = type->GetUINT32(MF_MT_MPEG2_PROFILE, &profile);
        HRESULT strideHr = type->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride);
        HRESULT rangeHr = type->GetUINT32(MF_MT_VIDEO_NOMINAL_RANGE, &range);
        HRESULT parHr = MFGetAttributeRatio(type, MF_MT_PIXEL_ASPECT_RATIO,
                                            &parNum, &parDen);
        std::fwprintf(stderr, L", profile=%ls", SUCCEEDED(profileHr) ? L"present" : L"MISSING");
        if (SUCCEEDED(profileHr)) std::fwprintf(stderr, L"(%u)", profile);
        std::fwprintf(stderr, L", PAR=%ls", SUCCEEDED(parHr) ? L"present" : L"MISSING");
        if (SUCCEEDED(parHr)) std::fwprintf(stderr, L"(%u:%u)", parNum, parDen);
        std::fwprintf(stderr, L", default_stride=%ls", SUCCEEDED(strideHr) ? L"present" : L"MISSING");
        if (SUCCEEDED(strideHr)) std::fwprintf(stderr, L"(0x%08X)", stride);
        std::fwprintf(stderr, L", nominal_range=%ls", SUCCEEDED(rangeHr) ? L"present" : L"MISSING");
        if (SUCCEEDED(rangeHr)) std::fwprintf(stderr, L"(%u)", range);
    }
    std::fwprintf(stderr, L"\n");
}

static void DumpTransformObject(IMFTopologyNode *node) {
    if (!node) return;

    GUID nodeClsid = GUID_NULL;
    if (SUCCEEDED(node->GetGUID(MF_TOPONODE_TRANSFORM_OBJECTID, &nodeClsid))) {
        WCHAR text[40] = {};
        StringFromGUID2(nodeClsid, text, ARRAYSIZE(text));
        std::fwprintf(stderr, L"      topology transform CLSID: %ls\n", text);
    }

    IUnknown *object = nullptr;
    HRESULT hr = node->GetObject(&object);
    if (FAILED(hr) || !object) {
        std::fwprintf(stderr, L"      transform object unavailable (HRESULT 0x%08lX)\n",
                      static_cast<unsigned long>(hr));
        return;
    }

    IMFActivate *activation = nullptr;
    if (SUCCEEDED(object->QueryInterface(IID_PPV_ARGS(&activation)))) {
        WCHAR *name = nullptr;
        UINT32 length = 0;
        if (SUCCEEDED(activation->GetAllocatedString(
                MFT_FRIENDLY_NAME_Attribute, &name, &length)) && name) {
            std::fwprintf(stderr, L"      MFT activation: %ls\n", name);
            CoTaskMemFree(name);
        } else {
            std::fwprintf(stderr, L"      MFT activation has no friendly name\n");
        }
        GUID clsid = GUID_NULL;
        if (SUCCEEDED(activation->GetGUID(MFT_TRANSFORM_CLSID_Attribute, &clsid))) {
            WCHAR text[40] = {};
            StringFromGUID2(clsid, text, ARRAYSIZE(text));
            std::fwprintf(stderr, L"      activation CLSID: %ls\n", text);
        }
    }

    IMFTransform *transform = nullptr;
    // Topology transform nodes normally store IMFActivate, not IMFTransform.
    // Activate the registered MFT before querying its stream types.
    if (activation) {
        hr = activation->ActivateObject(IID_PPV_ARGS(&transform));
    } else {
        hr = object->QueryInterface(IID_PPV_ARGS(&transform));
    }
    if (SUCCEEDED(hr) && transform) {
        IMFAttributes *attributes = nullptr;
        if (SUCCEEDED(transform->GetAttributes(&attributes)) && attributes) {
            WCHAR *name = nullptr;
            UINT32 length = 0;
            if (SUCCEEDED(attributes->GetAllocatedString(
                    MFT_FRIENDLY_NAME_Attribute, &name, &length)) && name) {
                std::fwprintf(stderr, L"      MFT instance: %ls\n", name);
                CoTaskMemFree(name);
            }
            GUID clsid = GUID_NULL;
            if (SUCCEEDED(attributes->GetGUID(MFT_TRANSFORM_CLSID_Attribute, &clsid))) {
                WCHAR text[40] = {};
                StringFromGUID2(clsid, text, ARRAYSIZE(text));
                std::fwprintf(stderr, L"      instance CLSID: %ls\n", text);
            }
        }
        SafeRelease(&attributes);

        DWORD inputCount = 0, outputCount = 0;
        hr = transform->GetStreamCount(&inputCount, &outputCount);
        if (SUCCEEDED(hr)) {
            std::fwprintf(stderr, L"      MFT streams: %lu input, %lu output\n",
                          static_cast<unsigned long>(inputCount),
                          static_cast<unsigned long>(outputCount));
            DWORD inputIds[16] = {}, outputIds[16] = {};
            const bool haveIds = inputCount <= ARRAYSIZE(inputIds) &&
                                 outputCount <= ARRAYSIZE(outputIds);
            if (haveIds) {
                HRESULT idsHr = transform->GetStreamIDs(
                    inputCount, inputIds, outputCount, outputIds);
                if (FAILED(idsHr)) {
                    for (DWORD i = 0; i < inputCount; ++i) inputIds[i] = i;
                    for (DWORD i = 0; i < outputCount; ++i) outputIds[i] = i;
                }
            }

            for (DWORD i = 0; haveIds && i < inputCount; ++i) {
                IMFMediaType *type = nullptr;
                HRESULT typeHr = transform->GetInputCurrentType(inputIds[i], &type);
                std::fwprintf(stderr,
                    L"      input stream %lu current type: HRESULT 0x%08lX\n",
                    static_cast<unsigned long>(inputIds[i]),
                    static_cast<unsigned long>(typeHr));
                if (SUCCEEDED(typeHr)) DumpMediaTypeDetails(L"current", type);
                SafeRelease(&type);

                for (DWORD index = 0; index < 4; ++index) {
                    type = nullptr;
                    typeHr = transform->GetInputAvailableType(inputIds[i], index, &type);
                    if (FAILED(typeHr)) break;
                    WCHAR label[40] = {};
                    swprintf(label, ARRAYSIZE(label), L"available input %lu",
                             static_cast<unsigned long>(index));
                    DumpMediaTypeDetails(label, type);
                    SafeRelease(&type);
                }
            }
            for (DWORD i = 0; haveIds && i < outputCount; ++i) {
                IMFMediaType *type = nullptr;
                HRESULT typeHr = transform->GetOutputCurrentType(outputIds[i], &type);
                std::fwprintf(stderr,
                    L"      output stream %lu current type: HRESULT 0x%08lX\n",
                    static_cast<unsigned long>(outputIds[i]),
                    static_cast<unsigned long>(typeHr));
                if (SUCCEEDED(typeHr)) DumpMediaTypeDetails(L"current", type);
                SafeRelease(&type);

                for (DWORD index = 0; index < 4; ++index) {
                    type = nullptr;
                    typeHr = transform->GetOutputAvailableType(outputIds[i], index, &type);
                    if (FAILED(typeHr)) break;
                    WCHAR label[40] = {};
                    swprintf(label, ARRAYSIZE(label), L"available output %lu",
                             static_cast<unsigned long>(index));
                    DumpMediaTypeDetails(label, type);
                    SafeRelease(&type);
                }
            }
        } else {
            std::fwprintf(stderr, L"      GetStreamCount failed (HRESULT 0x%08lX)\n",
                          static_cast<unsigned long>(hr));
        }
    } else {
        std::fwprintf(stderr, L"      node object is not an IMFTransform (QI HRESULT 0x%08lX)\n",
                      static_cast<unsigned long>(hr));
    }

    SafeRelease(&transform);
    if (activation) activation->ShutdownObject();
    SafeRelease(&activation);
    SafeRelease(&object);
}

static void DumpFailedTopology(IMFMediaEvent *event) {
    if (!event) return;

    PROPVARIANT value;
    PropVariantInit(&value);
    HRESULT hr = event->GetValue(&value);
    IMFTopology *topology = nullptr;
    if (SUCCEEDED(hr) && value.vt == VT_UNKNOWN && value.punkVal) {
        hr = value.punkVal->QueryInterface(IID_PPV_ARGS(&topology));
    } else if (SUCCEEDED(hr)) {
        hr = E_UNEXPECTED;
    }
    PropVariantClear(&value);

    if (FAILED(hr) || !topology) {
        std::fwprintf(stderr,
            L"  Failed-topology details unavailable (event value HRESULT 0x%08lX).\n",
            static_cast<unsigned long>(hr));
        SafeRelease(&topology);
        return;
    }

    WORD nodeCount = 0;
    hr = topology->GetNodeCount(&nodeCount);
    if (FAILED(hr)) {
        std::fwprintf(stderr,
            L"  Could not enumerate failed topology nodes (HRESULT 0x%08lX).\n",
            static_cast<unsigned long>(hr));
        SafeRelease(&topology);
        return;
    }

    std::fwprintf(stderr, L"  Failed topology contains %u nodes:\n", nodeCount);
    for (WORD i = 0; i < nodeCount; ++i) {
        IMFTopologyNode *node = nullptr;
        MF_TOPOLOGY_TYPE nodeType = MF_TOPOLOGY_MAX;
        HRESULT nodeHr = topology->GetNode(i, &node);
        if (SUCCEEDED(nodeHr)) nodeHr = node->GetNodeType(&nodeType);
        if (FAILED(nodeHr)) {
            std::fwprintf(stderr,
                L"    Node %u: inspection failed (HRESULT 0x%08lX).\n",
                i, static_cast<unsigned long>(nodeHr));
            if (nodeType == MF_TOPOLOGY_TRANSFORM_NODE) DumpTransformObject(node);
            SafeRelease(&node);
            continue;
        }

        UINT32 errorCode = 0;
        HRESULT errorHr = node->GetUINT32(MF_TOPONODE_ERRORCODE, &errorCode);
        GUID majorType = GUID_NULL;
        GUID subtype = GUID_NULL;
        const HRESULT majorHr = node->GetGUID(MF_TOPONODE_ERROR_MAJORTYPE, &majorType);
        const HRESULT subtypeHr = node->GetGUID(MF_TOPONODE_ERROR_SUBTYPE, &subtype);

        std::fwprintf(stderr, L"    Node %u (%ls)", i, TopologyNodeTypeName(nodeType));
        if (SUCCEEDED(errorHr)) {
            std::fwprintf(stderr, L": error 0x%08lX",
                          static_cast<unsigned long>(errorCode));
        } else {
            std::fwprintf(stderr, L": no MF_TOPONODE_ERRORCODE");
        }

        if (SUCCEEDED(majorHr)) {
            WCHAR guidText[40] = {};
            StringFromGUID2(majorType, guidText, ARRAYSIZE(guidText));
            std::fwprintf(stderr, L", major type %ls", guidText);
        }
        if (SUCCEEDED(subtypeHr)) {
            WCHAR guidText[40] = {};
            StringFromGUID2(subtype, guidText, ARRAYSIZE(guidText));
            std::fwprintf(stderr, L", subtype %ls", guidText);
        }
        std::fwprintf(stderr, L"\n");
        if (nodeType == MF_TOPOLOGY_TRANSFORM_NODE) DumpTransformObject(node);
        SafeRelease(&node);
    }

    SafeRelease(&topology);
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
        if (SUCCEEDED(hr) && FAILED(eventStatus)) {
            const wchar_t *eventName = type == MESessionTopologySet
                ? L"MESessionTopologySet"
                : type == MEError ? L"MEError" : L"unknown";
            std::fwprintf(stderr,
                L"Media Session event %ls (%u) reported failure: HRESULT 0x%08lX\n",
                eventName, static_cast<unsigned>(type), static_cast<unsigned long>(eventStatus));
            if (type == MESessionTopologySet) DumpFailedTopology(ev);
            hr = eventStatus;
        }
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
    if (SUCCEEDED(hr)) {
        stage = L"creating transcode profile";
        hr = CreateTranscodeProfile(options, source, &profile);
    }
    if (SUCCEEDED(hr)) {
        stage = L"building transcode topology";
        hr = MFCreateTranscodeTopology(source, output, profile, &topology);
    }
    if (SUCCEEDED(hr) &&
        (_wcsicmp(options.videoCodec.c_str(), L"h264_hw") == 0 ||
         _wcsicmp(options.videoCodec.c_str(), L"hevc_hw") == 0)) {
        stage = L"selecting hardware video encoder";
        // MFCreateTranscodeTopology has already built and negotiated its own encoder
        // branch. Replacing that transform after topology construction breaks type
        // negotiation (MF_E_NO_MORE_TYPES). Explicit hardware insertion needs a
        // separately constructed topology; do not mutate this resolved branch.
        hr = MF_E_TOPO_CODEC_NOT_FOUND;
        std::fwprintf(stderr,
            L"Explicit hardware encoder selection is not implemented yet; refusing to substitute an encoder silently.\n");
    }
    // For software aliases, let MFCreateTranscodeTopology choose the matching
    // registered encoder from the requested output subtype in the profile.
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
