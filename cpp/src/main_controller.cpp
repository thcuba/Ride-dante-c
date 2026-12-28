#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>

#include "dante/activator_modules.hpp"
#include "dante/api_handlers.hpp"
#include "dante/audio_bridge.hpp"
#include "dante/dante_service.hpp"
#include "dante/http_server.hpp"
#include "dante/json.hpp"
#include "dante/platform.hpp"
#include "dante/update.hpp"

namespace {

std::atomic<bool> g_shutdown{false};

void signal_handler(int) {
    g_shutdown.store(true);
}

void print_help() {
    std::cout
        << "Dante Control Linux (C++20)\n\n"
        << "Uso:\n"
        << "  dante_control_linux [opzioni]\n\n"
        << "Opzioni server HTTP:\n"
        << "  --port <porta>            Porta HTTP (default: env PORT o 3000)\n"
        << "  --host <ip>               Indirizzo di bind HTTP (default: 0.0.0.0)\n"
        << "  --static-dir <percorso>   Cartella frontend SPA compilato (default: ./dist o ../dist)\n"
        << "  --data-dir <percorso>     Cartella persistenza preset JSON\n\n"
        << "Modalita CLI diretta (senza server HTTP):\n"
        << "  --interfaces              Elenca le interfacce IPv4 locali in JSON\n"
        << "  --scan <cidr>             Scansiona una subnet RFC1918/link-local/loopback (es. 192.168.1.0/24)\n"
        << "  --probe <ip> [porta]      Esegue probe UDP ARC su un dispositivo Dante\n"
        << "  --sync <ip> [porta]       Interroga stato/canali/subscription via ARC\n"
        << "  --telemetry <ip> [porta]  Richiede telemetria ConMon UDP\n"
        << "  --discover                Esegue discovery DNS-SD con mDNSResponder embedded (379.27.1)\n"
        << "  --modules                 Mostra stato e versioni dei 10 moduli CLI Dante Activator\n"
        << "  --help                    Mostra questo messaggio\n";
}

std::string detect_static_dir(const std::string& explicit_dir) {
    if (!explicit_dir.empty()) return explicit_dir;
    std::error_code ec;
    for (const char* candidate : {"dist", "../dist", "../../dist"}) {
        if (std::filesystem::exists(std::filesystem::path(candidate) / "index.html", ec)) {
            return candidate;
        }
    }
    return "dist";
}

uint16_t parse_port_env_or_default(const char* env_name, uint16_t fallback) {
    const char* raw = std::getenv(env_name);
    if (!raw || !*raw) return fallback;
    try {
        int p = std::stoi(raw);
        if (p >= 1 && p <= 65535) return static_cast<uint16_t>(p);
    } catch (...) {}
    return fallback;
}

} // namespace

