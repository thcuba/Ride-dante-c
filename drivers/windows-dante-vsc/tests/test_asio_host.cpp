// Host-side integration test: loads dante_vsc_asio.dll the way an ASIO host does
// (DllGetClassObject + IClassFactory + COM-identical vtable) and drives a full session.
#include "../include/asio_abi.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>

using namespace dante_asio_abi;

static int g_failures = 0;
#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) {                                                   \
            std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            ++g_failures;                                                \
        }                                                                \
    } while (0)

static long sample_bytes(ASIOSampleType type) {
    switch (type) {
    case ASIOSTInt16LSB: return 2;
    case ASIOSTInt24LSB: return 3;
    case ASIOSTInt32LSB:
    case ASIOSTFloat32LSB: return 4;
    default: return 0;
    }
}

// Writes/reads a sample in the layout the driver declared via getChannelInfo().type.
// A host that ignored the declared format and always used 4-byte floats would overflow
// the buffer when the bridge config selects 16/24-bit PCM.
static void write_sample(ASIOSampleType type, void* buffer, long frame, float value) {
    uint8_t* dst = static_cast<uint8_t*>(buffer) + static_cast<size_t>(frame) * static_cast<size_t>(sample_bytes(type));
    switch (type) {
    case ASIOSTInt16LSB: {
        int16_t v = static_cast<int16_t>(std::lround(static_cast<double>(value) * 32768.0));
        std::memcpy(dst, &v, sizeof(v));
        break;
    }
    case ASIOSTInt24LSB: {
        int32_t v = static_cast<int32_t>(std::lround(static_cast<double>(value) * 8388608.0));
        dst[0] = static_cast<uint8_t>(v & 0xff);
        dst[1] = static_cast<uint8_t>((v >> 8) & 0xff);
        dst[2] = static_cast<uint8_t>((v >> 16) & 0xff);
        break;
    }
    case ASIOSTInt32LSB: {
        int32_t v = static_cast<int32_t>(std::lround(static_cast<double>(value) * 2147483648.0));
        std::memcpy(dst, &v, sizeof(v));
        break;
    }
    case ASIOSTFloat32LSB:
        std::memcpy(dst, &value, sizeof(value));
        break;
    default: break;
    }
}

static float read_sample(ASIOSampleType type, const void* buffer, long frame) {
    const uint8_t* src = static_cast<const uint8_t*>(buffer) + static_cast<size_t>(frame) * static_cast<size_t>(sample_bytes(type));
    switch (type) {
    case ASIOSTInt16LSB: {
        int16_t v = 0;
        std::memcpy(&v, src, sizeof(v));
        return static_cast<float>(v) / 32768.0f;
    }
    case ASIOSTInt24LSB: {
        int32_t v = static_cast<int32_t>(src[0]) | (static_cast<int32_t>(src[1]) << 8) |
                    (static_cast<int32_t>(static_cast<int8_t>(src[2])) << 16);
        return static_cast<float>(v) / 8388608.0f;
    }
    case ASIOSTInt32LSB: {
        int32_t v = 0;
        std::memcpy(&v, src, sizeof(v));
        return static_cast<float>(static_cast<double>(v) / 2147483648.0);
    }
    case ASIOSTFloat32LSB: {
        float v = 0.0f;
        std::memcpy(&v, src, sizeof(v));
        return v;
    }
    default: return 0.0f;
    }
}

struct Session {
    std::atomic<int> switches{0};
    std::atomic<int> bad_index{0};
    std::atomic<int> non_block_position{0};
    std::atomic<int> saw_signal{0};
    std::atomic<int> time_info_calls{0};
    std::atomic<int> direct_or_bad_flags{0};
    std::atomic<int> unsupported_format{0};
    long buffer_size = 0;
    ASIOSampleType sample_type = ASIOSTInt32LSB;
    ASIOBufferInfo* infos = nullptr;
    long num_channels = 0;
    long channels_expected = 2;
};

