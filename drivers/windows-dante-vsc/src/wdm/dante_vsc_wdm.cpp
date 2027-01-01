// Dante Virtual Soundcard - clean-room WDM/PortCls WaveRT virtual audio adapter.
//
// Single translation unit. The adapter exposes four subdevices:
//   WaveSpeaker / TopologySpeaker  - render endpoint
//   WaveMic     / TopologyMic      - capture endpoint
// The stream buffer is a WaveRT packet buffer mapped by the audio engine; the
// position clock advances at the stream byte rate and the buffer holds silence.

#pragma warning(disable : 4127)
#pragma warning(disable : 28118)

#define _NEW_DELETE_OPERATORS_
#define PUT_GUIDS_HERE

#include <initguid.h>
#include <portcls.h>
#include <stdunk.h>
#include <ksdebug.h>
#include <ntintsafe.h>
#include <wdf.h>
#include <wdfminiport.h>
#include <Ntstrsafe.h>

#define DANTE_TAG       'CSVD'          // pool tag for all allocations
#define DANTE_MAX_DEVS  4

//----------------------------------------------------------------------------
// Kernel C++ allocation operators (tagged, zeroed non-paged pool).
//----------------------------------------------------------------------------
#pragma code_seg()

PVOID operator new(size_t Size, POOL_FLAGS Flags, ULONG Tag)
{
    return ExAllocatePool2(Flags, Size, Tag);
}

PVOID operator new(size_t Size, POOL_FLAGS Flags)
{
    return ExAllocatePool2(Flags, Size, DANTE_TAG);
}

void __cdecl operator delete(PVOID Memory, ULONG Tag)
{
    if (Memory != NULL)
    {
        ExFreePoolWithTag(Memory, Tag);
    }
}

void __cdecl operator delete(PVOID Memory, size_t Size)
{
    UNREFERENCED_PARAMETER(Size);
    if (Memory != NULL)
    {
        ExFreePoolWithTag(Memory, DANTE_TAG);
    }
}

void __cdecl operator delete[](PVOID Memory)
{
    if (Memory != NULL)
    {
        ExFreePoolWithTag(Memory, DANTE_TAG);
    }
}

void __cdecl operator delete[](PVOID Memory, size_t Size)
{
    UNREFERENCED_PARAMETER(Size);
    if (Memory != NULL)
    {
        ExFreePoolWithTag(Memory, DANTE_TAG);
    }
}

//----------------------------------------------------------------------------
// Static KS descriptors.
//----------------------------------------------------------------------------

// Supported stream formats: 1..2 channels, 44.1 / 48 / 88.2 / 96 / 176.4 / 192 kHz,
// 16/24/32-bit integer PCM and 32-bit IEEE float.
static KSDATARANGE_AUDIO g_PcmDataRange =
{
    {
        sizeof(KSDATARANGE_AUDIO),
        0, 0, 0,
        STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
        STATICGUIDOF(KSDATAFORMAT_SUBTYPE_PCM),
        STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)
    },
    2,          // MaximumChannels
    16,         // MinimumBitsPerSample
    32,         // MaximumBitsPerSample
    44100,      // MinimumSampleFrequency
    192000      // MaximumSampleFrequency
};

static KSDATARANGE_AUDIO g_FloatDataRange =
{
    {
        sizeof(KSDATARANGE_AUDIO),
        0, 0, 0,
        STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
        STATICGUIDOF(KSDATAFORMAT_SUBTYPE_IEEE_FLOAT),
        STATICGUIDOF(KSDATAFORMAT_SPECIFIER_WAVEFORMATEX)
    },
    2,
    32,
    32,
    44100,
    192000
};

static PKSDATARANGE g_StreamDataRanges[] =
{
    PKSDATARANGE(&g_PcmDataRange),
    PKSDATARANGE(&g_FloatDataRange)
};

static KSDATARANGE g_AnalogBridgeRange =
{
    sizeof(KSDATARANGE),
    0, 0, 0,
    STATICGUIDOF(KSDATAFORMAT_TYPE_AUDIO),
    STATICGUIDOF(KSDATAFORMAT_SUBTYPE_ANALOG),
    STATICGUIDOF(KSDATAFORMAT_SPECIFIER_NONE)
};

static PKSDATARANGE g_BridgeDataRanges[] =
{
    PKSDATARANGE(&g_AnalogBridgeRange)
};

#define DANTE_STREAM_RANGE_COUNT  SIZEOF_ARRAY(g_StreamDataRanges)
#define DANTE_BRIDGE_RANGE_COUNT  SIZEOF_ARRAY(g_BridgeDataRanges)

// Wave filter pins: render - pin 0 host stream, pin 1 bridge (to topology).
static PCPIN_DESCRIPTOR g_WaveRenderPins[] =
{
    {
        1, 1, 0, NULL,
        {
            0, NULL, 0, NULL,
            DANTE_STREAM_RANGE_COUNT, g_StreamDataRanges,
            KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_SINK,
            &KSCATEGORY_AUDIO, NULL, 0
        }
    },
    {
        0, 0, 0, NULL,
        {
            0, NULL, 0, NULL,
            DANTE_BRIDGE_RANGE_COUNT, g_BridgeDataRanges,
            KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO, NULL, 0
        }
    }
};

// Capture wave filter: pin 0 bridge (from topology), pin 1 host stream.
static PCPIN_DESCRIPTOR g_WaveCapturePins[] =
{
    {
        0, 0, 0, NULL,
        {
            0, NULL, 0, NULL,
            DANTE_BRIDGE_RANGE_COUNT, g_BridgeDataRanges,
            KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO, NULL, 0
        }
    },
    {
        1, 1, 0, NULL,
        {
            0, NULL, 0, NULL,
            DANTE_STREAM_RANGE_COUNT, g_StreamDataRanges,
            KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_SINK,
            &KSCATEGORY_AUDIO, NULL, 0
        }
    }
};

static PCCONNECTION_DESCRIPTOR g_WaveConnections[] =
{
    { PCFILTER_NODE, 0, PCFILTER_NODE, 1 }
};

// Topology filter pins: pin 0 faces the wave filter, pin 1 faces the endpoint.
static PCPIN_DESCRIPTOR g_TopologySpeakerPins[] =
{
    {
        0, 0, 0, NULL,
        {
            0, NULL, 0, NULL,
            DANTE_BRIDGE_RANGE_COUNT, g_BridgeDataRanges,
            KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO, NULL, 0
        }
    },
    {
        0, 0, 0, NULL,
        {
            0, NULL, 0, NULL,
            DANTE_BRIDGE_RANGE_COUNT, g_BridgeDataRanges,
            KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE,
            &KSNODETYPE_SPEAKER, NULL, 0
        }
    }
};

