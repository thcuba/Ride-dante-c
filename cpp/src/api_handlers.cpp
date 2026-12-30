#include "dante/api_handlers.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <string>
#include <vector>

#include "dante/activator_modules.hpp"
#include "dante/audio_bridge.hpp"
#include "dante/json.hpp"
#include "dante/platform.hpp"
#include "dante/update.hpp"
#include "dante/wire.hpp"

namespace dante::api {
namespace {

json::Value parse_json_body(const http::Request& req, std::string* err = nullptr) {
    if (req.body.empty()) return json::Value::object();
    auto res = json::parse(req.body);
    if (!res.ok) {
        if (err) *err = res.error;
        return json::Value(nullptr);
    }
    if (!res.value.is_object()) {
        if (err) *err = "Il body JSON deve essere un oggetto.";
        return json::Value(nullptr);
    }
    return std::move(res.value);
}

http::Response bad_json(const std::string& msg) {
    json::Value obj = json::Value::object();
    obj["error"] = msg;
    return http::Response::json(400, obj.dump());
}

std::string extract_suffix_after(const std::string& path, const std::string& prefix) {
    if (path.size() <= prefix.size() || path.compare(0, prefix.size(), prefix) != 0) return {};
    return path.substr(prefix.size());
}

std::string b64_encode(const std::vector<uint8_t>& input) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((input.size() + 2) / 3) * 4);
    size_t i = 0;
    while (i + 2 < input.size()) {
        uint32_t v = (static_cast<uint32_t>(input[i]) << 16) |
                     (static_cast<uint32_t>(input[i + 1]) << 8) |
                     static_cast<uint32_t>(input[i + 2]);
        out.push_back(kAlphabet[(v >> 18) & 0x3F]);
        out.push_back(kAlphabet[(v >> 12) & 0x3F]);
        out.push_back(kAlphabet[(v >> 6) & 0x3F]);
        out.push_back(kAlphabet[v & 0x3F]);
        i += 3;
    }
    if (i < input.size()) {
        uint32_t v = static_cast<uint32_t>(input[i]) << 16;
        if (i + 1 < input.size()) v |= static_cast<uint32_t>(input[i + 1]) << 8;
        out.push_back(kAlphabet[(v >> 18) & 0x3F]);
        out.push_back(kAlphabet[(v >> 12) & 0x3F]);
        out.push_back((i + 1 < input.size()) ? kAlphabet[(v >> 6) & 0x3F] : '=');
        out.push_back('=');
    }
    return out;
}

bool b64_decode(const std::string& input, std::vector<uint8_t>& out, size_t max_bytes = 2 * 1024 * 1024) {
    auto val = [](unsigned char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    out.clear();
    int buf = 0;
    int bits = -8;
    for (unsigned char c : input) {
        if (std::isspace(c)) continue;
        if (c == '=') break;
        int d = val(c);
        if (d < 0) return false;
        buf = (buf << 6) | d;
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<uint8_t>((buf >> bits) & 0xFF));
            bits -= 8;
            if (out.size() > max_bytes) return false;
        }
    }
    return true;
}

std::string to_lower_ascii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string find_curl_backend_label() {
    auto rep = activator::modules_report_json();
    if (rep.contains("modules") && rep.at_or_null("modules").is_array()) {
        for (const auto& m : rep.at_or_null("modules").as_array()) {
            if (m.at_or_null("id").as_string() == "curl") {
                return m.at_or_null("activeBackend").as_string_or("libcurl");
            }
        }
    }
    return "libcurl";
}

} // namespace

