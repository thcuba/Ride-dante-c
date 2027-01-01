// Clean-room ASIO 2.3 ABI description for the Dante Virtual Soundcard module.
// Written from the public ASIO interface specification (Steinberg ASIO SDK documentation).
// No Steinberg SDK source or header is included or reproduced; only the binary contract.
#pragma once

#include <cstdint>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <unknwn.h>
#define DANTE_ASIO_EXPORT extern "C" __declspec(dllexport)
#define DANTE_ASIO_CALL __stdcall
#else
#error "The Dante ASIO/WDM module targets Windows"
#endif

namespace dante_asio_abi {

using ASIOBool = long;
using ASIOError = long;
using ASIOSampleRate = double;

constexpr ASIOBool ASIOFalse = 0;
constexpr ASIOBool ASIOTrue = 1;

constexpr ASIOError ASE_OK = 0;
constexpr ASIOError ASE_SUCCESS = 0x3f4847a0;
constexpr ASIOError ASE_NotPresent = -1000;
constexpr ASIOError ASE_HWMalfunction = -999;
constexpr ASIOError ASE_InvalidParameter = -998;
constexpr ASIOError ASE_InvalidMode = -997;
constexpr ASIOError ASE_SPNotAdvancing = -996;
constexpr ASIOError ASE_NoClock = -995;
constexpr ASIOError ASE_NoMemory = -994;

enum ASIOSampleType : long {
    ASIOSTInt16MSB = 0,
    ASIOSTInt24MSB = 1,
    ASIOSTInt32MSB = 2,
    ASIOSTFloat32MSB = 3,
    ASIOSTFloat64MSB = 4,
    ASIOSTInt32MSB16 = 8,
    ASIOSTInt32MSB18 = 9,
    ASIOSTInt32MSB20 = 10,
    ASIOSTInt32MSB24 = 11,
    ASIOSTInt16LSB = 16,
    ASIOSTInt24LSB = 17,
    ASIOSTInt32LSB = 18,
    ASIOSTFloat32LSB = 19,
    ASIOSTFloat64LSB = 20,
    ASIOSTInt32LSB16 = 24,
    ASIOSTInt32LSB18 = 25,
    ASIOSTInt32LSB20 = 26,
    ASIOSTInt32LSB24 = 27,
    ASIOSTDSDInt8LSB1 = 32,
    ASIOSTDSDInt8MSB1 = 33,
    ASIOSTDSDInt8NER8 = 40,
    ASIOSTLastEntry = 41
};

#pragma pack(push, 4)
struct ASIOSamples {
    unsigned long hi;
    unsigned long lo;
};
struct ASIOTimeStamp {
    unsigned long hi;
    unsigned long lo;
};
struct ASIOClockSource {
    long index;
    long associatedChannel;
    long associatedGroup;
    ASIOBool isCurrentSource;
    char name[32];
};
struct ASIOChannelInfo {
    long channel;
    ASIOBool isInput;
    ASIOBool isActive;
    long channelGroup;
    ASIOSampleType type;
    char name[32];
};
struct ASIOBufferInfo {
    ASIOBool isInput;
    long channelNum;
    void* buffers[2];
};
struct ASIODriverInfo {
    long asioVersion;
    long driverVersion;
    char name[32];
    char errorMessage[124];
    void* sysRef;
};
struct AsioTimeInfo {
    double speed;
    ASIOTimeStamp systemTime;
    ASIOSamples samplePosition;
    ASIOSampleRate sampleRate;
    unsigned long flags;
    char reserved[12];
};
struct ASIOTimeCode {
    double speed;
    ASIOSamples timeCodeSamples;
    unsigned long flags;
    char future[64];
};
struct ASIOTime {
    long reserved[4];
    AsioTimeInfo timeInfo;
    ASIOTimeCode timeCode;
};
struct ASIOCallbacks {
    void(DANTE_ASIO_CALL* bufferSwitch)(long doubleBufferIndex, ASIOBool directProcess);
    void(DANTE_ASIO_CALL* sampleRateDidChange)(ASIOSampleRate sRate);
    long(DANTE_ASIO_CALL* asioMessage)(long selector, long value, void* message, double* opt);
    ASIOTime*(DANTE_ASIO_CALL* bufferSwitchTimeInfo)(ASIOTime* params, long doubleBufferIndex, ASIOBool directProcess);
};
struct ASIOInputMonitor {
    long input;
    long output;
    long gain;
    ASIOBool state;
    long pan;
};
struct ASIOChannelControls {
    long channel;
    ASIOBool isInput;
    long gain;
    long meter;
    char future[32];
};
struct ASIOTransportParameters {
    long command;
    ASIOSamples samplePosition;
    long track;
    long trackSwitches[16];
    char future[64];
};
struct ASIOInternalBufferInfo {
    long inputSamples;
    long outputSamples;
};
#pragma pack(pop)

constexpr unsigned long kSystemTimeValid = 1;
constexpr unsigned long kSamplePositionValid = 2;
constexpr unsigned long kSampleRateValid = 4;
constexpr unsigned long kSpeedValid = 8;

enum AsioMessageSelectors : long {
    kAsioSelectorSupported = 1,
    kAsioEngineVersion = 2,
    kAsioResetRequest = 3,
    kAsioBufferSizeChange = 4,
    kAsioResyncRequest = 5,
    kAsioLatenciesChanged = 6,
    kAsioSupportsTimeInfo = 7,
    kAsioSupportsTimeCode = 8,
    kAsioMMCCommand = 9,
    kAsioSupportsInputMonitor = 10,
    kAsioSupportsInputGain = 11,
    kAsioSupportsInputMeter = 12,
    kAsioSupportsOutputGain = 13,
    kAsioSupportsOutputMeter = 14,
    kAsioOverload = 15,
    kAsioNumMessageSelectors = 16
};
enum AsioFutureSelectors : long {
    kAsioEnableTimeCodeRead = 1,
    kAsioDisableTimeCodeRead = 2,
    kAsioSetInputMonitor = 3,
    kAsioTransport = 4,
    kAsioSetInputGain = 5,
    kAsioGetInputMeter = 6,
    kAsioSetOutputGain = 7,
    kAsioGetOutputMeter = 8,
    kAsioCanInputMonitor = 9,
    kAsioCanTimeInfo = 10,
    kAsioCanTimeCode = 11,
    kAsioCanTransport = 12,
    kAsioCanInputGain = 13,
    kAsioCanInputMeter = 14,
    kAsioCanOutputGain = 15,
    kAsioCanOutputMeter = 16,
    kAsioOptionalOne = 17,
    kAsioSetIoFormat = 0x23111961,
    kAsioGetIoFormat = 0x23111983,
    kAsioCanDoIoFormat = 0x23112004,
    kAsioCanReportOverload = 0x24042012,
    kAsioGetInternalBufferSamples = 0x25042012
};
enum ASIOIoFormatType : long {
    kASIOFormatInvalid = -1,
    kASIOPCMFormat = 0,
    kASIODSDFormat = 1
};
#pragma pack(push, 4)
struct ASIOIoFormat {
    ASIOIoFormatType FormatType;
    char future[512 - sizeof(long)];
};
#pragma pack(pop)

// Binary layout of the IASIO vtable (after the three IUnknown slots).
#define DANTE_ASIO_METHODS(X)                                                                          \
    X(init, ASIOBool, (void* sysHandle))                                                                \
    X(getDriverName, void, (char* name))                                                                \
    X(getDriverVersion, long, ())                                                                       \
    X(getErrorMessage, void, (char* string))                                                            \
    X(start, ASIOError, ())                                                                             \
    X(stop, ASIOError, ())                                                                              \
    X(getChannels, ASIOError, (long* numInputChannels, long* numOutputChannels))                        \
    X(getLatencies, ASIOError, (long* inputLatency, long* outputLatency))                               \
    X(getBufferSize, ASIOError,                                                                         \
      (long* minSize, long* maxSize, long* preferredSize, long* granularity))                           \
    X(canSampleRate, ASIOError, (ASIOSampleRate sampleRate))                                            \
    X(getSampleRate, ASIOError, (ASIOSampleRate * currentRate))                                         \
    X(setSampleRate, ASIOError, (ASIOSampleRate sampleRate))                                            \
    X(getClockSources, ASIOError, (ASIOClockSource * clocks, long* numSources))                         \
    X(setClockSource, ASIOError, (long reference))                                                      \
    X(getSamplePosition, ASIOError, (ASIOSamples * sPos, ASIOTimeStamp* tStamp))                        \
    X(getChannelInfo, ASIOError, (ASIOChannelInfo * info))                                              \
    X(createBuffers, ASIOError,                                                                         \
      (ASIOBufferInfo * bufferInfos, long numChannels, long bufferSize, ASIOCallbacks * callbacks))     \
    X(disposeBuffers, ASIOError, ())                                                                    \
    X(controlPanel, ASIOError, ())                                                                      \
    X(future, ASIOError, (long selector, void* opt))                                                    \
    X(outputReady, ASIOError, ())

struct IASIO : public IUnknown {
#define DANTE_ASIO_DECLARE(name, ret, args) virtual ret DANTE_ASIO_CALL name args = 0;
    DANTE_ASIO_METHODS(DANTE_ASIO_DECLARE)
#undef DANTE_ASIO_DECLARE
};

static_assert(sizeof(ASIOBufferInfo) == 24, "ASIOBufferInfo must stay 4-byte packed");
static_assert(sizeof(ASIOChannelInfo) == 52, "ASIOChannelInfo must stay 4-byte packed");
static_assert(sizeof(ASIOClockSource) == 48, "ASIOClockSource must stay 4-byte packed");
static_assert(sizeof(ASIODriverInfo) == 172, "ASIODriverInfo layout");
static_assert(sizeof(ASIOTime) == 148, "ASIOTime layout");
static_assert(sizeof(ASIOCallbacks) == 4 * sizeof(void*), "ASIOCallbacks is four pointers");

} // namespace dante_asio_abi