static PCPIN_DESCRIPTOR g_TopologyMicPins[] =
{
    {
        0, 0, 0, NULL,
        {
            0, NULL, 0, NULL,
            DANTE_BRIDGE_RANGE_COUNT, g_BridgeDataRanges,
            KSPIN_DATAFLOW_IN, KSPIN_COMMUNICATION_NONE,
            &KSNODETYPE_MICROPHONE_ARRAY, NULL, 0
        }
    },
    {
        0, 0, 0, NULL,
        {
            0, NULL, 0, NULL,
            DANTE_BRIDGE_RANGE_COUNT, g_BridgeDataRanges,
            KSPIN_DATAFLOW_OUT, KSPIN_COMMUNICATION_NONE,
            &KSCATEGORY_AUDIO, NULL, 0
        }
    }
};
// Capture topology: pin 0 (mic array, data in) faces the endpoint; pin 1
// (audio, data out) bridges to the wave filter capture pin 0.

static PCFILTER_DESCRIPTOR g_WaveRenderDescriptor =
{
    0, NULL,
    sizeof(PCPIN_DESCRIPTOR), SIZEOF_ARRAY(g_WaveRenderPins), g_WaveRenderPins,
    sizeof(PCNODE_DESCRIPTOR), 0, NULL,
    SIZEOF_ARRAY(g_WaveConnections), g_WaveConnections,
    0, NULL
};

static PCFILTER_DESCRIPTOR g_WaveCaptureDescriptor =
{
    0, NULL,
    sizeof(PCPIN_DESCRIPTOR), SIZEOF_ARRAY(g_WaveCapturePins), g_WaveCapturePins,
    sizeof(PCNODE_DESCRIPTOR), 0, NULL,
    SIZEOF_ARRAY(g_WaveConnections), g_WaveConnections,
    0, NULL
};

static PCFILTER_DESCRIPTOR g_TopologySpeakerDescriptor =
{
    0, NULL,
    sizeof(PCPIN_DESCRIPTOR), SIZEOF_ARRAY(g_TopologySpeakerPins), g_TopologySpeakerPins,
    sizeof(PCNODE_DESCRIPTOR), 0, NULL,
    0, NULL,
    0, NULL
};

static PCFILTER_DESCRIPTOR g_TopologyMicDescriptor =
{
    0, NULL,
    sizeof(PCPIN_DESCRIPTOR), SIZEOF_ARRAY(g_TopologyMicPins), g_TopologyMicPins,
    sizeof(PCNODE_DESCRIPTOR), 0, NULL,
    0, NULL,
    0, NULL
};

// Physical bridge connections between wave and topology subdevices.
enum DANTE_CONNECTION_KIND
{
    DANTE_CONN_TOPOLOGY_TO_WAVE = 0,
    DANTE_CONN_WAVE_TO_TOPOLOGY = 1
};

struct DANTE_CONNECTION
{
    ULONG TopologyPin;
    ULONG WavePin;
    DANTE_CONNECTION_KIND Kind;
};

// Render: wave pin 1 (bridge) -> topology pin 0 (wave out source).
static const DANTE_CONNECTION g_RenderConnections[] =
{
    { 0, 1, DANTE_CONN_WAVE_TO_TOPOLOGY }
};

// Capture: topology pin 1 (bridge out) -> wave pin 0 (bridge in).
static const DANTE_CONNECTION g_CaptureConnections[] =
{
    { 1, 0, DANTE_CONN_TOPOLOGY_TO_WAVE }
};

// Render topology: pin 0 (audio, data out) bridges from the wave filter render
// pin 1; pin 1 (speaker, data in) faces the endpoint.

//----------------------------------------------------------------------------
// Shared helpers.
//----------------------------------------------------------------------------

static const ULONG g_SupportedRates[] = { 44100, 48000, 88200, 96000, 176400, 192000 };

static BOOLEAN DanteIsSupportedRate(ULONG Rate)
{
    for (ULONG i = 0; i < SIZEOF_ARRAY(g_SupportedRates); i++)
    {
        if (g_SupportedRates[i] == Rate)
        {
            return TRUE;
        }
    }
    return FALSE;
}

