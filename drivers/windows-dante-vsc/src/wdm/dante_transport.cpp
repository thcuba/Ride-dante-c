/*++

Module Name:

    dante_transport.cpp

Abstract:

    Kernel-mode AES67/RTP audio transport implemented with WSK datagram
    sockets. Modeled on the way the Microsoft SysVAD sample emulates a
    hardware DMA engine with a timer; here the "wire" is UDP.

    Wire format (matches src/core/audio_core.h):
      RTP version 2, fixed 12-byte header (CSRC list and extension are
      skipped on receive), payload type configurable, big-endian signed PCM
      L16 (2 bytes/sample) or L24 (3 bytes/sample). Packet payload is at
      most DANTE_MAX_PAYLOAD bytes, frames per packet rounded down to whole
      frames.

    Registry (HKLM\SYSTEM\CurrentControlSet\Services\DanteVSC\Parameters):
      TransportEnabled  REG_DWORD  1           0 disables the transport
      TxAddress         REG_SZ     "127.0.0.1" render destination (unicast)
      TxPort            REG_DWORD  5004
      RxPort            REG_DWORD  5004
      PayloadType       REG_DWORD  96          0..127
      PayloadEncoding   REG_SZ     "L16"       or "L24"
      Ssrc              REG_DWORD  1

--*/

#include <sysvad.h>
#include <wsk.h>
#include "dante_transport.h"

#define DANTE_TRANSPORT_POOLTAG 'TRDD'
#define DANTE_RING_POOLTAG      'RNGD'
#define DANTE_PACKET_POOLTAG    'PKTD'
#define DANTE_SCRATCH_POOLTAG   'SCRD'

#define DANTE_MAX_PAYLOAD       1200
#define DANTE_RTP_HEADER        12
#define DANTE_RING_FRAMES       16384UL      // power of two
#define DANTE_RING_MASK         (DANTE_RING_FRAMES - 1UL)
#define DANTE_MAX_CHANNELS      8UL
#define DANTE_RX_SCRATCH_BYTES  2048UL
#define DANTE_WORKER_WAIT       (-(LONGLONG)4 * 10000)   // 4 ms
#define DANTE_PROVIDER_WAIT_MS  5000UL

// NtWaitForSingleObject is not declared by wdm.h; ntoskrnl.lib exports it with C linkage.
extern "C" NTSYSAPI NTSTATUS NTAPI NtWaitForSingleObject(_In_ HANDLE Handle, _In_ BOOLEAN Alertable, _In_opt_ PLARGE_INTEGER Timeout);

typedef enum _DANTE_ENCODING
{
    DanteEncodingL16 = 0,
    DanteEncodingL24 = 1
} DANTE_ENCODING;

typedef struct _DANTE_CONFIG
{
    BOOLEAN        Enabled;
    UCHAR          TxAddress[4];
    ULONG          TxPort;
    ULONG          RxPort;
    ULONG          PayloadType;
    ULONG          Ssrc;
    DANTE_ENCODING Encoding;
} DANTE_CONFIG;

static DANTE_CONFIG g_DanteConfig =
{
    TRUE,
    { 127, 0, 0, 1 },
    5004,
    5004,
    96,
    1,
    DanteEncodingL16
};

struct DANTE_TRANSPORT
{
    BOOLEAN         Capture;

    // Ring state (protected by RingLock).
    LONG            Started;
    KSPIN_LOCK      RingLock;
    PUCHAR          TxRing;          // render: device -> worker (wire frames)
    ULONG           TxHead;
    ULONG           TxTail;
    PUCHAR          RxRing;          // capture: callback -> device (wire frames)
    ULONG           RxHead;
    ULONG           RxTail;

    // Format.
    ULONG           Channels;
    ULONG           SampleRate;
    ULONG           DeviceStride;    // bytes per device frame (nBlockAlign)
    ULONG           ContainerBytes;  // bytes per sample in the WaveRT buffer
    ULONG           WireBytes;       // bytes per sample on the wire (2 or 3)
    ULONG           WireFrameBytes;  // Channels * WireBytes
    ULONG           FramesPerPacket;

    // Configuration.
    ULONG           PayloadType;
    ULONG           Ssrc;
    SOCKADDR_IN     RemoteAddress;

    // WSK.
    PWSK_SOCKET     Socket;
    const WSK_PROVIDER_DATAGRAM_DISPATCH *Dispatch;
    EX_RUNDOWN_REF  Rundown;

    // Receive path (capture only).
    PUCHAR          RxScratch;

    // Render path (render only).
    KEVENT          WakeEvent;       // SynchronizationEvent
    HANDLE          ThreadHandle;
    PVOID           ThreadObject;
    PUCHAR          PacketBuffer;    // DANTE_RTP_HEADER + DANTE_MAX_PAYLOAD
    PMDL            PacketMdl;
    USHORT          Sequence;
    ULONG           Timestamp;
    BOOLEAN         Marker;

    volatile LONG   Stopping;
};

//-----------------------------------------------------------------------------
// WSK client registration
//-----------------------------------------------------------------------------

static
NTSTATUS
DanteWskClientEvent(
    _In_opt_ PVOID ClientContext,
    _In_ ULONG EventType,
    _In_opt_ PVOID Information,
    _In_ SIZE_T InformationLength
    )
{
    UNREFERENCED_PARAMETER(ClientContext);
    UNREFERENCED_PARAMETER(EventType);
    UNREFERENCED_PARAMETER(Information);
    UNREFERENCED_PARAMETER(InformationLength);
    return STATUS_SUCCESS;
}

static WSK_CLIENT_DISPATCH g_DanteClientDispatch =
{
    MAKE_WSK_VERSION(1, 0),
    0,
    DanteWskClientEvent
};

static WSK_CLIENT_NPI g_DanteClientNpi = { NULL, &g_DanteClientDispatch };
static WSK_REGISTRATION g_DanteRegistration;
static WSK_PROVIDER_NPI g_DanteProviderNpi;
static BOOLEAN g_DanteWskRegistered = FALSE;
static BOOLEAN g_DanteProviderCaptured = FALSE;

//-----------------------------------------------------------------------------
// Registry configuration
//-----------------------------------------------------------------------------