void register_controller_routes(
    http::HttpServer& server,
    service::DanteService& dante_service,
    audio_bridge::AudioBridgeManager* audio_bridge
) {
    server.route("GET", "/api/health", [&dante_service](const http::Request&) {
        return http::Response::json(200, dante_service.get_health_json().dump());
    });

    server.route("GET", "/api/activator/modules", [](const http::Request&) {
        return http::Response::json(200, activator::modules_report_json().dump());
    });

    server.route("GET", "/api/network/interfaces", [&dante_service](const http::Request&) {
        return http::Response::json(200, dante_service.get_network_interfaces_json().dump());
    });

    server.route("POST", "/api/network/scan", [&dante_service](const http::Request& req) {
        std::string err;
        auto body = parse_json_body(req, &err);
        if (body.is_null()) return bad_json("JSON non valido: " + err);
        return http::Response::json(200, dante_service.post_network_scan_json(body).dump());
    });

    server.route("GET", "/api/presets", [&dante_service](const http::Request&) {
        return http::Response::json(200, dante_service.list_presets_json().dump());
    });

    server.route("POST", "/api/presets", [&dante_service](const http::Request& req) {
        std::string err;
        auto body = parse_json_body(req, &err);
        if (body.is_null()) return bad_json("JSON non valido: " + err);
        auto [code, res] = dante_service.create_preset(body);
        return http::Response::json(code, res.dump());
    });

    server.route("DELETE", "/api/presets/:id", [&dante_service](const http::Request& req) {
        std::string id = extract_suffix_after(req.path, "/api/presets/");
        auto [code, res] = dante_service.delete_preset(id);
        return http::Response::json(code, res.dump());
    });

    server.route("POST", "/api/dante/probe", [&dante_service](const http::Request& req) {
        std::string err;
        auto body = parse_json_body(req, &err);
        if (body.is_null()) return bad_json("JSON non valido: " + err);
        auto [code, res] = dante_service.probe(body);
        return http::Response::json(code, res.dump());
    });

    server.route("POST", "/api/dante/mdns-browse", [&dante_service](const http::Request&) {
        return http::Response::json(200, dante_service.mdns_browse().dump());
    });

    server.route("POST", "/api/dante/discover", [&dante_service](const http::Request& req) {
        std::string err;
        auto body = parse_json_body(req, &err);
        if (body.is_null()) return bad_json("JSON non valido: " + err);
        return http::Response::json(200, dante_service.discover(body).dump());
    });

    server.route("POST", "/api/dante/subnet-scan", [&dante_service](const http::Request& req) {
        std::string err;
        auto body = parse_json_body(req, &err);
        if (body.is_null()) return bad_json("JSON non valido: " + err);
        auto [code, res] = dante_service.subnet_scan(body);
        return http::Response::json(code, res.dump());
    });

    server.route("POST", "/api/dante/sync-device", [&dante_service](const http::Request& req) {
        std::string err;
        auto body = parse_json_body(req, &err);
        if (body.is_null()) return bad_json("JSON non valido: " + err);
        auto [code, res] = dante_service.sync_device(body);
        return http::Response::json(code, res.dump());
    });

    server.route("POST", "/api/dante/telemetry", [&dante_service](const http::Request& req) {
        std::string err;
        auto body = parse_json_body(req, &err);
        if (body.is_null()) return bad_json("JSON non valido: " + err);
        auto [code, res] = dante_service.telemetry(body);
        return http::Response::json(code, res.dump());
    });

    server.route("POST", "/api/dante/arc-send", [&dante_service](const http::Request& req) {
        std::string err;
        auto body = parse_json_body(req, &err);
        if (body.is_null()) return bad_json("JSON non valido: " + err);
        auto [code, res] = dante_service.arc_send(body);
        return http::Response::json(code, res.dump());
    });

    // Audio Bridge (PipeWire / JACK / Windows WASAPI/ASIO)
    if (audio_bridge) {
        server.route("GET", "/api/audio-bridge/status", [audio_bridge](const http::Request&) {
            return http::Response::json(200, audio_bridge->status_json().dump());
        });

        server.route("POST", "/api/audio-bridge/config", [audio_bridge](const http::Request& req) {
            std::string err;
            auto body = parse_json_body(req, &err);
            if (body.is_null()) return bad_json("JSON non valido: " + err);
            auto [ok, msg] = audio_bridge->update_config(body);
            if (!ok) return bad_json(msg);
            json::Value res = audio_bridge->status_json();
            res["ok"] = true;
            return http::Response::json(200, res.dump());
        });

        server.route("POST", "/api/audio-bridge/apply", [audio_bridge](const http::Request&) {
            auto res = audio_bridge->apply_bridge();
            int code = res.at_or_null("ok").as_bool() ? 200 : 500;
            return http::Response::json(code, res.dump());
        });

        server.route("POST", "/api/audio-bridge/stop", [audio_bridge](const http::Request&) {
            return http::Response::json(200, audio_bridge->stop_bridge().dump());
        });
    }

    // Compressed Preset Backup (zlib + SHA-256)
    server.route("POST", "/api/presets/export-compressed", [](const http::Request& req) {
        std::string err;
        auto body = parse_json_body(req, &err);
        if (body.is_null()) return bad_json("JSON non valido: " + err);
        std::string name = body.at_or_null("name").as_string_or("preset-backup");
        std::string xml = body.at_or_null("xml").as_string();
        if (xml.empty() || xml.size() > 1024 * 1024) {
            return bad_json("Contenuto XML mancante o superiore a 1 MB.");
        }
        std::vector<uint8_t> raw(xml.begin(), xml.end());
        auto comp = activator::zlib_compress(raw);
        if (!comp.ok) {
            json::Value e = json::Value::object();
            e["error"] = "Compressione zlib fallita: " + comp.error;
            return http::Response::json(500, e.dump());
        }
        std::string hash_backend;
        std::string sha = activator::sha256_hex(comp.data.data(), comp.data.size(), &hash_backend);
        double ratio = raw.empty() ? 1.0 : static_cast<double>(comp.data.size()) / static_cast<double>(raw.size());

        json::Value res = json::Value::object();
        res["ok"] = true;
        res["name"] = name;
        res["format"] = "dante-preset-zlib-v1";
        res["originalBytes"] = static_cast<int64_t>(raw.size());
        res["compressedBytes"] = static_cast<int64_t>(comp.data.size());
        res["ratio"] = ratio;
        res["sha256"] = sha;
        res["compressBackend"] = comp.backend;
        res["hashBackend"] = hash_backend;
        res["payloadBase64"] = b64_encode(comp.data);
        res["createdAt"] = platform::iso_timestamp_now();
        return http::Response::json(200, res.dump());
    });

    server.route("POST", "/api/presets/import-compressed", [](const http::Request& req) {
        std::string err;
        auto body = parse_json_body(req, &err);
        if (body.is_null()) return bad_json("JSON non valido: " + err);
        std::string name = body.at_or_null("name").as_string_or("preset-importato");
        std::string payload_b64 = body.at_or_null("payloadBase64").as_string();
        std::string expected_sha = to_lower_ascii(body.at_or_null("sha256").as_string());
        if (payload_b64.empty() || expected_sha.size() != 64) {
            return bad_json("Archivio compresso o checksum SHA-256 non valido.");
        }
        std::vector<uint8_t> comp_bytes;
        if (!b64_decode(payload_b64, comp_bytes, 2 * 1024 * 1024) || comp_bytes.empty()) {
            return bad_json("Codifica base64 non valida o payload troppo grande.");
        }
        std::string hash_backend;
        std::string actual_sha = to_lower_ascii(activator::sha256_hex(comp_bytes.data(), comp_bytes.size(), &hash_backend));
        if (actual_sha != expected_sha) {
            json::Value e = json::Value::object();
            e["error"] = "Verifica integrita SHA-256 fallita: l'archivio e stato alterato o corrotto.";
            e["verified"] = false;
            e["expectedSha256"] = expected_sha;
            e["actualSha256"] = actual_sha;
            return http::Response::json(400, e.dump());
        }
        auto decomp = activator::zlib_decompress(comp_bytes, 4 * 1024 * 1024);
        if (!decomp.ok) {
            return bad_json("Decompressione zlib fallita: " + decomp.error);
        }
        std::string xml(decomp.data.begin(), decomp.data.end());
        if (xml.find("<preset") == std::string::npos) {
            return bad_json("Il contenuto decompresso non sembra un preset XML Dante valido.");
        }
        json::Value res = json::Value::object();
        res["ok"] = true;
        res["name"] = name;
        res["xml"] = xml;
        res["sha256"] = actual_sha;
        res["verified"] = true;
        res["decompressBackend"] = decomp.backend;
        res["hashBackend"] = hash_backend;
        res["decompressedBytes"] = static_cast<int64_t>(decomp.data.size());
        return http::Response::json(200, res.dump());
    });

    // Guided Network Diagnostics & Quick ARC/ConMon test
    server.route("POST", "/api/diagnostics/run", [&dante_service, audio_bridge](const http::Request& req) {
        std::string err;
        auto body = parse_json_body(req, &err);
        if (body.is_null()) return bad_json("JSON non valido: " + err);
        std::string target_ip = body.at_or_null("targetIp").as_string_or("127.0.0.1");
        int arc_port = std::clamp(static_cast<int>(body.at_or_null("arcPort").as_int(4440)), 1, 65535);
        int conmon_port = std::clamp(static_cast<int>(body.at_or_null("conmonPort").as_int(8700)), 1, 65535);

        if (!wire::is_allowed_dante_target_ip(target_ip)) {
            return bad_json("Target IP non consentito: ammessi solo RFC1918, link-local (escluso 169.254.169.254) o loopback.");
        }

        json::Value steps = json::Value::array();
        int pass_count = 0;
        int warn_count = 0;
        int fail_count = 0;

        auto push_step = [&](const std::string& id, const std::string& label, const std::string& status, const std::string& detail, double rtt_ms = -1.0) {
            if (status == "pass") ++pass_count;
            else if (status == "warn") ++warn_count;
            else ++fail_count;
            json::Value s = json::Value::object();
            s["id"] = id;
            s["label"] = label;
            s["status"] = status;
            s["detail"] = detail;
            if (rtt_ms >= 0.0) s["rttMs"] = rtt_ms;
            steps.push_back(std::move(s));
        };

        // 1. Local IPv4 interfaces
        auto ifaces_json = dante_service.get_network_interfaces_json();
        size_t iface_count = ifaces_json.at_or_null("interfaces").is_array()
            ? ifaces_json.at_or_null("interfaces").as_array().size()
            : 0;
        push_step(
            "interfaces",
            "Interfacce IPv4 locali",
            iface_count > 0 ? "pass" : "warn",
            iface_count > 0
                ? "Rilevate " + std::to_string(iface_count) + " interfacce IPv4 locali utilizzabili."
                : "Nessuna interfaccia LAN non-loopback rilevata; attivo solo loopback."
        );

        // 2. ARC probe (GET_DEVICE_NAME / channel count via DanteService)
        json::Value probe_req = json::Value::object();
        probe_req["ip"] = target_ip;
        probe_req["port"] = arc_port;
        auto [pcode, pres] = dante_service.probe(probe_req);
        std::string pstatus = pres.at_or_null("status").as_string();
        double prtt = pres.at_or_null("rttMs").as_double(-1.0);
        if (pcode == 200 && pstatus == "reply") {
            push_step(
                "arc_probe",
                "Test rapido ARC UDP (" + std::to_string(arc_port) + ")",
                "pass",
                "Risposta ARC ricevuta da " + target_ip + ":" + std::to_string(arc_port) + ".",
                prtt
            );
        } else {
            push_step(
                "arc_probe",
                "Test rapido ARC UDP (" + std::to_string(arc_port) + ")",
                "warn",
                "Nessuna risposta ARC da " + target_ip + ":" + std::to_string(arc_port) + " (normale se nessun nodo Dante/VSC e in ascolto).",
                prtt
            );
        }

        // 3. ConMon telemetry poll
        json::Value tel_req = json::Value::object();
        tel_req["ip"] = target_ip;
        tel_req["port"] = conmon_port;
        tel_req["conmonPort"] = conmon_port;
        auto [tcode, tres] = dante_service.telemetry(tel_req);
        std::string tstatus = tres.at_or_null("status").as_string();
        double trtt = tres.at_or_null("rttMs").as_double(-1.0);
        if (tcode == 200 && (tstatus == "ok" || tstatus == "reply")) {
            push_step(
                "conmon_telemetry",
                "Telemetria ConMon UDP (" + std::to_string(conmon_port) + ")",
                "pass",
                "Pacchetto ConMon valido ricevuto da " + target_ip + ":" + std::to_string(conmon_port) + ".",
                trtt
            );
        } else {
            push_step(
                "conmon_telemetry",
                "Telemetria ConMon UDP (" + std::to_string(conmon_port) + ")",
                "warn",
                "Nessuna telemetria ConMon ricevuta su " + target_ip + ":" + std::to_string(conmon_port) + ".",
                trtt
            );
        }

        // 4. PipeWire / JACK / Windows audio bridge readiness
        if (audio_bridge) {
            auto bs = audio_bridge->status_json();
            auto tools = bs.at_or_null("tools");
            bool pw = tools.at_or_null("pipewireDaemonActive").as_bool();
            bool jk = tools.at_or_null("jackDaemonActive").as_bool();
            bool win = tools.at_or_null("windowsHost").as_bool();
            if (pw || jk) {
                push_step("audio_bridge", "Bridge Audio Host (PipeWire/JACK)", "pass",
                    pw ? "Daemon PipeWire attivo e pronto per il bridge AES67." : "Server JACK attivo e pronto.");
            } else if (win) {
                push_step("audio_bridge", "Bridge Audio Host (Windows)", "pass",
                    "Ambiente Windows rilevato (profilo WASAPI/FlexASIO disponibile).");
            } else {
                push_step("audio_bridge", "Bridge Audio Host (PipeWire/JACK)", "warn",
                    "Nessun daemon PipeWire o JACK attivo rilevato in questo host; disponibile generazione config drop-in.");
            }
        }

        // 5. Activator modules health
        auto mod_sum = activator::modules_summary_json();
        int64_t total_m = mod_sum.at_or_null("total").as_int(10);
        int64_t runtime_m = mod_sum.at_or_null("compiledIn").as_int(0) + mod_sum.at_or_null("runtimeSoPresent").as_int(0);
        push_step(
            "activator_modules",
            "Moduli CLI Dante Activator",
            runtime_m > 0 ? "pass" : "warn",
            runtime_m >= total_m
                ? std::to_string(runtime_m) + " / " + std::to_string(total_m) + " moduli nativi compilati staticamente e attivi."
                : std::to_string(runtime_m) + " / " + std::to_string(total_m) + " moduli nativi/runtime attivi (fallback C++ attivo per i restanti)."
        );

        json::Value res = json::Value::object();
        res["ok"] = (fail_count == 0);
        res["targetIp"] = target_ip;
        res["arcPort"] = arc_port;
        res["conmonPort"] = conmon_port;
        res["timestamp"] = platform::iso_timestamp_now();
        res["steps"] = std::move(steps);
        json::Value summary = json::Value::object();
        summary["pass"] = pass_count;
        summary["warn"] = warn_count;
        summary["fail"] = fail_count;
        res["summary"] = std::move(summary);
        return http::Response::json(200, res.dump());
    });
}