static NTSTATUS DanteValidateFormat(_In_ const KSDATAFORMAT *DataFormat)
{
    if (DataFormat == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (DataFormat->FormatSize < sizeof(KSDATAFORMAT_WAVEFORMATEXTENSIBLE) ||
        !IsEqualGUIDAligned(DataFormat->MajorFormat, KSDATAFORMAT_TYPE_AUDIO) ||
        !IsEqualGUIDAligned(DataFormat->Specifier, KSDATAFORMAT_SPECIFIER_WAVEFORMATEX))
    {
        return STATUS_INVALID_PARAMETER;
    }

    const WAVEFORMATEXTENSIBLE *wf = (const WAVEFORMATEXTENSIBLE *)(DataFormat + 1);
    BOOLEAN isFloat = FALSE;
    BOOLEAN isPcm = FALSE;

    if (wf->Format.wFormatTag != WAVE_FORMAT_EXTENSIBLE)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (wf->Format.cbSize < sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (IsEqualGUIDAligned(wf->SubFormat, KSDATAFORMAT_SUBTYPE_PCM))
    {
        isPcm = TRUE;
    }
    else if (IsEqualGUIDAligned(wf->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT))
    {
        isFloat = TRUE;
    }
    else
    {
        return STATUS_INVALID_PARAMETER;
    }

    if (wf->Format.nChannels < 1 || wf->Format.nChannels > 2)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (!DanteIsSupportedRate(wf->Format.nSamplesPerSec))
    {
        return STATUS_INVALID_PARAMETER;
    }

    WORD bits = wf->Format.wBitsPerSample;
    WORD validBits = wf->Samples.wValidBitsPerSample;

    if (isFloat)
    {
        if (bits != 32 || (validBits != 0 && validBits != 32))
        {
            return STATUS_INVALID_PARAMETER;
        }
    }
    else
    {
        if (bits != 16 && bits != 24 && bits != 32)
        {
            return STATUS_INVALID_PARAMETER;
        }
        if (validBits > bits)
        {
            return STATUS_INVALID_PARAMETER;
        }
    }

    WORD blockAlign = (WORD)(wf->Format.nChannels * (bits / 8));
    if (wf->Format.nBlockAlign != blockAlign ||
        wf->Format.nAvgBytesPerSec != wf->Format.nSamplesPerSec * blockAlign)
    {
        return STATUS_INVALID_PARAMETER;
    }

    return STATUS_SUCCESS;
}

//----------------------------------------------------------------------------
// Forward declarations of the miniports.
//----------------------------------------------------------------------------

class CMiniportWaveRT;

//----------------------------------------------------------------------------
// CStream - IMiniportWaveRTStream.
//----------------------------------------------------------------------------

class CStream : public CUnknown, public IMiniportWaveRTStream
{
public:
    DECLARE_STD_UNKNOWN();
    IMP_IMiniportWaveRTStream;

    CStream(PUNKNOWN OuterUnknown);
    ~CStream();

    NTSTATUS Init(CMiniportWaveRT *Miniport, PPORTWAVERTSTREAM PortStream,
                  ULONG Pin, BOOLEAN Capture, const KSDATAFORMAT *DataFormat);

private:
    VOID UpdatePosition(LARGE_INTEGER Qpc);
    VOID ResetPosition(VOID);

    PPORTWAVERTSTREAM           m_PortStream;
    CMiniportWaveRT            *m_Miniport;
    ULONG                       m_Pin;
    BOOLEAN                     m_Capture;
    KSSTATE                     m_State;
    PMDL                        m_BufferMdl;
    BYTE                       *m_Buffer;
    ULONG                       m_BufferSize;
    ULONG                       m_BytesPerSecond;
    LARGE_INTEGER               m_PerfFrequency;
    ULONGLONG                   m_TimeStamp;
    LONGLONG                    m_TimeCarry;
    ULONG                       m_ByteCarry;
    ULONGLONG                   m_PlayOffset;
    ULONGLONG                   m_WriteOffset;
    KSPIN_LOCK                  m_PositionLock;
};

//----------------------------------------------------------------------------
// CMiniportWaveRT - IMiniportWaveRT.
//----------------------------------------------------------------------------

class CMiniportWaveRT : public CUnknown, public IMiniportWaveRT
{
public:
    DECLARE_STD_UNKNOWN();
    IMP_IMiniportWaveRT;

    CMiniportWaveRT(PUNKNOWN OuterUnknown, BOOLEAN Capture);
    ~CMiniportWaveRT();

private:
    BOOLEAN                 m_Capture;
    PCFILTER_DESCRIPTOR     m_FilterDescriptor;
};

//----------------------------------------------------------------------------
// CMiniportTopology - IMiniportTopology.
//----------------------------------------------------------------------------

class CMiniportTopology : public CUnknown, public IMiniportTopology
{
public:
    DECLARE_STD_UNKNOWN();
    IMP_IMiniportTopology;

    CMiniportTopology(PUNKNOWN OuterUnknown, BOOLEAN Capture);
    ~CMiniportTopology();

private:
    const PCFILTER_DESCRIPTOR  *m_Descriptor;
};

//----------------------------------------------------------------------------
// CAdapter - IAdapterPowerManagement + subdevice factory.
//----------------------------------------------------------------------------

typedef NTSTATUS (*DANTE_CREATE_MINIPORT)(PUNKNOWN *Unknown, REFCLSID ClassId, PUNKNOWN OuterUnknown,
                                          POOL_FLAGS PoolFlags, PUNKNOWN UnknownAdapter,
                                          PVOID DeviceContext, BOOLEAN Capture);

class CAdapter : public IAdapterPowerManagement, public CUnknown
{
public:
    DECLARE_STD_UNKNOWN();
    DEFINE_STD_CONSTRUCTOR(CAdapter);
    ~CAdapter();

    IMP_IAdapterPowerManagement;

    NTSTATUS Init(PDEVICE_OBJECT DeviceObject);
    VOID Cleanup(VOID);
    NTSTATUS InstallAllEndpoints(IN PIRP Irp);

private:
    NTSTATUS InstallSubdevice(IN PIRP Irp, IN PWSTR Name, IN REFCLSID PortClassId,
                              IN DANTE_CREATE_MINIPORT CreateMiniport, IN PVOID DeviceContext,
                              IN BOOLEAN Capture, OUT PUNKNOWN *OutPortUnknown);
    NTSTATUS ConnectTopologies(IN PUNKNOWN UnknownTopology, IN PUNKNOWN UnknownWave,
                               IN const DANTE_CONNECTION *Connections, IN ULONG Count);
    VOID DisconnectTopologies(IN PUNKNOWN UnknownTopology, IN PUNKNOWN UnknownWave,
                              IN const DANTE_CONNECTION *Connections, IN ULONG Count);
    NTSTATUS UnregisterSubdevice(IN PUNKNOWN Unknown);
    NTSTATUS InstallEndpoint(IN PIRP Irp, IN PWSTR TopologyName, IN PWSTR WaveName,
                             IN BOOLEAN Capture);

    PDEVICE_OBJECT      m_DeviceObject;
    DEVICE_POWER_STATE  m_PowerState;
};

//----------------------------------------------------------------------------
// CStream implementation.
//----------------------------------------------------------------------------

#pragma code_seg("PAGE")

CStream::CStream(PUNKNOWN OuterUnknown)
    : CUnknown(OuterUnknown)
{
    PAGED_CODE();
    m_PortStream = NULL;
    m_Miniport = NULL;
    m_Pin = 0;
    m_Capture = FALSE;
    m_State = KSSTATE_STOP;
    m_BufferMdl = NULL;
    m_Buffer = NULL;
    m_BufferSize = 0;
    m_BytesPerSecond = 0;
    m_PerfFrequency.QuadPart = 0;
    m_TimeStamp = 0;
    m_TimeCarry = 0;
    m_ByteCarry = 0;
    m_PlayOffset = 0;
    m_WriteOffset = 0;
    KeInitializeSpinLock(&m_PositionLock);
}

CStream::~CStream()
{
    PAGED_CODE();
    if (m_Miniport != NULL)
    {
        m_Miniport->Release();
        m_Miniport = NULL;
    }
}

NTSTATUS CStream::Init(CMiniportWaveRT *Miniport, PPORTWAVERTSTREAM PortStream,
                       ULONG Pin, BOOLEAN Capture, const KSDATAFORMAT *DataFormat)
{
    PAGED_CODE();
    ASSERT(Miniport != NULL);
    ASSERT(PortStream != NULL);
    ASSERT(DataFormat != NULL);

    const WAVEFORMATEXTENSIBLE *wf = (const WAVEFORMATEXTENSIBLE *)(DataFormat + 1);

    m_PortStream = PortStream;
    m_Miniport = Miniport;
    m_Miniport->AddRef();
    m_Pin = Pin;
    m_Capture = Capture;
    m_BytesPerSecond = wf->Format.nAvgBytesPerSec;

    return STATUS_SUCCESS;
}

NTSTATUS CStream::SetFormat(PKSDATAFORMAT DataFormat)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(DataFormat);
    return STATUS_NOT_SUPPORTED;
}

VOID CStream::GetHWLatency(KSRTAUDIO_HWLATENCY *hwLatency)
{
    PAGED_CODE();
    ASSERT(hwLatency != NULL);
    hwLatency->ChipsetDelay = 0;
    hwLatency->CodecDelay = 0;
    hwLatency->FifoSize = 0;
}

NTSTATUS CStream::GetPositionRegister(KSRTAUDIO_HWREGISTER *Register)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(Register);
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS CStream::GetClockRegister(KSRTAUDIO_HWREGISTER *Register)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(Register);
    return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS CStream::AllocateAudioBuffer(ULONG RequestedSize, PMDL *AudioBufferMdl,
                                      ULONG *ActualSize, ULONG *OffsetFromFirstPage,
                                      MEMORY_CACHING_TYPE *CacheType)
{
    PAGED_CODE();
    ASSERT(AudioBufferMdl != NULL);
    ASSERT(ActualSize != NULL);
    ASSERT(OffsetFromFirstPage != NULL);
    ASSERT(CacheType != NULL);

    if (RequestedSize == 0 || (RequestedSize % sizeof(LARGE_INTEGER)) != 0 || m_BufferMdl != NULL)
    {
        return STATUS_UNSUCCESSFUL;
    }

    PHYSICAL_ADDRESS highAddress;
    highAddress.QuadPart = MAXLONGLONG;

    PMDL mdl = m_PortStream->AllocatePagesForMdl(highAddress, RequestedSize);
    if (mdl == NULL)
    {
        return STATUS_UNSUCCESSFUL;
    }

    BYTE *buffer = (BYTE *)m_PortStream->MapAllocatedPages(mdl, MmCached);
    if (buffer == NULL)
    {
        m_PortStream->FreePagesFromMdl(mdl);
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(buffer, RequestedSize);

    KIRQL oldIrql;
    KeAcquireSpinLock(&m_PositionLock, &oldIrql);
    m_BufferMdl = mdl;
    m_Buffer = buffer;
    m_BufferSize = RequestedSize;
    m_TimeStamp = 0;
    m_TimeCarry = 0;
    m_ByteCarry = 0;
    m_PlayOffset = 0;
    m_WriteOffset = 0;
    KeReleaseSpinLock(&m_PositionLock, oldIrql);

    *AudioBufferMdl = mdl;
    *ActualSize = RequestedSize;
    *OffsetFromFirstPage = 0;
    *CacheType = MmCached;
    return STATUS_SUCCESS;
}

VOID CStream::FreeAudioBuffer(PMDL AudioBufferMdl, ULONG BufferSize)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(BufferSize);

    if (AudioBufferMdl != NULL)
    {
        if (m_Buffer != NULL)
        {
            m_PortStream->UnmapAllocatedPages(m_Buffer, AudioBufferMdl);
        }
        m_PortStream->FreePagesFromMdl(AudioBufferMdl);
    }

    KIRQL oldIrql;
    KeAcquireSpinLock(&m_PositionLock, &oldIrql);
    m_BufferMdl = NULL;
    m_Buffer = NULL;
    m_BufferSize = 0;
    m_TimeStamp = 0;
    m_TimeCarry = 0;
    m_ByteCarry = 0;
    m_PlayOffset = 0;
    m_WriteOffset = 0;
    KeReleaseSpinLock(&m_PositionLock, oldIrql);
}

//----------------------------------------------------------------------------
// Non-paged position clock.
//----------------------------------------------------------------------------

#pragma code_seg()

VOID CStream::ResetPosition(VOID)
{
    m_TimeStamp = 0;
    m_TimeCarry = 0;
    m_ByteCarry = 0;
    m_PlayOffset = 0;
    m_WriteOffset = 0;
}

VOID CStream::UpdatePosition(LARGE_INTEGER Qpc)
{
    LONGLONG now = KSCONVERT_PERFORMANCE_TIME(m_PerfFrequency.QuadPart, Qpc);
    LONGLONG elapsed = (now - (LONGLONG)m_TimeStamp) + m_TimeCarry;
    if (elapsed < 0)
    {
        elapsed = 0;
    }

    ULONG milliseconds = (ULONG)(elapsed / 10000);
    m_TimeCarry = elapsed % 10000;
    m_TimeStamp = (ULONGLONG)now;

    if (m_BufferSize == 0 || m_BytesPerSecond == 0)
    {
        return;
    }

    ULONGLONG scaled = (ULONGLONG)m_BytesPerSecond * milliseconds + m_ByteCarry;
    ULONG advance = (ULONG)(scaled / 1000);
    m_ByteCarry = (ULONG)(scaled % 1000);

    ULONGLONG next = (m_WriteOffset + advance) % m_BufferSize;
    m_WriteOffset = next;
    m_PlayOffset = next;
}

NTSTATUS CStream::GetPosition(KSAUDIO_POSITION *Position)
{
    ASSERT(Position != NULL);

    KIRQL oldIrql;
    KeAcquireSpinLock(&m_PositionLock, &oldIrql);
    if (m_State == KSSTATE_RUN && m_BufferSize != 0)
    {
        LARGE_INTEGER qpc = KeQueryPerformanceCounter(NULL);
        UpdatePosition(qpc);
    }
    Position->PlayOffset = m_PlayOffset;
    Position->WriteOffset = m_WriteOffset;
    KeReleaseSpinLock(&m_PositionLock, oldIrql);
    return STATUS_SUCCESS;
}

NTSTATUS CStream::SetState(KSSTATE State)
{
    KIRQL oldIrql;

    switch (State)
    {
    case KSSTATE_STOP:
        KeAcquireSpinLock(&m_PositionLock, &oldIrql);
        ResetPosition();
        KeReleaseSpinLock(&m_PositionLock, oldIrql);
        break;

    case KSSTATE_ACQUIRE:
        break;

    case KSSTATE_PAUSE:
        if (m_State == KSSTATE_RUN)
        {
            KeAcquireSpinLock(&m_PositionLock, &oldIrql);
            if (m_BufferSize != 0)
            {
                LARGE_INTEGER qpc = KeQueryPerformanceCounter(NULL);
                UpdatePosition(qpc);
            }
            KeReleaseSpinLock(&m_PositionLock, oldIrql);
        }
        break;

    case KSSTATE_RUN:
    {
        LARGE_INTEGER qpc = KeQueryPerformanceCounter(&m_PerfFrequency);
        KeAcquireSpinLock(&m_PositionLock, &oldIrql);
        m_TimeCarry = 0;
        m_ByteCarry = 0;
        m_TimeStamp = (ULONGLONG)KSCONVERT_PERFORMANCE_TIME(m_PerfFrequency.QuadPart, qpc);
        KeReleaseSpinLock(&m_PositionLock, oldIrql);
        break;
    }

    default:
        return STATUS_INVALID_PARAMETER;
    }

    m_State = State;
    return STATUS_SUCCESS;
}

//----------------------------------------------------------------------------
// CStream::NonDelegatingQueryInterface.
//----------------------------------------------------------------------------

#pragma code_seg("PAGE")

STDMETHODIMP_(NTSTATUS) CStream::NonDelegatingQueryInterface(REFIID Interface, PVOID *Object)
{
    PAGED_CODE();
    ASSERT(Object != NULL);

    if (IsEqualGUIDAligned(Interface, IID_IUnknown))
    {
        *Object = PVOID(PUNKNOWN(PMINIPORTWAVERTSTREAM(this)));
    }
    else if (IsEqualGUIDAligned(Interface, IID_IMiniportWaveRTStream))
    {
        *Object = PVOID(PMINIPORTWAVERTSTREAM(this));
    }
    else
    {
        *Object = NULL;
    }

    if (*Object != NULL)
    {
        PUNKNOWN(*Object)->AddRef();
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_PARAMETER;
}

//----------------------------------------------------------------------------
// CMiniportWaveRT implementation.
//----------------------------------------------------------------------------

CMiniportWaveRT::CMiniportWaveRT(PUNKNOWN OuterUnknown, BOOLEAN Capture)
    : CUnknown(OuterUnknown)
{
    PAGED_CODE();
    m_Capture = Capture;
    RtlCopyMemory(&m_FilterDescriptor,
                  Capture ? &g_WaveCaptureDescriptor : &g_WaveRenderDescriptor,
                  sizeof(m_FilterDescriptor));
}

CMiniportWaveRT::~CMiniportWaveRT()
{
    PAGED_CODE();
}

STDMETHODIMP_(NTSTATUS) CMiniportWaveRT::NonDelegatingQueryInterface(REFIID Interface, PVOID *Object)
{
    PAGED_CODE();
    ASSERT(Object != NULL);

    if (IsEqualGUIDAligned(Interface, IID_IUnknown))
    {
        *Object = PVOID(PUNKNOWN(PMINIPORTWAVERT(this)));
    }
    else if (IsEqualGUIDAligned(Interface, IID_IMiniport))
    {
        *Object = PVOID(PMINIPORT(this));
    }
    else if (IsEqualGUIDAligned(Interface, IID_IMiniportWaveRT))
    {
        *Object = PVOID(PMINIPORTWAVERT(this));
    }
    else
    {
        *Object = NULL;
    }

    if (*Object != NULL)
    {
        PUNKNOWN(*Object)->AddRef();
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_PARAMETER;
}

STDMETHODIMP_(NTSTATUS) CMiniportWaveRT::GetDescription(PPCFILTER_DESCRIPTOR *Description)
{
    PAGED_CODE();
    ASSERT(Description != NULL);
    *Description = &m_FilterDescriptor;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) CMiniportWaveRT::Init(PUNKNOWN UnknownAdapter,
                                              PRESOURCELIST ResourceList,
                                              PPORTWAVERT Port)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(UnknownAdapter);
    UNREFERENCED_PARAMETER(ResourceList);
    UNREFERENCED_PARAMETER(Port);
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) CMiniportWaveRT::GetDeviceDescription(PDEVICE_DESCRIPTION DeviceDescription)
{
    PAGED_CODE();
    ASSERT(DeviceDescription != NULL);

    RtlZeroMemory(DeviceDescription, sizeof(DEVICE_DESCRIPTION));
    DeviceDescription->Master = TRUE;
    DeviceDescription->ScatterGather = TRUE;
    DeviceDescription->Dma32BitAddresses = TRUE;
    DeviceDescription->InterfaceType = PCIBus;
    DeviceDescription->MaximumLength = 0xFFFFFFFF;
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) CMiniportWaveRT::NewStream(PMINIPORTWAVERTSTREAM *OutStream,
                                                   PPORTWAVERTSTREAM OuterUnknown,
                                                   ULONG Pin, BOOLEAN Capture,
                                                   PKSDATAFORMAT DataFormat)
{
    PAGED_CODE();
    ASSERT(OutStream != NULL);
    ASSERT(DataFormat != NULL);

    *OutStream = NULL;

    if (Capture != m_Capture)
    {
        return STATUS_INVALID_PARAMETER;
    }

    ULONG hostPin = m_Capture ? 1 : 0;
    if (Pin != hostPin)
    {
        return STATUS_INVALID_PARAMETER;
    }

    NTSTATUS status = DanteValidateFormat(DataFormat);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    CStream *stream = new (POOL_FLAG_NON_PAGED, DANTE_TAG) CStream(OuterUnknown);
    if (stream == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    stream->AddRef();
    status = stream->Init(this, OuterUnknown, Pin, Capture, DataFormat);
    if (NT_SUCCESS(status))
    {
        *OutStream = PMINIPORTWAVERTSTREAM(stream);
        (*OutStream)->AddRef();
    }
    stream->Release();
    return status;
}

STDMETHODIMP_(NTSTATUS) CMiniportWaveRT::DataRangeIntersection(
    ULONG PinId, PKSDATARANGE DataRange, PKSDATARANGE MatchingDataRange,
    ULONG OutputBufferLength, PVOID ResultantFormat, PULONG ResultantFormatLength)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(PinId);
    UNREFERENCED_PARAMETER(MatchingDataRange);

    ASSERT(ResultantFormatLength != NULL);

    PKSDATARANGE client = DataRange;
    if (client == NULL || !IsEqualGUIDAligned(client->Specifier, KSDATAFORMAT_SPECIFIER_WAVEFORMATEX))
    {
        return STATUS_NOT_IMPLEMENTED;
    }

    ULONG requiredSize = sizeof(KSDATAFORMAT_WAVEFORMATEXTENSIBLE);
    if (OutputBufferLength == 0)
    {
        *ResultantFormatLength = requiredSize;
        return STATUS_BUFFER_OVERFLOW;
    }
    if (OutputBufferLength < requiredSize)
    {
        return STATUS_BUFFER_TOO_SMALL;
    }

    ULONG channels = 2;
    ULONG bits = 16;
    ULONG rate = 48000;
    const GUID *subFormat = &KSDATAFORMAT_SUBTYPE_PCM;

    if (client->FormatSize >= sizeof(KSDATARANGE_AUDIO))
    {
        const KSDATARANGE_AUDIO *audio = (const KSDATARANGE_AUDIO *)client;

        if (IsEqualGUIDAligned(client->SubFormat, KSDATAFORMAT_SUBTYPE_PCM))
        {
            subFormat = &KSDATAFORMAT_SUBTYPE_PCM;
            if (audio->MaximumBitsPerSample < 16)
            {
                return STATUS_NO_MATCH;
            }
            if (audio->MinimumBitsPerSample <= 32 && audio->MaximumBitsPerSample >= 32)
            {
                bits = 32;
            }
            else if (audio->MinimumBitsPerSample <= 24 && audio->MaximumBitsPerSample >= 24)
            {
                bits = 24;
            }
            else
            {
                bits = 16;
            }
        }
        else if (IsEqualGUIDAligned(client->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT))
        {
            subFormat = &KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
            if (audio->MinimumBitsPerSample > 32 || audio->MaximumBitsPerSample < 32)
            {
                return STATUS_NO_MATCH;
            }
            bits = 32;
        }
        else
        {
            return STATUS_NO_MATCH;
        }

        if (audio->MaximumChannels == 0)
        {
            return STATUS_NO_MATCH;
        }
        channels = (audio->MaximumChannels >= 2) ? 2 : 1;

        ULONG minRate = audio->MinimumSampleFrequency;
        ULONG maxRate = audio->MaximumSampleFrequency;
        BOOLEAN found = FALSE;
        for (ULONG i = SIZEOF_ARRAY(g_SupportedRates); i-- > 0;)
        {
            ULONG candidate = g_SupportedRates[i];
            if (candidate <= maxRate && candidate >= minRate)
            {
                rate = candidate;
                found = TRUE;
                break;
            }
        }
        if (!found)
        {
            return STATUS_NO_MATCH;
        }
    }
    else
    {
        if (IsEqualGUIDAligned(client->SubFormat, KSDATAFORMAT_SUBTYPE_PCM))
        {
            subFormat = &KSDATAFORMAT_SUBTYPE_PCM;
        }
        else if (IsEqualGUIDAligned(client->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT))
        {
            subFormat = &KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
            bits = 32;
        }
        else
        {
            return STATUS_NO_MATCH;
        }
    }

    KSDATAFORMAT_WAVEFORMATEXTENSIBLE *result = (KSDATAFORMAT_WAVEFORMATEXTENSIBLE *)ResultantFormat;
    RtlZeroMemory(result, requiredSize);

    result->DataFormat.FormatSize = requiredSize;
    result->DataFormat.MajorFormat = KSDATAFORMAT_TYPE_AUDIO;
    result->DataFormat.SubFormat = *subFormat;
    result->DataFormat.Specifier = KSDATAFORMAT_SPECIFIER_WAVEFORMATEX;

    WAVEFORMATEX *wf = &result->WaveFormatExt.Format;
    wf->wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wf->nChannels = (WORD)channels;
    wf->nSamplesPerSec = rate;
    wf->wBitsPerSample = (WORD)bits;
    wf->nBlockAlign = (WORD)(channels * (bits / 8));
    wf->nAvgBytesPerSec = rate * wf->nBlockAlign;
    wf->cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);

    result->WaveFormatExt.Samples.wValidBitsPerSample = (WORD)bits;
    result->WaveFormatExt.dwChannelMask = (channels == 2) ? KSAUDIO_SPEAKER_STEREO : SPEAKER_FRONT_CENTER;
    result->WaveFormatExt.SubFormat = *subFormat;

    *ResultantFormatLength = requiredSize;
    return STATUS_SUCCESS;
}

static NTSTATUS CreateWaveMiniport(PUNKNOWN *Unknown, REFCLSID ClassId, PUNKNOWN OuterUnknown,
                                   POOL_FLAGS PoolFlags, PUNKNOWN UnknownAdapter,
                                   PVOID DeviceContext, BOOLEAN Capture)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(ClassId);
    UNREFERENCED_PARAMETER(UnknownAdapter);
    UNREFERENCED_PARAMETER(DeviceContext);

    CMiniportWaveRT *miniport = new (PoolFlags, DANTE_TAG) CMiniportWaveRT(OuterUnknown, Capture);
    if (miniport == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    miniport->AddRef();
    *Unknown = PUNKNOWN(miniport);
    return STATUS_SUCCESS;
}

//----------------------------------------------------------------------------
// CMiniportTopology implementation.
//----------------------------------------------------------------------------

CMiniportTopology::CMiniportTopology(PUNKNOWN OuterUnknown, BOOLEAN Capture)
    : CUnknown(OuterUnknown)
{
    PAGED_CODE();
    m_Descriptor = Capture ? &g_TopologyMicDescriptor : &g_TopologySpeakerDescriptor;
}

CMiniportTopology::~CMiniportTopology()
{
    PAGED_CODE();
}

STDMETHODIMP_(NTSTATUS) CMiniportTopology::NonDelegatingQueryInterface(REFIID Interface, PVOID *Object)
{
    PAGED_CODE();
    ASSERT(Object != NULL);

    if (IsEqualGUIDAligned(Interface, IID_IUnknown))
    {
        *Object = PVOID(PUNKNOWN(PMINIPORTTOPOLOGY(this)));
    }
    else if (IsEqualGUIDAligned(Interface, IID_IMiniport))
    {
        *Object = PVOID(PMINIPORT(this));
    }
    else if (IsEqualGUIDAligned(Interface, IID_IMiniportTopology))
    {
        *Object = PVOID(PMINIPORTTOPOLOGY(this));
    }
    else
    {
        *Object = NULL;
    }

    if (*Object != NULL)
    {
        PUNKNOWN(*Object)->AddRef();
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_PARAMETER;
}

STDMETHODIMP_(NTSTATUS) CMiniportTopology::GetDescription(PPCFILTER_DESCRIPTOR *Description)
{
    PAGED_CODE();
    ASSERT(Description != NULL);
    *Description = const_cast<PCFILTER_DESCRIPTOR *>(m_Descriptor);
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) CMiniportTopology::Init(PUNKNOWN UnknownAdapter,
                                                PRESOURCELIST ResourceList,
                                                PPORTTOPOLOGY Port)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(UnknownAdapter);
    UNREFERENCED_PARAMETER(ResourceList);
    UNREFERENCED_PARAMETER(Port);
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) CMiniportTopology::DataRangeIntersection(
    ULONG PinId, PKSDATARANGE DataRange, PKSDATARANGE MatchingDataRange,
    ULONG OutputBufferLength, PVOID ResultantFormat, PULONG ResultantFormatLength)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(PinId);
    UNREFERENCED_PARAMETER(DataRange);
    UNREFERENCED_PARAMETER(MatchingDataRange);
    UNREFERENCED_PARAMETER(OutputBufferLength);
    UNREFERENCED_PARAMETER(ResultantFormat);
    UNREFERENCED_PARAMETER(ResultantFormatLength);
    return STATUS_NOT_IMPLEMENTED;
}