#define DANTE_MAX_ADDRESS_CHARS 48

typedef struct _DANTE_REG_STRING
{
    WCHAR Buffer[DANTE_MAX_ADDRESS_CHARS];
} DANTE_REG_STRING;

//-----------------------------------------------------------------------------
// Receive path (called by WSK on an arbitrary thread, possibly DISPATCH_LEVEL)
//-----------------------------------------------------------------------------

static
ULONG
DanteCopyFromMdl(
    _In_ PMDL Mdl,
    _In_ ULONG Offset,
    _Out_writes_bytes_(MaxLength) PVOID Destination,
    _In_ ULONG MaxLength
    )
{
    PUCHAR dst = (PUCHAR)Destination;
    ULONG total = 0;

    while (Mdl != NULL && total < MaxLength)
    {
        ULONG byteCount = MmGetMdlByteCount(Mdl);
        ULONG skip = min(Offset, byteCount);

        Offset -= skip;
        if (skip < byteCount)
        {
            PUCHAR va = (PUCHAR)MmGetSystemAddressForMdlSafe(Mdl, NormalPagePriority | MdlMappingNoExecute);
            ULONG run;

            if (va == NULL)
            {
                break;
            }
            run = min(byteCount - skip, MaxLength - total);
            RtlCopyMemory(dst + total, va + skip, run);
            total += run;
        }
        Mdl = Mdl->Next;
    }

    return total;
}

static
NTSTATUS
DanteReceiveEvent(
    _In_opt_ PVOID SocketContext,
    _In_ ULONG Flags,
    _In_opt_ PWSK_DATAGRAM_INDICATION DataIndication
    )
{
    PDANTE_TRANSPORT t = (PDANTE_TRANSPORT)SocketContext;

    UNREFERENCED_PARAMETER(Flags);

    if (t == NULL)
    {
        return STATUS_SUCCESS;
    }

    if (!ExAcquireRundownProtection(&t->Rundown))
    {
        return STATUS_SUCCESS;
    }

    while (DataIndication != NULL)
    {
        PWSK_BUF buffer = &DataIndication->Buffer;

        if (buffer->Mdl != NULL &&
            buffer->Length > DANTE_RTP_HEADER &&
            buffer->Length <= DANTE_RX_SCRATCH_BYTES &&
            t->RxScratch != NULL)
        {
            KIRQL oldIrql;
            ULONG length;

            KeAcquireSpinLock(&t->RingLock, &oldIrql);

            if (t->Started && t->RxRing != NULL)
            {
                length = DanteCopyFromMdl(buffer->Mdl, buffer->Offset, t->RxScratch, DANTE_RX_SCRATCH_BYTES);
                if (length == buffer->Length && (t->RxScratch[0] & 0xc0) == 0x80 &&
                    (t->RxScratch[1] & 0x7f) == (UCHAR)t->PayloadType)
                {
                    ULONG header = DANTE_RTP_HEADER + (ULONG)(t->RxScratch[0] & 0x0f) * 4;
                    ULONG end = length;
                    BOOLEAN valid = TRUE;

                    if ((t->RxScratch[0] & 0x10) != 0)
                    {
                        if (length < header + 4)
                        {
                            valid = FALSE;
                        }
                        else
                        {
                            ULONG extWords = ((ULONG)t->RxScratch[header + 2] << 8) | t->RxScratch[header + 3];
                            header += 4 + extWords * 4;
                        }
                    }

                    if (valid && (t->RxScratch[0] & 0x20) != 0)
                    {
                        UCHAR pad;

                        if (end <= header)
                        {
                            valid = FALSE;
                        }
                        else
                        {
                            pad = t->RxScratch[end - 1];
                            if (pad == 0 || (ULONG)pad > end - header)
                            {
                                valid = FALSE;
                            }
                            else
                            {
                                end -= pad;
                            }
                        }
                    }

                    if (valid && header <= end)
                    {
                        ULONG frames = (end - header) / t->WireFrameBytes;

                        if (frames > 0)
                        {
                            ULONG freeFrames = DANTE_RING_FRAMES - (t->RxHead - t->RxTail);
                            ULONG i;

                            frames = min(frames, freeFrames);
                            for (i = 0; i < frames; i++)
                            {
                                PUCHAR slot = t->RxRing + ((t->RxHead + i) & DANTE_RING_MASK) * t->WireFrameBytes;
                                RtlCopyMemory(slot,
                                              t->RxScratch + header + i * t->WireFrameBytes,
                                              t->WireFrameBytes);
                            }
                            t->RxHead += frames;
                        }
                    }
                }
            }

            KeReleaseSpinLock(&t->RingLock, oldIrql);
        }

        DataIndication = DataIndication->Next;
    }

    ExReleaseRundownProtection(&t->Rundown);
    return STATUS_SUCCESS;
}

static const WSK_CLIENT_DATAGRAM_DISPATCH g_DanteDatagramDispatch =
{
    DanteReceiveEvent
};

static
NTSTATUS
DanteQueryName(
    _In_z_ PWSTR ValueName,
    _In_ PCWSTR Literal
    )
{
    UNICODE_STRING name;
    UNICODE_STRING literal;

    RtlInitUnicodeString(&name, ValueName);
    RtlInitUnicodeString(&literal, Literal);
    return RtlEqualUnicodeString(&name, &literal, TRUE);
}

