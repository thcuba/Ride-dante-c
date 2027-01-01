// User-mode ASIO 2.3 driver DLL for the Dante Virtual Soundcard external module.
// Clean-room implementation of the public ASIO binary interface, backed by the shared audio core.
#include "../../include/asio_abi.h"
#include "asio_backend.h"

#include <mmsystem.h>
#include <windows.h>
#include <process.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace dante_asio_abi;

// {23463FA0-3DFF-423D-AE86-6F2EE4661A75}
static const GUID CLSID_DanteAsioDriver = {0x23463fa0, 0x3dff, 0x423d, {0xae, 0x86, 0x6f, 0x2e, 0xe4, 0x66, 0x1a, 0x75}};
static const wchar_t kRegName[] = L"Dante Virtual Soundcard ASIO";
static const wchar_t kDescription[] = L"Dante Virtual Soundcard ASIO (external module)";

namespace {

constexpr char kDriverName[] = "Dante Virtual Soundcard ASIO";
constexpr long kDriverVersion = 0x00010000L;
constexpr long kAsioVersion = 2;

std::atomic<long> g_live_objects{0};
HMODULE g_module = nullptr;

void copy_name(char* dst, size_t dst_size, const std::string& src) {
    if (!dst || dst_size == 0) return;
    size_t n = std::min(src.size(), dst_size - 1);
    std::memcpy(dst, src.data(), n);
    dst[n] = '\0';
}

dante_vsc::PcmFormat format_from_env() {
    std::string v;
    if (!dante_vsc::read_bridge_setting("DANTE_ASIO_FORMAT", v) || v.empty()) return dante_vsc::PcmFormat::Int32;
    for (char& c : v) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    if (v == "int16") return dante_vsc::PcmFormat::Int16;
    if (v == "int24") return dante_vsc::PcmFormat::Int24;
    if (v == "int32") return dante_vsc::PcmFormat::Int32;
    if (v == "float32") return dante_vsc::PcmFormat::Float32;
    return dante_vsc::PcmFormat::Int32;
}

long preferred_buffer_size() {
    std::string v;
    if (!dante_vsc::read_bridge_setting("DANTE_ASIO_BUFFER_SIZE", v)) return 512;
    char* end = nullptr;
    unsigned long n = std::strtoul(v.c_str(), &end, 10);
    if (end && *end == '\0' && n >= dante_vsc::kMinBufferFrames && n <= dante_vsc::kMaxBufferFrames &&
        (n & (n - 1)) == 0) {
        return static_cast<long>(n);
    }
    return 512;
}

class DanteAsioDriver final : public IASIO {
public:
    DanteAsioDriver() {
        g_live_objects.fetch_add(1, std::memory_order_relaxed);
        format_ = format_from_env();
        dante_vsc::BackendConfig defaults;
        std::string ignored;
        dante_vsc::backend_config_from_env(defaults, ignored);
        in_channels_ = defaults.input_channels;
        out_channels_ = defaults.output_channels;
        sample_rate_ = defaults.sample_rate;
        for (uint32_t i = 0; i < dante_vsc::kMaxChannels; ++i) {
            char name[32];
            std::snprintf(name, sizeof(name), "%s %02u", "Dante In", i + 1);
            in_names_.emplace_back(name);
            std::snprintf(name, sizeof(name), "%s %02u", "Dante Out", i + 1);
            out_names_.emplace_back(name);
        }
    }