static NTSTATUS CreateTopologyMiniport(PUNKNOWN *Unknown, REFCLSID ClassId, PUNKNOWN OuterUnknown,
                                       POOL_FLAGS PoolFlags, PUNKNOWN UnknownAdapter,
                                       PVOID DeviceContext, BOOLEAN Capture)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(ClassId);
    UNREFERENCED_PARAMETER(UnknownAdapter);
    UNREFERENCED_PARAMETER(DeviceContext);

    CMiniportTopology *miniport = new (PoolFlags, DANTE_TAG) CMiniportTopology(OuterUnknown, Capture);
    if (miniport == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    miniport->AddRef();
    *Unknown = PUNKNOWN(miniport);
    return STATUS_SUCCESS;
}

//----------------------------------------------------------------------------
// CAdapter implementation.
//----------------------------------------------------------------------------

static NTSTATUS NewAdapter(PUNKNOWN *OutUnknown, REFCLSID ClassId, PUNKNOWN OuterUnknown,
                           POOL_FLAGS PoolFlags)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(ClassId);

    CAdapter *adapter = new (PoolFlags, DANTE_TAG) CAdapter(OuterUnknown);
    if (adapter == NULL)
    {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    adapter->AddRef();
    *OutUnknown = PUNKNOWN(adapter);
    return STATUS_SUCCESS;
}