static
NTSTATUS
DanteConfigQueryRoutine(
    _In_z_ PWSTR ValueName,
    _In_ ULONG ValueType,
    _In_opt_ PVOID ValueData,
    _In_ ULONG ValueLength,
    _In_opt_ PVOID Context,
    _In_opt_ PVOID EntryContext
    )
{
    DANTE_CONFIG *config = (DANTE_CONFIG *)EntryContext;

    UNREFERENCED_PARAMETER(Context);

    if (config == NULL || ValueData == NULL)
    {
        return STATUS_SUCCESS;
    }

    if (NT_SUCCESS(DanteQueryName(ValueName, L"TransportEnabled")))
    {
        if (ValueType == REG_DWORD && ValueLength >= sizeof(ULONG))
        {
            config->Enabled = (*(PULONG)ValueData != 0);
        }
    }
    else if (NT_SUCCESS(DanteQueryName(ValueName, L"TxPort")))
    {
        if (ValueType == REG_DWORD && ValueLength >= sizeof(ULONG))
        {
            ULONG port = *(PULONG)ValueData;
            if (port >= 1 && port <= 65535)
            {
                config->TxPort = port;
            }
        }
    }
    else if (NT_SUCCESS(DanteQueryName(ValueName, L"RxPort")))
    {
        if (ValueType == REG_DWORD && ValueLength >= sizeof(ULONG))
        {
            ULONG port = *(PULONG)ValueData;
            if (port >= 1 && port <= 65535)
            {
                config->RxPort = port;
            }
        }
    }
    else if (NT_SUCCESS(DanteQueryName(ValueName, L"PayloadType")))
    {
        if (ValueType == REG_DWORD && ValueLength >= sizeof(ULONG))
        {
            ULONG pt = *(PULONG)ValueData;
            if (pt <= 127)
            {
                config->PayloadType = pt;
            }
        }
    }
    else if (NT_SUCCESS(DanteQueryName(ValueName, L"Ssrc")))
    {
        if (ValueType == REG_DWORD && ValueLength >= sizeof(ULONG))
        {
            config->Ssrc = *(PULONG)ValueData;
        }
    }
    else if (NT_SUCCESS(DanteQueryName(ValueName, L"TxAddress")))
    {
        DANTE_REG_STRING text;
        ULONG a[4];
        ULONG part = 0;
        ULONG digits = 0;
        ULONG count = 0;
        ULONG chars;
        ULONG i;
        BOOLEAN ok = TRUE;
        BOOLEAN done = FALSE;

        if (ValueType != REG_SZ)
        {
            return STATUS_SUCCESS;
        }
        RtlZeroMemory(&text, sizeof(text));
        chars = ValueLength / sizeof(WCHAR);
        if (chars >= DANTE_MAX_ADDRESS_CHARS)
        {
            chars = DANTE_MAX_ADDRESS_CHARS - 1;
        }
        RtlCopyMemory(text.Buffer, ValueData, chars * sizeof(WCHAR));
        text.Buffer[chars] = L'\0';

        for (i = 0; ok && !done; i++)
        {
            WCHAR c = text.Buffer[i];

            if (c >= L'0' && c <= L'9')
            {
                part = part * 10 + (ULONG)(c - L'0');
                digits++;
                if (part > 255 || digits > 3)
                {
                    ok = FALSE;
                }
            }
            else if (c == L'.' || c == L'\0')
            {
                if (digits == 0 || count >= 4)
                {
                    ok = FALSE;
                }
                else
                {
                    a[count++] = part;
                    part = 0;
                    digits = 0;
                    if (c == L'\0')
                    {
                        done = TRUE;
                    }
                }
            }
            else
            {
                ok = FALSE;
            }
        }

        if (ok && count == 4)
        {
            for (i = 0; i < 4; i++)
            {
                config->TxAddress[i] = (UCHAR)a[i];
            }
        }
        else
        {
            DPF(D_VERBOSE, ("DanteTransport: invalid TxAddress, using 127.0.0.1"));
        }
    }
    else if (NT_SUCCESS(DanteQueryName(ValueName, L"PayloadEncoding")))
    {
        DANTE_REG_STRING text;
        ULONG chars;

        if (ValueType != REG_SZ)
        {
            return STATUS_SUCCESS;
        }
        RtlZeroMemory(&text, sizeof(text));
        chars = ValueLength / sizeof(WCHAR);
        if (chars >= DANTE_MAX_ADDRESS_CHARS)
        {
            chars = DANTE_MAX_ADDRESS_CHARS - 1;
        }
        RtlCopyMemory(text.Buffer, ValueData, chars * sizeof(WCHAR));
        text.Buffer[chars] = L'\0';

        if ((text.Buffer[0] == L'L' || text.Buffer[0] == L'l') &&
            text.Buffer[1] == L'2' && text.Buffer[2] == L'4')
        {
            config->Encoding = DanteEncodingL24;
        }
        else
        {
            config->Encoding = DanteEncodingL16;
        }
    }

    return STATUS_SUCCESS;
}

static
VOID
DanteLoadConfig(VOID)
{
    RTL_QUERY_REGISTRY_TABLE table[] =
    {
        { DanteConfigQueryRoutine, 0, L"TransportEnabled", &g_DanteConfig, 0, NULL, 0 },
        { DanteConfigQueryRoutine, 0, L"TxAddress",        &g_DanteConfig, 0, NULL, 0 },
        { DanteConfigQueryRoutine, 0, L"TxPort",           &g_DanteConfig, 0, NULL, 0 },
        { DanteConfigQueryRoutine, 0, L"RxPort",           &g_DanteConfig, 0, NULL, 0 },
        { DanteConfigQueryRoutine, 0, L"PayloadType",      &g_DanteConfig, 0, NULL, 0 },
        { DanteConfigQueryRoutine, 0, L"PayloadEncoding",  &g_DanteConfig, 0, NULL, 0 },
        { DanteConfigQueryRoutine, 0, L"Ssrc",             &g_DanteConfig, 0, NULL, 0 },
        { NULL, 0, NULL, NULL, 0, NULL, 0 }
    };
    HANDLE driverKey = NULL;
    NTSTATUS status;

    PAGED_CODE();

    status = IoOpenDriverRegistryKey(WdfDriverWdmGetDriverObject(WdfGetDriver()),
                                     DriverRegKeyParameters,
                                     KEY_READ,
                                     0,
                                     &driverKey);
    if (!NT_SUCCESS(status))
    {
        DPF(D_VERBOSE, ("DanteTransport: parameters not readable (0x%x), using defaults", status));
        return;
    }

    status = RtlQueryRegistryValues(RTL_REGISTRY_HANDLE,
                                    (PCWSTR)driverKey,
                                    table,
                                    NULL,
                                    NULL);
    if (!NT_SUCCESS(status))
    {
        DPF(D_VERBOSE, ("DanteTransport: RtlQueryRegistryValues 0x%x, using defaults", status));
    }

    ZwClose(driverKey);

    DPF(D_TERSE, ("DanteTransport: config enabled=%u tx=%u.%u.%u.%u:%u rx=%u pt=%u enc=%s ssrc=%u",
                  (ULONG)g_DanteConfig.Enabled,
                  g_DanteConfig.TxAddress[0], g_DanteConfig.TxAddress[1],
                  g_DanteConfig.TxAddress[2], g_DanteConfig.TxAddress[3],
                  g_DanteConfig.TxPort, g_DanteConfig.RxPort, g_DanteConfig.PayloadType,
                  g_DanteConfig.Encoding == DanteEncodingL24 ? "L24" : "L16",
                  g_DanteConfig.Ssrc));
}