int main(int argc, char* argv[]) {
    std::string host = "0.0.0.0";
    uint16_t port = parse_port_env_or_default("PORT", 3000);
    std::string static_dir;
    std::string data_dir;
    std::string cli_mode;
    std::string cli_arg1;
    std::string cli_arg2;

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
        } else if (arg == "--data-dir" && i + 1 < argc) {
            data_dir = argv[++i];
        } else if (arg == "--interfaces") {
            cli_mode = "interfaces";
        } else if (arg == "--discover") {
            cli_mode = "discover";
        } else if (arg == "--modules") {
            cli_mode = "modules";
        } else if (arg == "--scan" && i + 1 < argc) {
            cli_mode = "scan";
            cli_arg1 = argv[++i];
        } else if ((arg == "--probe" || arg == "--sync" || arg == "--telemetry") && i + 1 < argc) {
            cli_mode = arg.substr(2);
            cli_arg1 = argv[++i];
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                cli_arg2 = argv[++i];
            }
        } else {
            std::cerr << "Argomento non riconosciuto: " << arg << "\n";
            print_help();
            return 1;
        }
    }

    std::string cwd = std::filesystem::current_path().string();
    std::string app_version = dante::update::read_installed_version(cwd, "DANTE_APP_VERSION");
    if (data_dir.empty()) {
        const char* env_data = std::getenv("DANTE_DATA_DIR");
        data_dir = (env_data && *env_data)
            ? std::string(env_data)
            : dante::platform::resolve_data_dir(cwd);
    }

    dante::service::DanteService controller(data_dir, app_version);

    // One-shot CLI operations
    if (!cli_mode.empty()) {
        if (cli_mode == "interfaces") {
            std::cout << controller.get_network_interfaces_json().dump(true) << "\n";
            return 0;
        }
        if (cli_mode == "modules") {
            std::cout << dante::activator::modules_report_json().dump(true) << "\n";
            return 0;
        }
        if (cli_mode == "discover") {
            dante::json::Value body = dante::json::Value::object();
            std::cout << controller.discover(body).dump(true) << "\n";
            return 0;
        }
        if (cli_mode == "scan") {
            dante::json::Value body = dante::json::Value::object();
            body["cidr"] = cli_arg1;
            auto [code, res] = controller.subnet_scan(body);
            std::cout << res.dump(true) << "\n";
            return (code >= 200 && code < 300) ? 0 : 1;
        }
        if (cli_mode == "probe") {
            dante::json::Value body = dante::json::Value::object();
            body["ip"] = cli_arg1;
            body["port"] = cli_arg2.empty() ? 4440 : std::stoi(cli_arg2);
            auto [code, res] = controller.probe(body);
            std::cout << res.dump(true) << "\n";
            return (code >= 200 && code < 300) ? 0 : 1;
        }
        if (cli_mode == "sync") {
            dante::json::Value body = dante::json::Value::object();
            body["ip"] = cli_arg1;
            body["port"] = cli_arg2.empty() ? 4440 : std::stoi(cli_arg2);
            auto [code, res] = controller.sync_device(body);
            std::cout << res.dump(true) << "\n";
            return (code >= 200 && code < 300) ? 0 : 1;
        }
        if (cli_mode == "telemetry") {
            dante::json::Value body = dante::json::Value::object();
            body["ip"] = cli_arg1;
            body["conmonPort"] = cli_arg2.empty() ? 8700 : std::stoi(cli_arg2);
            auto [code, res] = controller.telemetry(body);
            std::cout << res.dump(true) << "\n";
            return (code >= 200 && code < 300) ? 0 : 1;
        }
    }

    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    dante::audio_bridge::AudioBridgeManager audio_bridge;
    dante::http::HttpServer server;
    server.enable_websocket("/ws/live");
    dante::api::register_controller_routes(server, controller, &audio_bridge);
    dante::api::register_update_routes(server, app_version, cwd, "/api/update");
    server.set_static_dir(detect_static_dir(static_dir));

    std::string err;
    if (!server.listen(host, port, &err)) {
        std::cerr << "[dante_control_linux] Errore avvio server: " << err << "\n";
        return 1;
    }

    std::thread ws_thread([&]() {
        uint64_t seq = 0;
        while (!g_shutdown.load()) {
            for (int i = 0; i < 20 && !g_shutdown.load(); ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            if (g_shutdown.load()) break;
            if (server.ws_client_count("/ws/live") == 0) continue;

            dante::json::Value msg = dante::json::Value::object();
            msg["type"] = "telemetry";
            msg["seq"] = static_cast<int64_t>(++seq);
            msg["timestamp"] = dante::platform::iso_timestamp_now();
            msg["wsClients"] = static_cast<int64_t>(server.ws_client_count("/ws/live"));
            msg["audioBridge"] = audio_bridge.status_json();
            msg["activatorModules"] = dante::activator::modules_summary_json();
            server.broadcast_ws("/ws/live", msg.dump());
        }
    });

    std::cout << "[dante_control_linux] Backend C++20 attivo su http://" << host << ":" << server.port()
              << " (ws: /ws/live, data: " << data_dir << ")\n" << std::flush;

    while (!g_shutdown.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    std::cout << "[dante_control_linux] Arresto pulito...\n" << std::flush;
    if (ws_thread.joinable()) ws_thread.join();
    server.stop();
    return 0;
}
