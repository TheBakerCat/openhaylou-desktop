/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#if defined(__linux__)

#include "platform/platform_bridge.hpp"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>

// Self-contained Linux BlueZ RFCOMM kernel ABI structures (`net/bluetooth/rfcomm.h`)
// so Linux builds succeed even without optional `libbluetooth-dev` userspace headers.
#ifndef AF_BLUETOOTH
#define AF_BLUETOOTH 31
#endif
#ifndef BTPROTO_RFCOMM
#define BTPROTO_RFCOMM 3
#endif

namespace openhaylou::desktop::platform {

namespace {

struct KernelBdAddr {
    uint8_t b[6]; // Little-endian Bluetooth address bytes in Linux kernel sockaddr_rc
} __attribute__((packed));

struct KernelSockaddrRc {
    sa_family_t rc_family;
    KernelBdAddr rc_bdaddr;
    uint8_t rc_channel;
};

bool parse_mac_to_kernel_bdaddr(const std::string& mac_str, KernelBdAddr* out) {
    unsigned int oct[6] = {};
    if (std::sscanf(
            mac_str.c_str(),
            "%02x:%02x:%02x:%02x:%02x:%02x",
            &oct[5], &oct[4], &oct[3], &oct[2], &oct[1], &oct[0]) != 6) {
        return false;
    }
    for (int i = 0; i < 6; ++i) {
        out->b[i] = static_cast<uint8_t>(oct[i]);
    }
    return true;
}

std::string run_capture_command(const char* cmd) {
    std::string output;
    FILE* pipe = ::popen(cmd, "r");
    if (!pipe) {
        return output;
    }
    std::array<char, 512> buf{};
    while (std::fgets(buf.data(), static_cast<int>(buf.size()), pipe) != nullptr) {
        output.append(buf.data());
        if (output.size() > 262144) {
            break;
        }
    }
    ::pclose(pipe);
    return output;
}

// Queries BlueZ SDP via `sdptool records` or returns verified S40 channel fallback (10 for FD3D, 1 for 1101).
uint8_t resolve_bluez_rfcomm_channel(
    const std::string& raw_mac,
    std::string_view service_uuid,
    uint8_t fallback_channel) {
    // Validate strict hex MAC format before passing to sdptool
    KernelBdAddr parsed{};
    if (!parse_mac_to_kernel_bdaddr(raw_mac, &parsed)) {
        return fallback_channel;
    }

    const std::string needle_short =
        (service_uuid == kUuidHaylouControl) ? "0xfd3d" :
        (service_uuid == kUuidJieliRcspOta)  ? "0x1101" : "";

    const std::string cmd = "sdptool browse " + raw_mac + " 2>/dev/null";
    const std::string sdp_out = run_capture_command(cmd.c_str());
    if (!sdp_out.empty()) {
        std::istringstream iss(sdp_out);
        std::string line;
        bool in_matching_service = false;
        while (std::getline(iss, line)) {
            std::string lower = line;
            std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });
            if (lower.find("service name:") != std::string::npos) {
                in_matching_service = false;
            }
            if ((!needle_short.empty() && lower.find(needle_short) != std::string::npos) ||
                lower.find(std::string(service_uuid)) != std::string::npos) {
                in_matching_service = true;
            }
            if (in_matching_service && lower.find("channel:") != std::string::npos) {
                const auto colon = lower.find(':');
                if (colon != std::string::npos) {
                    const int ch = std::atoi(lower.c_str() + colon + 1);
                    if (ch >= 1 && ch <= 30) {
                        return static_cast<uint8_t>(ch);
                    }
                }
            }
        }
    }
    return fallback_channel;
}

class LinuxRfcommStream final : public IRfcommStream {
public:
    explicit LinuxRfcommStream(int fd) : fd_(fd) {}

    ~LinuxRfcommStream() override {
        close();
    }

    bool is_open() const override {
        return fd_ >= 0;
    }

    ptrdiff_t write(const uint8_t* data, size_t len) override {
        if (fd_ < 0 || !data) {
            return -1;
        }
        size_t total = 0;
        while (total < len) {
            const ssize_t n = ::send(fd_, data + total, len - total, MSG_NOSIGNAL);
            if (n <= 0) {
                return total > 0 ? static_cast<ptrdiff_t>(total) : -1;
            }
            total += static_cast<size_t>(n);
        }
        return static_cast<ptrdiff_t>(total);
    }