CAdapter::~CAdapter()
{
    PAGED_CODE();
}

NTSTATUS CAdapter::Init(PDEVICE_OBJECT DeviceObject)
{
    PAGED_CODE();
    ASSERT(DeviceObject != NULL);

    m_DeviceObject = DeviceObject;
    m_PowerState = PowerDeviceD0;
    return STATUS_SUCCESS;
}

VOID CAdapter::Cleanup(VOID)
{
    PAGED_CODE();
}

STDMETHODIMP_(NTSTATUS) CAdapter::NonDelegatingQueryInterface(REFIID Interface, PVOID *Object)
{
    PAGED_CODE();
    ASSERT(Object != NULL);

    if (IsEqualGUIDAligned(Interface, IID_IUnknown))
    {
        *Object = PVOID(PUNKNOWN(this));
    }
    else if (IsEqualGUIDAligned(Interface, IID_IAdapterPowerManagement))
    {
        *Object = PVOID(PADAPTERPOWERMANAGEMENT(this));
    }
    else
    {
        *Object = NULL;
    }

    if (*Object != NULL)
    {
        PUNKNOWN(*Object)->AddRef();
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_PARAMETER;
}

STDMETHODIMP_(void) CAdapter::PowerChangeState(POWER_STATE NewState)
{
    PAGED_CODE();
    m_PowerState = NewState.DeviceState;
}

STDMETHODIMP_(NTSTATUS) CAdapter::QueryPowerChangeState(POWER_STATE NewStateQuery)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(NewStateQuery);
    return STATUS_SUCCESS;
}