    ~DanteAsioDriver() {
        stop_and_join();
        free_buffers();
        g_live_objects.fetch_sub(1, std::memory_order_relaxed);
    }

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == CLSID_DanteAsioDriver) {
            *ppv = static_cast<IASIO*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(refs_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = static_cast<ULONG>(refs_.fetch_sub(1) - 1);
        if (n == 0) delete this;
        return n;
    }

    // IASIO
    ASIOBool DANTE_ASIO_CALL init(void* sysHandle) override {
        std::lock_guard<std::mutex> lk(api_mutex_);
        if (sysHandle == nullptr) return ASIOFalse;
        if (prepared_ || running_) return ASIOFalse;
        sys_ref_ = sysHandle;
        initialized_ = true;
        return ASIOTrue;
    }

    void DANTE_ASIO_CALL getDriverName(char* name) override { copy_name(name, 32, kDriverName); }

    long DANTE_ASIO_CALL getDriverVersion() override { return kDriverVersion; }

    void DANTE_ASIO_CALL getErrorMessage(char* string) override {
        std::lock_guard<std::mutex> lk(error_mutex_);
        copy_name(string, 124, last_error_);
    }

    ASIOError DANTE_ASIO_CALL start() override {
        std::lock_guard<std::mutex> control_lk(control_mutex_);
        std::unique_lock<std::mutex> lk(api_mutex_);
        if (!prepared_) return set_error_locked("start() without createBuffers()", ASE_InvalidMode);
        if (running_) return set_error_locked("driver already started", ASE_InvalidMode);

        std::string error;
        dante_vsc::BackendConfig cfg;
        cfg.input_channels = in_channels_;
        cfg.output_channels = out_channels_;
        cfg.sample_rate = sample_rate_;
        cfg.block_frames = buffer_frames_;
        std::string kind = dante_vsc::backend_config_from_env(cfg, error);
        if (!error.empty()) return set_error_locked(error, ASE_HWMalfunction);
        std::unique_ptr<dante_vsc::AudioBackend> backend;
        if (kind == "loopback") backend = dante_vsc::create_loopback_backend();
        else if (kind == "dante") backend = dante_vsc::create_dante_backend();
        else backend = dante_vsc::create_aes67_backend();
        if (!backend->start(cfg, error)) return set_error_locked(error, ASE_HWMalfunction);

        backend_ = std::move(backend);
        backend_channels_ = std::max(in_channels_, out_channels_);
        decoded_.assign(static_cast<size_t>(std::max<uint32_t>(buffer_frames_, 1)) *
                            std::max<uint32_t>(backend_channels_, 1) * 4,
                        0);
        interleaved_.assign(static_cast<size_t>(std::max<uint32_t>(buffer_frames_, 1)) *
                                std::max<uint32_t>(backend_channels_, 1),
                            0.0f);
        status_ = Status::Stopped;
        last_error_.clear();
        prepare_time_info(0, now_ns());
        running_.store(true, std::memory_order_release);
        stream_thread_ = std::thread([this] { stream_loop(); });
        return ASE_OK;
    }

    ASIOError DANTE_ASIO_CALL stop() override {
        std::lock_guard<std::mutex> control_lk(control_mutex_);
        stop_and_join();
        std::lock_guard<std::mutex> lk(api_mutex_);
        if (!prepared_) return set_error_locked("stop() without buffers", ASE_InvalidMode);
        return ASE_OK;
    }

    ASIOError DANTE_ASIO_CALL getChannels(long* numInputChannels, long* numOutputChannels) override {
        if (!numInputChannels || !numOutputChannels) return ASE_InvalidParameter;
        *numInputChannels = static_cast<long>(in_channels_);
        *numOutputChannels = static_cast<long>(out_channels_);
        return ASE_OK;
    }

    ASIOError DANTE_ASIO_CALL getLatencies(long* inputLatency, long* outputLatency) override {
        if (!inputLatency || !outputLatency) return ASE_InvalidParameter;
        *inputLatency = prepared_ ? static_cast<long>(buffer_frames_) : 0;
        *outputLatency = prepared_ ? static_cast<long>(buffer_frames_) : 0;
        return ASE_OK;
    }

    ASIOError DANTE_ASIO_CALL getBufferSize(long* minSize, long* maxSize, long* preferredSize,
                                            long* granularity) override {
        if (!minSize || !maxSize || !preferredSize || !granularity) return ASE_InvalidParameter;
        *minSize = static_cast<long>(dante_vsc::kMinBufferFrames);
        *maxSize = static_cast<long>(dante_vsc::kMaxBufferFrames);
        *preferredSize = preferred_buffer_size();
        *granularity = -1; // powers of two
        return ASE_OK;
    }

    ASIOError DANTE_ASIO_CALL canSampleRate(ASIOSampleRate rate) override {
        return dante_vsc::is_valid_sample_rate(rate) ? ASE_OK : ASE_NoClock;
    }

    ASIOError DANTE_ASIO_CALL getSampleRate(ASIOSampleRate* currentRate) override {
        if (!currentRate) return ASE_InvalidParameter;
        *currentRate = sample_rate_;
        return ASE_OK;
    }

    ASIOError DANTE_ASIO_CALL setSampleRate(ASIOSampleRate rate) override {
        std::lock_guard<std::mutex> lk(api_mutex_);
        if (prepared_) return set_error_locked("cannot change sample rate while buffers are prepared",
                                               ASE_InvalidMode);
        if (!dante_vsc::is_valid_sample_rate(rate)) return set_error_locked("unsupported sample rate", ASE_NoClock);
        sample_rate_ = rate;
        return ASE_OK;
    }

    ASIOError DANTE_ASIO_CALL getClockSources(ASIOClockSource* clocks, long* numSources) override {
        if (!numSources) return ASE_InvalidParameter;
        const long available = 1;
        if (!clocks) {
            *numSources = available;
            return ASE_OK;
        }
        if (*numSources < available) return ASE_InvalidParameter;
        std::memset(clocks, 0, sizeof(ASIOClockSource));
        clocks[0].index = 0;
        clocks[0].associatedChannel = -1;
        clocks[0].associatedGroup = -1;
        clocks[0].isCurrentSource = ASIOTrue;
        copy_name(clocks[0].name, sizeof(clocks[0].name), "Dante internal (host timer)");
        *numSources = available;
        return ASE_OK;
    }

    ASIOError DANTE_ASIO_CALL setClockSource(long reference) override {
        return reference == 0 ? ASE_OK : ASE_InvalidParameter;
    }

    ASIOError DANTE_ASIO_CALL getSamplePosition(ASIOSamples* sPos, ASIOTimeStamp* tStamp) override {
        if (!sPos || !tStamp) return ASE_InvalidParameter;
        uint64_t pos = position_.load(std::memory_order_acquire);
        uint64_t ts = timestamp_ns_.load(std::memory_order_acquire);
        sPos->lo = static_cast<unsigned long>(pos & 0xffffffffULL);
        sPos->hi = static_cast<unsigned long>(pos >> 32);
        tStamp->lo = static_cast<unsigned long>(ts & 0xffffffffULL);
        tStamp->hi = static_cast<unsigned long>(ts >> 32);
        return ASE_OK;
    }

    ASIOError DANTE_ASIO_CALL getChannelInfo(ASIOChannelInfo* info) override {
        if (!info) return ASE_InvalidParameter;
        const bool is_input = info->isInput != ASIOFalse;
        const uint32_t total = is_input ? in_channels_ : out_channels_;
        if (info->channel < 0 || static_cast<uint32_t>(info->channel) >= total) return ASE_InvalidParameter;
        const bool active = active_in_.load(std::memory_order_relaxed);
        info->isActive = ASIOFalse;
        if (prepared_) {
            const std::vector<uint8_t>& mask = is_input ? enabled_in_ : enabled_out_;
            if (static_cast<size_t>(info->channel) < mask.size() && mask[static_cast<size_t>(info->channel)])
                info->isActive = (is_input ? active_in_ : active_out_).load(std::memory_order_relaxed) ? ASIOTrue
                                                                                                     : ASIOFalse;
        }
        info->channelGroup = 0;
        info->type = static_cast<ASIOSampleType>(to_asio_format(format_));
        std::string name = (is_input ? in_names_ : out_names_)[static_cast<size_t>(info->channel)];
        copy_name(info->name, sizeof(info->name), name);
        return ASE_OK;
    }

    ASIOError DANTE_ASIO_CALL createBuffers(ASIOBufferInfo* infos, long numChannels, long bufferSize,
                                            ASIOCallbacks* callbacks) override {
        std::lock_guard<std::mutex> lk(api_mutex_);
        if (prepared_ || running_) return set_error_locked("buffers already created", ASE_InvalidMode);
        if (!infos || !callbacks || numChannels <= 0) return set_error_locked("invalid createBuffers arguments", ASE_InvalidParameter);
        if (!dante_vsc::is_valid_buffer_size(bufferSize))
            return set_error_locked("buffer size must be a power of two between 32 and 2048", ASE_InvalidMode);

        const uint32_t bps = dante_vsc::bytes_per_sample(format_);
                std::vector<uint8_t> seen_in(in_channels_, 0);
                std::vector<uint8_t> seen_out(out_channels_, 0);
                enabled_in_.assign(in_channels_, 0);
        enabled_out_.assign(out_channels_, 0);
                std::vector<BufferSlot> slots;
                slots.reserve(static_cast<size_t>(numChannels));
        bool has_in = false, has_out = false;
                const size_t block = static_cast<size_t>(bufferSize) * bps;
        for (long i = 0; i < numChannels; ++i) {
            const bool is_input = infos[i].isInput != ASIOFalse;
            const long ch = infos[i].channelNum;
            const uint32_t total = is_input ? in_channels_ : out_channels_;
            if (ch < 0 || static_cast<uint32_t>(ch) >= total) {
                free_slots(slots);
                return set_error_locked("channel number out of range", ASE_InvalidParameter);
            }
                    std::vector<uint8_t>& seen = is_input ? seen_in : seen_out;
                    if (seen[static_cast<size_t>(ch)]) {
                free_slots(slots);
                        return set_error_locked("duplicate channel in createBuffers", ASE_InvalidParameter);
            }
                    seen[static_cast<size_t>(ch)] = 1;
            void* mem = _aligned_malloc(block * 2 + 64, 64);
            if (!mem) {
                free_slots(slots);
                return set_error_locked("out of memory allocating ASIO buffers", ASE_NoMemory);
            }
            std::memset(mem, 0, block * 2);
            BufferSlot slot;
            slot.is_input = is_input;
            slot.channel = static_cast<uint32_t>(ch);
            slot.base = mem;
            slot.buffer[0] = static_cast<uint8_t*>(mem);
            slot.buffer[1] = static_cast<uint8_t*>(mem) + block;
            slots.push_back(slot);
            has_in |= is_input;
            has_out |= !is_input;
        }
                for (const auto& s : slots) {
                    if (s.is_input) enabled_in_[s.channel] = 1;
                    else enabled_out_[s.channel] = 1;
                }
        active_in_.store(has_in ? 1 : 0, std::memory_order_relaxed);
        active_out_.store(has_out ? 1 : 0, std::memory_order_relaxed);
                slot_storage_ = std::move(slots);
        slots_.clear();
                slots_.reserve(slot_storage_.size());
                for (size_t i = 0; i < slot_storage_.size(); ++i) {
                    BufferSlot& s = slot_storage_[i];
            infos[i].buffers[0] = s.buffer[0];
            infos[i].buffers[1] = s.buffer[1];
            slots_.push_back(SlotView{s.is_input, s.channel, s.buffer[0], s.buffer[1]});
        }
        buffer_frames_ = static_cast<uint32_t>(bufferSize);
                buffer_bytes_ = block;
        callbacks_ = *callbacks;
        prepared_ = true;
        callback_index_.store(0, std::memory_order_relaxed);
        position_.store(0, std::memory_order_release);
        timestamp_ns_.store(0, std::memory_order_release);
        return ASE_OK;
    }

    ASIOError DANTE_ASIO_CALL disposeBuffers() override {
        std::lock_guard<std::mutex> control_lk(control_mutex_);
        stop_and_join();
        std::lock_guard<std::mutex> lk(api_mutex_);
        if (!prepared_) return ASE_InvalidMode;
        active_in_.store(0, std::memory_order_relaxed);
        active_out_.store(0, std::memory_order_relaxed);
        enabled_in_.clear();
        enabled_out_.clear();
        free_buffers_locked();
        return ASE_OK;
    }

    ASIOError DANTE_ASIO_CALL controlPanel() override { return ASE_NotPresent; }

    ASIOError DANTE_ASIO_CALL future(long selector, void* opt) override {
        switch (selector) {
        case kAsioCanTimeInfo:
            if (opt) *static_cast<double*>(opt) = 1.0;
            return ASE_SUCCESS;
        case kAsioCanTimeCode:
            if (opt) *static_cast<double*>(opt) = 0.0;
            return ASE_SUCCESS;
        case kAsioCanTransport:
            if (opt) *static_cast<double*>(opt) = 0.0;
            return ASE_SUCCESS;
        case kAsioCanInputMonitor:
            if (opt) *static_cast<double*>(opt) = 0.0;
            return ASE_SUCCESS;
        case kAsioCanInputGain:
        case kAsioCanInputMeter:
        case kAsioCanOutputGain:
        case kAsioCanOutputMeter:
            if (opt) *static_cast<double*>(opt) = 0.0;
            return ASE_SUCCESS;
        case kAsioCanReportOverload:
            if (opt) *static_cast<double*>(opt) = 0.0;
            return ASE_SUCCESS;
        case kAsioCanDoIoFormat: {
            if (!opt) return ASE_InvalidParameter;
            auto* f = static_cast<ASIOIoFormat*>(opt);
            return f->FormatType == kASIOPCMFormat ? ASE_OK : ASE_InvalidParameter;
        }
        case kAsioGetIoFormat: {
            if (!opt) return ASE_InvalidParameter;
            auto* f = static_cast<ASIOIoFormat*>(opt);
            std::memset(f, 0, sizeof(*f));
            f->FormatType = kASIOPCMFormat;
            return ASE_OK;
        }
        case kAsioSetIoFormat: {
            if (!opt) return ASE_InvalidParameter;
            auto* f = static_cast<ASIOIoFormat*>(opt);
            std::lock_guard<std::mutex> lk(api_mutex_);
            if (prepared_) return ASE_InvalidMode;
            return f->FormatType == kASIOPCMFormat ? ASE_OK : ASE_InvalidParameter;
        }
        case kAsioGetInternalBufferSamples: {
            if (!opt) return ASE_InvalidParameter;
            auto* info = static_cast<ASIOInternalBufferInfo*>(opt);
            info->inputSamples = static_cast<long>(buffer_frames_);
            info->outputSamples = static_cast<long>(buffer_frames_);
            return ASE_OK;
        }
        default:
            return ASE_InvalidParameter;
        }
    }

    ASIOError DANTE_ASIO_CALL outputReady() override { return ASE_NotPresent; }

private:
    enum class Status { Stopped, Running };

    struct BufferSlot {
        bool is_input = false;
        uint32_t channel = 0;
        void* base = nullptr;
        uint8_t* buffer[2] = {nullptr, nullptr};
    };
    struct SlotView {
        bool is_input;
        uint32_t channel;
        uint8_t* buffer[2];
    };

    static long to_asio_format(dante_vsc::PcmFormat f) {
        switch (f) {
        case dante_vsc::PcmFormat::Int16: return ASIOSTInt16LSB;
        case dante_vsc::PcmFormat::Int24: return ASIOSTInt24LSB;
        case dante_vsc::PcmFormat::Int32: return ASIOSTInt32LSB;
        case dante_vsc::PcmFormat::Float32: return ASIOSTFloat32LSB;
        }
        return ASIOSTInt32LSB;
    }

    ASIOError set_error_locked(const std::string& msg, ASIOError code) {
        std::lock_guard<std::mutex> lk(error_mutex_);
        last_error_ = msg;
        return code;
    }

    void free_slots(std::vector<BufferSlot>& slots) {
        for (auto& s : slots) {
            if (s.base) _aligned_free(s.base);
            s.base = nullptr;
        }
    }

    void free_buffers_locked() {
        free_slots(slot_storage_);
        slot_storage_.clear();
        slots_.clear();
        prepared_ = false;
        callbacks_ = {};
        buffer_frames_ = 0;
        buffer_bytes_ = 0;
    }

    void free_buffers() {
        std::lock_guard<std::mutex> lk(api_mutex_);
        free_buffers_locked();
    }

    void stop_and_join() {
        running_.store(false, std::memory_order_release);
        if (stream_thread_.joinable()) stream_thread_.join();
        if (backend_) {
            backend_->stop();
            backend_.reset();
        }
        status_ = Status::Stopped;
    }

    static uint64_t now_ns() {
        static const uint64_t freq = [] {
            LARGE_INTEGER f;
            QueryPerformanceFrequency(&f);
            return static_cast<uint64_t>(f.QuadPart);
        }();
        LARGE_INTEGER c;
        QueryPerformanceCounter(&c);
        uint64_t s = static_cast<uint64_t>(c.QuadPart);
        uint64_t sec = s / freq;
        uint64_t rem = s % freq;
        return sec * 1000000000ULL + (rem * 1000000000ULL) / freq;
    }

    void prepare_time_info(uint64_t sample_pos, uint64_t ts_ns) {
        std::memset(&time_info_, 0, sizeof(time_info_));
        time_info_.timeInfo.speed = 1.0;
        time_info_.timeInfo.systemTime.lo = static_cast<unsigned long>(ts_ns & 0xffffffffULL);
        time_info_.timeInfo.systemTime.hi = static_cast<unsigned long>(ts_ns >> 32);
        time_info_.timeInfo.samplePosition.lo = static_cast<unsigned long>(sample_pos & 0xffffffffULL);
        time_info_.timeInfo.samplePosition.hi = static_cast<unsigned long>(sample_pos >> 32);
        time_info_.timeInfo.sampleRate = sample_rate_;
        time_info_.timeInfo.flags = kSystemTimeValid | kSamplePositionValid | kSampleRateValid | kSpeedValid;
        time_info_.timeCode.timeCodeSamples = time_info_.timeInfo.samplePosition;
        time_info_.timeCode.flags = 0;
    }

    // Mix one block of ASIO double-buffer `index` into the planar core layout.
    void gather_outputs(long index) {
        const size_t frames = buffer_frames_;
        const uint32_t chans = std::max<uint32_t>(out_channels_, 1);
        std::fill(interleaved_.begin(), interleaved_.begin() + static_cast<ptrdiff_t>(frames * chans), 0.0f);
        for (const auto& s : slots_) {
            if (s.is_input || s.channel >= out_channels_) continue;
            dante_vsc::decode_interleaved(format_, s.buffer[index], frames, decoded_.data());
            for (size_t f = 0; f < frames; ++f)
                interleaved_[f * chans + s.channel] = decoded_[f];
        }
    }

    void scatter_inputs(long index) {
        const size_t frames = buffer_frames_;
        for (const auto& s : slots_) {
            if (!s.is_input || s.channel >= in_channels_) continue;
            std::memset(s.buffer[index], 0, buffer_bytes_);
        }
        if (in_channels_ == 0) return;
        const uint32_t chans = std::max<uint32_t>(in_channels_, 1);
        uint32_t got = backend_->read_input(interleaved_.data(), static_cast<uint32_t>(frames));
        for (const auto& s : slots_) {
            if (!s.is_input || s.channel >= in_channels_) continue;
            for (size_t f = 0; f < frames; ++f) decoded_[f] = f < got ? interleaved_[f * chans + s.channel] : 0.0f;
            dante_vsc::encode_interleaved(format_, decoded_.data(), frames, s.buffer[index]);
        }
    }

    void stream_loop() {
        timeBeginPeriod(1);
        const uint64_t period_ns = static_cast<uint64_t>(std::llround(1e9 * static_cast<double>(buffer_frames_) / sample_rate_));
        const uint64_t start_ns = now_ns();
        uint64_t next_deadline = start_ns;
        uint64_t samples_emitted = 0;
        long index = 0;
        bool first = true;
        while (running_.load(std::memory_order_acquire)) {
            // Sleep until deadline with sub-millisecond precision.
            for (;;) {
                uint64_t now = now_ns();
                if (now >= next_deadline) break;
                uint64_t remain = next_deadline - now;
                if (remain > 2000000ULL) std::this_thread::sleep_for(std::chrono::microseconds((remain - 1000000ULL) / 1000ULL));
                else if (remain > 500000ULL) std::this_thread::sleep_for(std::chrono::microseconds(remain / 2000ULL));
                else if (remain > 50000ULL) SwitchToThread();
                else YieldProcessor();
                if (!running_.load(std::memory_order_acquire)) break;
            }
            if (!running_.load(std::memory_order_acquire)) break;

            const uint64_t block_time_ns = now_ns();
            if (!first) {
                // Transmit the block the host filled during the previous callback.
                gather_outputs(index ^ 1);
                if (out_channels_) backend_->write_output(interleaved_.data(), buffer_frames_);
            }
            scatter_inputs(index);
            prepare_time_info(samples_emitted, block_time_ns);
            timestamp_ns_.store(block_time_ns, std::memory_order_release);
            position_.store(samples_emitted, std::memory_order_release);
            callback_index_.store(index, std::memory_order_release);
            first = false;

            // Invoke host callback with no mutex held.
            if (callbacks_.asioMessage && callbacks_.asioMessage(kAsioSupportsTimeInfo, 0, nullptr, nullptr) &&
                callbacks_.bufferSwitchTimeInfo) {
                callbacks_.bufferSwitchTimeInfo(&time_info_, index, ASIOFalse);
            } else if (callbacks_.bufferSwitch) {
                callbacks_.bufferSwitch(index, ASIOFalse);
            }

            samples_emitted += buffer_frames_;
            position_.store(samples_emitted, std::memory_order_release);
            index ^= 1;
            next_deadline = start_ns + (samples_emitted * 1000000000ULL) / static_cast<uint64_t>(std::llround(sample_rate_));
            (void)period_ns;
        }
        timeEndPeriod(1);
    }

    std::atomic<long> refs_{1};
    std::mutex api_mutex_;
    std::mutex control_mutex_;
    std::mutex error_mutex_;
    std::string last_error_;

    // Configuration
    dante_vsc::PcmFormat format_ = dante_vsc::PcmFormat::Int32;
    uint32_t in_channels_ = 16;
    uint32_t out_channels_ = 16;
    double sample_rate_ = 48000.0;
    void* sys_ref_ = nullptr;
    bool initialized_ = false;
    std::vector<std::string> in_names_;
    std::vector<std::string> out_names_;

    // Prepared state
    bool prepared_ = false;
    uint32_t buffer_frames_ = 0;
    size_t buffer_bytes_ = 0;
    ASIOCallbacks callbacks_{};
    std::vector<BufferSlot> slot_storage_;
    std::vector<SlotView> slots_;
    std::vector<uint8_t> enabled_in_;
    std::vector<uint8_t> enabled_out_;
    std::atomic<int> active_in_{0};
    std::atomic<int> active_out_{0};

    // Streaming state
    std::atomic<bool> running_{false};
    std::thread stream_thread_;
    std::unique_ptr<dante_vsc::AudioBackend> backend_;
    uint32_t backend_channels_ = 0;
    std::vector<float> interleaved_;
    std::vector<float> decoded_;
    ASIOTime time_info_{};
    Status status_ = Status::Stopped;
    std::atomic<uint64_t> position_{0};
    std::atomic<uint64_t> timestamp_ns_{0};
    std::atomic<long> callback_index_{0};
};

class DanteAsioFactory final : public IClassFactory {
public:
    DanteAsioFactory() { g_live_objects.fetch_add(1, std::memory_order_relaxed); }
    ~DanteAsioFactory() { g_live_objects.fetch_sub(1, std::memory_order_relaxed); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IClassFactory) {
            *ppv = static_cast<IClassFactory*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(refs_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG n = static_cast<ULONG>(refs_.fetch_sub(1) - 1);
        if (n == 0) delete this;
        return n;
    }
    HRESULT STDMETHODCALLTYPE CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        *ppv = nullptr;
        if (outer != nullptr) return CLASS_E_NOAGGREGATION;
        if (riid != IID_IUnknown && riid != CLSID_DanteAsioDriver) return E_NOINTERFACE;
        auto* drv = new (std::nothrow) DanteAsioDriver();
        if (!drv) return E_OUTOFMEMORY;
        HRESULT hr = drv->QueryInterface(riid, ppv);
        drv->Release();
        return hr;
    }
    HRESULT STDMETHODCALLTYPE LockServer(BOOL lock) override {
        if (lock) g_live_objects.fetch_add(1, std::memory_order_relaxed);
        else g_live_objects.fetch_sub(1, std::memory_order_relaxed);
        return S_OK;
    }

private:
    std::atomic<long> refs_{1};
};

std::wstring guid_to_string(const GUID& g) {
    wchar_t buf[64];
    StringFromGUID2(g, buf, 64);
    return buf;
}

std::wstring module_path() {
    wchar_t buf[MAX_PATH * 4];
    DWORD n = GetModuleFileNameW(g_module, buf, static_cast<DWORD>(std::size(buf)));
    return std::wstring(buf, n);
}

LSTATUS set_sz(HKEY key, const wchar_t* name, const std::wstring& value) {
    return RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()),
                          static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
}