//-----------------------------------------------------------------------------
// Global lifetime (PASSIVE_LEVEL)
//-----------------------------------------------------------------------------

VOID
DanteTransportGlobalInit(VOID)
{
    NTSTATUS status;

    PAGED_CODE();

    DanteLoadConfig();

    if (!g_DanteConfig.Enabled)
    {
        DPF(D_TERSE, ("DanteTransport: disabled by registry"));
        return;
    }

    if (g_DanteWskRegistered || g_DanteProviderCaptured)
    {
        return;
    }

    RtlZeroMemory(&g_DanteRegistration, sizeof(g_DanteRegistration));
    RtlZeroMemory(&g_DanteProviderNpi, sizeof(g_DanteProviderNpi));

    status = WskRegister(&g_DanteClientNpi, &g_DanteRegistration);
    if (!NT_SUCCESS(status))
    {
        DPF(D_ERROR, ("DanteTransport: WskRegister failed, 0x%x", status));
        return;
    }
    g_DanteWskRegistered = TRUE;

    status = WskCaptureProviderNPI(&g_DanteRegistration,
                                   DANTE_PROVIDER_WAIT_MS,
                                   &g_DanteProviderNpi);
    if (!NT_SUCCESS(status))
    {
        DPF(D_ERROR, ("DanteTransport: WskCaptureProviderNPI failed, 0x%x", status));
        return;
    }
    g_DanteProviderCaptured = TRUE;

    DPF(D_TERSE, ("DanteTransport: WSK provider captured (version 0x%04x)",
                  g_DanteProviderNpi.Dispatch->Version));
}

VOID
DanteTransportGlobalShutdown(VOID)
{
    PAGED_CODE();

    if (g_DanteProviderCaptured)
    {
        WskReleaseProviderNPI(&g_DanteRegistration);
        g_DanteProviderCaptured = FALSE;
    }

    if (g_DanteWskRegistered)
    {
        WskDeregister(&g_DanteRegistration);
        g_DanteWskRegistered = FALSE;
    }
}

//-----------------------------------------------------------------------------
// Sample conversion
//-----------------------------------------------------------------------------

static
INT32
DanteReadDeviceSample(
    _In_ const UCHAR *p,
    _In_ ULONG ContainerBytes
    )
{
    if (ContainerBytes == 2)
    {
        return (INT32)(INT16)((USHORT)p[0] | ((USHORT)p[1] << 8));
    }
    if (ContainerBytes == 3)
    {
        ULONG raw = (ULONG)p[0] | ((ULONG)p[1] << 8) | ((ULONG)p[2] << 16);
        if (raw & 0x800000UL)
        {
            raw |= 0xff000000UL;
        }
        return (INT32)raw;
    }
    return (INT32)((ULONG)p[0] | ((ULONG)p[1] << 8) | ((ULONG)p[2] << 16) | ((ULONG)p[3] << 24));
}

// Device PCM -> big-endian wire PCM, one frame at a time.
static
VOID
DanteEncodeFrame(
    _In_ const DANTE_TRANSPORT *t,
    _In_reads_bytes_(t->Channels * t->ContainerBytes) const UCHAR *Src,
    _Out_writes_bytes_(t->WireFrameBytes) UCHAR *Dst
    )
{
    ULONG containerBits = t->ContainerBytes * 8;
    ULONG wireBits = t->WireBytes * 8;
    ULONG c;

    for (c = 0; c < t->Channels; c++)
    {
        INT32 v = DanteReadDeviceSample(Src + c * t->ContainerBytes, t->ContainerBytes);
        ULONG w;

        if (containerBits >= wireBits)
        {
            w = ((ULONG)v) >> (containerBits - wireBits);
        }
        else
        {
            w = ((ULONG)v) << (wireBits - containerBits);
        }

        if (t->WireBytes == 2)
        {
            Dst[c * 2] = (UCHAR)(w >> 8);
            Dst[c * 2 + 1] = (UCHAR)w;
        }
        else
        {
            Dst[c * 3] = (UCHAR)(w >> 16);
            Dst[c * 3 + 1] = (UCHAR)(w >> 8);
            Dst[c * 3 + 2] = (UCHAR)w;
        }
    }
}

// Big-endian wire PCM -> device PCM, one frame at a time.
static
VOID
DanteDecodeFrame(
    _In_ const DANTE_TRANSPORT *t,
    _In_reads_bytes_(t->WireFrameBytes) const UCHAR *Src,
    _Out_writes_bytes_(t->DeviceStride) UCHAR *Dst
    )
{
    ULONG containerBits = t->ContainerBytes * 8;
    ULONG wireBits = t->WireBytes * 8;
    ULONG dataBytes = t->Channels * t->ContainerBytes;
    ULONG c;

    for (c = 0; c < t->Channels; c++)
    {
        ULONG w;
        ULONG o;
        UCHAR *d = Dst + c * t->ContainerBytes;

        if (t->WireBytes == 2)
        {
            w = ((ULONG)Src[c * 2] << 8) | Src[c * 2 + 1];
            if (w & 0x8000UL)
            {
                w |= 0xffff0000UL;
            }
        }
        else
        {
            w = ((ULONG)Src[c * 3] << 16) | ((ULONG)Src[c * 3 + 1] << 8) | Src[c * 3 + 2];
            if (w & 0x800000UL)
            {
                w |= 0xff000000UL;
            }
        }

        if (containerBits >= wireBits)
        {
            o = w << (containerBits - wireBits);
        }
        else
        {
            o = w >> (wireBits - containerBits);
        }

        d[0] = (UCHAR)o;
        if (t->ContainerBytes >= 2) d[1] = (UCHAR)(o >> 8);
        if (t->ContainerBytes >= 3) d[2] = (UCHAR)(o >> 16);
        if (t->ContainerBytes >= 4) d[3] = (UCHAR)(o >> 24);
    }

    if (t->DeviceStride > dataBytes)
    {
        RtlZeroMemory(Dst + dataBytes, t->DeviceStride - dataBytes);
    }
}