STDMETHODIMP_(NTSTATUS) CAdapter::QueryDeviceCapabilities(PDEVICE_CAPABILITIES PowerDeviceCaps)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(PowerDeviceCaps);
    return STATUS_SUCCESS;
}

NTSTATUS CAdapter::UnregisterSubdevice(IN PUNKNOWN Unknown)
{
    PAGED_CODE();
    if (Unknown == NULL)
    {
        return STATUS_SUCCESS;
    }

    PUNREGISTERSUBDEVICE unregister = NULL;
    NTSTATUS status = Unknown->QueryInterface(IID_IUnregisterSubdevice, (PVOID *)&unregister);
    if (NT_SUCCESS(status))
    {
        status = unregister->UnregisterSubdevice(m_DeviceObject, Unknown);
        unregister->Release();
    }
    return status;
}

NTSTATUS CAdapter::InstallSubdevice(IN PIRP Irp, IN PWSTR Name, IN REFCLSID PortClassId,
                                    IN DANTE_CREATE_MINIPORT CreateMiniport, IN PVOID DeviceContext,
                                    IN BOOLEAN Capture, OUT PUNKNOWN *OutPortUnknown)
{
    PAGED_CODE();
    ASSERT(Name != NULL);
    ASSERT(CreateMiniport != NULL);
    ASSERT(m_DeviceObject != NULL);

    if (OutPortUnknown != NULL)
    {
        *OutPortUnknown = NULL;
    }

    // Publish the subdevice interface so the INF can bind endpoint properties.
    PDEVICE_OBJECT pdo = NULL;
    NTSTATUS status = PcGetPhysicalDeviceObject(m_DeviceObject, &pdo);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    UNICODE_STRING reference;
    RtlInitUnicodeString(&reference, Name);

    UNICODE_STRING symbolicLink;
    RtlZeroMemory(&symbolicLink, sizeof(symbolicLink));
    status = IoRegisterDeviceInterface(pdo, &KSCATEGORY_AUDIO, &reference, &symbolicLink);
    if (!NT_SUCCESS(status))
    {
        return status;
    }
    RtlFreeUnicodeString(&symbolicLink);

    PPORT port = NULL;
    PUNKNOWN miniport = NULL;

    status = PcNewPort(&port, PortClassId);
    if (NT_SUCCESS(status))
    {
        status = CreateMiniport(&miniport, PortClassId, PUNKNOWN(this), POOL_FLAG_NON_PAGED,
                                PUNKNOWN(this), DeviceContext, Capture);
    }
    if (NT_SUCCESS(status))
    {
        status = port->Init(m_DeviceObject, Irp, miniport, PUNKNOWN(this), NULL);
    }
    if (NT_SUCCESS(status))
    {
        status = PcRegisterSubdevice(m_DeviceObject, Name, port);
    }
    if (NT_SUCCESS(status) && OutPortUnknown != NULL)
    {
        status = port->QueryInterface(IID_IUnknown, (PVOID *)OutPortUnknown);
    }

    if (port != NULL)
    {
        port->Release();
    }
    if (miniport != NULL)
    {
        miniport->Release();
    }
    return status;
}