static Session* g_session = nullptr;

static void DANTE_ASIO_CALL on_buffer_switch(long index, ASIOBool) {
    Session* s = g_session;
    ++s->switches;
    if (index != 0 && index != 1) ++s->bad_index;
    if (sample_bytes(s->sample_type) == 0) {
        ++s->unsupported_format;
        return;
    }
    for (long c = 0; c < s->num_channels; ++c) {
        ASIOBufferInfo& bi = s->infos[c];
        if (bi.isInput) continue;
        for (long f = 0; f < s->buffer_size; ++f) write_sample(s->sample_type, bi.buffers[index], f, 0.25f);
    }
    for (long c = 0; c < s->num_channels; ++c) {
        ASIOBufferInfo& bi = s->infos[c];
        if (!bi.isInput) continue;
        for (long f = 0; f < s->buffer_size; ++f) {
            if (std::fabs(read_sample(s->sample_type, bi.buffers[index], f)) > 0.2f) { s->saw_signal = 1; break; }
        }
    }
    (void)s->channels_expected;
}

static void DANTE_ASIO_CALL on_rate(double) {}
static long DANTE_ASIO_CALL on_message(long selector, long, void*, double*) { return selector == kAsioSupportsTimeInfo ? 1 : 0; }

static ASIOTime* DANTE_ASIO_CALL on_buffer_switch_time(ASIOTime* params, long index, ASIOBool direct) {
    Session* s = g_session;
    ++s->time_info_calls;
    if (params && (params->timeInfo.flags & kSamplePositionValid)) {
        const unsigned long long lo = (static_cast<unsigned long long>(params->timeInfo.samplePosition.hi) << 32) | params->timeInfo.samplePosition.lo;
        if ((lo % static_cast<unsigned long long>(s->buffer_size)) != 0) ++s->non_block_position;
    } else {
        ++s->direct_or_bad_flags;
    }
    if (params && !(params->timeInfo.flags & kSystemTimeValid)) ++s->direct_or_bad_flags;
    if (params && params->timeInfo.sampleRate != 48000.0) ++s->direct_or_bad_flags;
    on_buffer_switch(index, direct);
    return params;
}
typedef HRESULT(STDAPICALLTYPE* PFN_DllGetClassObject)(REFCLSID, REFIID, void**);
typedef HRESULT(STDAPICALLTYPE* PFN_DllCanUnloadNow)();