//-----------------------------------------------------------------------------
// WSK helpers
//-----------------------------------------------------------------------------

static
NTSTATUS
DanteWskCompletionRoutine(
    _In_ PDEVICE_OBJECT DeviceObject,
    _In_ PIRP Irp,
    _In_ PVOID Context
    )
{
    UNREFERENCED_PARAMETER(DeviceObject);
    UNREFERENCED_PARAMETER(Irp);
    KeSetEvent((PKEVENT)Context, IO_NO_INCREMENT, FALSE);
    return STATUS_MORE_PROCESSING_REQUIRED;
}

static
PIRP
DanteAllocIrp(
    _Out_ PKEVENT Event
    )
{
    PIRP irp = IoAllocateIrp(1, FALSE);

    if (irp != NULL)
    {
        KeInitializeEvent(Event, NotificationEvent, FALSE);
        IoSetCompletionRoutine(irp, DanteWskCompletionRoutine, Event, TRUE, TRUE, TRUE);
    }
    return irp;
}

static
NTSTATUS
DanteWaitIrp(
    _In_ PIRP Irp,
    _In_ PKEVENT Event,
    _In_ NTSTATUS Status
    )
{
    if (Status == STATUS_PENDING)
    {
        KeWaitForSingleObject(Event, Executive, KernelMode, FALSE, NULL);
        Status = Irp->IoStatus.Status;
    }
    return Status;
}

static
VOID
DanteCloseSocket(
    _In_ PDANTE_TRANSPORT t
    )
{
    PIRP irp;
    KEVENT event;
    NTSTATUS status;

    if (t->Socket == NULL || t->Dispatch == NULL)
    {
        return;
    }

    irp = DanteAllocIrp(&event);
    if (irp != NULL)
    {
        status = t->Dispatch->Basic.WskCloseSocket(t->Socket, irp);
        status = DanteWaitIrp(irp, &event, status);
        if (!NT_SUCCESS(status))
        {
            DPF(D_ERROR, ("DanteTransport: WskCloseSocket failed, 0x%x", status));
        }
        IoFreeIrp(irp);
    }
    else
    {
        // WskCloseSocket requires an IRP; without one the socket is left to
        // the provider rather than passed a NULL IRP.
        DPF(D_ERROR, ("DanteTransport: IoAllocateIrp failed, socket not closed"));
    }

    t->Socket = NULL;
    t->Dispatch = NULL;
}

static
VOID
DanteWorkerThread(
    _In_ PVOID Context
    )
{
    PDANTE_TRANSPORT t = (PDANTE_TRANSPORT)Context;
    LARGE_INTEGER timeout;

    timeout.QuadPart = DANTE_WORKER_WAIT;

    for (;;)
    {
        KeWaitForSingleObject(&t->WakeEvent, Executive, KernelMode, FALSE, &timeout);

        for (;;)
        {
            KIRQL oldIrql;
            ULONG available;
            ULONG frames;
            ULONG i;
            PUCHAR header;
            PUCHAR payload;
            PIRP irp;
            KEVENT event;
            NTSTATUS status;

            if (InterlockedCompareExchange(&t->Stopping, 0, 0) != 0)
            {
                goto Exit;
            }

            KeAcquireSpinLock(&t->RingLock, &oldIrql);
            available = t->TxHead - t->TxTail;
            if (!t->Started || t->TxRing == NULL || available < t->FramesPerPacket)
            {
                KeReleaseSpinLock(&t->RingLock, oldIrql);
                break;
            }

            frames = t->FramesPerPacket;
            payload = t->PacketBuffer + DANTE_RTP_HEADER;
            for (i = 0; i < frames; i++)
            {
                const UCHAR *slot = t->TxRing + ((t->TxTail + i) & DANTE_RING_MASK) * t->WireFrameBytes;
                RtlCopyMemory(payload + i * t->WireFrameBytes, slot, t->WireFrameBytes);
            }
            t->TxTail += frames;
            KeReleaseSpinLock(&t->RingLock, oldIrql);

            header = t->PacketBuffer;
            header[0] = 0x80;
            header[1] = (UCHAR)((t->Marker ? 0x80 : 0x00) | (t->PayloadType & 0x7f));
            header[2] = (UCHAR)(t->Sequence >> 8);
            header[3] = (UCHAR)(t->Sequence & 0xff);
            header[4] = (UCHAR)(t->Timestamp >> 24);
            header[5] = (UCHAR)(t->Timestamp >> 16);
            header[6] = (UCHAR)(t->Timestamp >> 8);
            header[7] = (UCHAR)t->Timestamp;
            header[8] = (UCHAR)(t->Ssrc >> 24);
            header[9] = (UCHAR)(t->Ssrc >> 16);
            header[10] = (UCHAR)(t->Ssrc >> 8);
            header[11] = (UCHAR)t->Ssrc;

            t->Marker = FALSE;
            t->Sequence++;
            t->Timestamp += frames;

            irp = DanteAllocIrp(&event);
            if (irp != NULL)
            {
                WSK_BUF buffer;

                buffer.Mdl = t->PacketMdl;
                buffer.Offset = 0;
                buffer.Length = DANTE_RTP_HEADER + frames * t->WireFrameBytes;

                status = t->Dispatch->WskSendTo(t->Socket,
                                                &buffer,
                                                0,
                                                (PSOCKADDR)&t->RemoteAddress,
                                                0,
                                                NULL,
                                                irp);
                status = DanteWaitIrp(irp, &event, status);
                if (!NT_SUCCESS(status))
                {
                    DPF(D_VERBOSE, ("DanteTransport: WskSendTo failed, 0x%x", status));
                }
                IoFreeIrp(irp);
            }
        }
    }

Exit:
    PsTerminateSystemThread(STATUS_SUCCESS);
}

//-----------------------------------------------------------------------------
// Public API
//-----------------------------------------------------------------------------