NTSTATUS CAdapter::ConnectTopologies(IN PUNKNOWN UnknownTopology, IN PUNKNOWN UnknownWave,
                                     IN const DANTE_CONNECTION *Connections, IN ULONG Count)
{
    PAGED_CODE();
    NTSTATUS status = STATUS_SUCCESS;

    for (ULONG i = 0; i < Count && NT_SUCCESS(status); i++)
    {
        if (Connections[i].Kind == DANTE_CONN_TOPOLOGY_TO_WAVE)
        {
            status = PcRegisterPhysicalConnection(m_DeviceObject, UnknownTopology,
                                                  Connections[i].TopologyPin, UnknownWave,
                                                  Connections[i].WavePin);
        }
        else
        {
            status = PcRegisterPhysicalConnection(m_DeviceObject, UnknownWave,
                                                  Connections[i].WavePin, UnknownTopology,
                                                  Connections[i].TopologyPin);
        }
    }

    if (!NT_SUCCESS(status))
    {
        DisconnectTopologies(UnknownTopology, UnknownWave, Connections, Count);
    }
    return status;
}

VOID CAdapter::DisconnectTopologies(IN PUNKNOWN UnknownTopology, IN PUNKNOWN UnknownWave,
                                    IN const DANTE_CONNECTION *Connections, IN ULONG Count)
{
    PAGED_CODE();

    PUNREGISTERPHYSICALCONNECTION unregister = NULL;
    NTSTATUS status = UnknownTopology->QueryInterface(IID_IUnregisterPhysicalConnection, (PVOID *)&unregister);
    if (!NT_SUCCESS(status))
    {
        return;
    }

    for (ULONG i = 0; i < Count; i++)
    {
        if (Connections[i].Kind == DANTE_CONN_TOPOLOGY_TO_WAVE)
        {
            unregister->UnregisterPhysicalConnection(m_DeviceObject, UnknownTopology,
                                                     Connections[i].TopologyPin, UnknownWave,
                                                     Connections[i].WavePin);
        }
        else
        {
            unregister->UnregisterPhysicalConnection(m_DeviceObject, UnknownWave,
                                                     Connections[i].WavePin, UnknownTopology,
                                                     Connections[i].TopologyPin);
        }
    }
    unregister->Release();
}

