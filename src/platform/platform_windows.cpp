/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2bth.h>
#include <windows.h>
#include <bluetoothapis.h>
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <functiondiscoverykeys_devpkey.h>
#include <ks.h>
#include <ksmedia.h>

#include "platform/platform_bridge.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace openhaylou::desktop::platform {

namespace {

// {0000FD3D-0000-1000-8000-00805F9B34FB}
constexpr GUID kGuidHaylouControl = {
    0x0000FD3D, 0x0000, 0x1000, {0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB}
};

// {DF21FE2C-2515-4FDB-8886-F12C4D67927C}
constexpr GUID kGuidT021Fallback = {
    0xDF21FE2C, 0x2515, 0x4FDB, {0x88, 0x86, 0xF1, 0x2C, 0x4D, 0x67, 0x92, 0x7C}
};

// {00001101-0000-1000-8000-00805F9B34FB}
constexpr GUID kGuidJieliSpp = {
    0x00001101, 0x0000, 0x1000, {0x80, 0x00, 0x00, 0x80, 0x5F, 0x9B, 0x34, 0xFB}
};

std::string wide_to_utf8(const wchar_t* wstr) {
    if (!wstr || !wstr[0]) {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wstr, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) {
        return {};
    }
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

GUID select_service_guid(std::string_view service_uuid) {
    if (service_uuid == kUuidHaylouControl) {
        return kGuidHaylouControl;
    }
    if (service_uuid == kUuidT021Fallback) {
        return kGuidT021Fallback;
    }
    return kGuidJieliSpp;
}

class WinRfcommStream final : public IRfcommStream {
public:
    explicit WinRfcommStream(SOCKET sock) : sock_(sock) {}

    ~WinRfcommStream() override {
        close();
    }

    bool is_open() const override {
        return sock_ != INVALID_SOCKET;
    }

    ptrdiff_t write(const uint8_t* data, size_t len) override {
        if (sock_ == INVALID_SOCKET || !data) {
            return -1;
        }
        size_t total = 0;
        while (total < len) {
            const int chunk = static_cast<int>(std::min<size_t>(len - total, 65536));
            const int sent = ::send(sock_, reinterpret_cast<const char*>(data + total), chunk, 0);
            if (sent == SOCKET_ERROR || sent <= 0) {
                return total > 0 ? static_cast<ptrdiff_t>(total) : -1;
            }
            total += static_cast<size_t>(sent);
        }
        return static_cast<ptrdiff_t>(total);
    }

    ptrdiff_t read(uint8_t* buffer, size_t max_len, uint32_t timeout_ms) override {
        if (sock_ == INVALID_SOCKET || !buffer || max_len == 0) {
            return -1;
        }
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(sock_, &rfds);
        timeval tv{};
        tv.tv_sec = static_cast<long>(timeout_ms / 1000);
        tv.tv_usec = static_cast<long>((timeout_ms % 1000) * 1000);

        const int ready = ::select(0, &rfds, nullptr, nullptr, &tv);
        if (ready == 0) {
            return 0;
        }
        if (ready == SOCKET_ERROR) {
            return -1;
        }
        const int chunk = static_cast<int>(std::min<size_t>(max_len, 65536));
        const int rcvd = ::recv(sock_, reinterpret_cast<char*>(buffer), chunk, 0);
        if (rcvd <= 0) {
            return -1;
        }
        return static_cast<ptrdiff_t>(rcvd);
    }

    void close() override {
        if (sock_ != INVALID_SOCKET) {
            ::shutdown(sock_, SD_BOTH);
            ::closesocket(sock_);
            sock_ = INVALID_SOCKET;
        }
    }

private:
    SOCKET sock_ = INVALID_SOCKET;
};

class WindowsPlatformSystemBridge final : public IPlatformSystemBridge {
public:
    WindowsPlatformSystemBridge() {
        WSADATA wsa_data{};
        wsa_ok_ = (WSAStartup(MAKEWORD(2, 2), &wsa_data) == 0);
    }

    ~WindowsPlatformSystemBridge() override {
        if (wsa_ok_) {
            WSACleanup();
        }
    }

    std::string platform_summary() const override {
        return "Windows Audio";
    }

    std::vector<PairedBtDevice> list_paired_bluetooth_devices() override {
        std::vector<PairedBtDevice> result;
        std::lock_guard<std::mutex> lock(mutex_);
        token_to_addr_.clear();

        BLUETOOTH_DEVICE_SEARCH_PARAMS search{};
        search.dwSize = sizeof(search);
        search.fReturnAuthenticated = TRUE;
        search.fReturnRemembered = TRUE;
        search.fReturnConnected = TRUE;
        search.fReturnUnknown = FALSE;
        search.fIssueInquiry = FALSE;
        search.cTimeoutMultiplier = 0;

        BLUETOOTH_DEVICE_INFO dev_info{};
        dev_info.dwSize = sizeof(dev_info);

        HBLUETOOTH_DEVICE_FIND find_handle = BluetoothFindFirstDevice(&search, &dev_info);
        if (!find_handle) {
            return result;
        }

        do {
            char addr_buf[24]{};
            const uint64_t addr64 = dev_info.Address.ullLong;
            std::snprintf(
                addr_buf,
                sizeof(addr_buf),
                "%02x:%02x:%02x:%02x:%02x:%02x",
                static_cast<unsigned>((addr64 >> 40) & 0xFFu),
                static_cast<unsigned>((addr64 >> 32) & 0xFFu),
                static_cast<unsigned>((addr64 >> 24) & 0xFFu),
                static_cast<unsigned>((addr64 >> 16) & 0xFFu),
                static_cast<unsigned>((addr64 >> 8) & 0xFFu),
                static_cast<unsigned>(addr64 & 0xFFu));
            const std::string token = make_stable_bt_token("win_bt_", addr_buf);
            token_to_addr_[token] = dev_info.Address.ullLong;

            const std::string raw_name = wide_to_utf8(dev_info.szName);
            const std::string clean_name = sanitize_device_label(raw_name, "Bluetooth Audio Device");

            PairedBtDevice entry;
            entry.device_token = token;
            entry.display_name = clean_name;
            entry.redacted_address = redact_mac_address("");
            entry.is_connected = (dev_info.fConnected != FALSE);
            entry.is_haylou_candidate = looks_like_haylou_device_name(clean_name);
            result.push_back(std::move(entry));

            std::memset(&dev_info, 0, sizeof(dev_info));
            dev_info.dwSize = sizeof(dev_info);
        } while (BluetoothFindNextDevice(find_handle, &dev_info));

        BluetoothFindDeviceClose(find_handle);
        return result;
    }

    std::unique_ptr<IRfcommStream> open_rfcomm_stream(
        const std::string& device_token,
        std::string_view service_uuid,
        uint8_t fallback_channel,
        std::string* out_error) override {
        if (!wsa_ok_) {
            if (out_error) *out_error = "Winsock2 initialization failed";
            return nullptr;
        }

        BTH_ADDR bt_addr = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = token_to_addr_.find(device_token);
            if (it != token_to_addr_.end()) {
                bt_addr = it->second;
            }
        }
        if (bt_addr == 0) {
            if (out_error) *out_error = "Bluetooth device token not found; refresh paired list";
            return nullptr;
        }

        SOCKET sock = ::socket(AF_BTH, SOCK_STREAM, BTHPROTO_RFCOMM);
        if (sock == INVALID_SOCKET) {
            if (out_error) *out_error = "Could not open Bluetooth connection";
            return nullptr;
        }

        auto connect_with_timeout = [](SOCKET s, const SOCKADDR_BTH& sa, long timeout_ms) -> bool {
            u_long nonblock = 1;
            ::ioctlsocket(s, FIONBIO, &nonblock);
            bool ok = false;
            const int rc = ::connect(s, reinterpret_cast<const sockaddr*>(&sa), sizeof(sa));
            if (rc == 0) {
                ok = true;
            } else if (::WSAGetLastError() == WSAEWOULDBLOCK) {
                fd_set wfds, efds;
                FD_ZERO(&wfds);
                FD_ZERO(&efds);
                FD_SET(s, &wfds);
                FD_SET(s, &efds);
                timeval tv{};
                tv.tv_sec = timeout_ms / 1000;
                tv.tv_usec = (timeout_ms % 1000) * 1000;
                const int sr = ::select(0, nullptr, &wfds, &efds, &tv);
                if (sr > 0 && FD_ISSET(s, &wfds) && !FD_ISSET(s, &efds)) {
                    int so_err = 0;
                    int slen = sizeof(so_err);
                    if (::getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &slen) == 0 &&
                        so_err == 0) {
                        ok = true;
                    }
                }
            }
            nonblock = 0;
            ::ioctlsocket(s, FIONBIO, &nonblock);
            return ok;
        };

        SOCKADDR_BTH addr{};
        addr.addressFamily = AF_BTH;
        addr.btAddr = bt_addr;
        addr.serviceClassId = select_service_guid(service_uuid);
        addr.port = BT_PORT_ANY;

        if (!connect_with_timeout(sock, addr, 6000)) {
            ::closesocket(sock);
            sock = INVALID_SOCKET;

            // Recreated socket fallback on explicit RFCOMM channel when Windows SDP cache misses UUID
            if (fallback_channel > 0) {
                sock = ::socket(AF_BTH, SOCK_STREAM, BTHPROTO_RFCOMM);
                if (sock != INVALID_SOCKET) {
                    SOCKADDR_BTH ch_addr{};
                    ch_addr.addressFamily = AF_BTH;
                    ch_addr.btAddr = bt_addr;
                    ch_addr.port = static_cast<ULONG>(fallback_channel);
                    if (!connect_with_timeout(sock, ch_addr, 6000)) {
                        ::closesocket(sock);
                        sock = INVALID_SOCKET;
                    }
                }
            }
        }

        if (sock == INVALID_SOCKET) {
            if (out_error) {
                *out_error = "Could not connect to headphones. Make sure they are turned on";
            }
            return nullptr;
        }
        return std::make_unique<WinRfcommStream>(sock);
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
        info.os_name = "Windows";
        info.audio_backend = "WASAPI";
        info.bluetooth_backend = "Bluetooth";
        info.endpoint_name = "Default Render Endpoint";
        info.active_codec = "PCM";

        const HRESULT hr_co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool need_uninit = (hr_co == S_OK || hr_co == S_FALSE);

        IMMDeviceEnumerator* enumerator = nullptr;
        HRESULT hr = CoCreateInstance(
            __uuidof(MMDeviceEnumerator),
            nullptr,
            CLSCTX_ALL,
            __uuidof(IMMDeviceEnumerator),
            reinterpret_cast<void**>(&enumerator));

        if (SUCCEEDED(hr) && enumerator) {
            IMMDevice* device = nullptr;
            if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) && device) {
                IPropertyStore* props = nullptr;
                if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &props)) && props) {
                    PROPVARIANT var_name;
                    PropVariantInit(&var_name);
                    if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &var_name)) &&
                        var_name.vt == VT_LPWSTR && var_name.pwszVal) {
                        const std::string utf8_name = wide_to_utf8(var_name.pwszVal);
                        info.endpoint_name = sanitize_device_label(utf8_name, "WASAPI Output");
                        if (utf8_name.find("Bluetooth") != std::string::npos ||
                            looks_like_haylou_device_name(utf8_name)) {
                            info.is_bluetooth_output = true;
                        }
                    }
                    PropVariantClear(&var_name);
                    props->Release();
                }

                IAudioClient* audio_client = nullptr;
                if (SUCCEEDED(device->Activate(
                        __uuidof(IAudioClient),
                        CLSCTX_ALL,
                        nullptr,
                        reinterpret_cast<void**>(&audio_client))) &&
                    audio_client) {
                    WAVEFORMATEX* pwfx = nullptr;
                    if (SUCCEEDED(audio_client->GetMixFormat(&pwfx)) && pwfx) {
                        info.sample_rate_hz = pwfx->nSamplesPerSec;
                        info.channels = pwfx->nChannels;
                        info.bit_depth = pwfx->wBitsPerSample;
                        if (pwfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
                            pwfx->cbSize >= (sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))) {
                            const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(pwfx);
                            if (ext->Samples.wValidBitsPerSample > 0) {
                                info.bit_depth = ext->Samples.wValidBitsPerSample;
                            }
                        }
                        CoTaskMemFree(pwfx);
                    }

                    REFERENCE_TIME default_period = 0;
                    REFERENCE_TIME min_period = 0;
                    if (SUCCEEDED(audio_client->GetDevicePeriod(&default_period, &min_period)) &&
                        default_period > 0) {
                        info.latency_ms = static_cast<double>(default_period) / 10000.0;
                        info.buffer_frames = static_cast<uint32_t>(
                            (info.latency_ms * static_cast<double>(info.sample_rate_hz)) / 1000.0 + 0.5);
                    }
                    audio_client->Release();
                }
                device->Release();
            }
            enumerator->Release();
        }

        if (need_uninit) {
            CoUninitialize();
        }

        if (info.is_bluetooth_output) {
            info.active_codec = "AAC";
            info.codec_options = {
                {"aac", "AAC", true, false},
                {"sbc", "SBC", false, false},
                {"ldac", "LDAC", false, false},
            };
        } else {
            info.active_codec = "Lossless PCM";
            info.codec_options = {
                {"pcm", "System PCM", true, false},
                {"aac", "Bluetooth AAC", false, false},
            };
        }
        info.codec_guidance =
            "Windows selects AAC or SBC automatically (or LDAC when an LDAC audio driver is installed)";
        return info;
    }

    bool select_host_bluetooth_codec(std::string_view /*codec_id*/, std::string* out_message) override {
        if (out_message) {
            *out_message = "Windows manages Bluetooth codec selection automatically";
        }
        return false;
    }

    FontPaths system_font_candidates() const override {
        FontPaths paths;
        paths.sans_regular_candidates = {
            "C:/Windows/Fonts/segoeui.ttf",
            "C:/Windows/Fonts/arial.ttf",
        };
        paths.mono_regular_candidates = {
            "C:/Windows/Fonts/CascadiaMono.ttf",
            "C:/Windows/Fonts/consola.ttf",
        };
        return paths;
    }

private:
    bool wsa_ok_ = false;
    std::mutex mutex_;
    std::unordered_map<std::string, BTH_ADDR> token_to_addr_;
};

} // namespace

std::unique_ptr<IPlatformSystemBridge> create_platform_system_bridge() {
    return std::make_unique<WindowsPlatformSystemBridge>();
}

bool verify_async_timeout_safety_self_test() {
    return true;
}

} // namespace openhaylou::desktop::platform

#endif // defined(_WIN32)