NTSTATUS
DanteTransportCreate(
    _Out_ PDANTE_TRANSPORT *Transport,
    _In_ const WAVEFORMATEX *Format,
    _In_ BOOLEAN Capture
    )
{
    PDANTE_TRANSPORT t;
    ULONG containerBytes;
    ULONG dataBytes;
    ULONG wireBytes;
    ULONG wireFrameBytes;
    ULONG framesPerPacket;
    SOCKADDR_IN localAddress;
    PIRP irp;
    KEVENT event;
    NTSTATUS status;

    PAGED_CODE();

    *Transport = NULL;

    if (!g_DanteConfig.Enabled ||
        !g_DanteProviderCaptured ||
        g_DanteProviderNpi.Client == NULL ||
        g_DanteProviderNpi.Dispatch == NULL)
    {
        return STATUS_SUCCESS;
    }

    if (Format == NULL)
    {
        return STATUS_SUCCESS;
    }

    if (Format->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
    {
        const WAVEFORMATEXTENSIBLE *ext = (const WAVEFORMATEXTENSIBLE *)Format;

        if (Format->cbSize < sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX) ||
            !IsEqualGUIDAligned(ext->SubFormat, KSDATAFORMAT_SUBTYPE_PCM))
        {
            DPF(D_VERBOSE, ("DanteTransport: unsupported subformat, transport disabled"));
            return STATUS_SUCCESS;
        }
    }
    else if (Format->wFormatTag != WAVE_FORMAT_PCM)
    {
        DPF(D_VERBOSE, ("DanteTransport: unsupported format tag %u, transport disabled",
                        Format->wFormatTag));
        return STATUS_SUCCESS;
    }

    if (Format->nChannels == 0 || Format->nChannels > DANTE_MAX_CHANNELS ||
        Format->nSamplesPerSec == 0 || Format->nSamplesPerSec > 384000 ||
        (Format->wBitsPerSample != 16 && Format->wBitsPerSample != 24 && Format->wBitsPerSample != 32))
    {
        DPF(D_VERBOSE, ("DanteTransport: unsupported format %uch %uHz %ubit, transport disabled",
                        Format->nChannels, Format->nSamplesPerSec, Format->wBitsPerSample));
        return STATUS_SUCCESS;
    }

    containerBytes = Format->wBitsPerSample / 8;
    dataBytes = Format->nChannels * containerBytes;
    if (Format->nBlockAlign < dataBytes || Format->nBlockAlign > 512)
    {
        DPF(D_VERBOSE, ("DanteTransport: unsupported block alignment %u, transport disabled",
                        Format->nBlockAlign));
        return STATUS_SUCCESS;
    }

    wireBytes = (g_DanteConfig.Encoding == DanteEncodingL24) ? 3 : 2;
    wireFrameBytes = Format->nChannels * wireBytes;
    if (wireFrameBytes > DANTE_MAX_PAYLOAD)
    {
        return STATUS_SUCCESS;
    }
    framesPerPacket = DANTE_MAX_PAYLOAD / wireFrameBytes;

    t = (PDANTE_TRANSPORT)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(DANTE_TRANSPORT), DANTE_TRANSPORT_POOLTAG);
    if (t == NULL)
    {
        return STATUS_SUCCESS;
    }

    t->Capture = Capture;
    t->Started = 0;
    KeInitializeSpinLock(&t->RingLock);
    t->Channels = Format->nChannels;
    t->SampleRate = Format->nSamplesPerSec;
    t->DeviceStride = Format->nBlockAlign;
    t->ContainerBytes = containerBytes;
    t->WireBytes = wireBytes;
    t->WireFrameBytes = wireFrameBytes;
    t->FramesPerPacket = framesPerPacket;
    t->PayloadType = g_DanteConfig.PayloadType;
    t->Ssrc = g_DanteConfig.Ssrc;
    ExInitializeRundownProtection(&t->Rundown);
    KeInitializeEvent(&t->WakeEvent, SynchronizationEvent, FALSE);

    t->RemoteAddress.sin_family = AF_INET;
    t->RemoteAddress.sin_port = (USHORT)((g_DanteConfig.TxPort >> 8) | ((g_DanteConfig.TxPort & 0xff) << 8));
    t->RemoteAddress.sin_addr.S_un.S_addr =
        (ULONG)g_DanteConfig.TxAddress[0] |
        ((ULONG)g_DanteConfig.TxAddress[1] << 8) |
        ((ULONG)g_DanteConfig.TxAddress[2] << 16) |
        ((ULONG)g_DanteConfig.TxAddress[3] << 24);

    RtlZeroMemory(&localAddress, sizeof(localAddress));
    localAddress.sin_family = AF_INET;
    localAddress.sin_addr.S_un.S_addr = 0;
    localAddress.sin_port = Capture
        ? (USHORT)((g_DanteConfig.RxPort >> 8) | ((g_DanteConfig.RxPort & 0xff) << 8))
        : 0;

    if (Capture)
    {
        t->RxRing = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, DANTE_RING_FRAMES * wireFrameBytes, DANTE_RING_POOLTAG);
        t->RxScratch = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, DANTE_RX_SCRATCH_BYTES, DANTE_SCRATCH_POOLTAG);
        if (t->RxRing == NULL || t->RxScratch == NULL)
        {
            goto Failure;
        }
    }
    else
    {
        t->TxRing = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, DANTE_RING_FRAMES * wireFrameBytes, DANTE_RING_POOLTAG);
        t->PacketBuffer = (PUCHAR)ExAllocatePool2(POOL_FLAG_NON_PAGED, DANTE_RTP_HEADER + DANTE_MAX_PAYLOAD, DANTE_PACKET_POOLTAG);
        if (t->TxRing == NULL || t->PacketBuffer == NULL)
        {
            goto Failure;
        }
        t->PacketMdl = IoAllocateMdl(t->PacketBuffer, DANTE_RTP_HEADER + DANTE_MAX_PAYLOAD, FALSE, FALSE, NULL);
        if (t->PacketMdl == NULL)
        {
            goto Failure;
        }
        MmBuildMdlForNonPagedPool(t->PacketMdl);
    }

    // Create the UDP socket.
    irp = DanteAllocIrp(&event);
    if (irp == NULL)
    {
        goto Failure;
    }
    status = g_DanteProviderNpi.Dispatch->WskSocket(g_DanteProviderNpi.Client,
                                                    AF_INET,
                                                    SOCK_DGRAM,
                                                    IPPROTO_UDP,
                                                    WSK_FLAG_DATAGRAM_SOCKET,
                                                    t,
                                                    &g_DanteDatagramDispatch,
                                                    NULL,
                                                    NULL,
                                                    NULL,
                                                    irp);
    status = DanteWaitIrp(irp, &event, status);
    if (NT_SUCCESS(status))
    {
        t->Socket = (PWSK_SOCKET)(ULONG_PTR)irp->IoStatus.Information;
    }
    IoFreeIrp(irp);
    if (!NT_SUCCESS(status) || t->Socket == NULL)
    {
        DPF(D_ERROR, ("DanteTransport: WskSocket failed, 0x%x", status));
        goto Failure;
    }
    t->Dispatch = (PWSK_PROVIDER_DATAGRAM_DISPATCH)t->Socket->Dispatch;

    // Bind.
    irp = DanteAllocIrp(&event);
    if (irp == NULL)
    {
        goto Failure;
    }
    status = t->Dispatch->WskBind(t->Socket, (PSOCKADDR)&localAddress, 0, irp);
    status = DanteWaitIrp(irp, &event, status);
    IoFreeIrp(irp);
    if (!NT_SUCCESS(status))
    {
        DPF(D_ERROR, ("DanteTransport: WskBind failed, 0x%x", status));
        goto Failure;
    }

    if (Capture)
    {
        WSK_EVENT_CALLBACK_CONTROL callbackControl;

        callbackControl.NpiId = (PNPIID)&NPI_WSK_INTERFACE_ID;
        callbackControl.EventMask = WSK_EVENT_RECEIVE_FROM;

        irp = DanteAllocIrp(&event);
        if (irp == NULL)
        {
            goto Failure;
        }
        status = t->Dispatch->Basic.WskControlSocket(t->Socket,
                                                     WskSetOption,
                                                     SO_WSK_EVENT_CALLBACK,
                                                     SOL_SOCKET,
                                                     sizeof(callbackControl),
                                                     &callbackControl,
                                                     0,
                                                     NULL,
                                                     NULL,
                                                     irp);
        status = DanteWaitIrp(irp, &event, status);
        IoFreeIrp(irp);
        if (!NT_SUCCESS(status))
        {
            DPF(D_ERROR, ("DanteTransport: enable receive callback failed, 0x%x", status));
            goto Failure;
        }
    }
    else
    {
        // Kernel system thread owns the RTP packetizer and the sends.
        status = PsCreateSystemThread(&t->ThreadHandle,
                                      THREAD_ALL_ACCESS,
                                      NULL,
                                      NULL,
                                      NULL,
                                      DanteWorkerThread,
                                      t);
        if (!NT_SUCCESS(status))
        {
            DPF(D_ERROR, ("DanteTransport: PsCreateSystemThread failed, 0x%x", status));
            t->ThreadHandle = NULL;
            goto Failure;
        }
        status = ObReferenceObjectByHandle(t->ThreadHandle,
                                           THREAD_ALL_ACCESS,
                                           *PsThreadType,
                                           KernelMode,
                                           &t->ThreadObject,
                                           NULL);
        if (!NT_SUCCESS(status))
        {
            DPF(D_ERROR, ("DanteTransport: ObReferenceObjectByHandle failed, 0x%x", status));
            goto Failure;
        }
    }

    DPF(D_TERSE, ("DanteTransport: %s %uch %uHz %ubit wire=%s frame=%uB packet=%u frames",
                  Capture ? "capture" : "render",
                  t->Channels,
                  t->SampleRate,
                  t->ContainerBytes * 8,
                  t->WireBytes == 3 ? "L24" : "L16",
                  t->WireFrameBytes,
                  t->FramesPerPacket));

    *Transport = t;
    return STATUS_SUCCESS;

