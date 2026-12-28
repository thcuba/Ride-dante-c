#include "dante/platform.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

#ifdef _WIN32
#include <winsock2.h>
#include <iphlpapi.h>
#include <windows.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/if_packet.h>
#endif
#endif

#include "dante/subnet_scanner.hpp"

namespace dante::platform {

bool is_windows() {
#ifdef _WIN32
    return true;
#else
    return false;
#endif
}

std::string platform_name() {
#ifdef _WIN32
    return "win32";
#elif defined(__APPLE__)
    return "darwin";
#else
    return "linux";
#endif
}

std::string arch_name() {
#if defined(__x86_64__) || defined(_M_X64)
    return "x64";
#elif defined(__aarch64__) || defined(_M_ARM64)
    return "arm64";
#elif defined(__i386__) || defined(_M_IX86)
    return "ia32";
#else
    return "unknown";
#endif
}

std::string hostname() {
#ifdef _WIN32
    char buf[256] = {};
    DWORD sz = sizeof(buf);
    if (GetComputerNameA(buf, &sz)) return std::string(buf, sz);
    return "localhost";
#else
    char buf[256] = {};
    if (gethostname(buf, sizeof(buf) - 1) == 0) return std::string(buf);
    return "localhost";
#endif
}

std::string os_release() {
#ifdef _WIN32
    return "windows";
#else
    struct utsname uts {};
    if (uname(&uts) == 0) return std::string(uts.release);
    return "unknown";
#endif
}

std::string iso_timestamp_now() {
    using namespace std::chrono;
    auto now = system_clock::now();
    auto ms = duration_cast<milliseconds>(now.time_since_epoch()) % 1000;
    std::time_t tt = system_clock::to_time_t(now);
    std::tm utc {};
#ifdef _WIN32
    gmtime_s(&utc, &tt);
#else
    gmtime_r(&tt, &utc);
#endif
    char buf[64];
    std::snprintf(
        buf,
        sizeof(buf),
        "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ",
        utc.tm_year + 1900,
        utc.tm_mon + 1,
        utc.tm_mday,
        utc.tm_hour,
        utc.tm_min,
        utc.tm_sec,
        static_cast<int>(ms.count())
    );
    return std::string(buf);
}

int64_t epoch_ms_now() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

int64_t monotonic_ns_now() {
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}

bool is_safe_command_name(const std::string& cmd) {
    if (cmd.empty() || cmd.size() > 64) return false;
    for (unsigned char c : cmd) {
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

std::string read_env(const char* name) {
    const char* val = std::getenv(name);
    return val ? std::string(val) : "";
}

bool command_exists(const std::string& cmd) {
    if (!is_safe_command_name(cmd)) return false;
    std::string path_env = read_env("PATH");
    if (path_env.empty()) return false;
    char sep = is_windows() ? ';' : ':';
    size_t start = 0;
    while (start <= path_env.size()) {
        size_t end = path_env.find(sep, start);
        std::string dir = path_env.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!dir.empty()) {
            std::filesystem::path candidate = std::filesystem::path(dir) / cmd;
#ifdef _WIN32
            if (std::filesystem::exists(candidate) || std::filesystem::exists(candidate.string() + ".exe")) {
                return true;
            }
#else
            if (access(candidate.c_str(), X_OK) == 0) {
                return true;
            }
#endif
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return false;
}

std::string run_command_capture(const std::string& cmd, const std::vector<std::string>& args, int timeout_ms, bool* ok) {
    if (ok) *ok = false;
    if (!is_safe_command_name(cmd)) return "";
#ifdef _WIN32
    (void)args;
    (void)timeout_ms;
    return "";
#else
    int pipe_fd[2];
    if (pipe(pipe_fd) != 0) return "";

    pid_t pid = fork();
    if (pid < 0) {
        close(pipe_fd[0]);
        close(pipe_fd[1]);
        return "";
    }

    if (pid == 0) {
        close(pipe_fd[0]);
        dup2(pipe_fd[1], STDOUT_FILENO);
        close(pipe_fd[1]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        std::vector<char*> argv;
        argv.push_back(const_cast<char*>(cmd.c_str()));
        for (const auto& a : args) {
            argv.push_back(const_cast<char*>(a.c_str()));
        }
        argv.push_back(nullptr);
        execvp(cmd.c_str(), argv.data());
        _exit(127);
    }

    close(pipe_fd[1]);
    int flags = fcntl(pipe_fd[0], F_GETFL, 0);
    if (flags >= 0) fcntl(pipe_fd[0], F_SETFL, flags | O_NONBLOCK);

    std::string output;
    int64_t deadline = epoch_ms_now() + timeout_ms;
    char buf[4096];
    bool exited = false;
    int status = 0;

    while (true) {
        int64_t remaining = deadline - epoch_ms_now();
        if (remaining <= 0) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            break;
        }
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(pipe_fd[0], &rfds);
        struct timeval tv {};
        tv.tv_sec = static_cast<long>(std::min<int64_t>(remaining, 100) / 1000);
        tv.tv_usec = static_cast<long>((std::min<int64_t>(remaining, 100) % 1000) * 1000);
        int sel = select(pipe_fd[0] + 1, &rfds, nullptr, nullptr, &tv);
        if (sel > 0 && FD_ISSET(pipe_fd[0], &rfds)) {
            ssize_t n = read(pipe_fd[0], buf, sizeof(buf));
            if (n > 0) {
                if (output.size() < 262144) output.append(buf, static_cast<size_t>(n));
            } else if (n == 0) {
                waitpid(pid, &status, 0);
                exited = true;
                break;
            }
        }
        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid) {
            // Drain any remaining bytes
            while (true) {
                ssize_t n = read(pipe_fd[0], buf, sizeof(buf));
                if (n > 0 && output.size() < 262144) output.append(buf, static_cast<size_t>(n));
                else break;
            }
            exited = true;
            break;
        }
    }
    close(pipe_fd[0]);
    if (ok && exited && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        *ok = true;
    }
    return output;
#endif
}

std::string resolve_data_dir(const std::string& base_dir) {
    std::string override = read_env("DANTE_DATA_DIR");
    if (!override.empty()) {
        return std::filesystem::absolute(override).string();
    }
#ifdef _WIN32
    std::string local = read_env("LOCALAPPDATA");
    if (!local.empty()) {
        return (std::filesystem::path(local) / "DanteControlLinux").string();
    }
#endif
    return (std::filesystem::path(base_dir) / ".data").string();
}

std::string format_missing_host_tool_note(const std::string& tool) {
    if (is_windows()) {
        if (tool == "avahi") {
            return "Discovery Avahi non applicabile su Windows: verra usata la query multicast mDNS raw RFC-6762 su 224.0.0.251:5353.";
        }
        if (tool == "ptp4l") {
            return "linuxptp (ptp4l) e disponibile solo su Linux: su Windows il monitoraggio clock avviene via protocollo PTP/ConMon dei dispositivi Dante.";
        }
        return "PipeWire e disponibile solo su Linux: su Windows usa il modulo separato Virtual Soundcard (RTP/SAP UDP).";
    }
    if (tool == "avahi") {
        return "Pacchetto avahi-utils non installato su questo host Linux: installare con \"sudo apt install avahi-utils\" oppure usare la query mDNS raw in Packet Inspector.";
    }
    if (tool == "ptp4l") {
        return "Pacchetto linuxptp (ptp4l) non trovato: installare con \"sudo apt install linuxptp\" per sincronizzazione PTP hardware.";
    }
    return "PipeWire CLI (pw-cli) non rilevato su questo ambiente container.";
}

std::vector<HostNetworkInterface> list_ipv4_interfaces() {
    std::vector<HostNetworkInterface> result;
#ifdef _WIN32
    ULONG size = 15000;
    std::vector<uint8_t> buf(size);
    auto* addrs = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data());
    if (GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_PREFIX, nullptr, addrs, &size) == ERROR_BUFFER_OVERFLOW) {
        buf.resize(size);
        addrs = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data());
    }
    if (GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_PREFIX, nullptr, addrs, &size) == NO_ERROR) {
        for (auto* a = addrs; a; a = a->Next) {
            std::string mac = "00:00:00:00:00:00";
            if (a->PhysicalAddressLength == 6) {
                char mb[32];
                std::snprintf(mb, sizeof(mb), "%02x:%02x:%02x:%02x:%02x:%02x",
                    a->PhysicalAddress[0], a->PhysicalAddress[1], a->PhysicalAddress[2],
                    a->PhysicalAddress[3], a->PhysicalAddress[4], a->PhysicalAddress[5]);
                mac = mb;
            }
            for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
                if (u->Address.lpSockaddr && u->Address.lpSockaddr->sa_family == AF_INET) {
                    auto* sin = reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr);
                    char ipbuf[INET_ADDRSTRLEN] = {};
                    inet_ntop(AF_INET, &sin->sin_addr, ipbuf, sizeof(ipbuf));
                    HostNetworkInterface hni;
                    hni.name = a->AdapterName ? a->AdapterName : "eth";
                    hni.address = ipbuf;
                    hni.netmask = "255.255.255.0";
                    hni.mac = mac;
                    hni.internal = (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK);
                    hni.cidr = hni.address + "/" + std::to_string(u->OnLinkPrefixLength);
                    result.push_back(std::move(hni));
                }
            }
        }
    }
