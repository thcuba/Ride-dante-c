#pragma once

#include <string>
#include <vector>

#include "dante/types.hpp"

namespace dante::platform {

bool is_windows();
std::string platform_name();
std::string arch_name();
std::string hostname();
std::string os_release();
std::string iso_timestamp_now();
int64_t epoch_ms_now();
int64_t monotonic_ns_now();

bool is_safe_command_name(const std::string& cmd);
bool command_exists(const std::string& cmd);
std::string run_command_capture(const std::string& cmd, const std::vector<std::string>& args, int timeout_ms = 2500, bool* ok = nullptr);

std::string resolve_data_dir(const std::string& base_dir);
std::string format_missing_host_tool_note(const std::string& tool);
std::vector<HostNetworkInterface> list_ipv4_interfaces();
bool file_exists(const std::string& path);
std::string read_text_file(const std::string& path, bool* ok = nullptr);
bool write_text_file(const std::string& path, const std::string& content);
bool ensure_directory(const std::string& dir);
bool is_writable_directory(const std::string& dir);
std::string read_env(const char* name);

} // namespace dante::platform