Failure:
    InterlockedExchange(&t->Stopping, 1);
    if (t->ThreadHandle != NULL)
    {
        // Wait on the handle so a failed ObReferenceObjectByHandle cannot
        // leave the worker running after the transport is freed.
        KeSetEvent(&t->WakeEvent, IO_NO_INCREMENT, FALSE);
        NtWaitForSingleObject(t->ThreadHandle, FALSE, NULL);
    }
    if (t->ThreadObject != NULL)
    {
        ObDereferenceObject(t->ThreadObject);
        t->ThreadObject = NULL;
    }
    if (t->ThreadHandle != NULL)
    {
        ZwClose(t->ThreadHandle);
        t->ThreadHandle = NULL;
    }
    DanteCloseSocket(t);
    if (t->PacketMdl != NULL)
    {
        IoFreeMdl(t->PacketMdl);
    }
    if (t->PacketBuffer != NULL)
    {
        ExFreePoolWithTag(t->PacketBuffer, DANTE_PACKET_POOLTAG);
    }
    if (t->RxScratch != NULL)
    {
        ExFreePoolWithTag(t->RxScratch, DANTE_SCRATCH_POOLTAG);
    }
    if (t->TxRing != NULL)
    {
        ExFreePoolWithTag(t->TxRing, DANTE_RING_POOLTAG);
    }
    if (t->RxRing != NULL)
    {
        ExFreePoolWithTag(t->RxRing, DANTE_RING_POOLTAG);
    }
    ExFreePoolWithTag(t, DANTE_TRANSPORT_POOLTAG);
    return STATUS_SUCCESS;
}