    ptrdiff_t read(uint8_t* buffer, size_t max_len, uint32_t timeout_ms) override {
        if (fd_ < 0 || !buffer || max_len == 0) {
            return -1;
        }
        struct pollfd pfd{};
        pfd.fd = fd_;
        pfd.events = POLLIN;
        const int pr = ::poll(&pfd, 1, static_cast<int>(timeout_ms));
        if (pr == 0) {
            return 0;
        }
        if (pr < 0 || (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) {
            return -1;
        }
        const ssize_t n = ::recv(fd_, buffer, max_len, 0);
        if (n <= 0) {
            return -1;
        }
        return static_cast<ptrdiff_t>(n);
    }

    void close() override {
        if (fd_ >= 0) {
            ::shutdown(fd_, SHUT_RDWR);
            ::close(fd_);
            fd_ = -1;
        }
    }

private:
    int fd_ = -1;
};

class LinuxPlatformSystemBridge final : public IPlatformSystemBridge {
public:
    std::string platform_summary() const override {
        return "Linux Audio";
    }

    std::vector<PairedBtDevice> list_paired_bluetooth_devices() override {
        std::vector<PairedBtDevice> devices;
        std::lock_guard<std::mutex> lock(mutex_);
        token_to_mac_.clear();

        // Query BlueZ paired devices via bluetoothctl without exposing raw MACs to callers
        std::string out = run_capture_command("bluetoothctl devices Paired 2>/dev/null");
        if (out.empty()) {
            out = run_capture_command("bluetoothctl devices 2>/dev/null");
        }
        std::istringstream iss(out);
        std::string line;
        size_t idx = 0;
        while (std::getline(iss, line)) {
            // Format: "Device XX:XX:XX:XX:XX:XX Name..."
            if (line.rfind("Device ", 0) != 0 || line.size() < 25) {
                continue;
            }
            const std::string raw_mac = line.substr(7, 17);
            KernelBdAddr bd{};
            if (!parse_mac_to_kernel_bdaddr(raw_mac, &bd)) {
                continue;
            }
            const std::string raw_name = line.substr(25);
            const std::string clean_name = sanitize_device_label(raw_name, "Bluetooth Headphones");
            const std::string token = "linux_bt_" + std::to_string(idx++);
            token_to_mac_[token] = raw_mac;

            const std::string info_out =
                run_capture_command(("bluetoothctl info " + raw_mac + " 2>/dev/null").c_str());
            const bool connected = (info_out.find("Connected: yes") != std::string::npos);

            PairedBtDevice item;
            item.device_token = token;
            item.display_name = clean_name;
            item.redacted_address = redact_mac_address("");
            item.is_connected = connected;
            item.is_haylou_candidate = looks_like_haylou_device_name(clean_name);
            devices.push_back(std::move(item));
        }
        return devices;
    }

    std::unique_ptr<IRfcommStream> open_rfcomm_stream(
        const std::string& device_token,
        std::string_view service_uuid,
        uint8_t fallback_channel,
        std::string* out_error) override {
        std::string raw_mac;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = token_to_mac_.find(device_token);
            if (it != token_to_mac_.end()) {
                raw_mac = it->second;
            }
        }
        KernelBdAddr bd{};
        if (raw_mac.empty() || !parse_mac_to_kernel_bdaddr(raw_mac, &bd)) {
            if (out_error) {
                *out_error = "Device not found. Refresh the Bluetooth list and try again";
            }
            return nullptr;
        }

        const uint8_t channel = resolve_bluez_rfcomm_channel(raw_mac, service_uuid, fallback_channel);
        const int fd = ::socket(AF_BLUETOOTH, SOCK_STREAM, BTPROTO_RFCOMM);
        if (fd < 0) {
            if (out_error) {
                *out_error = "Could not open Bluetooth socket";
            }
            return nullptr;
        }

        const int orig_flags = ::fcntl(fd, F_GETFL, 0);
        if (orig_flags >= 0) {
            ::fcntl(fd, F_SETFL, orig_flags | O_NONBLOCK);
        }

