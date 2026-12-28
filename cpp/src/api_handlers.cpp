#include "dante/api_handlers.hpp"

#include <string>

#include "dante/activator_modules.hpp"
#include "dante/json.hpp"
#include "dante/update.hpp"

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

} // namespace

void register_controller_routes(http::HttpServer& server, service::DanteService& dante_service) {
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
                        res["note"] = "Controllo online completato via " + http_res.backend + ".";
                        return http::Response::json(200, res.dump());
                    }
                }
            }
            res["note"] = "Controllo online via " + http_res.backend + " non completato: " + http_res.error;
            return http::Response::json(200, res.dump());
        }

        std::string curl_backend = "libcurl-static";
        const auto report = activator::modules_report_json();
        for (const auto& mod : report.at_or_null("modules").as_array()) {
            if (mod.at_or_null("id").as_string() == "curl") {
                curl_backend = mod.at_or_null("activeBackend").as_string_or(curl_backend);
                break;
            }
        }
        res["httpBackend"] = curl_backend;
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
