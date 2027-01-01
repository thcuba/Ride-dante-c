/*++

Module Name:

    dante_transport.h

Abstract:

    Kernel-mode AES67/RTP audio transport used by the Dante VSC WDM driver.

    Render streams packetize the WaveRT buffer as big-endian L16 or L24 RTP
    datagrams and send them over UDP (WSK). Capture streams receive RTP
    datagrams on a UDP socket and expose their payload to the WaveRT buffer.

    Configuration is read from the driver Parameters registry key.

--*/

#ifndef _DANTE_TRANSPORT_H_
#define _DANTE_TRANSPORT_H_

struct DANTE_TRANSPORT;
typedef DANTE_TRANSPORT *PDANTE_TRANSPORT;

// Registers the WSK client and captures the provider NPI. PASSIVE_LEVEL only.
VOID
DanteTransportGlobalInit(VOID);

// Releases the WSK client. Must be called after every transport is destroyed.
// PASSIVE_LEVEL only; safe to call when GlobalInit did not obtain a provider.
VOID
DanteTransportGlobalShutdown(VOID);

// Creates a transport for one stream. PASSIVE_LEVEL only. Never fails the
// stream: returns STATUS_SUCCESS with *Transport = NULL when the transport is
// disabled, WSK is unavailable, or the format is unsupported.
NTSTATUS
DanteTransportCreate(
    _Out_ PDANTE_TRANSPORT *Transport,
    _In_ const WAVEFORMATEX *Format,
    _In_ BOOLEAN Capture
    );

// Stops the worker and closes sockets. PASSIVE_LEVEL only.
VOID
DanteTransportDestroy(
    _In_ PDANTE_TRANSPORT Transport
    );

// Starts or resumes the stream. IRQL <= DISPATCH_LEVEL.
VOID
DanteTransportStart(
    _In_ PDANTE_TRANSPORT Transport
    );

// Stops the stream and discards buffered audio. IRQL <= DISPATCH_LEVEL.
VOID
DanteTransportStop(
    _In_ PDANTE_TRANSPORT Transport
    );

// Capture: fills Dst with received PCM, zero-filling when no audio is queued.
// Render: forwards Device PCM to the RTP packetizer. IRQL <= DISPATCH_LEVEL.
VOID
DanteTransportFillCapture(
    _In_opt_ PDANTE_TRANSPORT Transport,
    _Out_writes_bytes_(ByteCount) PVOID Dst,
    _In_ ULONG ByteCount
    );

VOID
DanteTransportWriteRender(
    _In_opt_ PDANTE_TRANSPORT Transport,
    _In_reads_bytes_(ByteCount) const VOID *Src,
    _In_ ULONG ByteCount
    );

#endif // _DANTE_TRANSPORT_H_