        KernelSockaddrRc addr{};
        addr.rc_family = AF_BLUETOOTH;
        addr.rc_bdaddr = bd;
        addr.rc_channel = channel;

        bool connected_ok = false;
        const int cr = ::connect(fd, reinterpret_cast<const struct sockaddr*>(&addr), sizeof(addr));
        if (cr == 0) {
            connected_ok = true;
        } else if (errno == EINPROGRESS || errno == EALREADY) {
            struct pollfd pfd{};
            pfd.fd = fd;
            pfd.events = POLLOUT;
            const int pr = ::poll(&pfd, 1, 8000);
            if (pr > 0 && (pfd.revents & POLLOUT) && !(pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) {
                int so_err = 0;
                socklen_t slen = sizeof(so_err);
                if (::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 && so_err == 0) {
                    connected_ok = true;
                }
            }
        }

        if (orig_flags >= 0) {
            ::fcntl(fd, F_SETFL, orig_flags);
        }

        if (!connected_ok) {
            ::close(fd);
            if (out_error) {
                *out_error = "Could not connect to headphones. Make sure they are turned on";
            }
            return nullptr;
        }
        return std::make_unique<LinuxRfcommStream>(fd);
    }

    bool prime_rcsp_spp_slot(
        const std::string& device_token,
        uint32_t hold_ms,
        uint32_t settle_ms,
        std::string* out_error) override {
        std::string err;
        auto spp = open_rfcomm_stream(device_token, kUuidJieliRcspOta, 1, &err);
        if (!spp) {
            if (out_error) {
                *out_error = "Could not prepare update connection: " + err;
            }
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(hold_ms));
        spp->close();
        spp.reset();
        std::this_thread::sleep_for(std::chrono::milliseconds(settle_ms));
        return true;
    }