void register_vsoundcard_routes(
    http::HttpServer& server,
    vsoundcard::VirtualSoundcardManager& manager,
    const std::string& /*app_version*/,
    const std::string& prefix
) {
    server.route("GET", prefix + "/status", [&manager](const http::Request&) {
        return http::Response::json(200, manager.get_status_json().dump());
    });

    server.route("POST", prefix + "/config", [&manager](const http::Request& req) {
        std::string err;
        auto body = parse_json_body(req, &err);
        if (body.is_null()) return bad_json("JSON non valido: " + err);
        auto validation = vsoundcard::validate_config(body);
        if (!validation.ok) {
            return bad_json(validation.error);
        }
        return http::Response::json(200, manager.update_config(validation.config).dump());
    });

    server.route("POST", prefix + "/start", [&manager](const http::Request& req) {
        std::string err;
        auto body = parse_json_body(req, &err);
        if (body.is_null()) return bad_json("JSON non valido: " + err);
        auto validation = vsoundcard::validate_config(body);
        if (!validation.ok) {
            return bad_json(validation.error);
        }
        return http::Response::json(200, manager.start(validation.config).dump());
    });

    server.route("POST", prefix + "/stop", [&manager](const http::Request&) {
        return http::Response::json(200, manager.stop().dump());
    });

    server.route("POST", prefix + "/sap-announce", [&manager](const http::Request&) {
        return http::Response::json(200, manager.send_one_shot_sap_probe().dump());
    });

    server.route("DELETE", prefix + "/discovered", [&manager](const http::Request&) {
        manager.clear_discovered();
        json::Value res = json::Value::object();
        res["ok"] = true;
        return http::Response::json(200, res.dump());
    });
}