NTSTATUS CAdapter::InstallEndpoint(IN PIRP Irp, IN PWSTR TopologyName, IN PWSTR WaveName,
                                   IN BOOLEAN Capture)
{
    PAGED_CODE();

    PUNKNOWN topology = NULL;
    PUNKNOWN wave = NULL;
    BOOLEAN topologyCreated = FALSE;
    BOOLEAN waveCreated = FALSE;

    NTSTATUS status = InstallSubdevice(Irp, TopologyName, CLSID_PortTopology, CreateTopologyMiniport,
                                       NULL, Capture, &topology);
    if (NT_SUCCESS(status))
    {
        topologyCreated = TRUE;
        status = InstallSubdevice(Irp, WaveName, CLSID_PortWaveRT, CreateWaveMiniport,
                                  NULL, Capture, &wave);
        if (NT_SUCCESS(status))
        {
            waveCreated = TRUE;
            status = ConnectTopologies(topology, wave,
                                       Capture ? g_CaptureConnections : g_RenderConnections,
                                       Capture ? SIZEOF_ARRAY(g_CaptureConnections) : SIZEOF_ARRAY(g_RenderConnections));
        }
    }

    if (!NT_SUCCESS(status))
    {
        if (waveCreated)
        {
            UnregisterSubdevice(wave);
        }
        if (topologyCreated)
        {
            UnregisterSubdevice(topology);
        }
    }

    if (wave != NULL)
    {
        wave->Release();
    }
    if (topology != NULL)
    {
        topology->Release();
    }
    return status;
}

NTSTATUS CAdapter::InstallAllEndpoints(IN PIRP Irp)
{
    PAGED_CODE();

    NTSTATUS status = InstallEndpoint(Irp, L"TopologySpeaker", L"WaveSpeaker", FALSE);
    if (NT_SUCCESS(status))
    {
        status = InstallEndpoint(Irp, L"TopologyMic", L"WaveMic", TRUE);
    }
    return status;
}

//----------------------------------------------------------------------------
// Driver plumbing: PnP and entry points.
//----------------------------------------------------------------------------

struct DANTE_DEVICE_EXTENSION
{
    // PortCls owns the leading bytes of the adapter device extension.
    ULONG_PTR Reserved1[2];
    PDEVICE_OBJECT PhysicalDeviceObject;
    PVOID Reserved2;
    PVOID Reserved3;
    CAdapter *Adapter;
    PVOID Reserved4;
    PVOID Reserved5;
};

typedef void (*DANTE_PC_UNLOAD_ROUTINE)(PDRIVER_OBJECT);
static DANTE_PC_UNLOAD_ROUTINE g_PcUnloadRoutine = NULL;

static DRIVER_ADD_DEVICE AddDevice;
static DRIVER_DISPATCH PnpHandler;

#pragma code_seg("PAGE")
static NTSTATUS StartDevice(_In_ PDEVICE_OBJECT DeviceObject, _In_ PIRP Irp,
                            _In_ PRESOURCELIST ResourceList)
{
    PAGED_CODE();
    UNREFERENCED_PARAMETER(ResourceList);
    ASSERT(DeviceObject != NULL);
    ASSERT(Irp != NULL);

    DANTE_DEVICE_EXTENSION *extension = (DANTE_DEVICE_EXTENSION *)DeviceObject->DeviceExtension;

    PUNKNOWN unknownAdapter = NULL;
    CAdapter *adapter = NULL;

    NTSTATUS status = NewAdapter(&unknownAdapter, IID_IUnknown, NULL, POOL_FLAG_NON_PAGED);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    status = unknownAdapter->QueryInterface(IID_IAdapterPowerManagement, (PVOID *)&adapter);
    if (NT_SUCCESS(status))
    {
        status = adapter->Init(DeviceObject);
    }
    if (NT_SUCCESS(status))
    {
        status = PcRegisterAdapterPowerManagement(PUNKNOWN(adapter), DeviceObject);
    }
    if (NT_SUCCESS(status))
    {
        status = adapter->InstallAllEndpoints(Irp);
    }

    unknownAdapter->Release();

    if (NT_SUCCESS(status))
    {
        extension->Adapter = adapter;
    }
    else if (adapter != NULL)
    {
        adapter->Release();
    }
    return status;
}

#pragma warning(disable : 28152)
static NTSTATUS AddDevice(IN PDRIVER_OBJECT DriverObject, IN PDEVICE_OBJECT PhysicalDeviceObject)
{
    PAGED_CODE();
    return PcAddAdapterDevice(DriverObject, PhysicalDeviceObject, StartDevice, DANTE_MAX_DEVS, 0);
}

static NTSTATUS PnpHandler(IN PDEVICE_OBJECT DeviceObject, IN PIRP Irp)
{
    PAGED_CODE();
    ASSERT(DeviceObject != NULL);
    ASSERT(Irp != NULL);

    PIO_STACK_LOCATION stack = IoGetCurrentIrpStackLocation(Irp);
    switch (stack->MinorFunction)
    {
    case IRP_MN_REMOVE_DEVICE:
    case IRP_MN_SURPRISE_REMOVAL:
    case IRP_MN_STOP_DEVICE:
    {
        DANTE_DEVICE_EXTENSION *extension = (DANTE_DEVICE_EXTENSION *)DeviceObject->DeviceExtension;
        if (extension->Adapter != NULL)
        {
            extension->Adapter->Cleanup();
            extension->Adapter->Release();
            extension->Adapter = NULL;
        }
        break;
    }
    default:
        break;
    }

    return PcDispatchIrp(DeviceObject, Irp);
}

static VOID DriverUnload(IN PDRIVER_OBJECT DriverObject)
{
    PAGED_CODE();

    if (DriverObject != NULL && g_PcUnloadRoutine != NULL)
    {
        g_PcUnloadRoutine(DriverObject);
    }
    if (WdfGetDriver() != NULL)
    {
        WdfDriverMiniportUnload(WdfGetDriver());
    }
}

#pragma code_seg("INIT")
extern "C" DRIVER_INITIALIZE DriverEntry;

extern "C" NTSTATUS DriverEntry(IN PDRIVER_OBJECT DriverObject, IN PUNICODE_STRING RegistryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_DRIVER_CONFIG_INIT(&config, WDF_NO_EVENT_CALLBACK);
    config.DriverInitFlags |= WdfDriverInitNoDispatchOverride;
    config.DriverPoolTag = DANTE_TAG;

    NTSTATUS status = WdfDriverCreate(DriverObject, RegistryPath, WDF_NO_OBJECT_ATTRIBUTES,
                                      &config, WDF_NO_HANDLE);
    if (!NT_SUCCESS(status))
    {
        return status;
    }

    status = PcInitializeAdapterDriver(DriverObject, RegistryPath, AddDevice);
    if (!NT_SUCCESS(status))
    {
        WdfDriverMiniportUnload(WdfGetDriver());
        return status;
    }

    DriverObject->MajorFunction[IRP_MJ_PNP] = PnpHandler;
    g_PcUnloadRoutine = DriverObject->DriverUnload;
    DriverObject->DriverUnload = DriverUnload;
    return STATUS_SUCCESS;
}

#pragma code_seg()