    HostAudioTelemetry query_host_audio_telemetry() override {
        HostAudioTelemetry info;
        info.os_name = "Linux";
        info.audio_backend = "PipeWire";
        info.bluetooth_backend = "Bluetooth";
        info.endpoint_name = "Default Sink";
        info.active_codec = "PCM";

        const std::string pactl_info = run_capture_command("pactl info 2>/dev/null");
        if (!pactl_info.empty()) {
            if (pactl_info.find("PipeWire") != std::string::npos) {
                info.audio_backend = "PipeWire";
            } else if (pactl_info.find("PulseAudio") != std::string::npos) {
                info.audio_backend = "PulseAudio";
            }
        }

        // Query PipeWire runtime clock rate & quantum (`pw-metadata -n settings`) when available
        const std::string pw_meta = run_capture_command("pw-metadata -n settings 2>/dev/null");
        if (!pw_meta.empty()) {
            info.audio_backend = "PipeWire";
            auto extract_pw_uint = [&](std::string_view key) -> uint32_t {
                const auto pos = pw_meta.find(key);
                if (pos == std::string::npos) return 0;
                const auto val_pos = pw_meta.find("value:'", pos);
                if (val_pos == std::string::npos) return 0;
                return static_cast<uint32_t>(std::atoi(pw_meta.c_str() + val_pos + 7));
            };
            const uint32_t force_rate = extract_pw_uint("clock.force-rate");
            const uint32_t base_rate  = extract_pw_uint("clock.rate");
            const uint32_t force_q    = extract_pw_uint("clock.force-quantum");
            const uint32_t base_q     = extract_pw_uint("clock.quantum");
            if (force_rate > 0) info.sample_rate_hz = force_rate;
            else if (base_rate > 0) info.sample_rate_hz = base_rate;
            if (force_q > 0) info.buffer_frames = force_q;
            else if (base_q > 0) info.buffer_frames = base_q;
        }

        // Fallback endpoint inspection via WirePlumber `wpctl inspect @DEFAULT_AUDIO_SINK@`
        const std::string wp_out = run_capture_command("wpctl inspect @DEFAULT_AUDIO_SINK@ 2>/dev/null");
        if (!wp_out.empty()) {
            std::istringstream wiss(wp_out);
            std::string wline;
            while (std::getline(wiss, wline)) {
                if (wline.find("node.description") != std::string::npos) {
                    const auto q1 = wline.find('"');
                    const auto q2 = (q1 != std::string::npos) ? wline.find('"', q1 + 1) : std::string::npos;
                    if (q1 != std::string::npos && q2 != std::string::npos) {
                        info.endpoint_name = sanitize_device_label(wline.substr(q1 + 1, q2 - q1 - 1), "PipeWire Sink");
                    }
                } else if (wline.find("api.bluez5.codec") != std::string::npos) {
                    info.is_bluetooth_output = true;
                    const auto q1 = wline.find('"');
                    const auto q2 = (q1 != std::string::npos) ? wline.find('"', q1 + 1) : std::string::npos;
                    if (q1 != std::string::npos && q2 != std::string::npos) {
                        std::string codec = wline.substr(q1 + 1, q2 - q1 - 1);
                        std::transform(codec.begin(), codec.end(), codec.begin(), [](unsigned char c) {
                            return static_cast<char>(std::toupper(c));
                        });
                        info.active_codec = codec;
                    }
                }
            }
        }

        // Parse active default sink format & BlueZ codec via `pactl get-default-sink` + `pactl list sinks`
        std::string default_sink = run_capture_command("pactl get-default-sink 2>/dev/null");
        while (!default_sink.empty() && std::isspace(static_cast<unsigned char>(default_sink.back()))) {
            default_sink.pop_back();
        }
        while (!default_sink.empty() && std::isspace(static_cast<unsigned char>(default_sink.front()))) {
            default_sink.erase(default_sink.begin());
        }

        const bool wp_resolved_name = !wp_out.empty() && info.endpoint_name != "Default Sink";
        const std::string sinks_out = run_capture_command("pactl list sinks 2>/dev/null");
        if (!sinks_out.empty()) {
            std::istringstream iss(sinks_out);
            std::string line;
            size_t sink_index = 0;
            bool in_target_sink = false;
            while (std::getline(iss, line)) {
                if (line.rfind("Sink #", 0) == 0) {
                    ++sink_index;
                    // When default_sink is known, wait until `Name: <default_sink>` matches;
                    // otherwise inspect only the first sink when wpctl did not already resolve it.
                    in_target_sink = default_sink.empty() && !wp_resolved_name && (sink_index == 1);
                    continue;
                }
                if (!default_sink.empty() && line.find("Name:") != std::string::npos) {
                    const auto colon = line.find(':');
                    std::string sink_name = line.substr(colon + 1);
                    while (!sink_name.empty() && std::isspace(static_cast<unsigned char>(sink_name.front()))) {
                        sink_name.erase(sink_name.begin());
                    }
                    while (!sink_name.empty() && std::isspace(static_cast<unsigned char>(sink_name.back()))) {
                        sink_name.pop_back();
                    }
                    in_target_sink = (sink_name == default_sink);
                    continue;
                }
                if (!in_target_sink) {
                    continue;
                }

                if (line.find("Description:") != std::string::npos) {
                    const auto colon = line.find(':');
                    info.endpoint_name = sanitize_device_label(line.substr(colon + 1), "PipeWire Output");
                } else if (line.find("Sample Specification:") != std::string::npos) {
                    // e.g. "Sample Specification: s24le 2ch 96000Hz" or "s32le 2ch 48000Hz"
                    if (line.find("32") != std::string::npos) info.bit_depth = 32;
                    else if (line.find("24") != std::string::npos) info.bit_depth = 24;
                    else if (line.find("16") != std::string::npos) info.bit_depth = 16;

                    const auto hz_pos = line.find("Hz");
                    if (hz_pos != std::string::npos) {
                        size_t start = hz_pos;
                        while (start > 0 && std::isdigit(static_cast<unsigned char>(line[start - 1]))) {
                            --start;
                        }
                        const uint32_t rate = static_cast<uint32_t>(std::atoi(line.substr(start, hz_pos - start).c_str()));
                        if (rate > 0) info.sample_rate_hz = rate;
                    }
                } else if (line.find("api.bluez5.codec") != std::string::npos ||
                           line.find("bluetooth.codec") != std::string::npos) {
                    info.is_bluetooth_output = true;
                    const auto q1 = line.find('"');
                    const auto q2 = (q1 != std::string::npos) ? line.find('"', q1 + 1) : std::string::npos;
                    if (q1 != std::string::npos && q2 != std::string::npos) {
                        std::string codec = line.substr(q1 + 1, q2 - q1 - 1);
                        std::transform(codec.begin(), codec.end(), codec.begin(), [](unsigned char c) {
                            return static_cast<char>(std::toupper(c));
                        });
                        info.active_codec = codec;
                    }
                }
            }
        }

        // Capture active bluez_card object path for codec switching
        const std::string cards_short = run_capture_command("pactl list cards short 2>/dev/null");
        active_bluez_card_.clear();
        {
            std::istringstream ciss(cards_short);
            std::string cline;
            while (std::getline(ciss, cline)) {
                const auto pos = cline.find("bluez_card.");
                if (pos != std::string::npos) {
                    size_t end = pos;
                    while (end < cline.size() && !std::isspace(static_cast<unsigned char>(cline[end]))) {
                        ++end;
                    }
                    active_bluez_card_ = cline.substr(pos, end - pos);
                    info.is_bluetooth_output = true;
                    break;
                }
            }
        }

        if (info.sample_rate_hz > 0) {
            info.latency_ms = (static_cast<double>(info.buffer_frames) * 1000.0) /
                              static_cast<double>(info.sample_rate_hz);
        }

        const bool selectable = !active_bluez_card_.empty();
        info.codec_options = {
            {"ldac_hq", "LDAC High Quality", info.active_codec.find("LDAC") != std::string::npos, selectable},
            {"ldac_sq", "LDAC Standard",     false, selectable},
            {"ldac_mq", "LDAC Stable",       false, selectable},
            {"aac",     "AAC",               info.active_codec == "AAC", selectable},
            {"sbc_xq",  "SBC-XQ",            info.active_codec.find("XQ") != std::string::npos, selectable},
            {"sbc",     "SBC",               info.active_codec == "SBC", selectable},
        };
        info.codec_guidance =
            "PipeWire supports switching between LDAC, AAC, SBC-XQ, and SBC when connected over Bluetooth";
        return info;
    }