void register_update_routes(
    http::HttpServer& server,
    const std::string& app_version,
    const std::string& app_dir,
    const std::string& prefix
) {
    server.route("GET", prefix + "/status", [app_version, app_dir](const http::Request&) {
        std::string current = update::read_installed_version(app_dir, "DANTE_APP_VERSION");
        if (current == update::DEV_VERSION && !app_version.empty()) current = app_version;
        json::Value res = json::Value::object();
        res["phase"] = "idle";
        res["inProgress"] = false;
        res["downloadedBytes"] = 0;
        res["currentVersion"] = current;
        res["isDev"] = update::is_dev_version(current);
        res["isDocker"] = update::is_docker_environment();
        res["repo"] = update::UPDATE_REPO;
        return http::Response::json(200, res.dump());
    });

    server.route("GET", prefix + "/check", [app_version, app_dir](const http::Request& req) {
        std::string current = update::read_installed_version(app_dir, "DANTE_APP_VERSION");
        if (current == update::DEV_VERSION && !app_version.empty()) current = app_version;
        json::Value res = json::Value::object();
        res["ok"] = true;
        res["updateAvailable"] = false;
        res["currentVersion"] = current;
        res["latestVersion"] = current;
        res["isDev"] = update::is_dev_version(current);
        res["isDocker"] = update::is_docker_environment();
        res["repo"] = update::UPDATE_REPO;
        res["releaseUrl"] = std::string("https://github.com/") + update::UPDATE_REPO + "/releases/latest";

        if (req.query_param("online") == "1") {
            std::string api_url = std::string("https://api.github.com/repos/") + update::UPDATE_REPO + "/releases/latest";
            auto http_res = activator::https_get(api_url, 6);
            res["httpBackend"] = http_res.backend;
            if (http_res.ok) {
                auto parsed = json::parse(http_res.body);
                if (parsed.ok && parsed.value.is_object()) {
                    std::string tag = parsed.value.at_or_null("tag_name").as_string();
                    if (!tag.empty()) {
                        std::string norm = update::normalize_version(tag);
                        res["latestVersion"] = norm;
                        res["updateAvailable"] = update::is_newer_version(norm, current);
                        res["releaseName"] = parsed.value.at_or_null("name").as_string_or(norm);
                        res["publishedAt"] = parsed.value.at_or_null("published_at").as_string();
                        std::string rel_body = parsed.value.at_or_null("body").as_string();
                        if (rel_body.size() > 2000) rel_body.resize(2000);
                        res["releaseNotes"] = rel_body;
                        res["note"] = "Controllo online completato via " + http_res.backend + ".";
                        return http::Response::json(200, res.dump());
                    }
                }
            }
            res["note"] = "Controllo online via " + http_res.backend + " non completato: " + http_res.error;
            return http::Response::json(200, res.dump());
        }

        res["httpBackend"] = find_curl_backend_label();
        res["note"] = "Usa ?online=1 per verificare l'ultima release su GitHub tramite libcurl statico pinned.";
        return http::Response::json(200, res.dump());
    });

    server.route("POST", prefix + "/install", [app_version, app_dir](const http::Request& req) {
        if (!update::is_loopback_address(req.remote_ip)) {
            json::Value err = json::Value::object();
            err["error"] = "Aggiornamento consentito solo da loopback locale (127.0.0.1 / ::1).";
            return http::Response::json(403, err.dump());
        }
        std::string current = update::read_installed_version(app_dir, "DANTE_APP_VERSION");
        if (current == update::DEV_VERSION && !app_version.empty()) current = app_version;
        json::Value res = json::Value::object();
        res["ok"] = false;
        res["currentVersion"] = current;
        res["isDocker"] = update::is_docker_environment();
        res["releaseUrl"] = std::string("https://github.com/") + update::UPDATE_REPO + "/releases/latest";
        res["error"] = "Installazione automatica non disponibile nella build C++20 (dipendenze pinned in cpp/scripts/build-activator-deps.sh): scarica il pacchetto da GitHub Releases e ricompila con make/cmake.";
        return http::Response::json(501, res.dump());
    });
}

} // namespace dante::api