LONG write_registration(bool install) {
    const std::wstring clsid = guid_to_string(CLSID_DanteAsioDriver);
    const std::wstring key_path = L"CLSID\\" + clsid + (install ? L"" : L"");
    if (install) {
        HKEY clsid_key = nullptr;
        LONG rc = RegCreateKeyExW(HKEY_CLASSES_ROOT, key_path.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &clsid_key, nullptr);
        if (rc != ERROR_SUCCESS) return rc;
        set_sz(clsid_key, nullptr, kDescription);
        HKEY inproc = nullptr;
        rc = RegCreateKeyExW(clsid_key, L"InprocServer32", 0, nullptr, 0, KEY_WRITE, nullptr, &inproc, nullptr);
        if (rc == ERROR_SUCCESS) {
            set_sz(inproc, nullptr, module_path());
            set_sz(inproc, L"ThreadingModel", L"Apartment");
            RegCloseKey(inproc);
        }
        RegCloseKey(clsid_key);
        if (rc != ERROR_SUCCESS) return rc;
        HKEY asio = nullptr;
        rc = RegCreateKeyExW(HKEY_LOCAL_MACHINE, (L"SOFTWARE\\ASIO\\" + std::wstring(kRegName)).c_str(), 0, nullptr, 0,
                             KEY_WRITE, nullptr, &asio, nullptr);
        if (rc != ERROR_SUCCESS) return rc;
        set_sz(asio, L"CLSID", clsid);
        set_sz(asio, L"Description", kDescription);
        RegCloseKey(asio);
        return ERROR_SUCCESS;
    }
    LONG rc = RegDeleteTreeW(HKEY_CLASSES_ROOT, key_path.c_str());
    if (rc != ERROR_SUCCESS && rc != ERROR_FILE_NOT_FOUND) return rc;
    rc = RegDeleteTreeW(HKEY_LOCAL_MACHINE, (L"SOFTWARE\\ASIO\\" + std::wstring(kRegName)).c_str());
    if (rc != ERROR_SUCCESS && rc != ERROR_FILE_NOT_FOUND) return rc;
    return ERROR_SUCCESS;
}

} // namespace

extern "C" {

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_module = module;
        DisableThreadLibraryCalls(module);
    }
    return TRUE;
}

HRESULT STDAPICALLTYPE DllGetClassObject(REFCLSID clsid, REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (clsid != CLSID_DanteAsioDriver) return CLASS_E_CLASSNOTAVAILABLE;
    if (riid != IID_IUnknown && riid != IID_IClassFactory) return E_NOINTERFACE;
    auto* factory = new (std::nothrow) DanteAsioFactory();
    if (!factory) return E_OUTOFMEMORY;
    HRESULT hr = factory->QueryInterface(riid, ppv);
    factory->Release();
    return hr;
}

HRESULT STDAPICALLTYPE DllCanUnloadNow() { return g_live_objects.load(std::memory_order_acquire) == 0 ? S_OK : S_FALSE; }

HRESULT STDAPICALLTYPE DllRegisterServer() { return write_registration(true) == ERROR_SUCCESS ? S_OK : E_FAIL; }

HRESULT STDAPICALLTYPE DllUnregisterServer() { return write_registration(false) == ERROR_SUCCESS ? S_OK : E_FAIL; }

} // extern "C"