#pragma once

#include <string>

#include "dante/audio_bridge.hpp"
#include "dante/dante_service.hpp"
#include "dante/http_server.hpp"
#include "dante/vsoundcard_service.hpp"

namespace dante::api {

void register_controller_routes(
    http::HttpServer& server,
    service::DanteService& dante_service,
    audio_bridge::AudioBridgeManager* audio_bridge = nullptr
);
void register_vsoundcard_routes(
    http::HttpServer& server,
    vsoundcard::VirtualSoundcardManager& manager,
    const std::string& app_version,
    const std::string& prefix = "/api/vsoundcard"
);
void register_update_routes(
    http::HttpServer& server,
    const std::string& app_version,
    const std::string& app_dir,
    const std::string& prefix = "/api/update"
);

} // namespace dante::api