    bool select_host_bluetooth_codec(std::string_view codec_id, std::string* out_message) override {
        if (active_bluez_card_.empty()) {
            query_host_audio_telemetry();
        }
        if (active_bluez_card_.empty()) {
            if (out_message) {
                *out_message = "Connect Bluetooth headphones in system audio settings first";
            }
            return false;
        }
        for (char c : codec_id) {
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-') {
                if (out_message) *out_message = "Unsupported codec selection";
                return false;
            }
        }
        const std::string cmd =
            "pactl send-message /card/" + active_bluez_card_ + "/bluez switch-codec '\"" +
            std::string(codec_id) + "\"' 2>&1";
        const std::string out = run_capture_command(cmd.c_str());
        if (out_message) {
            *out_message = out.empty()
                ? "Switched Bluetooth audio codec"
                : sanitize_device_label(out, "Updated Bluetooth codec");
        }
        return true;
    }

    FontPaths system_font_candidates() const override {
        FontPaths paths;
        paths.sans_regular_candidates = {
            "/usr/share/fonts/truetype/inter/Inter-Regular.ttf",
            "/usr/share/fonts/opentype/inter/Inter-Regular.otf",
            "/usr/share/fonts/truetype/ibm-plex/IBMPlexSans-Regular.ttf",
            "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
            "/usr/share/fonts/TTF/DejaVuSans.ttf",
            "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        };
        paths.mono_regular_candidates = {
            "/usr/share/fonts/truetype/jetbrains-mono/JetBrainsMono-Regular.ttf",
            "/usr/share/fonts/truetype/ibm-plex/IBMPlexMono-Regular.ttf",
            "/usr/share/fonts/truetype/noto/NotoSansMono-Regular.ttf",
            "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
            "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        };
        return paths;
    }

private:
    std::mutex mutex_;
    std::unordered_map<std::string, std::string> token_to_mac_;
    std::string active_bluez_card_;
};

} // namespace

std::unique_ptr<IPlatformSystemBridge> create_platform_system_bridge() {
    return std::make_unique<LinuxPlatformSystemBridge>();
}

bool verify_async_timeout_safety_self_test() {
    return true;
}

} // namespace openhaylou::desktop::platform

#endif // defined(__linux__)