#else
    struct ifaddrs* ifaddr = nullptr;
    if (getifaddrs(&ifaddr) != 0 || !ifaddr) return result;

    std::map<std::string, std::string> mac_by_name;
    for (auto* ifa = ifaddr; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr) continue;
#ifdef __linux__
        if (ifa->ifa_addr->sa_family == AF_PACKET) {
            auto* s = reinterpret_cast<struct sockaddr_ll*>(ifa->ifa_addr);
            if (s->sll_halen == 6) {
                char mb[32];
                std::snprintf(mb, sizeof(mb), "%02x:%02x:%02x:%02x:%02x:%02x",
                    s->sll_addr[0], s->sll_addr[1], s->sll_addr[2],
                    s->sll_addr[3], s->sll_addr[4], s->sll_addr[5]);
                mac_by_name[ifa->ifa_name] = mb;
            }
        }
#endif
    }

    for (auto* ifa = ifaddr; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET) continue;
        auto* sin = reinterpret_cast<sockaddr_in*>(ifa->ifa_addr);
        char ipbuf[INET_ADDRSTRLEN] = {};
        if (!inet_ntop(AF_INET, &sin->sin_addr, ipbuf, sizeof(ipbuf))) continue;

        std::string mask = "255.255.255.0";
        if (ifa->ifa_netmask && ifa->ifa_netmask->sa_family == AF_INET) {
            auto* msin = reinterpret_cast<sockaddr_in*>(ifa->ifa_netmask);
            char mbuf[INET_ADDRSTRLEN] = {};
            if (inet_ntop(AF_INET, &msin->sin_addr, mbuf, sizeof(mbuf))) mask = mbuf;
        }

        HostNetworkInterface hni;
        hni.name = ifa->ifa_name;
        hni.address = ipbuf;
        hni.netmask = mask;
        auto it = mac_by_name.find(hni.name);
        hni.mac = it != mac_by_name.end() ? it->second : "00:00:00:00:00:00";
        hni.internal = (ifa->ifa_flags & IFF_LOOPBACK) != 0;
        int prefix = scanner::netmask_to_prefix_length(mask);
        hni.cidr = hni.address + "/" + std::to_string(prefix);
        result.push_back(std::move(hni));
    }
    freeifaddrs(ifaddr);
#endif
    return result;
}

bool file_exists(const std::string& path) {
    std::error_code ec;
    return std::filesystem::exists(path, ec);
}

std::string read_text_file(const std::string& path, bool* ok) {
    if (ok) *ok = false;
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) return "";
    std::ostringstream oss;
    oss << ifs.rdbuf();
    if (ok) *ok = true;
    return oss.str();
}

bool ensure_directory(const std::string& dir) {
    std::error_code ec;
    if (std::filesystem::exists(dir, ec)) return std::filesystem::is_directory(dir, ec);
    return std::filesystem::create_directories(dir, ec);
}

bool write_text_file(const std::string& path, const std::string& content) {
    std::filesystem::path p(path);
    if (p.has_parent_path()) ensure_directory(p.parent_path().string());
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs) return false;
    ofs.write(content.data(), static_cast<std::streamsize>(content.size()));
    return ofs.good();
}

bool is_writable_directory(const std::string& dir) {
#ifdef _WIN32
    return file_exists(dir);
#else
    return access(dir.c_str(), W_OK) == 0;
#endif
}

} // namespace dante::platform
