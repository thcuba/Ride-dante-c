// ASIO transport backends:
//  - "loopback": echoes rendered audio to capture (default, used by tests);
//  - "aes67":    generic AES67/RTP (L16 or L24, payload type 96) over UDP;
//  - "dante":    native Dante media framing (9-byte header + big-endian S16/S24/S32, UDP 4321)
//                with timestamp-paced packet emission and reverse-keepalive handling.
#pragma once

#include "../core/audio_core.h"

#include <memory>
#include <string>

namespace dante_vsc {

struct BackendConfig {
    uint32_t input_channels = 16;
    uint32_t output_channels = 16;
    double sample_rate = 48000.0;
    uint32_t block_frames = 512;
    std::string tx_host = "127.0.0.1";
    uint16_t tx_port = aes67::kDefaultRtpPort;
    uint16_t rx_port = aes67::kDefaultRtpPort;
    aes67::PayloadEncoding payload = aes67::PayloadEncoding::L24;
    uint32_t ssrc = 1;
    // Native Dante media parameters (used by the "dante" backend only).
    dante::MediaEncoding media_encoding = dante::MediaEncoding::S24;
    uint16_t dante_fpp = dante::kFppDefault;
};

class AudioBackend {
public:
    virtual ~AudioBackend() = default;
    virtual bool start(const BackendConfig& cfg, std::string& error) = 0;
    virtual void stop() = 0;
    // Copy up to `frames` frames of interleaved input (input_channels wide) into `dst`.
    // Returns frames actually produced; caller zero-fills the rest.
    virtual uint32_t read_input(float* interleaved, uint32_t frames) = 0;
    // Consume `frames` frames of interleaved output (output_channels wide). Returns frames accepted.
    virtual uint32_t write_output(const float* interleaved, uint32_t frames) = 0;
    virtual const char* name() const = 0;
};

std::unique_ptr<AudioBackend> create_loopback_backend();
std::unique_ptr<AudioBackend> create_aes67_backend();
std::unique_ptr<AudioBackend> create_dante_backend();
// Reads DANTE_ASIO_* environment variables into `cfg`; returns backend kind ("loopback",
// "aes67" or "dante"). Per-kind defaults (ports, payload, fpp) are applied before overrides.
std::string backend_config_from_env(BackendConfig& cfg, std::string& error);
// Reads a single DANTE_ASIO_* setting: the environment variable wins; when it is not set,
// the flat JSON bridge config written by the Virtual Soundcard is consulted
// (DANTE_ASIO_CONFIG or %LOCALAPPDATA%\AES67VirtualSoundcard\asio-bridge.json).
bool read_bridge_setting(const char* env_name, std::string& out);

} // namespace dante_vsc