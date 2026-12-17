/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include "phon/phon_gatt.hpp"
#include "phon/types.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace openhaylou::desktop::platform {

// Bluetooth service identifiers (internal transport layer only — never shown in UI)
inline constexpr std::string_view kUuidHaylouControl = "0000fd3d-0000-1000-8000-00805f9b34fb";
inline constexpr std::string_view kUuidT021Fallback  = "df21fe2c-2515-4fdb-8886-f12c4d67927c";
inline constexpr std::string_view kUuidJieliRcspOta  = "00001101-0000-1000-8000-00805f9b34fb";
inline constexpr uint16_t kShortUuidHaylouControl    = 0xFD3D;
inline constexpr uint16_t kShortUuidJieliSpp         = 0x1101;
inline constexpr uint8_t  kDefaultS40RfcommChannel   = 10;

struct PairedBtDevice {
    std::string device_token;           // Internal opaque runtime key (never displayed)
    std::string display_name;           // Sanitized friendly device name
    std::string redacted_address;       // Always "XX:XX:XX:XX:XX:XX"
    bool is_connected = false;
    bool is_haylou_candidate = false;
    int rssi_dbm = 0;
    phon::FirmwareFlavor firmware_flavor = phon::FirmwareFlavor::OpenHaylou;
    std::optional<phon::PhonBeaconInfo> phon_beacon{};
    phon::ModelId model_hint = phon::ModelId::S40;
};

struct HostCodecOption {
    std::string id;
    std::string label;
    bool is_active = false;
    bool is_user_selectable = false;
};

struct HostAudioTelemetry {
    std::string os_name;
    std::string audio_backend;
    std::string bluetooth_backend;
    std::string endpoint_name;
    bool is_bluetooth_output = false;
    std::string active_codec;
    uint32_t sample_rate_hz = 48000;
    uint32_t bit_depth = 24;
    uint32_t channels = 2;
    uint32_t buffer_frames = 512;
    double latency_ms = 10.67;
    std::string codec_guidance;
    std::vector<HostCodecOption> codec_options;
};

struct FontPaths {
    std::vector<std::string> sans_regular_candidates;
    std::vector<std::string> mono_regular_candidates;
};

class IRfcommStream {
public:
    virtual ~IRfcommStream() = default;

    virtual bool is_open() const = 0;
    virtual ptrdiff_t write(const uint8_t* data, size_t len) = 0;
    virtual ptrdiff_t read(uint8_t* buffer, size_t max_len, uint32_t timeout_ms) = 0;
    virtual void close() = 0;
};

class IGattClientSession {
public:
    virtual ~IGattClientSession() = default;

    virtual bool is_open() const = 0;
    virtual bool write_command(const uint8_t* data, size_t len) = 0;
    virtual bool write_ota_stream(const uint8_t* data, size_t len) = 0;
    virtual std::vector<uint8_t> read_cached_command(uint32_t timeout_ms) = 0;
    virtual size_t max_att_write_limit() const = 0;
    virtual void set_on_notification(std::function<void(const uint8_t*, size_t)> cb) = 0;
    virtual void set_on_closed(std::function<void()> cb) = 0;
    virtual void close() = 0;
};

class IPlatformSystemBridge {
public:
    virtual ~IPlatformSystemBridge() = default;

    virtual void set_bluetooth_discovery_enabled(bool enabled) { (void)enabled; }
    virtual void start_ble_scan() {}
    virtual void stop_ble_scan() {}
    virtual void set_on_ble_devices_updated(std::function<void(std::vector<PairedBtDevice>)> cb) { (void)cb; }
    virtual void set_on_adapter_state_changed(std::function<void(bool available)> cb) { (void)cb; }

    virtual std::string platform_summary() const = 0;

    virtual std::vector<PairedBtDevice> list_paired_bluetooth_devices() = 0;

    virtual std::unique_ptr<IRfcommStream> open_rfcomm_stream(
        const std::string& device_token,
        std::string_view service_uuid,
        uint8_t fallback_channel,
        std::string* out_error) = 0;

    virtual std::unique_ptr<IGattClientSession> open_gatt_session(
        const std::string& device_token,
        std::string* out_error) {
        (void)device_token;
        if (out_error) {
            *out_error = "Phon BLE GATT is not supported on this platform";
        }
        return nullptr;
    }

    virtual bool prime_rcsp_spp_slot(
        const std::string& device_token,
        uint32_t hold_ms,
        uint32_t settle_ms,
        std::string* out_error) = 0;

    virtual HostAudioTelemetry query_host_audio_telemetry() = 0;

    virtual bool select_host_bluetooth_codec(
        std::string_view codec_id,
        std::string* out_message) = 0;

    virtual FontPaths system_font_candidates() const = 0;
};

std::unique_ptr<IPlatformSystemBridge> create_platform_system_bridge();

// Deterministic self-test for async Bluetooth RunLoop timeout/cancellation memory safety (ASan/TSan).
bool verify_async_timeout_safety_self_test();

std::string redact_mac_address(std::string_view raw_mac_or_any);
std::string make_stable_bt_token(std::string_view prefix, std::string_view raw_address);
std::string sanitize_device_label(std::string_view raw_label, std::string_view fallback_label = "Audio Output");
bool looks_like_haylou_device_name(std::string_view name);

} // namespace openhaylou::desktop::platform