int main(int argc, char** argv) {
    wchar_t path[MAX_PATH * 2];
    if (argc < 2) {
        GetModuleFileNameW(nullptr, path, MAX_PATH * 2);
        std::wstring p(path);
        p = p.substr(0, p.find_last_of(L"\\/") + 1) + L"dante_vsc_asio.dll";
        wcscpy_s(path, p.c_str());
    } else {
        MultiByteToWideChar(CP_UTF8, 0, argv[1], -1, path, MAX_PATH * 2);
    }
    HMODULE dll = LoadLibraryW(path);
    if (!dll) { std::printf("FAIL cannot load DLL (error %lu)\n", GetLastError()); return 1; }
    auto get_factory = reinterpret_cast<PFN_DllGetClassObject>(GetProcAddress(dll, "DllGetClassObject"));
    auto can_unload = reinterpret_cast<PFN_DllCanUnloadNow>(GetProcAddress(dll, "DllCanUnloadNow"));
    CHECK(get_factory != nullptr);
    CHECK(can_unload != nullptr);
    CHECK(GetProcAddress(dll, "DllRegisterServer") != nullptr);
    CHECK(GetProcAddress(dll, "DllUnregisterServer") != nullptr);
    if (!get_factory || !can_unload) return 1;
    CHECK(can_unload() == S_OK);

    const GUID clsid = {0x23463fa0, 0x3dff, 0x423d, {0xae, 0x86, 0x6f, 0x2e, 0xe4, 0x66, 0x1a, 0x75}};
    IClassFactory* factory = nullptr;
    HRESULT hr = get_factory(clsid, IID_IClassFactory, reinterpret_cast<void**>(&factory));
    CHECK(hr == S_OK && factory != nullptr);
    if (!factory) return 1;
    // Unknown CLSID must be rejected.
    GUID bogus = clsid; bogus.Data4[7] ^= 0xff;
    IClassFactory* none = nullptr;
    CHECK(get_factory(bogus, IID_IClassFactory, reinterpret_cast<void**>(&none)) == CLASS_E_CLASSNOTAVAILABLE);

    IASIO* drv = nullptr;
    hr = factory->CreateInstance(nullptr, clsid, reinterpret_cast<void**>(&drv));
    CHECK(hr == S_OK && drv != nullptr);
    if (!drv) return 1;
    factory->Release();
    CHECK(can_unload() == S_FALSE);

    // Pre-init behaviour.
    char msg[128] = {0};
    drv->getErrorMessage(msg);
    char name[32] = {0};
    drv->getDriverName(name);
    CHECK(std::strcmp(name, "Dante Virtual Soundcard ASIO") == 0);
    CHECK(drv->getDriverVersion() >= 0x00010000L);
    CHECK(drv->init(nullptr) == ASIOFalse);
    CHECK(drv->init(reinterpret_cast<void*>(1)) == ASIOTrue);

    long nin = 0, nout = 0;
    CHECK(drv->getChannels(&nin, &nout) == ASE_OK);
    CHECK(nin == 16 && nout == 16);
    long minS = 0, maxS = 0, pref = 0, gran = 0;
    CHECK(drv->getBufferSize(&minS, &maxS, &pref, &gran) == ASE_OK);
    CHECK(minS == 32 && maxS == 2048 && pref == 512 && gran == -1);
    ASIOSampleRate rate = 0;
    CHECK(drv->getSampleRate(&rate) == ASE_OK && rate == 48000.0);
    CHECK(drv->canSampleRate(48000.0) == ASE_OK);
    CHECK(drv->canSampleRate(44100.0) == ASE_OK);
    CHECK(drv->canSampleRate(12345.0) == ASE_NoClock);
    CHECK(drv->setSampleRate(96000.0) == ASE_OK);
    CHECK(drv->getSampleRate(&rate) == ASE_OK && rate == 96000.0);
    CHECK(drv->setSampleRate(48000.0) == ASE_OK);
    CHECK(drv->setSampleRate(-1.0) == ASE_NoClock);

    long sources = 0;
    CHECK(drv->getClockSources(nullptr, &sources) == ASE_OK && sources == 1);
    ASIOClockSource clk{};
    sources = 1;
    CHECK(drv->getClockSources(&clk, &sources) == ASE_OK);
    CHECK(clk.isCurrentSource == ASIOTrue && clk.index == 0);
    CHECK(drv->setClockSource(0) == ASE_OK);
    CHECK(drv->setClockSource(1) == ASE_InvalidParameter);

    ASIOChannelInfo info{};
    info.isInput = ASIOTrue;
    info.channel = 15;
    CHECK(drv->getChannelInfo(&info) == ASE_OK);
    CHECK(sample_bytes(info.type) > 0 && info.channelGroup == 0 && info.isActive == ASIOFalse);
    CHECK(std::strstr(info.name, "16") != nullptr);
    const ASIOSampleType driver_format = info.type;
    info.channel = 16;
    CHECK(drv->getChannelInfo(&info) == ASE_InvalidParameter);

    // future selectors
    double opt = 0.0;
    CHECK(drv->future(kAsioCanTimeInfo, &opt) == ASE_SUCCESS && opt == 1.0);
    CHECK(drv->future(kAsioCanTimeCode, &opt) == ASE_SUCCESS && opt == 0.0);
    CHECK(drv->future(999999, nullptr) == ASE_InvalidParameter);
    ASIOIoFormat fmt{};
    fmt.FormatType = kASIOPCMFormat;
    CHECK(drv->future(kAsioGetIoFormat, &fmt) == ASE_OK && fmt.FormatType == kASIOPCMFormat);
    fmt.FormatType = kASIODSDFormat;
    CHECK(drv->future(kAsioSetIoFormat, &fmt) == ASE_InvalidParameter);
    CHECK(drv->future(kAsioSetIoFormat, &fmt) == ASE_InvalidParameter); // still not prepared but unsupported

    // State machine validation.
    CHECK(drv->disposeBuffers() == ASE_InvalidMode);
    CHECK(drv->stop() == ASE_InvalidMode);
    CHECK(drv->outputReady() == ASE_NotPresent);
    CHECK(drv->controlPanel() == ASE_NotPresent);

    // Buffer creation with partial channel selection: in 0, in 3, out 0, out 1.
    ASIOBufferInfo infos[4]{};
    infos[0].isInput = ASIOTrue; infos[0].channelNum = 0;
    infos[1].isInput = ASIOTrue; infos[1].channelNum = 3;
    infos[2].isInput = ASIOFalse; infos[2].channelNum = 0;
    infos[3].isInput = ASIOFalse; infos[3].channelNum = 1;
    ASIOCallbacks cbs{};
    cbs.bufferSwitch = &on_buffer_switch;
    cbs.sampleRateDidChange = &on_rate;
    cbs.asioMessage = &on_message;
    cbs.bufferSwitchTimeInfo = &on_buffer_switch_time;

    CHECK(drv->createBuffers(infos, 4, 48, &cbs) == ASE_InvalidMode);   // not a power of two
    CHECK(drv->createBuffers(infos, 4, 4096, &cbs) == ASE_InvalidMode); // too large
    // Failed createBuffers must not prepare the driver, so a rate change is still allowed here.
        CHECK(drv->setSampleRate(96000.0) == ASE_OK);
        CHECK(drv->setSampleRate(48000.0) == ASE_OK);
    CHECK(drv->createBuffers(infos, 4, 128, &cbs) == ASE_OK);
        CHECK(drv->setSampleRate(96000.0) == ASE_InvalidMode); // prepared state locks rate
        CHECK(drv->future(kAsioSetIoFormat, &fmt) == ASE_InvalidMode); // format change also locked
        // After successful createBuffers only enabled channels report active.
        info.isInput = ASIOTrue; info.channel = 0;
        CHECK(drv->getChannelInfo(&info) == ASE_OK && info.isActive == ASIOTrue);
        info.isInput = ASIOTrue; info.channel = 1;
        CHECK(drv->getChannelInfo(&info) == ASE_OK && info.isActive == ASIOFalse);
        info.isInput = ASIOTrue; info.channel = 3;
        CHECK(drv->getChannelInfo(&info) == ASE_OK && info.isActive == ASIOTrue);
        info.isInput = ASIOFalse; info.channel = 1;
        CHECK(drv->getChannelInfo(&info) == ASE_OK && info.isActive == ASIOTrue);
        info.isInput = ASIOFalse; info.channel = 2;
        CHECK(drv->getChannelInfo(&info) == ASE_OK && info.isActive == ASIOFalse);
    for (int i = 0; i < 4; ++i) {
        CHECK(infos[i].buffers[0] != nullptr && infos[i].buffers[1] != nullptr);
        CHECK(infos[i].buffers[1] == static_cast<uint8_t*>(infos[i].buffers[0]) + 128 * sample_bytes(driver_format));
        CHECK((reinterpret_cast<uintptr_t>(infos[i].buffers[0]) % 64) == 0);
    }
    CHECK(drv->createBuffers(infos, 4, 128, &cbs) == ASE_InvalidMode); // already prepared
    info.isInput = ASIOTrue; info.channel = 16;
        CHECK(drv->getChannelInfo(&info) == ASE_InvalidParameter); // still out of range
    info.isInput = ASIOFalse; info.channel = 1;
    CHECK(drv->getChannelInfo(&info) == ASE_OK);
    CHECK(drv->getChannelInfo(&info) == ASE_OK);
    CHECK(drv->getLatencies(nullptr, nullptr) == ASE_InvalidParameter);

    Session session;
    session.buffer_size = 128;
    session.sample_type = driver_format;
    session.infos = infos;
    session.num_channels = 4;
    g_session = &session;
    CHECK(drv->start() == ASE_OK);
    CHECK(drv->start() == ASE_InvalidMode);
    long latIn = 0, latOut = 0;
    CHECK(drv->getLatencies(&latIn, &latOut) == ASE_OK && latIn == 128 && latOut == 128);

    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (session.switches.load() < 40 && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK(session.switches.load() >= 40);
    CHECK(session.bad_index.load() == 0);
    CHECK(session.non_block_position.load() == 0);
    CHECK(session.direct_or_bad_flags.load() == 0);
    CHECK(session.time_info_calls.load() >= 40);
    CHECK(session.unsupported_format.load() == 0);
    CHECK(session.saw_signal.load() == 1); // loopback echo of our 0.25 render level

    ASIOSamples sp{}; ASIOTimeStamp ts{};
    CHECK(drv->getSamplePosition(&sp, &ts) == ASE_OK);
    uint64_t pos = (static_cast<uint64_t>(sp.hi) << 32) | sp.lo;
    CHECK(pos >= 40ULL * 128ULL);
    CHECK((pos % 128ULL) == 0);
    CHECK(((static_cast<uint64_t>(ts.hi) << 32) | ts.lo) > 0);

    CHECK(drv->stop() == ASE_OK);
    int after_stop = session.switches.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    CHECK(session.switches.load() == after_stop); // no callbacks after stop returns
    CHECK((pos % 128) == 0);

    CHECK(drv->disposeBuffers() == ASE_OK);
    CHECK(drv->disposeBuffers() == ASE_InvalidMode);

    // Restart with a partial output-only selection and buffer size 512.
    ASIOBufferInfo outonly[1]{};
    outonly[0].isInput = ASIOFalse; outonly[0].channelNum = 7;
    session.switches = 0;
    session.infos = outonly;
    session.num_channels = 1;
    session.buffer_size = 512;
    session.saw_signal = 0;
    CHECK(drv->createBuffers(outonly, 1, 512, &cbs) == ASE_OK);
    CHECK(drv->start() == ASE_OK);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    CHECK(session.switches.load() >= 4);
    CHECK(drv->stop() == ASE_OK);
    ASIOSamples restart_sp{}; ASIOTimeStamp restart_ts{};
    CHECK(drv->getSamplePosition(&restart_sp, &restart_ts) == ASE_OK);
    CHECK(restart_sp.hi == 0 && (restart_sp.lo % 512) == 0);
    CHECK(drv->disposeBuffers() == ASE_OK);

    // Duplicate / out-of-range channels rejected.
    ASIOBufferInfo dup[2]{};
    dup[0].isInput = ASIOFalse; dup[0].channelNum = 2;
    dup[1].isInput = ASIOFalse; dup[1].channelNum = 2;
    CHECK(drv->createBuffers(dup, 2, 64, &cbs) == ASE_InvalidParameter);
    dup[1].channelNum = 16;
    CHECK(drv->createBuffers(dup, 2, 64, &cbs) == ASE_InvalidParameter);

    ULONG refs = drv->Release();
    CHECK(refs == 0);
    CHECK(can_unload() == S_OK);
    FreeLibrary(dll);

    if (g_failures == 0) std::printf("asio_host: all tests passed (%d callbacks in first session)\n", after_stop);
    else std::printf("asio_host: %d failure(s)\n", g_failures);
    return g_failures == 0 ? 0 : 1;
}