VOID
DanteTransportDestroy(
    _In_ PDANTE_TRANSPORT Transport
    )
{
    PDANTE_TRANSPORT t = Transport;

    PAGED_CODE();

    if (t == NULL)
    {
        return;
    }

    InterlockedExchange(&t->Started, 0);
    InterlockedExchange(&t->Stopping, 1);

    if (t->ThreadHandle != NULL)
    {
        KeSetEvent(&t->WakeEvent, IO_NO_INCREMENT, FALSE);
        NtWaitForSingleObject(t->ThreadHandle, FALSE, NULL);
    }
    if (t->ThreadObject != NULL)
    {
        ObDereferenceObject(t->ThreadObject);
        t->ThreadObject = NULL;
    }
    if (t->ThreadHandle != NULL)
    {
        ZwClose(t->ThreadHandle);
        t->ThreadHandle = NULL;
    }

    // Wait for any in-flight receive callback before closing the socket and
    // releasing memory; later callbacks fail the rundown acquisition.
    ExWaitForRundownProtectionRelease(&t->Rundown);

    DanteCloseSocket(t);

    if (t->PacketMdl != NULL)
    {
        IoFreeMdl(t->PacketMdl);
        t->PacketMdl = NULL;
    }
    if (t->PacketBuffer != NULL)
    {
        ExFreePoolWithTag(t->PacketBuffer, DANTE_PACKET_POOLTAG);
        t->PacketBuffer = NULL;
    }
    if (t->RxScratch != NULL)
    {
        ExFreePoolWithTag(t->RxScratch, DANTE_SCRATCH_POOLTAG);
        t->RxScratch = NULL;
    }
    if (t->TxRing != NULL)
    {
        ExFreePoolWithTag(t->TxRing, DANTE_RING_POOLTAG);
        t->TxRing = NULL;
    }
    if (t->RxRing != NULL)
    {
        ExFreePoolWithTag(t->RxRing, DANTE_RING_POOLTAG);
        t->RxRing = NULL;
    }

    ExFreePoolWithTag(t, DANTE_TRANSPORT_POOLTAG);
}

VOID
DanteTransportStart(
    _In_ PDANTE_TRANSPORT Transport
    )
{
    PDANTE_TRANSPORT t = Transport;
    KIRQL oldIrql;
    BOOLEAN wake = FALSE;

    if (t == NULL)
    {
        return;
    }

    KeAcquireSpinLock(&t->RingLock, &oldIrql);
    if (!t->Started)
    {
        t->TxHead = 0;
        t->TxTail = 0;
        t->RxHead = 0;
        t->RxTail = 0;
        if (!t->Capture)
        {
            t->Sequence = 0;
            t->Timestamp = 0;
            t->Marker = TRUE;
        }
        InterlockedExchange(&t->Started, 1);
        if (!t->Capture)
        {
            wake = TRUE;
        }
    }
    KeReleaseSpinLock(&t->RingLock, oldIrql);

    if (wake)
    {
        KeSetEvent(&t->WakeEvent, IO_NO_INCREMENT, FALSE);
    }
}

VOID
DanteTransportStop(
    _In_ PDANTE_TRANSPORT Transport
    )
{
    PDANTE_TRANSPORT t = Transport;
    KIRQL oldIrql;

    if (t == NULL)
    {
        return;
    }

    KeAcquireSpinLock(&t->RingLock, &oldIrql);
    InterlockedExchange(&t->Started, 0);
    t->TxHead = 0;
    t->TxTail = 0;
    t->RxHead = 0;
    t->RxTail = 0;
    KeReleaseSpinLock(&t->RingLock, oldIrql);
}

VOID
DanteTransportFillCapture(
    _In_opt_ PDANTE_TRANSPORT Transport,
    _Out_writes_bytes_(ByteCount) PVOID Dst,
    _In_ ULONG ByteCount
    )
{
    PDANTE_TRANSPORT t = Transport;
    PUCHAR dst = (PUCHAR)Dst;
    ULONG stride;
    ULONG frames;
    ULONG decoded = 0;
    KIRQL oldIrql;
    ULONG i;

    if (ByteCount == 0)
    {
        return;
    }

    if (t == NULL || !t->Capture || t->RxRing == NULL)
    {
        RtlZeroMemory(dst, ByteCount);
        return;
    }

    stride = t->DeviceStride;
    frames = ByteCount / stride;

    if (frames > 0)
    {
        KeAcquireSpinLock(&t->RingLock, &oldIrql);
        if (t->Started)
        {
            ULONG available = t->RxHead - t->RxTail;
            decoded = min(frames, available);
            for (i = 0; i < decoded; i++)
            {
                const UCHAR *slot = t->RxRing + ((t->RxTail + i) & DANTE_RING_MASK) * t->WireFrameBytes;
                DanteDecodeFrame(t, slot, dst + i * stride);
            }
            t->RxTail += decoded;
        }
        KeReleaseSpinLock(&t->RingLock, oldIrql);
    }

    if (decoded < frames)
    {
        RtlZeroMemory(dst + decoded * stride, (frames - decoded) * stride);
    }
    if (frames * stride < ByteCount)
    {
        RtlZeroMemory(dst + frames * stride, ByteCount - frames * stride);
    }
}

VOID
DanteTransportWriteRender(
    _In_opt_ PDANTE_TRANSPORT Transport,
    _In_reads_bytes_(ByteCount) const VOID *Src,
    _In_ ULONG ByteCount
    )
{
    PDANTE_TRANSPORT t = Transport;
    const UCHAR *src = (const UCHAR *)Src;
    ULONG stride;
    ULONG frames;
    KIRQL oldIrql;
    ULONG i;
    BOOLEAN wake = FALSE;

    if (t == NULL || t->Capture || t->TxRing == NULL || ByteCount == 0)
    {
        return;
    }

    stride = t->DeviceStride;
    frames = ByteCount / stride;
    if (frames == 0)
    {
        return;
    }

    KeAcquireSpinLock(&t->RingLock, &oldIrql);
    if (t->Started)
    {
        ULONG freeFrames = DANTE_RING_FRAMES - (t->TxHead - t->TxTail);
        ULONG accepted = min(frames, freeFrames);

        for (i = 0; i < accepted; i++)
        {
            UCHAR *slot = t->TxRing + ((t->TxHead + i) & DANTE_RING_MASK) * t->WireFrameBytes;
            DanteEncodeFrame(t, src + i * stride, slot);
        }
        t->TxHead += accepted;
        if (t->TxHead - t->TxTail >= t->FramesPerPacket)
        {
            wake = TRUE;
        }
    }
    KeReleaseSpinLock(&t->RingLock, oldIrql);

    if (wake)
    {
        KeSetEvent(&t->WakeEvent, IO_NO_INCREMENT, FALSE);
    }
}
