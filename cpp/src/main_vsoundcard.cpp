#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>

#include "dante/api_handlers.hpp"
#include "dante/audio_bridge.hpp"
#include "dante/http_server.hpp"
#include "dante/json.hpp"
#include "dante/update.hpp"
#include "dante/vsoundcard_service.hpp"

namespace {

std::atomic<bool> g_shutdown{false};

void signal_handler(int) {
    g_shutdown.store(true);
}

void print_help() {
    std::cout
        << "AES67 Virtual Soundcard (C++20)\n\n"
        << "Uso:\n"
        << "  aes67_vsoundcard [opzioni]\n\n"
        << "Opzioni:\n"
        << "  --port <porta>            Porta HTTP (default: env VSOUNDCARD_PORT, PORT o 3001)\n"
        << "  --host <ip>               Indirizzo di bind HTTP (default: 0.0.0.0)\n"
        << "  --static-dir <percorso>   Cartella frontend SPA compilato\n"
        << "  --help                    Mostra questo messaggio\n";
}

std::string detect_static_dir(const std::string& explicit_dir) {
    if (!explicit_dir.empty()) return explicit_dir;
    std::error_code ec;
    for (const char* candidate : {
        "packages/virtual-soundcard/dist",
        "../packages/virtual-soundcard/dist",
        "../../packages/virtual-soundcard/dist",
        "dist"
    }) {
        if (std::filesystem::exists(std::filesystem::path(candidate) / "index.html", ec)) {
            return candidate;
        }
    }
    return "packages/virtual-soundcard/dist";
}

uint16_t parse_port_env_or_default() {
    for (const char* env_name : {"VSOUNDCARD_PORT", "PORT"}) {
        const char* raw = std::getenv(env_name);
        if (!raw || !*raw) continue;
        try {
            int p = std::stoi(raw);
            if (p >= 1 && p <= 65535) return static_cast<uint16_t>(p);
        } catch (...) {}
    }
    return 3001;
}

} // namespace

int main(int argc, char* argv[]) {
    std::string host = "0.0.0.0";
    uint16_t port = parse_port_env_or_default();
    std::string static_dir;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            print_help();
            return 0;
        } else if (arg == "--port" && i + 1 < argc) {
            int p = std::stoi(argv[++i]);
            if (p < 1 || p > 65535) {
                std::cerr << "Porta HTTP non valida: " << p << "\n";
                return 1;
            }
            port = static_cast<uint16_t>(p);
        } else if (arg == "--host" && i + 1 < argc) {
            host = argv[++i];
        } else if (arg == "--static-dir" && i + 1 < argc) {
            static_dir = argv[++i];
        } else {
            std::cerr << "Argomento non riconosciuto: " << arg << "\n";
            print_help();
            return 1;
        }
    }

    std::string cwd = std::filesystem::current_path().string();
    std::string app_version = dante::update::read_installed_version(cwd, "VSOUNDCARD_APP_VERSION");

    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    dante::vsoundcard::VirtualSoundcardManager manager;
    dante::audio_bridge::AudioBridgeManager audio_bridge;
    dante::http::HttpServer server;
    server.enable_websocket("/ws/live");

    server.route("GET", "/api/health", [app_version](const dante::http::Request&) {
        dante::json::Value res = dante::json::Value::object();
        res["status"] = "ok";
        res["service"] = "aes67-vsoundcard-cpp";
        res["appVersion"] = app_version;
        return dante::http::Response::json(200, res.dump());
    });

    server.route("GET", "/api/vsoundcard/audio-bridge", [&audio_bridge](const dante::http::Request&) {
        return dante::http::Response::json(200, audio_bridge.status_json().dump());
    });
    server.route("POST", "/api/vsoundcard/audio-bridge/apply", [&audio_bridge](const dante::http::Request&) {
        auto res = audio_bridge.apply_bridge();
        return dante::http::Response::json(res.at_or_null("ok").as_bool() ? 200 : 500, res.dump());
    });
    server.route("POST", "/api/vsoundcard/audio-bridge/stop", [&audio_bridge](const dante::http::Request&) {
        return dante::http::Response::json(200, audio_bridge.stop_bridge().dump());
    });

    dante::api::register_vsoundcard_routes(server, manager, app_version, "/api/vsoundcard");
    dante::api::register_update_routes(server, app_version, cwd, "/api/update");
    server.set_static_dir(detect_static_dir(static_dir));

    std::string err;
    if (!server.listen(host, port, &err)) {
        std::cerr << "[aes67_vsoundcard] Errore avvio server: " << err << "\n";
        return 1;
    }

    std::cout << "[aes67_vsoundcard] Server C++20 attivo su http://" << host << ":" << server.port()
              << "\n" << std::flush;

    while (!g_shutdown.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    std::cout << "[aes67_vsoundcard] Arresto motori RTP/SAP...\n" << std::flush;
    manager.stop();
    server.stop();
    return 0;
}
