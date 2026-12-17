/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "core_controller.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <random>
#include <sstream>

namespace openhaylou::desktop {

namespace {

std::array<double, 10> preset_display_curve(phon::EqPreset preset, phon::SoundMarketPreset market) {
    if (market != phon::SoundMarketPreset::None) {
        switch (market) {
            case phon::SoundMarketPreset::MarketMode6:
                return {-1.0, 0.5, 1.5, 2.0, 2.5, 3.0, 2.0, 1.0, 0.0, -1.0};
            case phon::SoundMarketPreset::MarketMode7:
                return {-2.0, -1.5, -0.5, 0.0, 0.5, 1.5, 3.0, 4.0, 4.5, 3.5};
            case phon::SoundMarketPreset::MarketMode8:
                return {5.5, 6.0, 4.0, 1.0, -0.5, 0.0, 1.5, 2.5, 2.0, 1.0};
            case phon::SoundMarketPreset::MarketMode9:
                return {0.5, 1.0, 0.5, 0.0, 0.0, 0.5, 1.0, 1.5, 1.0, 0.0};
            case phon::SoundMarketPreset::None:
                break;
        }
    }
    switch (preset) {
        case phon::EqPreset::Default:
            return {0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
        case phon::EqPreset::Subwoofer:
        case phon::EqPreset::Bass:
            return {5.5, 7.0, 6.0, 2.5, 0.0, -0.5, 0.0, 0.5, 1.0, 0.5};
        case phon::EqPreset::Rock:
            return {4.0, 3.5, 1.5, -1.0, -1.5, 0.5, 2.5, 3.5, 3.5, 2.5};
        case phon::EqPreset::Soft:
            return {-1.0, 0.0, 1.0, 1.5, 1.0, 0.5, -0.5, -1.5, -2.0, -2.5};
        case phon::EqPreset::Classical:
            return {2.0, 1.5, 0.5, 0.0, 0.0, 0.5, 2.0, 3.0, 3.5, 3.0};
        case phon::EqPreset::Vocal:
            return {-2.0, -1.0, 0.5, 2.0, 3.5, 3.5, 2.5, 1.0, -0.5, -1.0};
        case phon::EqPreset::Pop:
            return {2.5, 3.0, 1.5, 0.0, -0.5, 1.0, 2.5, 3.0, 2.5, 1.5};
        default:
            return {0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
    }
}

phon::TouchGestureAction next_gesture_action(phon::TouchGestureAction cur) {
    static constexpr phon::TouchGestureAction kOrder[] = {
        phon::TouchGestureAction::PlayPause,
        phon::TouchGestureAction::NextTrack,
        phon::TouchGestureAction::PreviousTrack,
        phon::TouchGestureAction::CycleAncMode,
        phon::TouchGestureAction::ToggleGameMode,
        phon::TouchGestureAction::VoiceAssistant,
        phon::TouchGestureAction::VolumeUp,
        phon::TouchGestureAction::VolumeDown,
        phon::TouchGestureAction::None,
    };
    for (size_t i = 0; i < std::size(kOrder); ++i) {
        if (kOrder[i] == cur) {
            return kOrder[(i + 1) % std::size(kOrder)];
        }
    }
    return phon::TouchGestureAction::PlayPause;
}

// Trims whitespace and clamps UTF-8 cleanly at codepoint boundaries without splitting multi-byte chars.
std::string clamp_utf8_device_name(std::string_view raw, size_t max_bytes = 31) {
    auto is_ws = [](char c) noexcept {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    while (!raw.empty() && is_ws(raw.front())) {
        raw.remove_prefix(1);
    }
    while (!raw.empty() && is_ws(raw.back())) {
        raw.remove_suffix(1);
    }
    std::string trimmed(raw);
    if (trimmed.size() <= max_bytes) {
        return trimmed;
    }
    size_t cut = max_bytes;
    while (cut > 0 && (static_cast<unsigned char>(trimmed[cut]) & 0xC0u) == 0x80u) {
        --cut;
    }
    trimmed.resize(cut);
    while (!trimmed.empty() && is_ws(trimmed.back())) {
        trimmed.pop_back();
    }
    return trimmed;
}

std::vector<phon::DeviceProfile> build_visible_catalog() {
    auto out = phon::DeviceRegistry::release_catalog_profiles();
    if (out.empty()) {
        out = phon::DeviceRegistry::all_profiles();
    }
    auto s40_it = std::find_if(out.begin(), out.end(), [](const phon::DeviceProfile& p) {
        return p.model_id == phon::ModelId::S40;
    });
    if (s40_it != out.end() && s40_it != out.begin()) {
        phon::DeviceProfile s40 = std::move(*s40_it);
        out.erase(s40_it);
        out.insert(out.begin(), std::move(s40));
    }
    return out;
}

dsp::PsychoacousticsState map_psycho_to_ui(const phon::PsychoacousticsConfig& c) {
    dsp::PsychoacousticsState ui_psy{};
    ui_psy.fletcher_munson_enabled = c.loudness.enabled;
    ui_psy.reference_spl_db = c.loudness.reference_spl_db;
    ui_psy.loudness_strength_pct = static_cast<uint8_t>(std::clamp(std::lround(c.loudness.strength * 100.0f), 0L, 100L));
    ui_psy.bs2b_preset = static_cast<dsp::Bs2bPreset>(std::min<uint8_t>(static_cast<uint8_t>(c.spatial.bs2b_preset), 3));
    ui_psy.mid_side_width_pct = c.spatial.mid_side_enabled
        ? static_cast<uint8_t>(std::clamp(std::lround(c.spatial.stereo_width * 100.0f), 50L, 150L))
        : 100u;
    ui_psy.warm_tube_enabled = c.harmonics.tube_warmth_enabled;
    ui_psy.warm_tube_drive_pct = static_cast<uint8_t>(std::clamp(std::lround(c.harmonics.tube_drive * 100.0f), 0L, 100L));
    ui_psy.psycho_bass_enabled = c.harmonics.psycho_bass_enabled;
    ui_psy.psycho_bass_blend_pct = static_cast<uint8_t>(std::clamp(std::lround(c.harmonics.psycho_bass_blend * 100.0f), 0L, 100L));
    ui_psy.psycho_bass_cutoff_hz = c.harmonics.psycho_bass_cutoff_hz;
    return ui_psy;
}

phon::PsychoacousticsConfig to_core_psycho(const dsp::PsychoacousticsState& config) {
    phon::PsychoacousticsConfig core_cfg = phon::default_psychoacoustics_config();
    core_cfg.loudness.enabled = config.fletcher_munson_enabled;
    core_cfg.loudness.reference_spl_db = config.reference_spl_db;
    core_cfg.loudness.listening_volume_pct = 0xFFu;
    core_cfg.loudness.strength = static_cast<float>(config.loudness_strength_pct) / 100.0f;
    core_cfg.loudness.auto_headroom = true;
    phon::apply_bs2b_preset(core_cfg.spatial, static_cast<phon::Bs2bPreset>(config.bs2b_preset));
    core_cfg.spatial.mid_side_enabled = (config.mid_side_width_pct != 100);
    core_cfg.spatial.stereo_width = static_cast<float>(config.mid_side_width_pct) / 100.0f;
    core_cfg.spatial.clip_protect = true;
    core_cfg.harmonics.tube_warmth_enabled = config.warm_tube_enabled;
    core_cfg.harmonics.tube_drive = static_cast<float>(config.warm_tube_drive_pct) / 100.0f;
    core_cfg.harmonics.psycho_bass_enabled = config.psycho_bass_enabled;
    core_cfg.harmonics.psycho_bass_cutoff_hz = config.psycho_bass_cutoff_hz;
    core_cfg.harmonics.psycho_bass_blend = static_cast<float>(config.psycho_bass_blend_pct) / 100.0f;
    return core_cfg;
}

dsp::PeripheralsConfigState map_peripheral_to_ui(const phon::PhonPeripheralConfig& pc) {
    dsp::PeripheralsConfigState ui_p{};
    ui_p.idle_to_standby_sec = pc.idle_to_standby_sec;
    ui_p.layflat_to_deep_sec = pc.layflat_to_deep_sec;
    ui_p.wom_threshold_mg = pc.wom_threshold_mg;
    ui_p.gestures_mask = pc.gestures_mask;
    ui_p.touch_enabled = (pc.touch_flags & phon::PhonTouchFlags::TouchEnabled) != 0;
    ui_p.palm_transparency_enabled = (pc.touch_flags & phon::PhonTouchFlags::PalmTransparency) != 0;
    ui_p.tap_enabled = (pc.touch_flags & phon::PhonTouchFlags::TouchTapEnabled) != 0;
    ui_p.palm_duck_media = (pc.touch_flags & phon::PhonTouchFlags::PalmDuckMedia) != 0;
    ui_p.palm_hold_ms = static_cast<uint16_t>(pc.palm_hold_ms_x10) * 10u;
    ui_p.palm_duck_pct = pc.palm_duck_pct;
    ui_p.led_mode = static_cast<dsp::LedIndicatorMode>(std::min<uint8_t>(static_cast<uint8_t>(pc.led_mode), 3));
    ui_p.led_brightness_pct = pc.led_brightness_pct;
    ui_p.led_red_enabled = (pc.led_color_mask & phon::PhonLedColorMask::Red) != 0;
    ui_p.led_white_enabled = (pc.led_color_mask & phon::PhonLedColorMask::White) != 0;
    dsp::heal_led_color_mask(ui_p);
    ui_p.imu_wear_enabled = (pc.imu_flags & phon::PhonImuFlags::WearDetectEnabled) != 0;
    ui_p.imu_wear_pause = (pc.imu_flags & phon::PhonImuFlags::WearAutoPause) != 0;
    ui_p.imu_wear_anc = (pc.imu_flags & phon::PhonImuFlags::WearAutoAnc) != 0;
    ui_p.imu_head_shake_stc_gate = (pc.imu_flags & phon::PhonImuFlags::HeadShakeSpeakGate) != 0;
    ui_p.auto_off_minutes = pc.auto_off_minutes;
    return ui_p;
}

std::string format_phon_firmware_version(
    const phon::PhonSessionSnapshot* ps,
    const phon::PhonDeviceState& ds) {
    if (ps && ps->has_build_info) {
        const auto& bi = ps->build_info;
        if (bi.is_release) {
            if (!bi.version_string.empty()) {
                if (bi.version_string.front() == 'v' || bi.version_string.front() == 'V') {
                    return bi.version_string;
                }
                return "v" + bi.version_string;
            }
            return "v" + std::to_string(bi.major) + "." + std::to_string(bi.minor) + "." + std::to_string(bi.patch);
        }
        if (!bi.version_string.empty()) {
            return bi.version_string;
        }
        return std::to_string(bi.major) + "." + std::to_string(bi.minor) + "." + std::to_string(bi.patch);
    }
    return std::to_string(ds.firmware_version[0]) + "." +
           std::to_string(ds.firmware_version[1]) + "." +
           std::to_string(ds.firmware_version[2]);
}

std::string format_epoch_ms_timestamp(int64_t epoch_ms) {
    const std::time_t secs = static_cast<std::time_t>(epoch_ms / 1000);
    std::tm tm_buf{};
#if defined(_WIN32)
    localtime_s(&tm_buf, &secs);
#else
    localtime_r(&secs, &tm_buf);
#endif
    char buf[32];
    if (std::strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_buf) == 0) {
        return "0000-00-00 00:00:00";
    }
    return std::string(buf);
}

uint32_t parse_uptime_prefix_ms(std::string_view line) noexcept {
    // Parse "[HH:MM:SS.mmm]" prefix if present in Phon device runtime logs
    if (line.size() < 14 || line[0] != '[') {
        return 0;
    }
    const size_t close = line.find(']');
    if (close == std::string_view::npos || close < 9) {
        return 0;
    }
    const std::string_view ts = line.substr(1, close - 1);
    unsigned hh = 0, mm = 0, ss = 0, ms = 0;
    std::string tmp(ts);
    if (std::sscanf(tmp.c_str(), "%u:%u:%u.%u", &hh, &mm, &ss, &ms) >= 3) {
        return static_cast<uint32_t>(((hh * 3600u + mm * 60u + ss) * 1000u) + ms);
    }
    return 0;
}

std::string trim_copy(std::string_view sv) {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
    return std::string(sv);
}

std::string format_uptime_short(uint32_t ms) {
    char buf[32];
    const uint32_t total_s = ms / 1000u;
    const uint32_t rem_ms = ms % 1000u;
    const uint32_t h = total_s / 3600u;
    const uint32_t m = (total_s / 60u) % 60u;
    const uint32_t s = total_s % 60u;
    std::snprintf(buf, sizeof(buf), "%02u:%02u:%02u.%03u", h, m, s, rem_ms);
    return std::string(buf);
}

} // namespace

struct CoreController::ActiveRfcommBridge {
    std::shared_ptr<platform::IPlatformSystemBridge> os_bridge;
    std::string device_token;

    std::mutex io_mutex;
    std::shared_ptr<platform::IRfcommStream> control_stream;
    std::shared_ptr<platform::IRfcommStream> ota_stream;

    std::atomic<bool> stop_rx{false};
    std::atomic<int64_t> last_rcsp_reset_ns{0};
    std::thread control_rx_thread;
    std::thread ota_rx_thread;
    std::weak_ptr<phon::CallbackTransport> callback_transport;

    ~ActiveRfcommBridge() {
        shutdown();
    }

    void shutdown() {
        stop_rx.store(true, std::memory_order_release);
        {
            std::lock_guard<std::mutex> lock(io_mutex);
            if (control_stream) {
                control_stream->close();
            }
            if (ota_stream) {
                ota_stream->close();
            }
        }
        if (control_rx_thread.joinable() && control_rx_thread.get_id() != std::this_thread::get_id()) {
            control_rx_thread.join();
        }
        if (ota_rx_thread.joinable() && ota_rx_thread.get_id() != std::this_thread::get_id()) {
            ota_rx_thread.join();
        }
        {
            std::lock_guard<std::mutex> lock(io_mutex);
            control_stream.reset();
            ota_stream.reset();
        }
    }
};

struct CoreController::ActiveGattBridge {
    std::mutex io_mutex;
    std::shared_ptr<platform::IPlatformSystemBridge> os_bridge;
    std::string device_token;
    bool closed_explicitly = false;
    std::shared_ptr<platform::IGattClientSession> session;
    std::weak_ptr<phon::CallbackTransport> callback_transport;

    ~ActiveGattBridge() {
        shutdown();
    }

    void wire_session_callbacks(const std::shared_ptr<platform::IGattClientSession>& sess) {
        if (!sess) {
            return;
        }
        const auto weak_cb = callback_transport;
        sess->set_on_notification([weak_cb](const uint8_t* bytes, size_t len) {
            if (auto cb = weak_cb.lock()) {
                cb->deliver_rx(phon::TransportChannel::PhonGatt, std::span<const uint8_t>(bytes, len));
            }
        });
        sess->set_on_closed([weak_cb]() {
            if (auto cb = weak_cb.lock()) {
                cb->deliver_state(phon::TransportChannel::PhonGatt, false, "GATT disconnected");
            }
        });
    }

    void shutdown() {
        std::shared_ptr<platform::IGattClientSession> s;
        {
            std::lock_guard<std::mutex> lk(io_mutex);
            closed_explicitly = true;
            s = std::move(session);
        }
        if (s) {
            s->close();
        }
    }
};

namespace {

phon::AncMode phon_anc_to_openhaylou(phon::PhonAncMode wire) {
    switch (wire) {
        case phon::PhonAncMode::On: return phon::AncMode::AncOn;
        case phon::PhonAncMode::Transparency: return phon::AncMode::Transparency;
        case phon::PhonAncMode::Adaptive: return phon::AncMode::Adaptive;
        default: return phon::AncMode::Off;
    }
}

phon::PhonAncMode openhaylou_anc_to_phon(phon::AncMode m) {
    switch (m) {
        case phon::AncMode::AncOn: return phon::PhonAncMode::On;
        case phon::AncMode::Transparency: return phon::PhonAncMode::Transparency;
        case phon::AncMode::Adaptive: return phon::PhonAncMode::Adaptive;
        default: return phon::PhonAncMode::Off;
    }
}

void apply_phon_caps_to_profile(
    phon::DeviceProfile& prof,
    const phon::PhonCapabilities& caps) {
    prof.capabilities = caps.to_device_capabilities();
}

bool has_smart_anc_v2_caps(const std::optional<phon::PhonCapabilities>& caps) noexcept {
    if (!caps) { return false; }
    constexpr uint64_t kSmartAncMask =
        phon::PhonFeatureFlags::QuietRoomAnc |
        phon::PhonFeatureFlags::HoodMode |
        phon::PhonFeatureFlags::FitSealCalib |
        phon::PhonFeatureFlags::AntiShockDrc |
        phon::PhonFeatureFlags::HumNotchTracker |
        phon::PhonFeatureFlags::SpeakToChat |
        phon::PhonFeatureFlags::TransparencyProfiles;
    return (caps->feature_flags.raw & kSmartAncMask) != 0ULL;
}

std::filesystem::path pro_eq_cache_dir() {
    std::filesystem::path base;
#if defined(_WIN32)
    if (const char* appdata = std::getenv("APPDATA"); appdata && *appdata) {
        base = std::filesystem::path(appdata);
    }
#elif defined(__APPLE__)
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        base = std::filesystem::path(xdg);
    } else if (const char* home = std::getenv("HOME"); home && *home) {
        base = std::filesystem::path(home) / "Library" / "Application Support";
    }
#else
    if (const char* xdg = std::getenv("XDG_CONFIG_HOME"); xdg && *xdg) {
        base = std::filesystem::path(xdg);
    } else if (const char* home = std::getenv("HOME"); home && *home) {
        base = std::filesystem::path(home) / ".config";
    }
#endif
    if (base.empty()) {
        std::error_code ec;
        base = std::filesystem::temp_directory_path(ec);
    }
    return base / "openhaylou" / "pro_eq_cache";
}

std::string fnv1a_hex(std::string_view input) {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : input) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    std::ostringstream oss;
    oss << std::hex << std::setw(16) << std::setfill('0') << h;
    return oss.str();
}

std::string json_escape(std::string_view in) {
    std::string out;
    out.reserve(in.size() + 4);
    for (unsigned char c : in) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c >= 0x20) {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

std::string make_crash_slot_fingerprint(const phon::PhonCrashSlotInfo& slot) {
    const std::string& body = !slot.formatted.empty() ? slot.formatted : slot.log_tail;
    return std::to_string(slot.slot_index) + "|" +
           std::to_string(slot.bank) + "|" +
           std::to_string(slot.uptime_ms) + "|" +
           fnv1a_hex(body);
}

int64_t upsert_crash_first_seen(
    DesktopSettings& settings,
    std::string_view fingerprint,
    int64_t now_s,
    bool& out_dirty) {
    for (const auto& item : settings.crash_first_seen) {
        if (item.fingerprint == fingerprint && item.first_seen_epoch_s > 0) {
            return item.first_seen_epoch_s;
        }
    }
    const int64_t recorded_s = std::max<int64_t>(1, now_s);
    settings.crash_first_seen.push_back(CrashFirstSeenEntry{std::string(fingerprint), recorded_s});
    while (settings.crash_first_seen.size() > DesktopSettings::kMaxCrashFirstSeenEntries) {
        auto oldest = std::min_element(
            settings.crash_first_seen.begin(),
            settings.crash_first_seen.end(),
            [](const CrashFirstSeenEntry& a, const CrashFirstSeenEntry& b) {
                return a.first_seen_epoch_s < b.first_seen_epoch_s;
            });
        settings.crash_first_seen.erase(oldest);
    }
    out_dirty = true;
    return recorded_s;
}

std::string serialize_pro_eq_cache_json(const dsp::PeqStudioState& st) {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(4);
    oss << "{\n"
        << "  \"version\": 1,\n"
        << "  \"bypass\": " << (st.global_bypass ? "true" : "false") << ",\n"
        << "  \"auto_preamp\": " << (st.auto_preamp_enabled ? "true" : "false") << ",\n"
        << "  \"manual_preamp_db\": " << st.manual_preamp_db << ",\n"
        << "  \"factory_comp\": " << (st.is_layer_enabled(dsp::PeqLayerKind::Base) ? "true" : "false") << ",\n"
        << "  \"autoeq_name\": \"" << json_escape(st.active_autoeq_name) << "\",\n"
        << "  \"emulation_name\": \"" << json_escape(st.active_emulation_name) << "\",\n"
        << "  \"bands\": [\n";
    bool first = true;
    for (const auto& b : st.bands) {
        if (b.layer == dsp::PeqLayerKind::Base) {
            continue;
        }
        if (!first) {
            oss << ",\n";
        }
        first = false;
        oss << "    {\"layer\":" << static_cast<unsigned>(b.layer)
            << ",\"enabled\":" << (b.enabled ? "true" : "false")
            << ",\"type\":" << static_cast<unsigned>(b.type)
            << ",\"freq\":" << b.frequency_hz
            << ",\"q\":" << b.q
            << ",\"gain\":" << b.gain_db << "}";
    }
    oss << "\n  ]\n}\n";
    return oss.str();
}

bool deserialize_pro_eq_cache_json(std::string_view json, dsp::PeqStudioState& out) {
    if (json.find("\"bands\"") == std::string_view::npos) {
        return false;
    }
    auto find_bool = [&](std::string_view scope, std::string_view key, bool fallback) {
        const std::string pat = "\"" + std::string(key) + "\"";
        const size_t pos = scope.find(pat);
        if (pos == std::string_view::npos) return fallback;
        const size_t colon = scope.find(':', pos + pat.size());
        if (colon == std::string_view::npos) return fallback;
        const size_t t_pos = scope.find("true", colon);
        const size_t f_pos = scope.find("false", colon);
        const size_t end_pos = scope.find_first_of(",}\n", colon);
        if (t_pos != std::string_view::npos && t_pos < end_pos) return true;
        if (f_pos != std::string_view::npos && f_pos < end_pos) return false;
        return fallback;
    };
    auto find_float = [&](std::string_view scope, std::string_view key, float fallback) {
        const std::string pat = "\"" + std::string(key) + "\"";
        const size_t pos = scope.find(pat);
        if (pos == std::string_view::npos) return fallback;
        const size_t colon = scope.find(':', pos + pat.size());
        if (colon == std::string_view::npos) return fallback;
        size_t start = scope.find_first_not_of(" \t\r\n", colon + 1);
        if (start == std::string_view::npos) return fallback;
        std::string num(scope.substr(start, 32));
        char* endp = nullptr;
        const float val = std::strtof(num.c_str(), &endp);
        if (endp == num.c_str() || !std::isfinite(val)) return fallback;
        return val;
    };
    auto find_string = [&](std::string_view scope, std::string_view key) -> std::string {
        const std::string pat = "\"" + std::string(key) + "\"";
        const size_t pos = scope.find(pat);
        if (pos == std::string_view::npos) return {};
        const size_t colon = scope.find(':', pos + pat.size());
        if (colon == std::string_view::npos) return {};
        const size_t q1 = scope.find('"', colon + 1);
        if (q1 == std::string_view::npos) return {};
        std::string res;
        for (size_t i = q1 + 1; i < scope.size(); ++i) {
            if (scope[i] == '\\' && i + 1 < scope.size()) {
                const char esc = scope[++i];
                if (esc == 'n') res.push_back('\n');
                else if (esc == 'r') res.push_back('\r');
                else if (esc == 't') res.push_back('\t');
                else res.push_back(esc);
            } else if (scope[i] == '"') {
                break;
            } else {
                res.push_back(scope[i]);
            }
        }
        return res;
    };

    dsp::PeqStudioState parsed = dsp::make_default_peq_studio_state();
    parsed.global_bypass = find_bool(json, "bypass", false);
    parsed.auto_preamp_enabled = find_bool(json, "auto_preamp", true);
    parsed.manual_preamp_db = std::clamp(find_float(json, "manual_preamp_db", 0.0f), -18.0f, 0.0f);
    const bool factory_comp = find_bool(json, "factory_comp", true);
    parsed.layers[static_cast<size_t>(dsp::PeqLayerKind::Base)].enabled = factory_comp;
    parsed.active_autoeq_name = find_string(json, "autoeq_name");
    parsed.active_emulation_name = find_string(json, "emulation_name");

    const size_t bands_pos = json.find("\"bands\"");
    const size_t arr_start = json.find('[', bands_pos);
    const size_t arr_end = (arr_start != std::string_view::npos) ? json.find(']', arr_start) : std::string_view::npos;
    if (arr_start == std::string_view::npos || arr_end == std::string_view::npos) {
        return false;
    }

    uint32_t next_id = 1;
    size_t cursor = arr_start + 1;
    while (cursor < arr_end && parsed.bands.size() < 64u) {
        const size_t obj_start = json.find('{', cursor);
        if (obj_start == std::string_view::npos || obj_start >= arr_end) {
            break;
        }
        const size_t obj_end = json.find('}', obj_start);
        if (obj_end == std::string_view::npos || obj_end >= arr_end) {
            break;
        }
        const std::string_view obj = json.substr(obj_start, obj_end - obj_start + 1);
        const int raw_layer = static_cast<int>(std::lround(find_float(obj, "layer", 1.0f)));
        const int raw_type = static_cast<int>(std::lround(find_float(obj, "type", 0.0f)));
        dsp::ProPeqBand b{};
        b.id = next_id++;
        b.layer = (raw_layer == 2)
            ? dsp::PeqLayerKind::AutoEq
            : ((raw_layer == 3) ? dsp::PeqLayerKind::Emulation : dsp::PeqLayerKind::User);
        b.enabled = find_bool(obj, "enabled", true);
        b.type = static_cast<phon::PhonFilterType>(std::clamp(raw_type, 0, 7));
        b.frequency_hz = std::clamp(find_float(obj, "freq", 1000.0f), 20.0f, 20000.0f);
        b.q = std::clamp(find_float(obj, "q", 1.41f), 0.1f, 24.0f);
        b.gain_db = std::clamp(find_float(obj, "gain", 0.0f), -15.0f, 15.0f);
        parsed.bands.push_back(b);
        cursor = obj_end + 1;
    }

    parsed.next_band_id = next_id;
    parsed.saved_flash_bands = parsed.bands;
    parsed.selected_band_id = parsed.bands.empty()
        ? std::nullopt
        : std::optional<uint32_t>(parsed.bands.front().id);
    parsed.ram_dirty = false;
    parsed.recompute_preamp();
    out = std::move(parsed);
    return true;
}

} // namespace

CoreController::CoreController(bool enable_bt_discovery)
    : bridge_(platform::create_platform_system_bridge()) {
    if (bridge_) {
        bridge_->set_bluetooth_discovery_enabled(enable_bt_discovery);
        cached_fonts_ = bridge_->system_font_candidates();
    }

    {
        std::lock_guard<std::mutex> lk(settings_mutex_);
        settings_ = load_desktop_settings_from_disk();
    }

    auto initial = std::make_shared<UiSnapshot>();
    initial->catalog_profiles = build_visible_catalog();
    initial->saved_custom_eq_presets = load_custom_eq_presets_from_disk();
    {
        std::lock_guard<std::mutex> lk(settings_mutex_);
        initial->auto_reconnect_last_device = settings_.auto_reconnect_last_device;
        initial->update_check_interval = settings_.update_check_interval;
        initial->last_update_check_epoch_s = settings_.last_update_check_epoch_s;
        initial->skipped_app_tag = settings_.skipped_app_tag;
        initial->skipped_fw_tag = settings_.skipped_fw_tag;
    }
#if OPENHAYLOU_ENABLE_DEMO_MODELS
    if (const auto* s40 = phon::DeviceRegistry::find_by_model(phon::ModelId::S40)) {
        initial->device_profile = *s40;
        if (s40->capabilities.supports_touch_gestures) {
            ensure_default_gestures(initial->device_state);
        }
    }
#else
    worker_using_sim_ = false;
    initial->using_simulator = false;
    initial->sync_status = dsp::ConnectionSyncStatus::Disconnected;
    initial->device_state.connection = phon::ConnectionState::Disconnected;
    initial->device_state.bluetooth_name.clear();
    initial->device_state.firmware_version.clear();
    initial->status_message = "Ready";
    if (const auto* s40 = phon::DeviceRegistry::find_by_model(phon::ModelId::S40)) {
        initial->device_profile = *s40;
    }
#endif
    current_snapshot_ = std::move(initial);

    // Wire asynchronous unsolicited device state updates (`0x0E` earcup button presses, etc.)
    // strictly through leaf `snapshot_mutex_` with ZERO calls back into `OpenHaylouClient` or `cmd_mutex_`.
    client_.set_state_changed_callback([this](const phon::DeviceState& live_state) {
        phon::DeviceState adjusted = live_state;
        if (client_.profile().capabilities.supports_touch_gestures) {
            ensure_default_gestures(adjusted);
        } else {
            adjusted.gestures.clear();
        }
        mutate_snapshot([this, &adjusted](UiSnapshot& snap) {
            const auto prev_gestures = snap.device_state.gestures;
            const auto prev_custom_eq = snap.device_state.custom_eq;
            const auto prev_eq_preset = snap.device_state.eq_preset;
            const bool eq_in_flight =
                eq_edit_seq_.load(std::memory_order_acquire) >
                eq_ack_seq_.load(std::memory_order_acquire);
            const bool incoming_eq_all_zero = std::all_of(
                adjusted.custom_eq.bands.begin(),
                adjusted.custom_eq.bands.end(),
                [](const auto& b) { return std::abs(b.gain_db) < 0.01f; });
            snap.device_state = adjusted;
            if (!snap.using_simulator && snap.firmware_flavor == phon::FirmwareFlavor::OpenHaylou) {
                switch (adjusted.connection) {
                    case phon::ConnectionState::Connected:
                        snap.sync_status = dsp::ConnectionSyncStatus::Connected;
                        break;
                    case phon::ConnectionState::Reconnecting:
                        snap.sync_status = dsp::ConnectionSyncStatus::Reconnecting;
                        snap.status_message = "Reconnecting...";
                        snap.status_is_error = false;
                        break;
                    case phon::ConnectionState::Connecting:
                        snap.sync_status = dsp::ConnectionSyncStatus::Connecting;
                        break;
                    case phon::ConnectionState::Disconnected:
                    case phon::ConnectionState::FailedOrClosed:
                        snap.sync_status = dsp::ConnectionSyncStatus::Disconnected;
                        break;
                }
            }
            if (eq_in_flight) {
                snap.device_state.custom_eq = prev_custom_eq;
                snap.device_state.eq_preset = prev_eq_preset;
            } else if (snap.firmware_flavor == phon::FirmwareFlavor::OpenHaylou && incoming_eq_all_zero) {
                snap.device_state.custom_eq = prev_custom_eq;
            }
            if (snap.device_profile.capabilities.supports_touch_gestures) {
                if (snap.device_state.gestures.empty()) {
                    snap.device_state.gestures = prev_gestures;
                }
            } else {
                snap.device_state.gestures.clear();
            }
        });
    });

    worker_thread_ = std::thread([this]() { worker_loop(); });
}

CoreController::~CoreController() {
    set_on_snapshot_updated(nullptr);
    if (bridge_) {
        bridge_->set_on_adapter_state_changed(nullptr);
        bridge_->set_on_ble_devices_updated(nullptr);
        bridge_->stop_ble_scan();
    }
    {
        std::lock_guard<std::mutex> lock(cmd_mutex_);
        stop_worker_ = true;
        phon_pending_mutations_ = 0;
        pro_peq_autosave_pending_ = false;
        cmd_queue_.clear();
        coalesced_eq_.reset();
        coalesced_pro_peq_.reset();
    }
    cmd_cv_.notify_all();
    // Immediately wake any in-flight OpenHaylouClient request or OTA wait so worker_thread_.join() never stalls
    client_.disconnect();
    if (worker_thread_.joinable()) {
        worker_thread_.join();
    }
}

void CoreController::set_on_snapshot_updated(std::function<void()> cb) {
    std::lock_guard<std::mutex> lock(notify_cb_mutex_);
    on_updated_cb_ = std::move(cb);
}

std::shared_ptr<const UiSnapshot> CoreController::snapshot() const {
    std::lock_guard<std::mutex> lock(snapshot_mutex_);
    return current_snapshot_;
}

platform::FontPaths CoreController::font_candidates() const {
    return cached_fonts_;
}

void CoreController::notify_snapshot_updated() {
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lock(notify_cb_mutex_);
        cb = on_updated_cb_;
    }
    if (cb) {
        cb();
    }
}

void CoreController::mutate_snapshot(const std::function<void(UiSnapshot&)>& mutator) {
    {
        std::lock_guard<std::mutex> lock(snapshot_mutex_);
        auto next = std::make_shared<UiSnapshot>(*current_snapshot_);
        mutator(*next);
        current_snapshot_ = std::move(next);
    }
    notify_snapshot_updated();
}

void CoreController::enqueue_task(std::function<void()> fn) {
    {
        std::lock_guard<std::mutex> lock(cmd_mutex_);
        if (stop_worker_) {
            return;
        }
        cmd_queue_.push_back(std::move(fn));
    }
    cmd_cv_.notify_one();
}

bool CoreController::wait_idle(uint32_t timeout_ms) {
    std::unique_lock<std::mutex> lock(cmd_mutex_);
    return idle_cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms), [this]() {
        return (cmd_queue_.empty() && !coalesced_eq_.has_value() && !coalesced_pro_peq_.has_value() &&
                active_tasks_ == 0 && phon_pending_mutations_ == 0) || stop_worker_;
    });
}

void CoreController::worker_loop() {
    for (;;) {
        std::function<void()> task;
        std::optional<phon::CustomEqConfig> eq_to_send;
        uint64_t eq_to_send_seq = 0;
        std::optional<dsp::PeqStudioState> pro_peq_to_send;
        bool run_autosave = false;

        {
            std::unique_lock<std::mutex> lock(cmd_mutex_);
            auto has_immediate = [this]() {
                return stop_worker_ || !cmd_queue_.empty() || coalesced_eq_.has_value() || coalesced_pro_peq_.has_value();
            };
            if (pro_peq_autosave_pending_) {
                cmd_cv_.wait_until(lock, pro_peq_autosave_deadline_, has_immediate);
            } else {
                cmd_cv_.wait(lock, has_immediate);
            }
            if (stop_worker_) {
                break;
            }
            if (!cmd_queue_.empty()) {
                task = std::move(cmd_queue_.front());
                cmd_queue_.pop_front();
            } else if (coalesced_pro_peq_.has_value()) {
                // Latest-Wins Conflation (~28 ms pacing): if a previous PEQ delta just flew,
                // wait briefly so rapid 60/120 fps point drags collapse into one slot.
                const auto now = std::chrono::steady_clock::now();
                const auto min_gap = std::chrono::milliseconds(28);
                if (last_pro_peq_tx_time_.time_since_epoch().count() != 0 && (now - last_pro_peq_tx_time_) < min_gap) {
                    const auto wait_rem = min_gap - (now - last_pro_peq_tx_time_);
                    cmd_cv_.wait_for(lock, wait_rem, [this]() { return stop_worker_ || !cmd_queue_.empty(); });
                    if (stop_worker_) {
                        break;
                    }
                    if (!cmd_queue_.empty()) {
                        task = std::move(cmd_queue_.front());
                        cmd_queue_.pop_front();
                    } else if (coalesced_pro_peq_.has_value()) {
                        pro_peq_to_send = std::move(coalesced_pro_peq_);
                        coalesced_pro_peq_.reset();
                        last_pro_peq_tx_time_ = std::chrono::steady_clock::now();
                    }
                } else {
                    pro_peq_to_send = std::move(coalesced_pro_peq_);
                    coalesced_pro_peq_.reset();
                    last_pro_peq_tx_time_ = now;
                }
            } else if (coalesced_eq_.has_value()) {
                eq_to_send = std::move(coalesced_eq_);
                eq_to_send_seq = coalesced_eq_seq_;
                coalesced_eq_.reset();
            } else if (pro_peq_autosave_pending_ && std::chrono::steady_clock::now() >= pro_peq_autosave_deadline_) {
                pro_peq_autosave_pending_ = false;
                run_autosave = true;
            } else {
                continue;
            }
            ++active_tasks_;
        }

        if (task) {
            task();
        } else if (pro_peq_to_send.has_value()) {
            worker_push_pro_peq_ram(*pro_peq_to_send, false);
        } else if (run_autosave) {
            if (snapshot()->peq_studio.ram_dirty) {
                post_save_pro_peq_to_flash();
            }
        } else if (eq_to_send.has_value()) {
            auto advance_eq_ack = [this, eq_to_send_seq]() {
                uint64_t cur = eq_ack_seq_.load(std::memory_order_acquire);
                while (cur < eq_to_send_seq &&
                       !eq_ack_seq_.compare_exchange_weak(
                           cur, eq_to_send_seq, std::memory_order_acq_rel, std::memory_order_acquire)) {
                }
            };
            if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
                std::vector<phon::PhonPeqBand> bands;
                bands.reserve(10);
                for (size_t i = 0; i < 10; ++i) {
                    const auto& b = eq_to_send->bands[i];
                    bands.push_back(phon::PhonPeqBand{
                        static_cast<uint8_t>(i),
                        3,
                        true,
                        phon::PhonFilterType::Peaking,
                        static_cast<float>(b.frequency_hz),
                        1.0f,
                        b.gain_db
                    });
                }
                const auto bres = phon_client_->set_peq_bands(bands);
                if (bres.ok()) {
                    const auto cres = phon_client_->commit_peq();
                    if (cres.ok()) {
                        mutate_snapshot([&](UiSnapshot& snap) {
                            advance_eq_ack();
                            if (eq_edit_seq_.load(std::memory_order_acquire) == eq_to_send_seq) {
                                snap.device_state.custom_eq = *eq_to_send;
                                snap.device_state.eq_preset = phon::EqPreset::Custom;
                                snap.device_state.sound_market_preset = phon::SoundMarketPreset::None;
                            }
                            snap.status_message = "Equalizer updated";
                            snap.status_is_error = false;
                        });
                    } else {
                        advance_eq_ack();
                        worker_sync_from_phon("Could not update equalizer", true);
                    }
                } else {
                    advance_eq_ack();
                    worker_sync_from_phon("Could not update equalizer", true);
                }
            } else {
                const auto res = client_.set_custom_eq(*eq_to_send);
                if (res.ok()) {
                    const auto saved_eq = *eq_to_send;
                    auto st = client_.state();
                    st.custom_eq = saved_eq;
                    st.eq_preset = phon::EqPreset::Custom;
                    st.sound_market_preset = phon::SoundMarketPreset::None;
                    ensure_default_gestures(st);
                    bool was_latest = false;
                    mutate_snapshot([&](UiSnapshot& snap) {
                        advance_eq_ack();
                        was_latest = (eq_edit_seq_.load(std::memory_order_acquire) == eq_to_send_seq);
                        if (was_latest) {
                            snap.device_state = std::move(st);
                        } else {
                            const auto keep_eq = snap.device_state.custom_eq;
                            const auto keep_preset = snap.device_state.eq_preset;
                            const auto keep_market = snap.device_state.sound_market_preset;
                            snap.device_state = std::move(st);
                            snap.device_state.custom_eq = keep_eq;
                            snap.device_state.eq_preset = keep_preset;
                            snap.device_state.sound_market_preset = keep_market;
                        }
                        snap.status_message = "Equalizer updated";
                        snap.status_is_error = false;
                    });
                    if (was_latest) {
                        persist_device_custom_eq_curve(current_custom_eq_device_key(), saved_eq);
                    }
                } else {
                    advance_eq_ack();
                    worker_sync_from_client("Could not update equalizer", true);
                }
            }
        }

        {
            std::lock_guard<std::mutex> lock(cmd_mutex_);
            if (active_tasks_ > 0) {
                --active_tasks_;
            }
            if (cmd_queue_.empty() && !coalesced_eq_.has_value() && active_tasks_ == 0) {
                idle_cv_.notify_all();
            }
        }
    }

    // Deterministic teardown on worker thread before exit: silence callbacks first, then close streams.
    client_.set_state_changed_callback(nullptr);
    worker_disconnect();
    {
        std::lock_guard<std::mutex> lock(cmd_mutex_);
        idle_cv_.notify_all();
    }
}

void CoreController::ensure_default_gestures(phon::DeviceState& st) {
    if (!st.gestures.empty()) {
        return;
    }
    st.gestures = {
        {false, phon::TouchGestureTrigger::DoubleTap, phon::TouchGestureAction::PlayPause},
        {true,  phon::TouchGestureTrigger::DoubleTap, phon::TouchGestureAction::PlayPause},
        {false, phon::TouchGestureTrigger::TripleTap, phon::TouchGestureAction::PreviousTrack},
        {true,  phon::TouchGestureTrigger::TripleTap, phon::TouchGestureAction::NextTrack},
        {false, phon::TouchGestureTrigger::LongPress, phon::TouchGestureAction::ToggleGameMode},
        {true,  phon::TouchGestureTrigger::LongPress, phon::TouchGestureAction::CycleAncMode},
    };
}

void CoreController::worker_sync_from_client(std::string status_msg, bool is_err) {
    auto st = client_.state();
    auto prof = client_.profile();
    auto catalog = build_visible_catalog();
    if (prof.capabilities.supports_touch_gestures) {
        ensure_default_gestures(st);
    } else {
        st.gestures.clear();
    }
    const bool st_eq_all_zero = std::all_of(
        st.custom_eq.bands.begin(),
        st.custom_eq.bands.end(),
        [](const auto& b) { return std::abs(b.gain_db) < 0.01f; });
    if (st_eq_all_zero) {
        (void)load_device_custom_eq_curve(current_custom_eq_device_key(), st.custom_eq);
    }

    mutate_snapshot([&](UiSnapshot& snap) {
        const auto prev_gestures = snap.device_state.gestures;
        snap.device_state = std::move(st);
        if (prof.capabilities.supports_touch_gestures) {
            if (snap.device_state.gestures.empty()) {
                snap.device_state.gestures = prev_gestures;
            }
        } else {
            snap.device_state.gestures.clear();
        }
        snap.device_profile = std::move(prof);
        snap.catalog_profiles = std::move(catalog);
        snap.using_simulator = worker_using_sim_;
        snap.active_paired_index = worker_paired_idx_;
        snap.firmware_flavor = phon::FirmwareFlavor::OpenHaylou;
        if (!worker_ufw_bytes_.empty()) {
            snap.ufw_valid = worker_ufw_valid_for_stock_;
        }
        snap.phon_capabilities.reset();
        snap.phon_caps_synthesized_fallback = false;
        snap.phon_has_build_info = false;
        snap.phon_build_info = phon::PhonBuildInfo{};
        snap.phon_smart_anc_config = phon::PhonSmartAncConfig{};
        snap.phon_smart_anc_telemetry = phon::PhonSmartAncTelemetry{};
        snap.phon_fit_calib_result = phon::PhonFitCalibResult{};
        snap.phon_codec = 0;
        snap.phon_sample_rate_hz = 0;
        snap.phon_vbus_present = false;
        snap.phon_full_latched = false;
        snap.phon_auracast_state = 0;
        snap.phon_broadcast_id = 0;
        snap.auracast_sources.clear();
        snap.auracast_scanning = false;
        snap.crash_dump = dsp::CrashDumpNotice{};
        snap.device_logs.clear();
        snap.device_logs_loading = false;
        snap.device_logs_error.clear();
        snap.sync_status = (snap.device_state.connection == phon::ConnectionState::Connected)
            ? (worker_using_sim_ ? dsp::ConnectionSyncStatus::Demo : dsp::ConnectionSyncStatus::Connected)
            : dsp::ConnectionSyncStatus::Disconnected;
        snap.busy = false;
        if (!status_msg.empty()) {
            snap.status_message = platform::sanitize_device_label(status_msg, "Ready");
            snap.status_is_error = is_err;
        }
    });
}

void CoreController::worker_drain_phon_events() {
    if (!phon_client_) { return; }
    for (const auto& ev : phon_client_->take_events()) {
        if (ev.id == phon::PhonEventIds::SmartAncState) {
            if (auto dec = phon::decode_smart_anc_telemetry(ev.payload); dec.ok()) {
                worker_phon_smart_anc_telem_ = *dec.value;
            }
        }
    }
    if (auto cached_st = phon_client_->cached_device_state(); cached_st.has_value()) {
        worker_phon_state_ = *cached_st;
    }
}

void CoreController::worker_fetch_smart_anc_state() {
    if (!phon_client_ || !has_smart_anc_v2_caps(worker_phon_caps_)) {
        return;
    }
    if (auto cfg = phon_client_->get_smart_anc_config(); cfg.ok()) {
        worker_phon_smart_anc_cfg_ = *cfg.value;
    }
    if (auto telem = phon_client_->get_smart_anc_telemetry(); telem.ok()) {
        worker_phon_smart_anc_telem_ = *telem.value;
    }
    if (worker_phon_caps_->has_feature(phon::PhonFeatureFlags::FitSealCalib)) {
        if (auto fit = phon_client_->run_fit_calibration(
                {phon::PhonFitCalibAction::GetStatus, worker_phon_fit_comp_enabled_,
                 worker_phon_fit_max_boost_db_x10_, 0});
            fit.ok()) {
            worker_phon_fit_calib_ = *fit.value;
            worker_phon_fit_comp_enabled_ =
                (fit.value->flags & phon::PhonFitResultFlags::CompEnabled) != 0;
            if (fit.value->max_boost_db_x10 > 0) {
                worker_phon_fit_max_boost_db_x10_ = fit.value->max_boost_db_x10;
            }
        }
    }
    worker_drain_phon_events();
}

void CoreController::worker_sync_from_phon(std::string status_msg, bool is_err) {
    worker_drain_phon_events();
    std::optional<phon::PhonSessionSnapshot> phon_snap_opt;
    std::string reported_model_name;
    std::string reported_device_name = worker_phon_target_name_;
    if (phon_client_) {
        phon_snap_opt = phon_client_->snapshot();
        if (phon_snap_opt->has_build_info && !phon_snap_opt->build_info.model_name.empty()) {
            reported_model_name = phon_snap_opt->build_info.model_name;
        }
        if (phon_snap_opt->has_device_name && !phon_snap_opt->device_name.empty()) {
            reported_device_name = phon_snap_opt->device_name;
        }
    }

    phon::ModelId model_id = worker_phon_caps_
        ? static_cast<phon::ModelId>(worker_phon_caps_->model_id)
        : phon::ModelId::Unknown;
    const auto* reg = phon::DeviceRegistry::find_by_model(model_id);
    const bool reg_matches_reported_model = (reg != nullptr) &&
        (reported_model_name.empty() ||
         phon::DeviceRegistry::identify_device(std::nullopt, reported_model_name) == reg);
    // PHON_MODEL_ID_GENERIC == 0 collides with ModelId::S35 == 0; avoid labeling generic
    // Phon boards as Haylou S35 ANC when their name identifies a Phon device instead of S35.
    const bool generic_id_collision = (model_id == phon::ModelId::S35) &&
        !reported_device_name.empty() &&
        reported_device_name.find("S35") == std::string::npos &&
        reported_device_name.find("s35") == std::string::npos;

    phon::DeviceProfile prof{};
    if (reg != nullptr && reg_matches_reported_model && !generic_id_collision) {
        prof = *reg;
    } else {
        prof.model_id = (generic_id_collision || !reg_matches_reported_model)
            ? phon::ModelId::Unknown
            : model_id;
        prof.group = (worker_phon_caps_ && worker_phon_caps_->has_feature(phon::PhonFeatureFlags::TwsBattery))
            ? phon::DeviceGroup::Tws
            : phon::DeviceGroup::Headset;
        prof.form_factor = (prof.group == phon::DeviceGroup::Tws)
            ? phon::DeviceFormFactor::TwsInEar
            : phon::DeviceFormFactor::OverEarHeadphone;
        prof.display_name = !reported_model_name.empty()
            ? reported_model_name
            : (!reported_device_name.empty() ? reported_device_name : "Phon Device");
    }
    if (worker_phon_caps_) {
        apply_phon_caps_to_profile(prof, *worker_phon_caps_);
    }

    auto catalog = build_visible_catalog();
    mutate_snapshot([&](UiSnapshot& snap) {
        snap.device_state.connection = (phon_client_ && phon_client_->is_connected())
            ? phon::ConnectionState::Connected
            : phon::ConnectionState::Disconnected;
        std::string resolved_name = !reported_device_name.empty()
            ? reported_device_name
            : prof.display_name;
        snap.device_state.battery.single_percent = worker_phon_state_.battery_percent;
        snap.device_state.battery.left_charging = (worker_phon_state_.charging_flags & 0x01u) != 0u;
        snap.device_state.anc_mode = phon_anc_to_openhaylou(worker_phon_state_.anc_mode);
        snap.device_state.anc_depth = phon::visible_level_to_anc_depth(
            std::clamp<uint8_t>(static_cast<uint8_t>(worker_phon_state_.anc_depth), 1, 3));
        snap.device_state.wind_noise_reduction = worker_phon_state_.wind_noise_cancel;
        snap.device_state.ldac_enabled = (worker_phon_state_.audio_mode == phon::PhonAudioMode::ClassicLdac);
        snap.phon_has_build_info = false;
        snap.phon_build_info = phon::PhonBuildInfo{};
        snap.phon_active_bank = worker_phon_state_.active_bank;
        if (phon_snap_opt.has_value()) {
            const auto& phon_snap = *phon_snap_opt;
            if (phon_snap.has_peripheral_config) {
                snap.peripherals = map_peripheral_to_ui(phon_snap.peripheral_config);
            }
            if (phon_snap.has_build_info) {
                snap.phon_has_build_info = true;
                snap.phon_build_info = phon_snap.build_info;
                if (phon_snap.build_info.active_bank == 1u || phon_snap.build_info.active_bank == 2u) {
                    snap.phon_active_bank = phon_snap.build_info.active_bank;
                }
            }
            snap.device_state.firmware_version = format_phon_firmware_version(&phon_snap, worker_phon_state_);
        } else {
            snap.device_state.firmware_version = format_phon_firmware_version(nullptr, worker_phon_state_);
        }
        snap.device_state.bluetooth_name = std::move(resolved_name);
        snap.device_state.wear_detection_enabled = snap.peripherals.imu_wear_enabled;
        snap.device_state.gestures.clear();

        snap.device_profile = std::move(prof);
        snap.catalog_profiles = std::move(catalog);
        snap.using_simulator = worker_using_sim_;
        snap.active_paired_index = worker_paired_idx_;
        snap.firmware_flavor = phon::FirmwareFlavor::Phon;
        if (!worker_ufw_bytes_.empty()) {
            snap.ufw_valid = worker_ufw_valid_for_phon_;
        }
        snap.phon_capabilities = worker_phon_caps_;
        snap.phon_caps_synthesized_fallback = worker_phon_caps_fallback_;
        snap.phon_audio_mode = static_cast<uint8_t>(worker_phon_state_.audio_mode);
        snap.phon_cue_config = worker_phon_cues_;
        snap.phon_factory_comp_enabled = worker_phon_factory_comp_;
        snap.phon_battery_mv = worker_phon_state_.battery_mv;
        snap.phon_codec = worker_phon_state_.codec;
        snap.phon_sample_rate_hz = worker_phon_state_.sample_rate_hz;
        snap.phon_vbus_present = (worker_phon_state_.charging_flags & 0x02u) != 0u;
        snap.phon_full_latched = (worker_phon_state_.charging_flags & 0x04u) != 0u;
        snap.phon_auracast_state = worker_phon_state_.auracast_state;
        snap.phon_broadcast_id = worker_phon_state_.broadcast_id;
        snap.phon_smart_anc_config = worker_phon_smart_anc_cfg_;
        snap.phon_smart_anc_telemetry = worker_phon_smart_anc_telem_;
        snap.phon_fit_calib_result = worker_phon_fit_calib_;
        snap.phon_fit_comp_enabled = worker_phon_fit_comp_enabled_;
        snap.phon_fit_max_boost_db_x10 = worker_phon_fit_max_boost_db_x10_;
        snap.auracast_sources = worker_auracast_sources_;
        snap.auracast_scanning = false;
        if (snap.device_state.connection == phon::ConnectionState::Disconnected) {
            snap.device_logs.clear();
            snap.device_logs_loading = false;
            snap.device_logs_error.clear();
            snap.last_logs_exported_path.clear();
            snap.crash_dump = dsp::CrashDumpNotice{};
        }
        snap.sync_status = (snap.device_state.connection == phon::ConnectionState::Connected)
            ? (worker_using_sim_ ? dsp::ConnectionSyncStatus::Demo : dsp::ConnectionSyncStatus::Connected)
            : dsp::ConnectionSyncStatus::Disconnected;
        snap.busy = false;
        if (!status_msg.empty()) {
            snap.status_message = platform::sanitize_device_label(status_msg, "Ready");
            snap.status_is_error = is_err;
        }
    });
}

void CoreController::worker_disconnect() {
    cancel_pro_peq_autosave();
    worker_phon_cache_key_.clear();
    worker_phon_target_name_.clear();
    active_hw_transport_.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(adapter_client_mutex_);
        active_hw_phon_client_.reset();
    }
    client_.disconnect();
    client_.set_transport(nullptr);
    {
        std::lock_guard<std::mutex> lk(ota_cancel_mutex_);
        active_phon_ota_client_.reset();
    }
    if (phon_client_) {
        phon_client_->set_snapshot_callback(nullptr);
        phon_client_->disconnect();
        phon_client_.reset();
    }
    {
        std::lock_guard<std::mutex> lock(cmd_mutex_);
        phon_pending_mutations_ = 0;
    }
    idle_cv_.notify_all();
    phon_cb_transport_.reset();
    if (gatt_bridge_) {
        gatt_bridge_->shutdown();
        gatt_bridge_->callback_transport.reset();
        gatt_bridge_.reset();
    }
    if (rfcomm_bridge_) {
        rfcomm_bridge_->shutdown();
        rfcomm_bridge_->callback_transport.reset();
        rfcomm_bridge_.reset();
    }
    sim_transport_.reset();
    worker_using_sim_ = false;
    worker_paired_idx_.reset();
    worker_firmware_flavor_ = phon::FirmwareFlavor::OpenHaylou;
    worker_phon_caps_.reset();
    worker_phon_caps_fallback_ = false;
    worker_phon_state_ = phon::PhonDeviceState{};
    worker_phon_cues_ = phon::PhonCueConfig{};
    worker_phon_factory_comp_ = true;
    worker_phon_smart_anc_cfg_ = phon::PhonSmartAncConfig{};
    worker_phon_smart_anc_telem_ = phon::PhonSmartAncTelemetry{};
    worker_phon_fit_calib_ = phon::PhonFitCalibResult{};
    worker_phon_fit_comp_enabled_ = true;
    worker_phon_fit_max_boost_db_x10_ = 40;
    worker_auracast_sources_.clear();
    mutate_snapshot([](UiSnapshot& s) {
        s.device_state = phon::DeviceState{};
        s.device_state.connection = phon::ConnectionState::Disconnected;
        s.device_state.bluetooth_name.clear();
        s.device_state.firmware_version.clear();
        if (const auto* s40 = phon::DeviceRegistry::find_by_model(phon::ModelId::S40)) {
            s.device_profile = *s40;
        } else {
            s.device_profile = phon::DeviceProfile{};
        }
        s.using_simulator = false;
        s.active_paired_index.reset();
        s.firmware_flavor = phon::FirmwareFlavor::OpenHaylou;
        s.phon_capabilities.reset();
        s.phon_caps_synthesized_fallback = false;
        s.phon_audio_mode = 0;
        s.phon_cue_config = phon::PhonCueConfig{};
        s.phon_factory_comp_enabled = true;
        s.phon_active_bank = 1;
        s.phon_battery_mv = 0;
        s.phon_codec = 0;
        s.phon_sample_rate_hz = 0;
        s.phon_has_build_info = false;
        s.phon_build_info = phon::PhonBuildInfo{};
        s.phon_vbus_present = false;
        s.phon_full_latched = false;
        s.phon_auracast_state = 0;
        s.phon_broadcast_id = 0;
        s.auracast_sources.clear();
        s.auracast_scanning = false;
        s.phon_smart_anc_config = phon::PhonSmartAncConfig{};
        s.phon_smart_anc_telemetry = phon::PhonSmartAncTelemetry{};
        s.phon_fit_calib_result = phon::PhonFitCalibResult{};
        s.phon_fit_comp_enabled = true;
        s.phon_fit_max_boost_db_x10 = 40;
        s.peq_studio = dsp::make_default_peq_studio_state();
        s.psychoacoustics = dsp::PsychoacousticsState{};
        s.convolver = dsp::ConvolverState{};
        s.peripherals = dsp::PeripheralsConfigState{};
        s.multipoint_state = phon::PhonMultipointState{};
        s.pairing_proto = phon::PhonPairingProtoConfig{};
        s.find_my_state = phon::PhonFindMyState{};
        s.device_logs.clear();
        s.device_logs_loading = false;
        s.device_logs_error.clear();
        s.last_logs_exported_path.clear();
        s.crash_dump = dsp::CrashDumpNotice{};
        s.sync_status = dsp::ConnectionSyncStatus::Disconnected;
        s.busy = false;
    });
}

void CoreController::worker_connect_demo(phon::ModelId model_id) {
    worker_disconnect();
    worker_firmware_flavor_ = phon::FirmwareFlavor::OpenHaylou;

    sim_transport_ = std::make_shared<phon::SimulatedOpenHaylouTransport>(model_id);
    const auto* prof_ptr = phon::DeviceRegistry::find_by_model(model_id);
    const phon::DeviceGroup grp = prof_ptr ? prof_ptr->group : phon::DeviceGroup::Headset;
    if (grp == phon::DeviceGroup::Tws) {
        sim_transport_->set_battery_levels(88, 88, 84, 92);
    } else {
        sim_transport_->set_battery_levels(84, 84, 84, 95);
    }

    client_.set_reconnect_policy(phon::ReconnectPolicy{});
    client_.set_adapter_available(true);
    client_.set_transport(sim_transport_);
    const auto res = client_.connect(phon::kRedactedMacPlaceholder, model_id, true);
    if (!res.ok()) {
        worker_sync_from_client("Could not start device preview", true);
        return;
    }

    if (prof_ptr && prof_ptr->capabilities.supports_anc) {
        (void)client_.set_anc_mode(phon::AncMode::AncOn);
    }

    worker_using_sim_ = true;
    worker_paired_idx_.reset();
    const std::string label = prof_ptr ? prof_ptr->display_name : "Haylou Headphones";
    worker_sync_from_client("Connected to " + label);
}

void CoreController::worker_connect_demo_phon() {
    worker_disconnect();

    sim_transport_ = std::make_shared<phon::SimulatedS40Transport>(phon::ModelId::S40);
    sim_transport_->set_battery_levels(88, 88, 88, 95);
    phon_client_ = std::make_shared<phon::PhonGattClient>(sim_transport_);

    if (!phon_client_->connect("sim-phon-s40").ok()) {
        worker_connect_demo(phon::ModelId::S40);
        return;
    }

    (void)phon_client_->hydrate_full_session(3000);

    const std::string cache_key = "sim-phon-s40";
    if (auto cap_res = phon_client_->get_capabilities(3000, phon::ModelId::S40, false); cap_res.ok()) {
        worker_phon_caps_ = *cap_res.value;
        worker_phon_caps_fallback_ = cap_res.value->synthesized_fallback;
        phon_cap_cache_[cache_key] = *cap_res.value;
    } else {
        worker_phon_caps_ = phon::default_phon_capabilities(phon::ModelId::S40);
        worker_phon_caps_fallback_ = true;
    }

    if (auto st_res = phon_client_->get_device_state(); st_res.ok()) {
        worker_phon_state_ = *st_res.value;
    }
    if (auto cue_res = phon_client_->get_cue_config(); cue_res.ok()) {
        worker_phon_cues_ = *cue_res.value;
    }
    worker_phon_factory_comp_ = true;
    worker_phon_cache_key_.clear();
    worker_phon_target_name_ = "Phon-S40";
    worker_fetch_smart_anc_state();
    worker_fetch_wave2_phon_state();
    worker_fetch_wave3_phon_state();
    worker_fetch_crash_dump_silently();
    worker_firmware_flavor_ = phon::FirmwareFlavor::Phon;
    worker_using_sim_ = true;
    worker_paired_idx_.reset();
    worker_sync_from_phon("Connected to Phon-S40");
}

void CoreController::worker_record_last_device(
    const platform::PairedBtDevice& dev,
    LastDeviceTransport transport) {
    if (dev.device_token.empty()) {
        return;
    }
    const std::string sanitized_name = platform::sanitize_device_label(
        dev.display_name,
        dev.firmware_flavor == phon::FirmwareFlavor::Phon ? "Phon Headset" : "Haylou Headphones");

    std::optional<DesktopSettings> to_save;
    {
        std::lock_guard<std::mutex> lk(settings_mutex_);
        auto& cur = settings_.last_device;
        if (cur.last_device_token != dev.device_token ||
            cur.last_device_name != sanitized_name ||
            cur.last_device_flavor != dev.firmware_flavor ||
            cur.last_device_transport != transport) {
            cur.last_device_token = dev.device_token;
            cur.last_device_name = sanitized_name;
            cur.last_device_flavor = dev.firmware_flavor;
            cur.last_device_transport = transport;
            to_save = settings_;
        }
    }
    if (to_save.has_value()) {
        save_desktop_settings_to_disk(*to_save);
    }
}

void CoreController::worker_connect_phon_gatt(
    const platform::PairedBtDevice& target,
    std::optional<size_t> paired_idx) {
    if (!bridge_) {
        worker_sync_from_client("Platform Bluetooth bridge unavailable", true);
        return;
    }
    if (!adapter_available_.load(std::memory_order_acquire)) {
        mutate_snapshot([](UiSnapshot& s) {
            s.busy = false;
            s.sync_status = dsp::ConnectionSyncStatus::Disconnected;
            s.status_message = "Bluetooth is turned off";
            s.status_is_error = false;
        });
        return;
    }

    worker_disconnect();

    mutate_snapshot([&target](UiSnapshot& s) {
        s.busy = false;
        s.sync_status = dsp::ConnectionSyncStatus::Connecting;
        s.status_message = "Connecting to " +
            platform::sanitize_device_label(target.display_name, "Phon device") + "...";
        s.status_is_error = false;
    });

    std::string err;
    auto raw_session = bridge_->open_gatt_session(target.device_token, &err);
    if (!raw_session) {
        worker_using_sim_ = false;
        worker_paired_idx_.reset();
        mutate_snapshot([&target, &err](UiSnapshot& s) {
            s.using_simulator = false;
            s.active_paired_index.reset();
            s.firmware_flavor = phon::FirmwareFlavor::OpenHaylou;
            s.sync_status = dsp::ConnectionSyncStatus::Disconnected;
            s.busy = false;
            s.status_message = platform::sanitize_device_label(
                "Could not connect to " + target.display_name + (err.empty() ? "" : (" (" + err + ")")),
                "Could not connect to Phon headset");
            s.status_is_error = true;
        });
        return;
    }

    auto gbridge = std::make_shared<ActiveGattBridge>();
    gbridge->os_bridge = bridge_;
    gbridge->device_token = target.device_token;
    gbridge->session = std::move(raw_session);

    phon::CallbackTransport::Hooks hooks;
    hooks.name = "CoreBluetooth Phon GATT";
    hooks.connect_fn = [gbridge](phon::TransportChannel /*ch*/, std::string_view, std::string_view) -> phon::Result<void> {
        {
            std::lock_guard<std::mutex> lk(gbridge->io_mutex);
            if (gbridge->closed_explicitly) {
                return phon::Result<void>::failure(phon::ErrorCode::NotConnected, "GATT closed");
            }
            if (gbridge->session && gbridge->session->is_open()) {
                return phon::Result<void>::success();
            }
        }
        if (!gbridge->os_bridge || gbridge->device_token.empty()) {
            return phon::Result<void>::failure(phon::ErrorCode::NotConnected, "GATT bridge unavailable");
        }
        std::string reconn_err;
        auto reopened = gbridge->os_bridge->open_gatt_session(gbridge->device_token, &reconn_err);
        if (!reopened || !reopened->is_open()) {
            return phon::Result<void>::failure(
                phon::ErrorCode::NotConnected,
                reconn_err.empty() ? "Could not reconnect Phon GATT" : reconn_err);
        }
        std::shared_ptr<platform::IGattClientSession> shared_sess(std::move(reopened));
        gbridge->wire_session_callbacks(shared_sess);
        {
            std::lock_guard<std::mutex> lk(gbridge->io_mutex);
            if (gbridge->closed_explicitly) {
                shared_sess->close();
                return phon::Result<void>::failure(phon::ErrorCode::NotConnected, "GATT closed");
            }
            gbridge->session = std::move(shared_sess);
        }
        return phon::Result<void>::success();
    };
    hooks.disconnect_fn = [gbridge](phon::TransportChannel /*ch*/) {
        gbridge->shutdown();
    };
    hooks.is_connected_fn = [gbridge](phon::TransportChannel ch) -> bool {
        if (ch != phon::TransportChannel::PhonGatt && ch != phon::TransportChannel::PhonOta) {
            return false;
        }
        std::lock_guard<std::mutex> lk(gbridge->io_mutex);
        return gbridge->session && gbridge->session->is_open();
    };
    hooks.write_fn = [gbridge](phon::TransportChannel ch, std::span<const uint8_t> data) -> phon::Result<void> {
        std::shared_ptr<platform::IGattClientSession> s;
        {
            std::lock_guard<std::mutex> lk(gbridge->io_mutex);
            s = gbridge->session;
        }
        if (!s || !s->is_open()) {
            return phon::Result<void>::failure(phon::ErrorCode::NotConnected, "GATT disconnected");
        }
        const bool ok = (ch == phon::TransportChannel::PhonOta)
            ? s->write_ota_stream(data.data(), data.size())
            : s->write_command(data.data(), data.size());
        return ok
            ? phon::Result<void>::success()
            : phon::Result<void>::failure(phon::ErrorCode::TransportError, "GATT write failed");
    };

    auto cb_transport = std::make_shared<phon::CallbackTransport>(std::move(hooks));
    gbridge->callback_transport = cb_transport;
    gbridge->wire_session_callbacks(gbridge->session);

    phon_cb_transport_ = std::move(cb_transport);
    gatt_bridge_ = std::move(gbridge);
    phon_client_ = std::make_shared<phon::PhonGattClient>(phon_cb_transport_);
    active_hw_transport_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lk(adapter_client_mutex_);
        active_hw_phon_client_ = phon_client_;
    }
    bool auto_reconn = true;
    {
        std::lock_guard<std::mutex> lk(settings_mutex_);
        auto_reconn = settings_.auto_reconnect_last_device;
    }
    phon::ReconnectPolicy rpol{};
    rpol.enabled = auto_reconn && !user_explicit_disconnect_;
    rpol.auto_sync_on_reconnect = true;
    phon_client_->set_reconnect_policy(rpol);
    phon_client_->set_adapter_available(adapter_available_.load(std::memory_order_acquire));
    phon_client_->set_optimistic_projection(true);

    auto weak_gbridge = std::weak_ptr<ActiveGattBridge>(gatt_bridge_);
    phon_client_->set_cached_read_fallback([weak_gbridge]() {
        if (auto gb = weak_gbridge.lock()) {
            std::shared_ptr<platform::IGattClientSession> sess;
            {
                std::lock_guard<std::mutex> lk(gb->io_mutex);
                sess = gb->session;
            }
            if (sess) {
                (void)sess->read_cached_command(1500);
            }
        }
    }, 450);

    if (!adapter_available_.load(std::memory_order_acquire) ||
        !phon_client_->connect(target.device_token).ok() ||
        !phon_client_->hydrate_full_session(3000).ok()) {
        const bool bt_off = !adapter_available_.load(std::memory_order_acquire);
        worker_disconnect();
        mutate_snapshot([&target, bt_off](UiSnapshot& s) {
            s.using_simulator = false;
            s.active_paired_index.reset();
            s.firmware_flavor = phon::FirmwareFlavor::OpenHaylou;
            s.sync_status = dsp::ConnectionSyncStatus::Disconnected;
            s.busy = false;
            s.status_message = bt_off
                ? std::string("Bluetooth is turned off")
                : platform::sanitize_device_label(
                    "Timed out syncing with " + target.display_name + ". Try connecting again",
                    "Timed out syncing with Phon headset");
            s.status_is_error = !bt_off;
        });
        return;
    }

    auto cached_it = phon_cap_cache_.find(target.device_token);
    if (cached_it != phon_cap_cache_.end()) {
        worker_phon_caps_ = cached_it->second;
        worker_phon_caps_fallback_ = cached_it->second.synthesized_fallback;
    } else if (auto cap_res = phon_client_->get_capabilities(3000, target.model_hint, false); cap_res.ok()) {
        worker_phon_caps_ = *cap_res.value;
        worker_phon_caps_fallback_ = cap_res.value->synthesized_fallback;
        phon_cap_cache_[target.device_token] = *cap_res.value;
    } else {
        worker_phon_caps_ = phon::default_phon_capabilities(target.model_hint);
        worker_phon_caps_fallback_ = true;
    }

    if (auto st_res = phon_client_->get_device_state(); st_res.ok()) {
        worker_phon_state_ = *st_res.value;
    }
    if (worker_phon_caps_->has_feature(phon::PhonFeatureFlags::CustomCues)) {
        if (auto cue_res = phon_client_->get_cue_config(); cue_res.ok()) {
            worker_phon_cues_ = *cue_res.value;
        }
    }

    worker_phon_factory_comp_ = true;
    worker_phon_cache_key_ = "dev_" + fnv1a_hex(target.device_token);
    {
        dsp::PeqStudioState cached_studio;
        if (worker_load_pro_peq_cache(worker_phon_cache_key_, cached_studio)) {
            mutate_snapshot([&cached_studio](UiSnapshot& s) {
                s.peq_studio = cached_studio;
                s.phon_factory_comp_enabled = cached_studio.is_layer_enabled(dsp::PeqLayerKind::Base);
            });
        }
    }
    worker_fetch_smart_anc_state();
    worker_fetch_wave2_phon_state();
    worker_fetch_wave3_phon_state();
    worker_fetch_crash_dump_silently();
    worker_firmware_flavor_ = phon::FirmwareFlavor::Phon;
    worker_using_sim_ = false;
    worker_paired_idx_ = paired_idx;
    worker_phon_target_name_ = target.display_name;
    worker_record_last_device(target, LastDeviceTransport::BleGatt);
    worker_sync_from_phon("Connected to " + target.display_name);
}

void CoreController::worker_try_auto_reconnect(const std::vector<platform::PairedBtDevice>& devices) {
    if (!bridge_ || !adapter_available_.load(std::memory_order_acquire) || user_explicit_disconnect_) {
        return;
    }

    bool auto_reconnect = true;
    LastDeviceRecord last_dev{};
    {
        std::lock_guard<std::mutex> lk(settings_mutex_);
        auto_reconnect = settings_.auto_reconnect_last_device;
        last_dev = settings_.last_device;
    }
    if (!auto_reconnect) {
        return;
    }

    const bool no_active_hw_session = worker_using_sim_ || (!phon_client_ && !client_.is_connected());
    if (!no_active_hw_session) {
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    constexpr auto kRetryCooldown = std::chrono::seconds(15);

    if (!auto_attempted_classic_token_.empty()) {
        auto it = std::find_if(devices.begin(), devices.end(), [&](const platform::PairedBtDevice& d) {
            return d.device_token == auto_attempted_classic_token_;
        });
        if (it == devices.end() || !it->is_connected) {
            auto_attempted_classic_token_.clear();
        }
    }

    if (!last_dev.last_device_token.empty()) {
        for (size_t i = 0; i < devices.size(); ++i) {
            const auto& dev = devices[i];
            if (dev.device_token != last_dev.last_device_token) {
                continue;
            }
            if (dev.firmware_flavor == phon::FirmwareFlavor::Phon) {
                const bool connectable = !dev.phon_beacon.has_value() || dev.phon_beacon->is_connectable_ready();
                if (!connectable) {
                    continue;
                }
                if (auto_connecting_phon_token_ == dev.device_token &&
                    (now - last_auto_connect_attempt_tp_) < kRetryCooldown) {
                    return;
                }
                auto_connecting_phon_token_ = dev.device_token;
                last_auto_connect_attempt_tp_ = now;
                worker_connect_phon_gatt(dev, i);
                return;
            }
            const bool is_ble_stock =
                (last_dev.last_device_transport == LastDeviceTransport::BleGatt) ||
                (dev.device_token.rfind("mac_ble_", 0) == 0);
            if (!dev.is_connected && !is_ble_stock) {
                return;
            }
            if (auto_attempted_classic_token_ == dev.device_token &&
                (now - last_auto_connect_attempt_tp_) < kRetryCooldown) {
                return;
            }
            auto_attempted_classic_token_ = dev.device_token;
            last_auto_connect_attempt_tp_ = now;
            worker_connect_paired(i);
            return;
        }
        return;
    }

    std::optional<size_t> phon_idx;
    for (size_t i = 0; i < devices.size(); ++i) {
        if (devices[i].firmware_flavor == phon::FirmwareFlavor::Phon &&
            (!devices[i].phon_beacon.has_value() || devices[i].phon_beacon->is_connectable_ready())) {
            phon_idx = i;
            break;
        }
    }

    const bool has_connected_stock_haylou = std::any_of(
        devices.begin(),
        devices.end(),
        [](const platform::PairedBtDevice& d) {
            return d.firmware_flavor == phon::FirmwareFlavor::OpenHaylou &&
                   d.is_connected &&
                   d.is_haylou_candidate;
        });

    if (phon_idx.has_value() && !has_connected_stock_haylou) {
        const auto& dev = devices[*phon_idx];
        if (auto_connecting_phon_token_ != dev.device_token ||
            (now - last_auto_connect_attempt_tp_) >= kRetryCooldown) {
            auto_connecting_phon_token_ = dev.device_token;
            last_auto_connect_attempt_tp_ = now;
            worker_connect_phon_gatt(dev, phon_idx);
        }
    }
}

void CoreController::worker_handle_ble_devices_updated(std::vector<platform::PairedBtDevice> ble_devices) {
    std::vector<platform::PairedBtDevice> merged = bridge_
        ? bridge_->list_paired_bluetooth_devices()
        : std::move(ble_devices);

    mutate_snapshot([&](UiSnapshot& s) {
        s.paired_devices = merged;
    });

    worker_try_auto_reconnect(merged);
}

void CoreController::on_platform_adapter_state_changed(bool available) {
    adapter_available_.store(available, std::memory_order_release);
    if (!available) {
        if (active_hw_transport_.load(std::memory_order_acquire)) {
            client_.set_adapter_available(false);
            std::shared_ptr<phon::PhonGattClient> phon;
            {
                std::lock_guard<std::mutex> lk(adapter_client_mutex_);
                phon = active_hw_phon_client_;
            }
            if (phon) {
                phon->set_adapter_available(false);
            }
        }
    } else {
        client_.set_adapter_available(true);
    }
    enqueue_task([this, available]() {
        worker_handle_adapter_state_changed(available);
    });
}

void CoreController::worker_handle_adapter_state_changed(bool available) {
    if (!available) {
        auto_connecting_phon_token_.clear();
        auto_attempted_classic_token_.clear();
        if (!worker_using_sim_) {
            worker_disconnect();
            mutate_snapshot([](UiSnapshot& s) {
                s.paired_devices.clear();
                s.status_message = "Bluetooth is turned off";
                s.status_is_error = false;
            });
        } else {
            mutate_snapshot([](UiSnapshot& s) {
                s.paired_devices.clear();
            });
        }
        return;
    }

    if (phon_client_) {
        phon_client_->set_adapter_available(true);
    }
    if (!bridge_) {
        return;
    }
    bridge_->start_ble_scan();
    auto ha = bridge_->query_host_audio_telemetry();
    auto devs = bridge_->list_paired_bluetooth_devices();
    auto catalog = build_visible_catalog();
    mutate_snapshot([&](UiSnapshot& s) {
        s.host_audio = std::move(ha);
        s.paired_devices = devs;
        s.catalog_profiles = std::move(catalog);
        if (!worker_using_sim_ && !phon_client_ && !client_.is_connected()) {
            s.status_message = "Bluetooth is on";
            s.status_is_error = false;
        }
    });
    auto_connecting_phon_token_.clear();
    auto_attempted_classic_token_.clear();
    worker_try_auto_reconnect(devs);
}

void CoreController::worker_connect_paired(size_t index) {
    user_explicit_disconnect_ = false;
    std::vector<platform::PairedBtDevice> paired_copy;
    {
        auto snap = snapshot();
        paired_copy = snap->paired_devices;
    }
    if (index >= paired_copy.size() || !bridge_) {
        worker_sync_from_client("Select a paired Bluetooth device from the list", true);
        return;
    }
    if (!adapter_available_.load(std::memory_order_acquire)) {
        mutate_snapshot([](UiSnapshot& s) {
            s.busy = false;
            s.sync_status = dsp::ConnectionSyncStatus::Disconnected;
            s.status_message = "Bluetooth is turned off";
            s.status_is_error = false;
        });
        return;
    }
    if (paired_copy[index].firmware_flavor == phon::FirmwareFlavor::Phon) {
        worker_connect_phon_gatt(paired_copy[index], index);
        return;
    }

    worker_disconnect();

    mutate_snapshot([](UiSnapshot& s) {
        s.busy = true;
        s.sync_status = dsp::ConnectionSyncStatus::Connecting;
        s.status_message = "Connecting...";
        s.status_is_error = false;
    });

    struct BusyClearGuard {
        CoreController* self;
        ~BusyClearGuard() {
            self->mutate_snapshot([](UiSnapshot& s) { s.busy = false; });
        }
    } busy_guard{this};

    const auto& target = paired_copy[index];
    auto bridge_ctx = std::make_shared<ActiveRfcommBridge>();
    bridge_ctx->os_bridge = bridge_;
    bridge_ctx->device_token = target.device_token;

    phon::CallbackTransport::Hooks hooks;
    hooks.name = bridge_->platform_summary();

    hooks.connect_fn = [bridge_ctx](
                           phon::TransportChannel channel,
                           std::string_view /*addr*/,
                           std::string_view uuid) -> phon::Result<void> {
        if (!bridge_ctx->os_bridge) {
            return phon::Result<void>::failure(phon::ErrorCode::TransportError, "Platform unavailable");
        }
        std::string err;
        const uint8_t fallback_ch = (channel == phon::TransportChannel::OpenHaylouControlRfcomm) ? 10 : 1;
        auto unique_stream =
            bridge_ctx->os_bridge->open_rfcomm_stream(bridge_ctx->device_token, uuid, fallback_ch, &err);
        if (!unique_stream) {
            return phon::Result<void>::failure(phon::ErrorCode::TransportError, err);
        }
        std::shared_ptr<platform::IRfcommStream> stream(std::move(unique_stream));

        if (channel == phon::TransportChannel::OpenHaylouControlRfcomm) {
            {
                std::lock_guard<std::mutex> lock(bridge_ctx->io_mutex);
                if (bridge_ctx->control_stream) {
                    bridge_ctx->control_stream->close();
                }
            }
            if (bridge_ctx->control_rx_thread.joinable() &&
                bridge_ctx->control_rx_thread.get_id() != std::this_thread::get_id()) {
                bridge_ctx->control_rx_thread.join();
            }
            {
                std::lock_guard<std::mutex> lock(bridge_ctx->io_mutex);
                bridge_ctx->control_stream = stream;
                bridge_ctx->stop_rx.store(false, std::memory_order_release);
            }
            const std::weak_ptr<phon::CallbackTransport> weak_tp = bridge_ctx->callback_transport;
            bridge_ctx->control_rx_thread = std::thread([bridge_ctx, stream, weak_tp]() {
                uint8_t buf[512];
                while (!bridge_ctx->stop_rx.load(std::memory_order_acquire) && stream->is_open()) {
                    const ptrdiff_t n = stream->read(buf, sizeof(buf), 80);
                    if (n > 0) {
                        if (auto tp = weak_tp.lock()) {
                            tp->deliver_rx(
                                phon::TransportChannel::OpenHaylouControlRfcomm,
                                std::span<const uint8_t>(buf, static_cast<size_t>(n)));
                        }
                    } else if (n < 0) {
                        if (auto tp = weak_tp.lock()) {
                            tp->deliver_state(
                                phon::TransportChannel::OpenHaylouControlRfcomm, false, "Disconnected");
                        }
                        break;
                    }
                }
            });

            // Physical S40 requires ~1500 ms after RFCOMM channel 10 opens before accepting
            // the first AA BB CC command (`0x02 GetDeviceInfo` — docs/CONNECTION.md L138, L270).
            // Slice into 15 x 100 ms intervals so app shutdown or channel drop aborts promptly.
            for (int step = 0; step < 15; ++step) {
                if (bridge_ctx->stop_rx.load(std::memory_order_acquire) || !stream->is_open()) {
                    return phon::Result<void>::failure(
                        phon::ErrorCode::NotConnected, "Bluetooth connection closed");
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
        } else {
            {
                std::lock_guard<std::mutex> lock(bridge_ctx->io_mutex);
                if (bridge_ctx->ota_stream) {
                    bridge_ctx->ota_stream->close();
                }
            }
            if (bridge_ctx->ota_rx_thread.joinable() &&
                bridge_ctx->ota_rx_thread.get_id() != std::this_thread::get_id()) {
                bridge_ctx->ota_rx_thread.join();
            }
            {
                std::lock_guard<std::mutex> lock(bridge_ctx->io_mutex);
                bridge_ctx->ota_stream = stream;
                bridge_ctx->last_rcsp_reset_ns.store(0, std::memory_order_release);
            }
            const std::weak_ptr<phon::CallbackTransport> weak_tp = bridge_ctx->callback_transport;
            bridge_ctx->ota_rx_thread = std::thread([bridge_ctx, stream, weak_tp]() {
                uint8_t buf[1024];
                while (!bridge_ctx->stop_rx.load(std::memory_order_acquire) && stream->is_open()) {
                    const ptrdiff_t n = stream->read(buf, sizeof(buf), 80);
                    if (n > 0) {
                        if (auto tp = weak_tp.lock()) {
                            tp->deliver_rx(
                                phon::TransportChannel::JieliRcspSpp,
                                std::span<const uint8_t>(buf, static_cast<size_t>(n)));
                        }
                    } else if (n < 0) {
                        if (auto tp = weak_tp.lock()) {
                            tp->deliver_state(
                                phon::TransportChannel::JieliRcspSpp, false, "Disconnected");
                        }
                        break;
                    }
                }
            });

            // Allow RCSP SPP reader thread & device listener to settle after RFCOMM 00001101 open
            for (int step = 0; step < 3; ++step) {
                if (bridge_ctx->stop_rx.load(std::memory_order_acquire) || !stream->is_open()) {
                    return phon::Result<void>::failure(
                        phon::ErrorCode::NotConnected, "Update connection closed");
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        }
        return phon::Result<void>::success();
    };

    hooks.disconnect_fn = [bridge_ctx](phon::TransportChannel channel) {
        std::lock_guard<std::mutex> lock(bridge_ctx->io_mutex);
        if (channel == phon::TransportChannel::OpenHaylouControlRfcomm && bridge_ctx->control_stream) {
            bridge_ctx->control_stream->close();
        } else if (channel == phon::TransportChannel::JieliRcspSpp && bridge_ctx->ota_stream) {
            bridge_ctx->ota_stream->close();
            bridge_ctx->ota_stream.reset();
        }
    };

    hooks.is_connected_fn = [bridge_ctx](phon::TransportChannel channel) -> bool {
        std::lock_guard<std::mutex> lock(bridge_ctx->io_mutex);
        if (channel == phon::TransportChannel::OpenHaylouControlRfcomm) {
            return bridge_ctx->control_stream && bridge_ctx->control_stream->is_open();
        }
        if (channel == phon::TransportChannel::JieliRcspSpp) {
            return bridge_ctx->ota_stream && bridge_ctx->ota_stream->is_open();
        }
        return false;
    };

    hooks.prime_spp_fn = [bridge_ctx](std::string_view /*addr*/) -> phon::Result<void> {
        if (!bridge_ctx->os_bridge) {
            return phon::Result<void>::failure(phon::ErrorCode::TransportError, "Platform unavailable");
        }
        std::string err;
        // 150 ms hold + 1000 ms post-close settle ensures S40's async SPP_USER_ST_DISCONN (0x0400b3e8)
        // retires completely before ota_stream opens on 00001101 (even under BR/EDR sniff mode).
        if (!bridge_ctx->os_bridge->prime_rcsp_spp_slot(bridge_ctx->device_token, 150, 1000, &err)) {
            return phon::Result<void>::failure(phon::ErrorCode::TransportError, err);
        }
        return phon::Result<void>::success();
    };

    hooks.write_fn = [bridge_ctx](
                         phon::TransportChannel channel,
                         std::span<const uint8_t> data) -> phon::Result<void> {
        // Prevent OS RFCOMM TX coalescing of the 10-byte RCSP auth-reset packet (`FE DC BA C0 06 00 02 00 01 EF`)
        // and the subsequent 17-byte `[0x00, rand_A[16]]` auth challenge into a single UIH frame:
        // firmware `rcsp_rx_auth_gate` drops any trailing bytes behind an unauthenticated `FE DC BA` header.
        if (channel == phon::TransportChannel::JieliRcspSpp && !data.empty()) {
            const int64_t prev_reset_ns = bridge_ctx->last_rcsp_reset_ns.load(std::memory_order_acquire);
            if (prev_reset_ns > 0) {
                const int64_t now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count();
                const int64_t elapsed_ms = (now_ns - prev_reset_ns) / 1000000;
                if (elapsed_ms >= 0 && elapsed_ms < 90) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(90 - elapsed_ms));
                }
                bridge_ctx->last_rcsp_reset_ns.store(0, std::memory_order_release);
            }
        }

        std::shared_ptr<platform::IRfcommStream> s;
        {
            std::lock_guard<std::mutex> lock(bridge_ctx->io_mutex);
            s = (channel == phon::TransportChannel::OpenHaylouControlRfcomm)
                    ? bridge_ctx->control_stream
                    : bridge_ctx->ota_stream;
        }
        if (!s || !s->is_open()) {
            return phon::Result<void>::failure(phon::ErrorCode::NotConnected, "Disconnected");
        }
        const ptrdiff_t written = s->write(data.data(), data.size());
        if (written < 0 || static_cast<size_t>(written) != data.size()) {
            return phon::Result<void>::failure(phon::ErrorCode::TransportError, "Write failed");
        }

        if (channel == phon::TransportChannel::JieliRcspSpp &&
            data.size() == 10 &&
            data[0] == 0xFE && data[1] == 0xDC && data[2] == 0xBA &&
            data[4] == 0x06 && data[9] == 0xEF) {
            const int64_t reset_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
            bridge_ctx->last_rcsp_reset_ns.store(reset_ns, std::memory_order_release);
        }
        return phon::Result<void>::success();
    };

    auto cb_transport = std::make_shared<phon::CallbackTransport>(std::move(hooks));
    bridge_ctx->callback_transport = cb_transport;
    active_hw_transport_.store(true, std::memory_order_release);
    bool auto_reconn = true;
    {
        std::lock_guard<std::mutex> lk(settings_mutex_);
        auto_reconn = settings_.auto_reconnect_last_device;
    }
    phon::ReconnectPolicy rpol{};
    rpol.enabled = auto_reconn && !user_explicit_disconnect_;
    rpol.initial_delay_ms = 350;
    rpol.max_delay_ms = 5000;
    rpol.max_attempts = 5;
    rpol.auto_sync_on_reconnect = true;
    client_.set_reconnect_policy(rpol);
    client_.set_adapter_available(adapter_available_.load(std::memory_order_acquire));
    client_.set_transport(cb_transport);

    const auto* identified = phon::DeviceRegistry::identify_device(std::nullopt, target.display_name);
    const phon::ModelId model_hint = identified ? identified->model_id : target.model_hint;

    const auto res = client_.connect(phon::kRedactedMacPlaceholder, model_hint, true);
    if (!res.ok() || !adapter_available_.load(std::memory_order_acquire)) {
        const bool bt_off = !adapter_available_.load(std::memory_order_acquire);
        active_hw_transport_.store(false, std::memory_order_release);
        client_.set_transport(nullptr);
        bridge_ctx->shutdown();
        bridge_ctx->callback_transport.reset();
        worker_using_sim_ = false;
        worker_paired_idx_.reset();
        mutate_snapshot([&target, bt_off](UiSnapshot& s) {
            s.using_simulator = false;
            s.active_paired_index.reset();
            s.firmware_flavor = phon::FirmwareFlavor::OpenHaylou;
            s.sync_status = dsp::ConnectionSyncStatus::Disconnected;
            s.busy = false;
            s.status_message = bt_off
                ? std::string("Bluetooth is turned off")
                : platform::sanitize_device_label(
                    "Could not connect to " + target.display_name + ". Check that the headphones are powered on and connected",
                    "Could not connect to headphones");
            s.status_is_error = !bt_off;
        });
        return;
    }

    rfcomm_bridge_ = std::move(bridge_ctx);
    worker_using_sim_ = false;
    worker_paired_idx_ = index;
    const LastDeviceTransport tr = (target.device_token.rfind("mac_ble_", 0) == 0)
        ? LastDeviceTransport::BleGatt
        : LastDeviceTransport::ClassicRfcomm;
    worker_record_last_device(target, tr);
    worker_sync_from_client("Connected to " + target.display_name);
}

void CoreController::worker_inspect_ufw(std::string_view file_path, bool quiet_if_missing) {
    std::filesystem::path p{std::string(file_path)};
    if (!std::filesystem::exists(p)) {
        worker_ufw_bytes_.clear();
        worker_ufw_valid_for_stock_ = false;
        worker_ufw_valid_for_phon_ = false;
        if (!quiet_if_missing) {
            mutate_snapshot([](UiSnapshot& s) {
                s.ufw_loaded = false;
                s.ufw_valid = false;
                s.status_message = "Firmware file not found";
                s.status_is_error = true;
            });
        }
        return;
    }
    std::ifstream ifs(p, std::ios::binary | std::ios::ate);
    if (!ifs) {
        mutate_snapshot([](UiSnapshot& s) {
            s.ufw_loaded = false;
            s.ufw_valid = false;
            s.status_message = "Could not open firmware file";
            s.status_is_error = true;
        });
        return;
    }
    const auto sz = ifs.tellg();
    if (sz <= 0) {
        worker_ufw_bytes_.clear();
        worker_ufw_valid_for_stock_ = false;
        worker_ufw_valid_for_phon_ = false;
        mutate_snapshot([](UiSnapshot& s) {
            s.ufw_loaded = false;
            s.ufw_valid = false;
            s.status_message = "Selected firmware file is empty";
            s.status_is_error = true;
        });
        return;
    }
    std::vector<uint8_t> bytes(static_cast<size_t>(sz));
    ifs.seekg(0, std::ios::beg);
    if (!ifs.read(reinterpret_cast<char*>(bytes.data()), sz)) {
        worker_ufw_bytes_.clear();
        worker_ufw_valid_for_stock_ = false;
        worker_ufw_valid_for_phon_ = false;
        return;
    }
    worker_inspect_firmware_bytes(std::move(bytes), p.filename().string(), quiet_if_missing);
}

void CoreController::worker_inspect_firmware_bytes(
    std::vector<uint8_t> bytes,
    std::string filename,
    bool quiet_if_missing) {
    if (bytes.empty()) {
        worker_ufw_bytes_.clear();
        worker_ufw_valid_for_stock_ = false;
        worker_ufw_valid_for_phon_ = false;
        mutate_snapshot([](UiSnapshot& s) {
            s.ufw_loaded = false;
            s.ufw_valid = false;
            s.status_message = "Selected firmware file is empty";
            s.status_is_error = true;
        });
        return;
    }

    worker_ufw_bytes_ = std::move(bytes);
    const std::string fname = std::move(filename);
    std::string lower_fname = fname;
    std::transform(lower_fname.begin(), lower_fname.end(), lower_fname.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    const bool has_phonota_ext = (lower_fname.size() >= 8 &&
                                  lower_fname.compare(lower_fname.size() - 8, 8, ".phonota") == 0);
    const bool has_ufw_ext = (lower_fname.size() >= 4 &&
                              lower_fname.compare(lower_fname.size() - 4, 4, ".ufw") == 0);
    const bool has_phonota_magic = (worker_ufw_bytes_.size() >= 8 &&
                                   worker_ufw_bytes_[0] == 0x50u &&
                                   worker_ufw_bytes_[1] == 0x48u &&
                                   worker_ufw_bytes_[2] == 0x4Fu &&
                                   worker_ufw_bytes_[3] == 0x4Eu &&
                                   worker_ufw_bytes_[4] == 0x4Fu &&
                                   worker_ufw_bytes_[5] == 0x54u &&
                                   worker_ufw_bytes_[6] == 0x41u &&
                                   worker_ufw_bytes_[7] == 0x01u);
    const bool expect_phon = (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon);
    worker_ufw_valid_for_stock_ = false;
    worker_ufw_valid_for_phon_ = false;
    if (!has_phonota_ext && !has_phonota_magic) {
        const auto verify_res = phon::UfwVerifier::verify_bytes(worker_ufw_bytes_);
        worker_ufw_valid_for_stock_ = verify_res.ok() && verify_res.value->valid;
    }
    if (!has_ufw_ext || has_phonota_ext || has_phonota_magic) {
        const auto s40_res = phon::verify_phonota_bytes(worker_ufw_bytes_);
        worker_ufw_valid_for_phon_ = s40_res.ok() && s40_res.value->image_size > 0;
    }
    bool ok = expect_phon ? worker_ufw_valid_for_phon_ : worker_ufw_valid_for_stock_;
    std::string fail_msg = "Firmware package failed integrity check";
    if (expect_phon && !ok && !has_phonota_ext && !has_phonota_magic && has_ufw_ext) {
        fail_msg = "Phon headphones require a signed .phonota firmware package";
    } else if (!expect_phon && !ok && (has_phonota_ext || has_phonota_magic)) {
        fail_msg = "Stock Haylou headphones require a .ufw firmware file";
    }

    mutate_snapshot([&](UiSnapshot& s) {
        s.ufw_loaded = true;
        s.ufw_valid = ok;
        s.ufw_filename = fname;
        if (!quiet_if_missing) {
            s.status_message = ok
                ? "Firmware package verified and ready to install"
                : fail_msg;
            s.status_is_error = !ok;
        }
    });
}

void CoreController::start(std::optional<phon::ModelId> initial_demo_model) {
    if (bridge_) {
        bridge_->set_on_adapter_state_changed([this](bool available) {
            on_platform_adapter_state_changed(available);
        });
        bridge_->set_on_ble_devices_updated([this](std::vector<platform::PairedBtDevice> devs) {
            enqueue_task([this, d = std::move(devs)]() mutable {
                worker_handle_ble_devices_updated(std::move(d));
            });
        });
        bridge_->start_ble_scan();
    }
    enqueue_task([this, initial_demo_model]() {
        if (bridge_) {
            auto ha = bridge_->query_host_audio_telemetry();
            auto devs = bridge_->list_paired_bluetooth_devices();
            mutate_snapshot([&](UiSnapshot& s) {
                s.host_audio = std::move(ha);
                s.paired_devices = std::move(devs);
            });
        }

        const std::filesystem::path candidates[] = {
            "firmware/S40/v1.0.3.0/update_s40_1030.ufw",
            "../firmware/S40/v1.0.3.0/update_s40_1030.ufw",
            "../../firmware/S40/v1.0.3.0/update_s40_1030.ufw",
            "../../../firmware/S40/v1.0.3.0/update_s40_1030.ufw",
        };
        for (const auto& c : candidates) {
            if (std::filesystem::exists(c)) {
                worker_inspect_ufw(c.string(), true);
                break;
            }
        }

        if (initial_demo_model.has_value()) {
            worker_connect_demo(*initial_demo_model);

            dsp::PeqStudioState cached_studio;
            if (worker_load_pro_peq_cache("last_device", cached_studio)) {
                mutate_snapshot([&cached_studio](UiSnapshot& s) {
                    s.peq_studio = cached_studio;
                    s.phon_factory_comp_enabled = cached_studio.is_layer_enabled(dsp::PeqLayerKind::Base);
                });
            }
        } else {
            worker_using_sim_ = false;
            mutate_snapshot([](UiSnapshot& s) {
                s.using_simulator = false;
                s.device_state.connection = phon::ConnectionState::Disconnected;
                s.sync_status = dsp::ConnectionSyncStatus::Disconnected;
                s.status_message = "Ready";
                s.status_is_error = false;
            });
        }

        if (bridge_) {
            auto devs = bridge_->list_paired_bluetooth_devices();
            mutate_snapshot([&](UiSnapshot& s) {
                s.paired_devices = devs;
            });
            if (!devs.empty()) {
                worker_try_auto_reconnect(devs);
            }
        }

        if (auto_update_checks_enabled_.load(std::memory_order_acquire)) {
            worker_run_github_update_check(/*manual=*/false);
        }
    });
}

void CoreController::post_refresh_system() {
    if (bridge_) {
        bridge_->start_ble_scan();
    }
    enqueue_task([this]() {
        if (!bridge_) {
            return;
        }
        auto ha = bridge_->query_host_audio_telemetry();
        auto devs = bridge_->list_paired_bluetooth_devices();
        auto catalog = build_visible_catalog();
        mutate_snapshot([&](UiSnapshot& s) {
            s.host_audio = std::move(ha);
            s.paired_devices = devs;
            s.catalog_profiles = std::move(catalog);
            s.status_message = "Audio and Bluetooth list refreshed";
            s.status_is_error = false;
        });
        auto_attempted_classic_token_.clear();
        auto_connecting_phon_token_.clear();
        worker_try_auto_reconnect(devs);
    });
}

void CoreController::post_connect_demo_model(phon::ModelId model_id) {
    enqueue_task([this, model_id]() {
        worker_connect_demo(model_id);
    });
}

void CoreController::post_connect_demo_phon() {
    enqueue_task([this]() {
        worker_connect_demo_phon();
    });
}

void CoreController::post_connect_paired_bluetooth(size_t index) {
    enqueue_task([this, index]() {
        auto_attempted_classic_token_.clear();
        auto_connecting_phon_token_.clear();
        worker_connect_paired(index);
    });
}

void CoreController::post_disconnect() {
    enqueue_task([this]() {
        user_explicit_disconnect_ = true;
        auto_connecting_phon_token_.clear();
        auto_attempted_classic_token_.clear();
        worker_disconnect();
        mutate_snapshot([](UiSnapshot& s) {
            s.status_message = "Disconnected";
            s.status_is_error = false;
        });
    });
}

void CoreController::post_set_auto_reconnect_last_device(bool enabled) {
    DesktopSettings copy{};
    {
        std::lock_guard<std::mutex> lk(settings_mutex_);
        settings_.auto_reconnect_last_device = enabled;
        copy = settings_;
    }
    mutate_snapshot([enabled](UiSnapshot& s) {
        s.auto_reconnect_last_device = enabled;
        s.status_message = enabled ? "Auto-reconnect enabled" : "Auto-reconnect disabled";
        s.status_is_error = false;
    });
    enqueue_task([this, enabled, copy = std::move(copy)]() {
        save_desktop_settings_to_disk(copy);
        if (active_hw_transport_.load(std::memory_order_acquire)) {
            if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
                auto pol = phon_client_->reconnect_policy();
                pol.enabled = enabled && !user_explicit_disconnect_;
                phon_client_->set_reconnect_policy(pol);
            } else if (!worker_using_sim_) {
                auto pol = client_.reconnect_policy();
                pol.enabled = enabled && !user_explicit_disconnect_;
                client_.set_reconnect_policy(pol);
            }
        }
        if (enabled && !user_explicit_disconnect_ &&
            adapter_available_.load(std::memory_order_acquire) && bridge_) {
            const bool no_active_hw_session = worker_using_sim_ || (!phon_client_ && !client_.is_connected());
            if (no_active_hw_session) {
                auto devs = bridge_->list_paired_bluetooth_devices();
                mutate_snapshot([&](UiSnapshot& s) {
                    s.paired_devices = devs;
                });
                auto_attempted_classic_token_.clear();
                auto_connecting_phon_token_.clear();
                worker_try_auto_reconnect(devs);
            }
        }
    });
}

void CoreController::post_set_anc_mode(phon::AncMode mode) {
    const uint64_t seq = anc_edit_seq_.fetch_add(1, std::memory_order_acq_rel) + 1;
    // Optimistic UI update so mode pills feel instantaneous
    mutate_snapshot([mode](UiSnapshot& s) {
        s.device_state.anc_mode = mode;
    });
    enqueue_task([this, mode, seq]() {
        // Latest-wins coalescing: skip superseded queued ANC commands so rapid clicks never pile up over RFCOMM
        if (anc_edit_seq_.load(std::memory_order_acquire) != seq) {
            return;
        }
        const char* label =
            mode == phon::AncMode::AncOn ? "Noise cancellation on" :
            mode == phon::AncMode::Transparency ? "Transparency mode on" :
            mode == phon::AncMode::Adaptive ? "Adaptive noise control on" : "Noise control off";
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            const auto res = phon_client_->set_anc(
                openhaylou_anc_to_phon(mode), worker_phon_state_.anc_depth, worker_phon_state_.wind_noise_cancel);
            if (anc_edit_seq_.load(std::memory_order_acquire) != seq) {
                return;
            }
            if (res.ok()) {
                worker_phon_state_.anc_mode = openhaylou_anc_to_phon(mode);
                if (has_smart_anc_v2_caps(worker_phon_caps_)) {
                    if (auto telem = phon_client_->get_smart_anc_telemetry(); telem.ok()) {
                        worker_phon_smart_anc_telem_ = *telem.value;
                    }
                }
                worker_sync_from_phon(label);
            } else {
                worker_sync_from_phon("Could not change noise control mode", true);
            }
            return;
        }
        const auto res = client_.set_anc_mode(mode);
        if (anc_edit_seq_.load(std::memory_order_acquire) != seq) {
            return;
        }
        if (!res.ok()) {
            worker_sync_from_client("Could not change noise control mode", true);
            return;
        }
        worker_sync_from_client(label);
    });
}

void CoreController::post_set_anc_visible_depth(uint8_t level_1_to_3) {
    const auto depth = phon::visible_level_to_anc_depth(level_1_to_3);
    const uint8_t clamped = std::clamp<uint8_t>(level_1_to_3, 1, 3);
    mutate_snapshot([depth](UiSnapshot& s) {
        s.device_state.anc_depth = depth;
    });
    enqueue_task([this, depth, clamped]() {
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            const auto of_depth = static_cast<phon::PhonAncDepth>(clamped);
            const auto res = phon_client_->set_anc(
                worker_phon_state_.anc_mode, of_depth, worker_phon_state_.wind_noise_cancel);
            if (res.ok()) {
                worker_phon_state_.anc_depth = of_depth;
            }
            worker_sync_from_phon(
                res.ok() ? "Noise cancellation strength updated" : "Could not update strength",
                !res.ok());
            return;
        }
        const auto res = client_.set_anc_depth(depth);
        worker_sync_from_client(
            res.ok() ? "Noise cancellation strength updated" : "Could not update strength",
            !res.ok());
    });
}

void CoreController::post_set_wind_noise_reduction(bool enabled) {
    mutate_snapshot([enabled](UiSnapshot& s) {
        s.device_state.wind_noise_reduction = enabled;
    });
    enqueue_task([this, enabled]() {
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            const auto res = phon_client_->set_anc(
                worker_phon_state_.anc_mode, worker_phon_state_.anc_depth, enabled);
            if (res.ok()) {
                worker_phon_state_.wind_noise_cancel = enabled;
            }
            worker_sync_from_phon(
                res.ok()
                    ? (enabled ? "Wind noise reduction on" : "Wind noise reduction off")
                    : "Could not change wind noise setting",
                !res.ok());
            return;
        }
        const auto res = client_.set_wind_noise_reduction(enabled);
        worker_sync_from_client(
            res.ok()
                ? (enabled ? "Wind noise reduction on" : "Wind noise reduction off")
                : "Could not change wind noise setting",
            !res.ok());
    });
}

void CoreController::stage_custom_eq_band_drag(size_t band_index, float gain_db) {
    if (band_index >= 10) {
        return;
    }
    const float snapped = std::round(std::clamp(gain_db, -12.0f, 12.0f));
    phon::CustomEqConfig cfg;
    uint64_t seq = 0;
    {
        std::lock_guard<std::mutex> lock(snapshot_mutex_);
        seq = eq_edit_seq_.fetch_add(1, std::memory_order_acq_rel) + 1;
        auto next = std::make_shared<UiSnapshot>(*current_snapshot_);
        next->device_state.custom_eq.bands[band_index].gain_db = snapped;
        next->device_state.eq_preset = phon::EqPreset::Custom;
        next->device_state.sound_market_preset = phon::SoundMarketPreset::None;
        cfg = next->device_state.custom_eq;
        current_snapshot_ = std::move(next);
    }
    notify_snapshot_updated();

    // Coalesce latest custom EQ configuration onto worker queue without flooding serial requests
    {
        std::lock_guard<std::mutex> lock(cmd_mutex_);
        if (!stop_worker_ && seq >= coalesced_eq_seq_) {
            coalesced_eq_ = std::move(cfg);
            coalesced_eq_seq_ = seq;
        }
    }
    cmd_cv_.notify_one();
}

void CoreController::post_commit_staged_custom_eq() {
    phon::CustomEqConfig cfg;
    uint64_t seq = 0;
    {
        std::lock_guard<std::mutex> lock(snapshot_mutex_);
        seq = eq_edit_seq_.fetch_add(1, std::memory_order_acq_rel) + 1;
        auto next = std::make_shared<UiSnapshot>(*current_snapshot_);
        next->device_state.eq_preset = phon::EqPreset::Custom;
        next->device_state.sound_market_preset = phon::SoundMarketPreset::None;
        cfg = next->device_state.custom_eq;
        current_snapshot_ = std::move(next);
    }
    notify_snapshot_updated();
    {
        std::lock_guard<std::mutex> lock(cmd_mutex_);
        if (!stop_worker_ && seq >= coalesced_eq_seq_) {
            coalesced_eq_ = std::move(cfg);
            coalesced_eq_seq_ = seq;
        }
    }
    cmd_cv_.notify_one();
}

void CoreController::post_select_eq_preset(phon::EqPreset preset) {
    if (preset == phon::EqPreset::Custom) {
        post_commit_staged_custom_eq();
        return;
    }
    mutate_snapshot([preset](UiSnapshot& s) {
        s.device_state.eq_preset = preset;
        s.device_state.sound_market_preset = phon::SoundMarketPreset::None;
    });
    enqueue_task([this, preset]() {
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            const auto gains = preset_display_curve(preset, phon::SoundMarketPreset::None);
            std::vector<phon::PhonPeqBand> bands;
            bands.reserve(10);
            const auto base = phon::CustomEqConfig::neutral_s40();
            for (size_t i = 0; i < 10; ++i) {
                bands.push_back(phon::PhonPeqBand{
                    static_cast<uint8_t>(i),
                    3,
                    true,
                    phon::PhonFilterType::Peaking,
                    static_cast<float>(base.bands[i].frequency_hz),
                    1.0f,
                    static_cast<float>(gains[i])
                });
            }
            const auto bres = phon_client_->set_peq_bands(bands);
            const bool ok = bres.ok() && phon_client_->commit_peq().ok();
            worker_sync_from_phon(
                ok ? "Sound preset applied" : "Could not change sound preset",
                !ok);
            return;
        }
        const auto res = client_.set_eq_preset(preset);
        worker_sync_from_client(
            res.ok() ? "Sound preset applied" : "Could not change sound preset",
            !res.ok());
    });
}

void CoreController::post_select_sound_market_preset(phon::SoundMarketPreset market) {
    mutate_snapshot([market](UiSnapshot& s) {
        s.device_state.sound_market_preset = market;
    });
    enqueue_task([this, market]() {
        const auto res = client_.set_sound_market_preset(market);
        if (res.ok()) {
            auto st = client_.state();
            st.sound_market_preset = market;
            ensure_default_gestures(st);
            mutate_snapshot([&](UiSnapshot& s) {
                s.device_state = std::move(st);
                s.status_message = "Sound profile applied";
                s.status_is_error = false;
            });
        } else {
            worker_sync_from_client("Could not apply sound profile", true);
        }
    });
}

void CoreController::post_reset_custom_eq_flat() {
    const auto flat = phon::CustomEqConfig::neutral_s40();
    uint64_t seq = 0;
    mutate_snapshot([this, &flat, &seq](UiSnapshot& s) {
        seq = eq_edit_seq_.fetch_add(1, std::memory_order_acq_rel) + 1;
        s.device_state.custom_eq = flat;
        s.device_state.eq_preset = phon::EqPreset::Custom;
        s.device_state.sound_market_preset = phon::SoundMarketPreset::None;
    });
    {
        std::lock_guard<std::mutex> lock(cmd_mutex_);
        if (!stop_worker_ && seq >= coalesced_eq_seq_) {
            coalesced_eq_ = flat;
            coalesced_eq_seq_ = seq;
        }
    }
    cmd_cv_.notify_one();
}

std::string CoreController::current_custom_eq_device_key() const {
    if (!worker_phon_cache_key_.empty()) {
        return worker_phon_cache_key_;
    }
    const auto active_model = static_cast<unsigned>(client_.profile().model_id);
    const auto snap = snapshot();
    const auto paired_idx = worker_paired_idx_.has_value() ? worker_paired_idx_ : snap->active_paired_index;
    if (paired_idx.has_value() && *paired_idx < snap->paired_devices.size()) {
        const auto& dev = snap->paired_devices[*paired_idx];
        const std::string stable_id = dev.display_name + "#" + std::to_string(active_model);
        return "paired_" + fnv1a_hex(stable_id);
    }
    return "model_" + std::to_string(active_model);
}

void CoreController::persist_custom_eq_presets_to_disk(const std::vector<SavedCustomEqPreset>& list) const {
    std::error_code ec;
    const auto dir = pro_eq_cache_dir().parent_path();
    std::filesystem::create_directories(dir, ec);
    const auto file = dir / "custom_eq_presets_v1.tsv";
    const auto tmp = dir / "custom_eq_presets_v1.tsv.tmp";
    std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        return;
    }
    for (const auto& p : list) {
        std::string safe_id = p.id;
        std::replace(safe_id.begin(), safe_id.end(), '\t', '_');
        std::replace(safe_id.begin(), safe_id.end(), '\n', '_');
        std::string safe_name = p.name;
        std::replace(safe_name.begin(), safe_name.end(), '\t', ' ');
        std::replace(safe_name.begin(), safe_name.end(), '\n', ' ');
        ofs << safe_id << '\t' << safe_name << '\t';
        for (size_t i = 0; i < 10; ++i) {
            if (i > 0) ofs << ',';
            ofs << static_cast<int>(p.gains_db[i]);
        }
        ofs << '\n';
    }
    ofs.close();
    std::filesystem::rename(tmp, file, ec);
}

std::vector<SavedCustomEqPreset> CoreController::load_custom_eq_presets_from_disk() {
    std::vector<SavedCustomEqPreset> out;
    const auto file = pro_eq_cache_dir().parent_path() / "custom_eq_presets_v1.tsv";
    std::ifstream ifs(file, std::ios::binary);
    if (!ifs) {
        return out;
    }
    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const size_t t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        const size_t t2 = line.find('\t', t1 + 1);
        if (t2 == std::string::npos) continue;
        SavedCustomEqPreset p{};
        p.id = line.substr(0, t1);
        p.name = line.substr(t1 + 1, t2 - (t1 + 1));
        if (p.id.empty() || p.name.empty()) continue;
        std::stringstream ss(line.substr(t2 + 1));
        std::string tok;
        size_t idx = 0;
        while (idx < 10 && std::getline(ss, tok, ',')) {
            const int v = std::clamp(std::atoi(tok.c_str()), -12, 12);
            p.gains_db[idx++] = static_cast<int8_t>(v);
        }
        if (idx == 10) {
            out.push_back(std::move(p));
        }
    }
    return out;
}

void CoreController::persist_device_custom_eq_curve(
    const std::string& dev_key,
    const phon::CustomEqConfig& cfg) const {
    if (dev_key.empty()) {
        return;
    }
    std::error_code ec;
    const auto dir = pro_eq_cache_dir().parent_path();
    std::filesystem::create_directories(dir, ec);
    std::ofstream ofs(dir / ("custom_curve_" + dev_key + ".txt"), std::ios::binary | std::ios::trunc);
    if (!ofs) {
        return;
    }
    for (size_t i = 0; i < 10; ++i) {
        if (i > 0) ofs << ',';
        const int g = std::clamp(static_cast<int>(std::lround(cfg.bands[i].gain_db)), -12, 12);
        ofs << g;
    }
    ofs << '\n';
}

bool CoreController::load_device_custom_eq_curve(
    const std::string& dev_key,
    phon::CustomEqConfig& io_cfg) const {
    if (dev_key.empty()) {
        return false;
    }
    const auto file = pro_eq_cache_dir().parent_path() / ("custom_curve_" + dev_key + ".txt");
    std::ifstream ifs(file, std::ios::binary);
    if (!ifs) {
        return false;
    }
    std::string line;
    if (!std::getline(ifs, line)) {
        return false;
    }
    std::stringstream ss(line);
    std::string tok;
    std::array<float, 10> vals{};
    size_t idx = 0;
    while (idx < 10 && std::getline(ss, tok, ',')) {
        const int v = std::clamp(std::atoi(tok.c_str()), -12, 12);
        vals[idx++] = static_cast<float>(v);
    }
    if (idx != 10) {
        return false;
    }
    for (size_t i = 0; i < 10; ++i) {
        io_cfg.bands[i].gain_db = vals[i];
    }
    return true;
}

void CoreController::post_save_custom_eq_preset(std::string name) {
    std::string clean = clamp_utf8_device_name(name, 32);
    for (char& ch : clean) {
        if (ch == '\t' || ch == '\n' || ch == '\r') {
            ch = ' ';
        }
    }
    const auto cur_snap = snapshot();
    if (clean.empty()) {
        clean = "Preset " + std::to_string(cur_snap->saved_custom_eq_presets.size() + 1u);
    }
    std::array<int8_t, 10> gains{};
    phon::CustomEqConfig cfg_to_commit;
    uint64_t seq = 0;
    std::vector<SavedCustomEqPreset> updated;
    mutate_snapshot([&](UiSnapshot& s) {
        seq = eq_edit_seq_.fetch_add(1, std::memory_order_acq_rel) + 1;
        for (size_t i = 0; i < 10; ++i) {
            gains[i] = static_cast<int8_t>(std::clamp(
                static_cast<int>(std::lround(s.device_state.custom_eq.bands[i].gain_db)),
                -12,
                12));
            s.device_state.custom_eq.bands[i].gain_db = static_cast<float>(gains[i]);
        }
        cfg_to_commit = s.device_state.custom_eq;
        bool replaced = false;
        for (auto& existing : s.saved_custom_eq_presets) {
            if (existing.name.size() == clean.size() &&
                std::equal(existing.name.begin(), existing.name.end(), clean.begin(), [](unsigned char a, unsigned char b) {
                    return std::tolower(a) == std::tolower(b);
                })) {
                existing.name = clean;
                existing.gains_db = gains;
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            SavedCustomEqPreset created{};
            created.id = "user_" + fnv1a_hex(clean + "_" + std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
            created.name = clean;
            created.gains_db = gains;
            s.saved_custom_eq_presets.push_back(std::move(created));
        }
        s.device_state.eq_preset = phon::EqPreset::Custom;
        s.device_state.sound_market_preset = phon::SoundMarketPreset::None;
        s.status_message = "Saved preset \"" + clean + "\"";
        s.status_is_error = false;
        updated = s.saved_custom_eq_presets;
    });
    enqueue_task([this, updated = std::move(updated), cfg_to_commit]() {
        persist_custom_eq_presets_to_disk(updated);
        persist_device_custom_eq_curve(current_custom_eq_device_key(), cfg_to_commit);
    });
    {
        std::lock_guard<std::mutex> lock(cmd_mutex_);
        if (!stop_worker_ && seq >= coalesced_eq_seq_) {
            coalesced_eq_ = std::move(cfg_to_commit);
            coalesced_eq_seq_ = seq;
        }
    }
    cmd_cv_.notify_one();
}

void CoreController::post_apply_saved_custom_eq_preset(std::string preset_id) {
    bool found = false;
    phon::CustomEqConfig cfg_to_commit;
    uint64_t seq = 0;
    mutate_snapshot([&](UiSnapshot& s) {
        for (const auto& p : s.saved_custom_eq_presets) {
            if (p.id == preset_id) {
                seq = eq_edit_seq_.fetch_add(1, std::memory_order_acq_rel) + 1;
                for (size_t i = 0; i < 10; ++i) {
                    s.device_state.custom_eq.bands[i].gain_db = static_cast<float>(p.gains_db[i]);
                }
                cfg_to_commit = s.device_state.custom_eq;
                s.device_state.eq_preset = phon::EqPreset::Custom;
                s.device_state.sound_market_preset = phon::SoundMarketPreset::None;
                s.status_message = "Applied preset \"" + p.name + "\"";
                s.status_is_error = false;
                found = true;
                break;
            }
        }
    });
    if (found) {
        {
            std::lock_guard<std::mutex> lock(cmd_mutex_);
            if (!stop_worker_ && seq >= coalesced_eq_seq_) {
                coalesced_eq_ = std::move(cfg_to_commit);
                coalesced_eq_seq_ = seq;
            }
        }
        cmd_cv_.notify_one();
    }
}

void CoreController::post_delete_saved_custom_eq_preset(std::string preset_id) {
    std::vector<SavedCustomEqPreset> updated;
    mutate_snapshot([&](UiSnapshot& s) {
        s.saved_custom_eq_presets.erase(
            std::remove_if(
                s.saved_custom_eq_presets.begin(),
                s.saved_custom_eq_presets.end(),
                [&](const SavedCustomEqPreset& p) { return p.id == preset_id; }),
            s.saved_custom_eq_presets.end());
        updated = s.saved_custom_eq_presets;
    });
    enqueue_task([this, updated = std::move(updated)]() {
        persist_custom_eq_presets_to_disk(updated);
    });
}

std::array<double, 10> CoreController::display_eq_gains_for(const UiSnapshot& snap) {
    const auto& st = snap.device_state;
    if (st.eq_preset == phon::EqPreset::Custom &&
        st.sound_market_preset == phon::SoundMarketPreset::None) {
        std::array<double, 10> out{};
        for (size_t i = 0; i < 10; ++i) {
            out[i] = static_cast<double>(st.custom_eq.bands[i].gain_db);
        }
        return out;
    }
    return preset_display_curve(st.eq_preset, st.sound_market_preset);
}

void CoreController::post_set_ldac_enabled(bool enabled) {
    mutate_snapshot([enabled](UiSnapshot& s) {
        s.device_state.ldac_enabled = enabled;
    });
    enqueue_task([this, enabled]() {
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            const auto mode = enabled
                ? phon::PhonAudioMode::ClassicLdac
                : phon::PhonAudioMode::ClassicAacSbc;
            const auto res = phon_client_->set_audio_mode(mode);
            if (res.ok()) {
                worker_phon_state_.audio_mode = mode;
            }
            worker_sync_from_phon(
                res.ok()
                    ? (enabled ? "High-resolution LDAC audio enabled" : "LDAC audio turned off")
                    : "Could not change LDAC setting",
                !res.ok());
            return;
        }
        const auto res = client_.set_ldac(enabled);
        worker_sync_from_client(
            res.ok()
                ? (enabled ? "High-resolution LDAC audio enabled" : "LDAC audio turned off")
                : "Could not change LDAC setting",
            !res.ok());
    });
}

void CoreController::post_set_game_mode(bool enabled) {
    mutate_snapshot([enabled](UiSnapshot& s) {
        s.device_state.game_mode_enabled = enabled;
    });
    enqueue_task([this, enabled]() {
        const auto res = client_.set_game_mode(enabled);
        worker_sync_from_client(
            res.ok()
                ? (enabled ? "Low-latency game mode on" : "Game mode off")
                : "Could not change game mode",
            !res.ok());
    });
}

void CoreController::post_set_spatial_audio(phon::SpatialAudioMode mode, phon::SpatialAudioScene scene) {
    mutate_snapshot([mode, scene](UiSnapshot& s) {
        s.device_state.spatial_mode = mode;
        s.device_state.spatial_scene = scene;
    });
    enqueue_task([this, mode, scene]() {
        const auto res = client_.set_spatial_audio(mode, scene);
        worker_sync_from_client(
            res.ok()
                ? (mode == phon::SpatialAudioMode::Off ? "Spatial audio off" : "Spatial audio updated")
                : "Could not change spatial audio",
            !res.ok());
    });
}

void CoreController::post_set_multipoint_enabled(bool enabled) {
    mutate_snapshot([enabled](UiSnapshot& s) {
        s.device_state.multipoint_enabled = enabled;
    });
    enqueue_task([this, enabled]() {
        const auto res = client_.set_multipoint(enabled);
        worker_sync_from_client(
            res.ok()
                ? (enabled ? "Dual-device connection on" : "Dual-device connection off")
                : "Could not change dual-device connection",
            !res.ok());
    });
}

void CoreController::post_select_host_codec(std::string codec_id) {
    enqueue_task([this, cid = std::move(codec_id)]() {
        if (!bridge_) {
            return;
        }
        std::string msg;
        const bool ok = bridge_->select_host_bluetooth_codec(cid, &msg);
        auto ha = bridge_->query_host_audio_telemetry();
        mutate_snapshot([&](UiSnapshot& s) {
            s.host_audio = std::move(ha);
            s.status_message = msg;
            s.status_is_error = !ok;
        });
    });
}

void CoreController::post_set_phon_audio_mode(uint8_t mode) {
    const uint64_t seq = audio_mode_edit_seq_.fetch_add(1, std::memory_order_acq_rel) + 1;
    mutate_snapshot([mode](UiSnapshot& s) {
        s.phon_audio_mode = mode;
        s.device_state.ldac_enabled = (mode == 0);
    });
    enqueue_task([this, mode, seq]() {
        if (audio_mode_edit_seq_.load(std::memory_order_acquire) != seq) {
            return; // Superseded by a newer rapid mode switch click
        }
        if (worker_firmware_flavor_ != phon::FirmwareFlavor::Phon || !phon_client_) {
            return;
        }
        const auto of_mode = static_cast<phon::PhonAudioMode>(std::min<uint8_t>(mode, 3));
        const auto res = phon_client_->set_audio_mode(of_mode);
        if (res.ok()) {
            worker_phon_state_.audio_mode = of_mode;
            if (auto st = phon_client_->get_device_state(); st.ok()) {
                worker_phon_state_ = *st.value;
            }
        }
        if (audio_mode_edit_seq_.load(std::memory_order_acquire) == seq) {
            worker_sync_from_phon(
                res.ok() ? "Audio transport mode updated" : "Could not change audio transport mode",
                !res.ok());
        }
    });
}

void CoreController::stage_phon_cue_config(phon::PhonCueConfig config) {
    mutate_snapshot([config](UiSnapshot& s) {
        s.phon_cue_config = config;
    });
}

void CoreController::post_set_phon_cue_config(phon::PhonCueConfig config) {
    mutate_snapshot([config](UiSnapshot& s) {
        s.phon_cue_config = config;
    });
    enqueue_task([this, config]() {
        if (worker_firmware_flavor_ != phon::FirmwareFlavor::Phon || !phon_client_) {
            return;
        }
        const auto res = phon_client_->set_cue_config(config);
        if (res.ok()) {
            worker_phon_cues_ = config;
        }
        worker_sync_from_phon(
            res.ok() ? "Audio cues updated" : "Could not update audio cues",
            !res.ok());
    });
}

void CoreController::post_set_phon_factory_comp(bool enabled) {
    mutate_snapshot([enabled](UiSnapshot& s) {
        s.phon_factory_comp_enabled = enabled;
        s.peq_studio.layers[static_cast<size_t>(dsp::PeqLayerKind::Base)].enabled = enabled;
        if (s.peq_studio.active_edit_layer == dsp::PeqLayerKind::Base) {
            s.peq_studio.active_edit_layer = dsp::PeqLayerKind::User;
        }
    });
    enqueue_task([this, enabled]() {
        if (worker_firmware_flavor_ != phon::FirmwareFlavor::Phon || !phon_client_) {
            return;
        }
        const auto res = phon_client_->set_factory_compensation(enabled);
        if (res.ok()) {
            worker_phon_factory_comp_ = enabled;
        }
        worker_sync_from_phon(
            res.ok() ? "Factory reference curve updated" : "Could not update factory curve",
            !res.ok());
    });
}

void CoreController::post_scan_auracast() {
    mutate_snapshot([](UiSnapshot& s) {
        s.auracast_scanning = true;
    });
    enqueue_task([this]() {
        if (worker_firmware_flavor_ != phon::FirmwareFlavor::Phon || !phon_client_) {
            mutate_snapshot([](UiSnapshot& s) { s.auracast_scanning = false; });
            return;
        }
        (void)phon_client_->auracast_scan_start();
        auto src_res = phon_client_->auracast_get_sources();
        if (src_res.ok()) {
            worker_auracast_sources_ = std::move(*src_res.value);
        }
        worker_sync_from_phon(
            src_res.ok() ? "Auracast broadcasts refreshed" : "Could not scan Auracast broadcasts",
            !src_res.ok());
    });
}

void CoreController::post_join_auracast(uint32_t broadcast_id, std::vector<uint8_t> code) {
    enqueue_task([this, broadcast_id, code = std::move(code)]() {
        if (worker_firmware_flavor_ != phon::FirmwareFlavor::Phon || !phon_client_) {
            return;
        }
        std::optional<std::array<uint8_t, 16>> opt_code;
        if (!code.empty()) {
            std::array<uint8_t, 16> arr{};
            const size_t n = std::min<size_t>(code.size(), 16u);
            std::copy_n(code.data(), n, arr.data());
            opt_code = arr;
        }
        const auto res = phon_client_->auracast_join(broadcast_id, opt_code);
        if (res.ok()) {
            if (auto st = phon_client_->get_device_state(); st.ok()) {
                worker_phon_state_ = *st.value;
            }
        }
        worker_sync_from_phon(
            res.ok() ? "Joined Auracast broadcast" : "Could not join Auracast broadcast",
            !res.ok());
    });
}

void CoreController::post_stop_auracast() {
    enqueue_task([this]() {
        if (worker_firmware_flavor_ != phon::FirmwareFlavor::Phon || !phon_client_) {
            return;
        }
        const auto res = phon_client_->auracast_stop();
        if (res.ok()) {
            if (auto st = phon_client_->get_device_state(); st.ok()) {
                worker_phon_state_ = *st.value;
            }
        }
        worker_sync_from_phon(
            res.ok() ? "Stopped Auracast playback" : "Could not stop Auracast",
            !res.ok());
    });
}

void CoreController::stage_smart_anc_config(const phon::PhonSmartAncConfig& config) {
    mutate_snapshot([config](UiSnapshot& s) {
        s.phon_smart_anc_config = config;
        s.device_state.wind_noise_reduction = (config.wind_mode != phon::PhonWindMode::Off);
    });
}

void CoreController::post_set_smart_anc_config(const phon::PhonSmartAncConfig& config) {
    stage_smart_anc_config(config);
    enqueue_task([this, config]() {
        if (worker_firmware_flavor_ != phon::FirmwareFlavor::Phon || !phon_client_ ||
            !has_smart_anc_v2_caps(worker_phon_caps_)) {
            return;
        }
        const auto res = phon_client_->set_smart_anc_config(config);
        if (res.ok()) {
            worker_phon_smart_anc_cfg_ = *res.value;
            worker_phon_state_.wind_noise_cancel =
                (res.value->wind_mode != phon::PhonWindMode::Off);
            if (auto telem = phon_client_->get_smart_anc_telemetry(); telem.ok()) {
                worker_phon_smart_anc_telem_ = *telem.value;
            }
        }
        worker_sync_from_phon(
            res.ok() ? "Smart ANC settings updated" : "Could not update Smart ANC settings",
            !res.ok());
    });
}

void CoreController::post_refresh_smart_anc_telemetry() {
    enqueue_task([this]() {
        if (worker_firmware_flavor_ != phon::FirmwareFlavor::Phon || !phon_client_ ||
            !has_smart_anc_v2_caps(worker_phon_caps_)) {
            return;
        }
        const auto telem = phon_client_->get_smart_anc_telemetry();
        if (telem.ok()) {
            worker_phon_smart_anc_telem_ = *telem.value;
        }
        worker_sync_from_phon(
            telem.ok() ? "Smart ANC telemetry refreshed" : "Could not read Smart ANC telemetry",
            !telem.ok());
    });
}

void CoreController::stage_fit_comp_settings(bool comp_enabled, uint8_t max_boost_db_x10) {
    const uint8_t clamped = std::clamp<uint8_t>(max_boost_db_x10, 10, 60);
    mutate_snapshot([comp_enabled, clamped](UiSnapshot& s) {
        s.phon_fit_comp_enabled = comp_enabled;
        s.phon_fit_max_boost_db_x10 = clamped;
    });
}

void CoreController::post_run_fit_calibration(
    phon::PhonFitCalibAction action,
    bool comp_enabled,
    uint8_t max_boost_db_x10) {
    const uint8_t clamped = std::clamp<uint8_t>(max_boost_db_x10, 10, 60);
    stage_fit_comp_settings(comp_enabled, clamped);
    enqueue_task([this, action, comp_enabled, clamped]() {
        if (worker_firmware_flavor_ != phon::FirmwareFlavor::Phon || !phon_client_ ||
            !worker_phon_caps_ ||
            !worker_phon_caps_->has_feature(phon::PhonFeatureFlags::FitSealCalib)) {
            return;
        }
        const phon::PhonFitCalibCommand cmd{action, comp_enabled, clamped, 0};
        const auto res = phon_client_->run_fit_calibration(cmd);
        if (res.ok()) {
            worker_phon_fit_calib_ = *res.value;
            worker_phon_fit_comp_enabled_ =
                (res.value->flags & phon::PhonFitResultFlags::CompEnabled) != 0;
            if (res.value->max_boost_db_x10 > 0) {
                worker_phon_fit_max_boost_db_x10_ = res.value->max_boost_db_x10;
            }
            if (auto telem = phon_client_->get_smart_anc_telemetry(); telem.ok()) {
                worker_phon_smart_anc_telem_ = *telem.value;
            }
        }
        std::string msg = "Fit calibration updated";
        bool err = !res.ok();
        if (res.ok()) {
            if (res.value->fit_state == phon::PhonFitState::AncRequired) {
                msg = "Enable Noise Cancellation before Fit calibration";
                err = true;
            } else if (res.value->fit_state == phon::PhonFitState::RefMissing) {
                msg = "Calibrate Reference seal before running seal check";
                err = true;
            } else if (res.value->fit_state == phon::PhonFitState::NoisyEnv) {
                msg = "Environment too noisy for reliable Fit calibration";
                err = true;
            }
        } else {
            msg = "Fit calibration command failed";
        }
        worker_sync_from_phon(msg, err);
    });
}

void CoreController::post_cycle_touch_gesture(bool right_side, phon::TouchGestureTrigger trigger) {
    enqueue_task([this, right_side, trigger]() {
        auto snap = snapshot();
        auto gestures = snap->device_state.gestures;
        phon::TouchGestureMapping updated{right_side, trigger, phon::TouchGestureAction::PlayPause};
        for (auto& g : gestures) {
            if (g.right_side == right_side && g.trigger == trigger) {
                g.action = next_gesture_action(g.action);
                updated = g;
                break;
            }
        }
        const auto res = client_.set_touch_gesture(updated);
        if (res.ok()) {
            worker_sync_from_client("Touch control updated");
            mutate_snapshot([&gestures](UiSnapshot& s) {
                if (s.device_profile.capabilities.supports_touch_gestures &&
                    s.device_state.gestures.empty()) {
                    s.device_state.gestures = gestures;
                }
            });
        } else {
            worker_sync_from_client("Could not update touch control", true);
        }
    });
}

void CoreController::post_set_touch_sleep_mode(bool enabled) {
    mutate_snapshot([enabled](UiSnapshot& s) {
        s.device_state.touch_sleep_mode_enabled = enabled;
    });
    enqueue_task([this, enabled]() {
        const auto res = client_.set_touch_sleep_mode(enabled);
        worker_sync_from_client(
            res.ok()
                ? (enabled ? "Touch panel disabled (Sleep mode)" : "Touch panel enabled")
                : "Could not update touch sleep mode",
            !res.ok());
    });
}

void CoreController::post_set_find_device_ring(bool ring) {
    enqueue_task([this, ring]() {
        const auto res = client_.find_device(ring);
        worker_sync_from_client(
            res.ok()
                ? (ring ? "Playing locator sound" : "Locator sound stopped")
                : "Could not trigger locator sound",
            !res.ok());
    });
}

void CoreController::post_set_wear_detection(bool enabled) {
    mutate_snapshot([enabled](UiSnapshot& s) {
        s.device_state.wear_detection_enabled = enabled;
        if (s.firmware_flavor == phon::FirmwareFlavor::Phon) {
            s.peripherals.imu_wear_enabled = enabled;
        }
    });
    enqueue_task([this, enabled]() {
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            phon::PhonPeripheralConfig pc{};
            const auto cur = phon_client_->snapshot();
            if (cur.has_peripheral_config) {
                pc = cur.peripheral_config;
            }
            if (enabled) {
                pc.imu_flags |= phon::PhonImuFlags::WearDetectEnabled;
            } else {
                pc.imu_flags = static_cast<uint8_t>(pc.imu_flags & ~phon::PhonImuFlags::WearDetectEnabled);
            }
            const auto res = phon_client_->set_peripheral_config(pc);
            worker_sync_from_phon(
                res.ok()
                    ? (enabled ? "Wearing detection on" : "Wearing detection off")
                    : "Could not change wearing detection",
                !res.ok());
            return;
        }
        const auto res = client_.set_wear_detection(enabled);
        worker_sync_from_client(
            res.ok()
                ? (enabled ? "Wearing detection on" : "Wearing detection off")
                : "Could not change wearing detection",
            !res.ok());
    });
}

void CoreController::post_set_auto_off_minutes(uint16_t minutes) {
    mutate_snapshot([minutes](UiSnapshot& s) {
        s.device_state.auto_off_minutes = minutes;
    });
    enqueue_task([this, minutes]() {
        const auto res = client_.set_auto_off_timer(minutes);
        worker_sync_from_client(
            res.ok()
                ? (minutes == 0 ? "Auto power-off turned off" : "Auto power-off timer updated")
                : "Could not update auto power-off",
            !res.ok());
    });
}

void CoreController::post_rename_device(std::string new_name) {
    const std::string trimmed = clamp_utf8_device_name(new_name, 31);
    if (trimmed.empty()) {
        return;
    }
    enqueue_task([this, trimmed]() {
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            const std::string phon_clean = clamp_utf8_device_name(trimmed, PHON_DEVICE_NAME_MAX_BYTES);
            if (phon_clean.empty()) {
                return;
            }
            const auto res = phon_client_->set_device_name(phon_clean);
            worker_sync_from_phon(
                res.ok() ? "Device name updated" : "Could not rename device",
                !res.ok());
            return;
        }
        const auto res = client_.set_bluetooth_name(trimmed);
        worker_sync_from_client(
            res.ok() ? "Device name updated" : "Could not rename device",
            !res.ok());
    });
}

void CoreController::post_factory_reset() {
    enqueue_task([this]() {
        const auto res = client_.factory_reset();
        worker_sync_from_client(
            res.ok() ? "Restored factory defaults" : "Factory reset failed",
            !res.ok());
    });
}

void CoreController::post_inspect_ufw_path(std::string file_path) {
    enqueue_task([this, path = std::move(file_path)]() {
        worker_inspect_ufw(path, false);
    });
}

void CoreController::post_execute_ota() {
    ota_cancel_requested_.store(false, std::memory_order_release);
    enqueue_task([this]() {
        if (ota_cancel_requested_.load(std::memory_order_acquire)) {
            mutate_snapshot([](UiSnapshot& s) {
                s.busy = false;
                s.ota_progress.phase = phon::OtaPhase::Cancelled;
                s.status_message = "Firmware update cancelled";
                s.status_is_error = false;
            });
            return;
        }
        const auto pre = snapshot();
        const bool container_matches_flavor =
            (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon)
                ? [&]() {
                      const auto sr = phon::verify_phonota_bytes(worker_ufw_bytes_);
                      return sr.ok() && sr.value->image_size > 0;
                  }()
                : [&]() {
                      const auto vr = phon::UfwVerifier::verify_bytes(worker_ufw_bytes_);
                      return vr.ok() && vr.value->valid;
                  }();
        if (worker_ufw_bytes_.empty() || !pre->ufw_valid || !container_matches_flavor) {
            mutate_snapshot([expect_phon = (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon)](UiSnapshot& s) {
                s.busy = false;
                s.ufw_valid = false;
                s.status_message = expect_phon
                    ? "Select a valid signed .phonota firmware package first"
                    : "Select a valid .ufw firmware file first";
                s.status_is_error = true;
            });
            return;
        }

        {
            std::lock_guard<std::mutex> cmd_lk(cmd_mutex_);
            coalesced_eq_.reset();
        }
        {
            std::lock_guard<std::mutex> lock(ota_cancel_mutex_);
            active_ota_bridge_ = rfcomm_bridge_;
        }
        struct ActiveOtaBridgeGuard {
            CoreController* self;
            ~ActiveOtaBridgeGuard() {
                std::shared_ptr<ActiveRfcommBridge> br;
                {
                    std::lock_guard<std::mutex> lk(self->ota_cancel_mutex_);
                    br = std::move(self->active_ota_bridge_);
                }
                if (br) {
                    std::lock_guard<std::mutex> io_lk(br->io_mutex);
                    if (br->ota_stream) {
                        br->ota_stream->close();
                        br->ota_stream.reset();
                    }
                }
            }
        } ota_bridge_guard{this};

        mutate_snapshot([](UiSnapshot& s) {
            s.busy = true;
            s.ota_progress = phon::OtaProgress{phon::OtaPhase::ValidatingUfw, 0, 0, 0.0f, 0, "Preparing update..."};
            s.status_message = "Installing firmware update...";
            s.status_is_error = false;
        });

        const bool log_hw_ota = !worker_using_sim_;
        auto phase_tag = [](phon::OtaPhase ph) -> const char* {
            switch (ph) {
                case phon::OtaPhase::Idle:               return "Idle";
                case phon::OtaPhase::ValidatingUfw:      return "ValidatingUfw";
                case phon::OtaPhase::PrimingSppSlot:     return "PrimingSppSlot";
                case phon::OtaPhase::Authenticating:     return "Authenticating";
                case phon::OtaPhase::QueryingTargetInfo: return "QueryingTargetInfo";
                case phon::OtaPhase::ReadingFileOffset:  return "ReadingFileOffset";
                case phon::OtaPhase::InquiringCanUpdate: return "InquiringCanUpdate";
                case phon::OtaPhase::EnteringUpdateMode: return "EnteringUpdateMode";
                case phon::OtaPhase::TransferringBlocks: return "TransferringBlocks";
                case phon::OtaPhase::VerifyingOnDevice:  return "VerifyingOnDevice";
                case phon::OtaPhase::Rebooting:          return "Rebooting";
                case phon::OtaPhase::Succeeded:          return "Succeeded";
                case phon::OtaPhase::Failed:             return "Failed";
                case phon::OtaPhase::Cancelled:          return "Cancelled";
            }
            return "Unknown";
        };

        phon::OtaPhase last_logged_phase = phon::OtaPhase::Idle;
        if (log_hw_ota) {
            std::cerr << "[OpenHaylouOta] start bytes=" << worker_ufw_bytes_.size() << "\n";
        }

        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            {
                std::lock_guard<std::mutex> lk(ota_cancel_mutex_);
                active_phon_ota_client_ = phon_client_;
            }
            struct PhonOtaCancelGuard {
                std::mutex& mu;
                std::shared_ptr<phon::PhonGattClient>& slot;
                ~PhonOtaCancelGuard() {
                    std::lock_guard<std::mutex> lk(mu);
                    slot.reset();
                }
            } phon_ota_guard{ota_cancel_mutex_, active_phon_ota_client_};

            phon::PhonOtaOptions opts{};
            opts.prefer_ota_stream_channel = !worker_using_sim_;
            if (gatt_bridge_) {
                std::lock_guard<std::mutex> lk(gatt_bridge_->io_mutex);
                if (gatt_bridge_->session) {
                    opts.max_att_write_limit = static_cast<uint16_t>(
                        std::min<size_t>(512, std::max<size_t>(20, gatt_bridge_->session->max_att_write_limit())));
                }
            }
            const auto ota_res = phon_client_->run_ota(
                worker_ufw_bytes_,
                [this](const phon::PhonOtaProgress& op) {
                    phon::OtaProgress p{};
                    switch (op.phase) {
                        case phon::PhonOtaPhase::Idle: p.phase = phon::OtaPhase::Idle; break;
                        case phon::PhonOtaPhase::VerifyingImage: p.phase = phon::OtaPhase::ValidatingUfw; break;
                        case phon::PhonOtaPhase::Beginning:
                        case phon::PhonOtaPhase::PreparingOnDevice: p.phase = phon::OtaPhase::EnteringUpdateMode; break;
                        case phon::PhonOtaPhase::Transferring: p.phase = phon::OtaPhase::TransferringBlocks; break;
                        case phon::PhonOtaPhase::Finalizing:
                        case phon::PhonOtaPhase::VerifyingOnDevice: p.phase = phon::OtaPhase::VerifyingOnDevice; break;
                        case phon::PhonOtaPhase::Succeeded: p.phase = phon::OtaPhase::Succeeded; break;
                        case phon::PhonOtaPhase::Failed: p.phase = phon::OtaPhase::Failed; break;
                    }
                    p.bytes_transferred = op.bytes_transferred;
                    p.total_bytes = op.total_bytes;
                    p.percent = op.percent;
                    p.message = op.message;
                    mutate_snapshot([&p](UiSnapshot& s) {
                        s.ota_progress = p;
                    });
                },
                opts);
            if (!ota_res.ok()) {
                mutate_snapshot([&ota_res](UiSnapshot& s) {
                    s.busy = false;
                    s.ota_progress.phase = phon::OtaPhase::Failed;
                    s.status_message = ota_res.error.message.empty()
                        ? "Firmware update could not complete"
                        : ota_res.error.message;
                    s.ota_progress.message = s.status_message;
                    s.status_is_error = true;
                });
                return;
            }
            if (auto st = phon_client_->get_device_state(); st.ok()) {
                worker_phon_state_ = *st.value;
            }
            worker_sync_from_phon("Firmware update complete");
            mutate_snapshot([](UiSnapshot& s) {
                s.ota_progress.phase = phon::OtaPhase::Succeeded;
                s.ota_progress.percent = 100.0f;
            });
            return;
        }

        const auto res = client_.run_rcsp_ota(
            worker_ufw_bytes_,
            [this, log_hw_ota, &last_logged_phase, &phase_tag](const phon::OtaProgress& prog) {
                if (log_hw_ota && prog.phase != last_logged_phase) {
                    last_logged_phase = prog.phase;
                    std::cerr << "[OpenHaylouOta] phase=" << phase_tag(prog.phase)
                              << " pct=" << static_cast<int>(prog.percent) << "\n";
                }
                mutate_snapshot([&prog](UiSnapshot& s) {
                    s.ota_progress = prog;
                });
            },
            600000);

        if (!res.ok()) {
            const bool user_cancelled = ota_cancel_requested_.load(std::memory_order_acquire);
            const bool any_cancelled = user_cancelled || (res.error.code == phon::ErrorCode::Cancelled);

            std::string lower_msg = res.error.message;
            std::transform(lower_msg.begin(), lower_msg.end(), lower_msg.begin(), [](unsigned char c) {
                return static_cast<char>(std::tolower(c));
            });

            if (log_hw_ota) {
                std::cerr << "[OpenHaylouOta] failed cancelled=" << (any_cancelled ? 1 : 0)
                          << " code=" << static_cast<int>(res.error.code)
                          << " status=" << static_cast<unsigned>(res.error.device_status)
                          << " phase=" << phase_tag(last_logged_phase)
                          << " detail=" << platform::sanitize_device_label(res.error.message, "none") << "\n";
            }

            std::string friendly_err = "Firmware update could not complete";
            if (user_cancelled) {
                friendly_err = "Firmware update cancelled";
            } else if (any_cancelled) {
                friendly_err = "Headphones exited update mode";
            } else {
                switch (res.error.code) {
                    case phon::ErrorCode::Timeout:
                        friendly_err = "Update connection timed out. Keep headphones nearby and try again";
                        break;
                    case phon::ErrorCode::OtaAuthFailed:
                        friendly_err = (lower_msg.find("timed out") != std::string::npos)
                            ? "Update handshake timed out. Close other headphone apps and try again"
                            : "Headphones declined update verification. Reconnect and try again";
                        break;
                    case phon::ErrorCode::OtaPreconditionFailed:
                        if (lower_msg.find("battery") != std::string::npos) {
                            friendly_err = "Charge headphones above 50% before installing";
                        } else if (lower_msg.find("version") != std::string::npos ||
                                   lower_msg.find("already") != std::string::npos) {
                            friendly_err = "This firmware version is already installed on your headphones";
                        } else if (lower_msg.find("host") != std::string::npos ||
                                   lower_msg.find("multipoint") != std::string::npos ||
                                   lower_msg.find("second") != std::string::npos) {
                            friendly_err = "Disconnect the second Bluetooth device before updating";
                        } else {
                            friendly_err = "Charge headphones above 50% and disconnect any second device first";
                        }
                        break;
                    case phon::ErrorCode::DeviceRejected:
                        friendly_err = "Headphones declined the update request. Restart headphones and try again";
                        break;
                    case phon::ErrorCode::ProtocolError:
                        friendly_err = "Unexpected response from headphones during update setup";
                        break;
                    case phon::ErrorCode::OtaTransferFailed:
                        friendly_err = "Update transfer interrupted. Keep headphones nearby and try again";
                        break;
                    case phon::ErrorCode::OtaVerificationFailed:
                        if ((res.error.device_status == 0x8Eu || lower_msg.find("0x8e") != std::string::npos) &&
                            !res.error.message.empty()) {
                            friendly_err = res.error.message;
                        } else {
                            friendly_err = "Headphones rejected the transferred package. Re-select the firmware file";
                        }
                        break;
                    case phon::ErrorCode::UfwInvalid:
                        friendly_err = "Selected firmware package is not valid for this model";
                        break;
                    case phon::ErrorCode::NotConnected:
                    case phon::ErrorCode::TransportError:
                        friendly_err = "Bluetooth update link closed. Close other headphone apps and try again";
                        break;
                    default:
                        break;
                }
            }

            mutate_snapshot([user_cancelled, any_cancelled, &friendly_err, &res](UiSnapshot& s) {
                s.busy = false;
                s.ota_progress.phase = any_cancelled ? phon::OtaPhase::Cancelled : phon::OtaPhase::Failed;
                s.ota_progress.last_e6_result = res.error.device_status;
                s.ota_progress.message = friendly_err;
                s.status_message = friendly_err;
                s.status_is_error = !user_cancelled;
            });
            return;
        }

        if (log_hw_ota) {
            std::cerr << "[OpenHaylouOta] succeeded\n";
        }

        const auto final_prog = *res.value;
        worker_sync_from_client("Firmware update complete");
        mutate_snapshot([&final_prog](UiSnapshot& s) {
            s.ota_progress = final_prog;
        });
    });
}

void CoreController::post_cancel_ota() {
    ota_cancel_requested_.store(true, std::memory_order_release);
    std::shared_ptr<ActiveRfcommBridge> br;
    std::shared_ptr<phon::PhonGattClient> of;
    {
        std::lock_guard<std::mutex> lock(ota_cancel_mutex_);
        br = active_ota_bridge_;
        of = active_phon_ota_client_;
    }
    if (of) {
        of->cancel_ota();
    }
    if (br) {
        {
            std::lock_guard<std::mutex> io_lk(br->io_mutex);
            if (br->ota_stream) {
                br->ota_stream->close();
                br->ota_stream.reset();
            }
        }
        if (auto tp = br->callback_transport.lock()) {
            tp->deliver_state(phon::TransportChannel::JieliRcspSpp, false, "Cancelled");
        }
    }
}

void CoreController::simulate_adapter_state_for_test(bool available) {
    on_platform_adapter_state_changed(available);
}

void CoreController::post_simulate_earcup_event_for_test() {
    enqueue_task([this]() {
        if (sim_transport_) {
            sim_transport_->simulate_hardware_anc_button_cycle();
        }
    });
}

void CoreController::post_set_simulated_crash_dump_for_test(std::vector<uint8_t> raw_dump) {
    enqueue_task([this, raw_dump = std::move(raw_dump)]() {
        if (sim_transport_) {
            sim_transport_->set_simulated_crash_dump(raw_dump);
        }
    });
}

void CoreController::worker_fetch_wave2_phon_state() {
    if (!phon_client_) {
        return;
    }
    if (!worker_phon_caps_ || worker_phon_caps_->has_feature(phon::PhonFeatureFlags::PeqStudioFastDelta)) {
        if (auto ps = phon_client_->get_peq_studio_state(2000); ps.ok()) {
            const auto& st = *ps.value;
            dsp::PeqStudioState hydrated_copy;
            bool should_cache = false;
            mutate_snapshot([&](UiSnapshot& s) {
                const bool factory_comp = (st.flags & phon::PhonPeqStudioFlags::FactoryCompEnabled) != 0u;
                s.phon_factory_comp_enabled = factory_comp;
                s.peq_studio.layers[static_cast<size_t>(dsp::PeqLayerKind::Base)].enabled = factory_comp;

                if (st.active_band_count == 0u || !st.bands.empty()) {
                    std::vector<dsp::ProPeqBand> hydrated;
                    hydrated.reserve(st.bands.size());
                    uint32_t next_id = 1;
                    for (const auto& hw : st.bands) {
                        dsp::ProPeqBand b{};
                        b.id = next_id++;
                        switch (hw.layer) {
                            case 2u: b.layer = dsp::PeqLayerKind::AutoEq; break;
                            case 3u: b.layer = dsp::PeqLayerKind::Emulation; break;
                            default: b.layer = dsp::PeqLayerKind::User; break;
                        }
                        b.enabled = hw.enabled;
                        b.type = hw.type;
                        b.frequency_hz = std::clamp(hw.frequency_hz, 20.0f, 20000.0f);
                        b.q = std::clamp(hw.q, 0.1f, 24.0f);
                        b.gain_db = std::clamp(hw.gain_db, -15.0f, 15.0f);
                        hydrated.push_back(b);
                    }
                    s.peq_studio.bands = hydrated;
                    s.peq_studio.saved_flash_bands = std::move(hydrated);
                    s.peq_studio.next_band_id = next_id;
                    s.peq_studio.selected_band_id = s.peq_studio.bands.empty()
                        ? std::nullopt
                        : std::optional<uint32_t>(s.peq_studio.bands.front().id);
                    if (st.solo_mode != phon::PhonPeqSoloMode::Off &&
                        st.solo_slot < s.peq_studio.bands.size()) {
                        s.peq_studio.solo_band_id = s.peq_studio.bands[st.solo_slot].id;
                    } else {
                        s.peq_studio.solo_band_id.reset();
                    }
                    s.peq_studio.layers[static_cast<size_t>(dsp::PeqLayerKind::User)].enabled = true;
                    s.peq_studio.layers[static_cast<size_t>(dsp::PeqLayerKind::AutoEq)].enabled = true;
                    s.peq_studio.layers[static_cast<size_t>(dsp::PeqLayerKind::Emulation)].enabled = true;
                }

                if (st.active_band_count > 0u || (st.flags & 0x07u) != 0u || st.preamp_left_db != 0.0f) {
                    const bool bypass = (st.flags & phon::PhonPeqStudioFlags::GlobalBypass) != 0u;
                    const bool auto_pre = (st.flags & phon::PhonPeqStudioFlags::AutoPreamp) != 0u;
                    const bool dirty = (st.flags & phon::PhonPeqStudioFlags::Dirty) != 0u;
                    s.peq_studio.global_bypass = bypass;
                    s.peq_studio.auto_preamp_enabled = auto_pre;
                    s.peq_studio.ram_dirty = dirty;
                    if (!auto_pre) {
                        s.peq_studio.manual_preamp_db = std::clamp(st.preamp_left_db, -18.0f, 0.0f);
                    }
                    s.peq_studio.effective_preamp_db = bypass ? 0.0f : std::clamp(st.preamp_left_db, -24.0f, 6.0f);
                } else {
                    s.peq_studio.global_bypass = false;
                    s.peq_studio.ram_dirty = false;
                    s.peq_studio.recompute_preamp();
                }
                hydrated_copy = s.peq_studio;
                should_cache = true;
            });
            cancel_pro_peq_autosave();
            if (should_cache && !worker_phon_cache_key_.empty()) {
                worker_save_pro_peq_cache(worker_phon_cache_key_, hydrated_copy, !worker_using_sim_);
            }
        }
    }
    if (auto psy = phon_client_->get_psychoacoustics_config(2000); psy.ok()) {
        const dsp::PsychoacousticsState ui_psy = map_psycho_to_ui(*psy.value);
        mutate_snapshot([&ui_psy](UiSnapshot& s) { s.psychoacoustics = ui_psy; });
    }
    if (auto conv = phon_client_->get_convolver_status(2000); conv.ok()) {
        const auto& st = *conv.value;
        mutate_snapshot([&st](UiSnapshot& s) {
            s.convolver.enabled = st.enabled;
            s.convolver.channels = st.channels;
            s.convolver.wet_pct = st.wet_pct;
            s.convolver.gain_db_x10 = st.gain_db_x10;
            s.convolver.loaded_taps = st.loaded_taps;
            s.convolver.max_taps = st.max_taps;
            s.convolver.sample_rate_hz = st.sample_rate_hz;
        });
    }
    if (auto per = phon_client_->get_peripheral_config(2000); per.ok()) {
        const dsp::PeripheralsConfigState ui_p = map_peripheral_to_ui(*per.value);
        mutate_snapshot([&ui_p](UiSnapshot& s) {
            s.peripherals = ui_p;
            if (s.firmware_flavor == phon::FirmwareFlavor::Phon) {
                s.device_state.wear_detection_enabled = ui_p.imu_wear_enabled;
            }
        });
    }
}

void CoreController::worker_fetch_wave3_phon_state() {
    if (!phon_client_) {
        return;
    }
    phon_client_->set_snapshot_callback([this](const phon::PhonSessionSnapshot& snap) {
        mutate_snapshot([&snap](UiSnapshot& s) {
            if (!s.using_simulator && s.firmware_flavor == phon::FirmwareFlavor::Phon) {
                switch (snap.connection) {
                    case phon::PhonConnectionPhase::Connected:
                        s.sync_status = dsp::ConnectionSyncStatus::Connected;
                        s.device_state.connection = phon::ConnectionState::Connected;
                        break;
                    case phon::PhonConnectionPhase::Connecting:
                        s.sync_status = dsp::ConnectionSyncStatus::Connecting;
                        s.device_state.connection = phon::ConnectionState::Connecting;
                        break;
                    case phon::PhonConnectionPhase::Reconnecting:
                        s.sync_status = dsp::ConnectionSyncStatus::Reconnecting;
                        s.device_state.connection = phon::ConnectionState::Reconnecting;
                        break;
                    case phon::PhonConnectionPhase::Disconnected:
                        s.sync_status = dsp::ConnectionSyncStatus::Disconnected;
                        s.device_state.connection = phon::ConnectionState::Disconnected;
                        if (!snap.has_device_state) {
                            s.device_state.battery = phon::BatteryTelemetry{};
                            s.device_state.firmware_version.clear();
                            s.phon_has_build_info = false;
                            s.phon_build_info = phon::PhonBuildInfo{};
                            s.phon_battery_mv = 0;
                            s.phon_codec = 0;
                            s.phon_sample_rate_hz = 0;
                            s.phon_vbus_present = false;
                            s.phon_full_latched = false;
                            s.phon_auracast_state = 0;
                            s.phon_broadcast_id = 0;
                        }
                        break;
                }
            }
            if (snap.has_device_state) {
                const auto& ds = snap.device_state;
                s.device_state.anc_mode = phon_anc_to_openhaylou(ds.anc_mode);
                s.device_state.anc_depth = phon::visible_level_to_anc_depth(
                    std::clamp<uint8_t>(static_cast<uint8_t>(ds.anc_depth), 1u, 3u));
                s.device_state.wind_noise_reduction = ds.wind_noise_cancel;
                s.phon_audio_mode = static_cast<uint8_t>(ds.audio_mode);
                s.phon_codec = ds.codec;
                s.phon_sample_rate_hz = ds.sample_rate_hz;
                s.phon_vbus_present = (ds.charging_flags & 0x02u) != 0u;
                s.phon_full_latched = (ds.charging_flags & 0x04u) != 0u;
                s.phon_auracast_state = ds.auracast_state;
                s.phon_broadcast_id = ds.broadcast_id;
                s.phon_active_bank = ds.active_bank;
                s.phon_battery_mv = ds.battery_mv;
                s.device_state.battery.single_percent = ds.battery_percent;
                s.device_state.battery.left_charging = (ds.charging_flags & 0x01u) != 0u;
                s.device_state.ldac_enabled = (ds.audio_mode == phon::PhonAudioMode::ClassicLdac);
            }
            if (snap.has_smart_anc_config) {
                s.phon_smart_anc_config = snap.smart_anc_config;
            }
            if (snap.has_smart_anc_telemetry) {
                s.phon_smart_anc_telemetry = snap.smart_anc_telemetry;
            }
            if (snap.has_cue_config) {
                s.phon_cue_config = snap.cue_config;
            }
            if (snap.has_peq_studio_state) {
                const auto& st = snap.peq_studio_state;
                const bool factory_comp = (st.flags & phon::PhonPeqStudioFlags::FactoryCompEnabled) != 0u;
                s.phon_factory_comp_enabled = factory_comp;
                s.peq_studio.layers[static_cast<size_t>(dsp::PeqLayerKind::Base)].enabled = factory_comp;
                if (st.active_band_count > 0u || (st.flags & 0x07u) != 0u || st.preamp_left_db != 0.0f) {
                    const bool prev_auto = s.peq_studio.auto_preamp_enabled;
                    const bool prev_bypass = s.peq_studio.global_bypass;
                    s.peq_studio.global_bypass = (st.flags & phon::PhonPeqStudioFlags::GlobalBypass) != 0u;
                    s.peq_studio.auto_preamp_enabled = (st.flags & phon::PhonPeqStudioFlags::AutoPreamp) != 0u;
                    s.peq_studio.ram_dirty = (st.flags & phon::PhonPeqStudioFlags::Dirty) != 0u;
                    if (prev_auto != s.peq_studio.auto_preamp_enabled || prev_bypass != s.peq_studio.global_bypass) {
                        s.peq_studio.recompute_preamp();
                    }
                }
            }
            if (snap.has_psychoacoustics) {
                s.psychoacoustics = map_psycho_to_ui(snap.psychoacoustics);
            }
            if (snap.has_convolver_status) {
                const auto& cv = snap.convolver_status;
                s.convolver.enabled = cv.enabled;
                s.convolver.channels = cv.channels;
                s.convolver.wet_pct = cv.wet_pct;
                s.convolver.gain_db_x10 = cv.gain_db_x10;
                s.convolver.loaded_taps = cv.loaded_taps;
                s.convolver.max_taps = cv.max_taps;
                s.convolver.sample_rate_hz = cv.sample_rate_hz;
            }
            if (snap.has_peripheral_config) {
                s.peripherals = map_peripheral_to_ui(snap.peripheral_config);
                if (s.firmware_flavor == phon::FirmwareFlavor::Phon) {
                    s.device_state.wear_detection_enabled = s.peripherals.imu_wear_enabled;
                }
            }
            if (snap.has_multipoint_state) {
                s.multipoint_state = snap.multipoint_state;
                s.device_state.multipoint_enabled = snap.multipoint_state.enabled;
            }
            if (snap.has_pairing_proto_config) {
                s.pairing_proto = snap.pairing_proto_config;
            }
            if (snap.has_find_my_state) {
                s.find_my_state = snap.find_my_state;
                s.device_state.find_my_ringing_left = snap.find_my_state.siren_active;
                s.device_state.find_my_ringing_right = snap.find_my_state.siren_active;
            }
            if (snap.has_build_info) {
                s.phon_has_build_info = true;
                s.phon_build_info = snap.build_info;
                if (snap.build_info.active_bank == 1u || snap.build_info.active_bank == 2u) {
                    s.phon_active_bank = snap.build_info.active_bank;
                }
                const phon::PhonDeviceState ds = snap.has_device_state ? snap.device_state : phon::PhonDeviceState{};
                s.device_state.firmware_version = format_phon_firmware_version(&snap, ds);
            }
            if (snap.last_mutation_rolled_back) {
                s.status_message = snap.last_error_message.empty()
                    ? "Change was not confirmed by headphones"
                    : snap.last_error_message;
                s.status_is_error = true;
            }
        });
        {
            std::lock_guard<std::mutex> lock(cmd_mutex_);
            phon_pending_mutations_ = snap.pending_mutations;
        }
        if (snap.pending_mutations == 0u) {
            idle_cv_.notify_all();
        }
    });

    if (worker_phon_caps_ && worker_phon_caps_->has_feature(phon::PhonFeatureFlags::Multipoint)) {
        if (auto mp = phon_client_->get_multipoint_state(2000); mp.ok()) {
            const auto st = *mp.value;
            mutate_snapshot([&st](UiSnapshot& s) {
                s.multipoint_state = st;
                s.device_state.multipoint_enabled = st.enabled;
            });
        }
    }
    if (worker_phon_caps_ && worker_phon_caps_->has_feature(phon::PhonFeatureFlags::FastSwiftPair)) {
        if (auto pp = phon_client_->get_pairing_proto_config(2000); pp.ok()) {
            const auto cfg = *pp.value;
            mutate_snapshot([&cfg](UiSnapshot& s) { s.pairing_proto = cfg; });
        }
    }
    if (worker_phon_caps_ && worker_phon_caps_->has_feature(phon::PhonFeatureFlags::FindMyBeacons)) {
        if (auto fm = phon_client_->get_find_my_state(2000); fm.ok()) {
            const auto st = *fm.value;
            mutate_snapshot([&st](UiSnapshot& s) {
                s.find_my_state = st;
                s.device_state.find_my_ringing_left = st.siren_active;
                s.device_state.find_my_ringing_right = st.siren_active;
            });
        }
    }
}

void CoreController::worker_fetch_crash_dump_silently() {
    if (!phon_client_ || !worker_phon_caps_ ||
        !worker_phon_caps_->has_feature(phon::PhonFeatureFlags::CrashDumpRead)) {
        return;
    }
    if (auto dump = phon_client_->read_crash_dump(2000); dump.ok() && dump.value->present) {
        auto notice = dsp::format_crash_dump_notice(*dump.value);
        {
            std::lock_guard<std::mutex> lk(settings_mutex_);
            if (!settings_.dismissed_crash_fingerprint.empty() &&
                notice.fingerprint == settings_.dismissed_crash_fingerprint) {
                notice.dismissed = true;
            }
        }
        mutate_snapshot([&notice](UiSnapshot& s) {
            s.crash_dump = std::move(notice);
        });
    }
}

void CoreController::worker_push_pro_peq_ram(const dsp::PeqStudioState& studio, bool persist_flash,
                                             uint64_t expected_edit_epoch) {
    if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
        const bool base_enabled = studio.is_layer_enabled(dsp::PeqLayerKind::Base);
        const uint8_t hw_limit = base_enabled ? 54u : 64u;
        const float pre = std::clamp(studio.effective_preamp_db, phon::kPeqMinPreampDb, phon::kPeqMaxPreampDb);
        const bool fast_delta = worker_phon_caps_.has_value() &&
            worker_phon_caps_->has_feature(phon::PhonFeatureFlags::PeqStudioFastDelta);

        bool ok = true;
        if (fast_delta) {
            std::optional<uint8_t> solo_slot_opt;
            const auto raw_hw = studio.flatten_hw_bands(&solo_slot_opt);
            auto hw_bands = phon::fit_peq_bands_to_limit(raw_hw, hw_limit);
            for (size_t i = 0; i < hw_bands.size(); ++i) {
                hw_bands[i].index = static_cast<uint8_t>(i);
            }
            if (solo_slot_opt.has_value() && *solo_slot_opt >= hw_bands.size()) {
                solo_slot_opt.reset();
            }

            // Fast 0x14 delta path: single-packet Latest-Wins conflation for <=30 bands,
            // or chunked <=30-band 0x14 writes (chunk 0 ReplaceAll, subsequent incremental) for 31..64 bands.
            uint8_t base_flags = 0u;
            if (studio.global_bypass) base_flags |= phon::PhonPeqStudioFlags::GlobalBypass;
            if (studio.auto_preamp_enabled) base_flags |= phon::PhonPeqStudioFlags::AutoPreamp;
            const auto solo_mode = solo_slot_opt.has_value()
                ? phon::PhonPeqSoloMode::Isolate
                : phon::PhonPeqSoloMode::Off;
            const uint8_t solo_slot = solo_slot_opt.value_or(0u);

            if (!persist_flash && hw_bands.size() <= 30u) {
                phon::PhonPeqDeltaRequest req{};
                req.flags = base_flags | phon::PhonPeqStudioFlags::ApplyPreamp | phon::PhonPeqStudioFlags::ReplaceAll;
                req.solo_mode = solo_mode;
                req.solo_slot = solo_slot;
                req.preamp_left_db = pre;
                req.preamp_right_db = pre;
                req.bands = std::move(hw_bands);
                phon_client_->submit_peq_delta_conflated(std::move(req));
                ok = true;
            } else {
                constexpr size_t kFastChunk = 30u;
                size_t offset = 0u;
                bool first = true;
                do {
                    const size_t len = std::min(kFastChunk, hw_bands.size() - offset);
                    phon::PhonPeqDeltaRequest req{};
                    req.flags = base_flags;
                    if (first) {
                        req.flags |= phon::PhonPeqStudioFlags::ApplyPreamp | phon::PhonPeqStudioFlags::ReplaceAll;
                    }
                    req.solo_mode = solo_mode;
                    req.solo_slot = solo_slot;
                    req.preamp_left_db = pre;
                    req.preamp_right_db = pre;
                    if (len > 0u) {
                        req.bands.assign(hw_bands.begin() + static_cast<std::ptrdiff_t>(offset),
                                         hw_bands.begin() + static_cast<std::ptrdiff_t>(offset + len));
                    }
                    ok = phon_client_->apply_peq_studio_delta(req).ok();
                    first = false;
                    offset += len;
                } while (ok && offset < hw_bands.size());

                if (ok && persist_flash) {
                    ok = phon_client_->save_peq_studio_to_flash().ok();
                }
            }
        } else {
            // Legacy multi-batch path (>30 bands or older Phon firmware without bit 27)
            const auto raw_active = studio.flatten_active_bands();
            auto hw_bands = phon::fit_peq_bands_to_limit(raw_active, hw_limit);
            for (size_t i = 0; i < hw_bands.size(); ++i) {
                hw_bands[i].index = static_cast<uint8_t>(i);
            }
            std::vector<phon::PhonPeqBand> clear_bands;
            const size_t clear_up_to = std::min<size_t>(hw_limit, 64u);
            if (hw_bands.size() < clear_up_to) {
                clear_bands.reserve(clear_up_to - hw_bands.size());
                for (size_t idx = hw_bands.size(); idx < clear_up_to; ++idx) {
                    phon::PhonPeqBand off{};
                    off.index = static_cast<uint8_t>(idx);
                    off.channel_mask = 3;
                    off.enabled = false;
                    off.type = phon::PhonFilterType::Peaking;
                    off.frequency_hz = 1000.0f;
                    off.q = 1.0f;
                    off.gain_db = 0.0f;
                    clear_bands.push_back(off);
                }
            }
            ok = phon_client_->set_peq_preamp(pre, pre).ok();
            auto send_batches = [&](const std::vector<phon::PhonPeqBand>& list) {
                constexpr size_t kChunk = 8;
                for (size_t offset = 0; offset < list.size() && ok; offset += kChunk) {
                    const size_t len = std::min(kChunk, list.size() - offset);
                    ok = phon_client_->set_peq_bands(
                        std::span<const phon::PhonPeqBand>(list.data() + offset, len)).ok();
                }
            };
            if (ok) send_batches(hw_bands);
            if (ok && !clear_bands.empty()) send_batches(clear_bands);
            if (ok) ok = phon_client_->commit_peq().ok();
            if (ok && persist_flash && fast_delta) {
                ok = phon_client_->save_peq_studio_to_flash().ok();
            }
        }

        dsp::PeqStudioState cached_studio;
        mutate_snapshot([this, ok, persist_flash, expected_edit_epoch, using_sim = worker_using_sim_, &cached_studio](UiSnapshot& s) {
            s.sync_status = using_sim ? dsp::ConnectionSyncStatus::Demo : dsp::ConnectionSyncStatus::Connected;
            if (ok) {
                if (persist_flash) {
                    s.peq_studio.saved_flash_bands = s.peq_studio.bands;
                    if (expected_edit_epoch == 0u ||
                        peq_edit_epoch_.load(std::memory_order_acquire) == expected_edit_epoch) {
                        s.peq_studio.ram_dirty = false;
                    }
                    s.status_message = "PEQ profile saved to flash";
                } else {
                    s.status_message = "PEQ live RAM updated";
                }
                s.status_is_error = false;
                cached_studio = s.peq_studio;
            } else {
                s.status_message = "Could not sync PEQ to device";
                s.status_is_error = true;
            }
        });
        if (ok && !worker_phon_cache_key_.empty()) {
            worker_save_pro_peq_cache(worker_phon_cache_key_, cached_studio, !worker_using_sim_);
        }
        return;
    }

    // Preview / Stock mode: keep instant optimistic studio model responsive
    dsp::PeqStudioState preview_studio;
    mutate_snapshot([persist_flash, using_sim = worker_using_sim_, &preview_studio](UiSnapshot& s) {
        s.sync_status = using_sim ? dsp::ConnectionSyncStatus::Demo : dsp::ConnectionSyncStatus::Connected;
        if (persist_flash) {
            s.peq_studio.saved_flash_bands = s.peq_studio.bands;
            s.peq_studio.ram_dirty = false;
            s.status_message = "PEQ profile saved";
        } else {
            s.status_message = "PEQ updated";
        }
        s.status_is_error = false;
        preview_studio = s.peq_studio;
    });
    if (!worker_phon_cache_key_.empty()) {
        worker_save_pro_peq_cache(worker_phon_cache_key_, preview_studio, !worker_using_sim_);
    }
}

void CoreController::schedule_pro_peq_autosave() {
    {
        std::lock_guard<std::mutex> lock(cmd_mutex_);
        if (stop_worker_) {
            return;
        }
        pro_peq_autosave_pending_ = true;
        pro_peq_autosave_deadline_ = std::chrono::steady_clock::now() + std::chrono::milliseconds(1800);
    }
    cmd_cv_.notify_one();
}

void CoreController::cancel_pro_peq_autosave() {
    std::lock_guard<std::mutex> lock(cmd_mutex_);
    pro_peq_autosave_pending_ = false;
}

void CoreController::worker_save_pro_peq_cache(
    const std::string& cache_key,
    const dsp::PeqStudioState& studio,
    bool update_last_device) {
    if (cache_key.empty()) {
        return;
    }
    std::error_code ec;
    const auto dir = pro_eq_cache_dir();
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        return;
    }
    const auto file_path = dir / (cache_key + ".json");
    {
        std::ofstream ofs(file_path, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            return;
        }
        ofs << serialize_pro_eq_cache_json(studio);
    }
    if (update_last_device) {
        std::ofstream last_ofs(dir / "last_device.txt", std::ios::binary | std::ios::trunc);
        if (last_ofs) {
            last_ofs << cache_key << "\n";
        }
    }
}

bool CoreController::worker_load_pro_peq_cache(
    const std::string& cache_key,
    dsp::PeqStudioState& out_studio) {
    if (cache_key.empty()) {
        return false;
    }
    const auto dir = pro_eq_cache_dir();
    std::string resolved_key = cache_key;
    if (cache_key == "last_device") {
        std::ifstream last_ifs(dir / "last_device.txt", std::ios::binary);
        if (!last_ifs || !std::getline(last_ifs, resolved_key)) {
            return false;
        }
        while (!resolved_key.empty() && (resolved_key.back() == '\r' || resolved_key.back() == '\n' || resolved_key.back() == ' ')) {
            resolved_key.pop_back();
        }
        if (resolved_key.empty() || resolved_key.find("..") != std::string::npos ||
            resolved_key.find('/') != std::string::npos || resolved_key.find('\\') != std::string::npos) {
            return false;
        }
    }
    const auto file_path = dir / (resolved_key + ".json");
    std::ifstream ifs(file_path, std::ios::binary);
    if (!ifs) {
        return false;
    }
    std::string raw((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
    return deserialize_pro_eq_cache_json(raw, out_studio);
}

void CoreController::stage_pro_peq_band_drag(
    uint32_t band_id,
    float freq_hz,
    float gain_db,
    std::optional<float> q) {
    peq_edit_epoch_.fetch_add(1, std::memory_order_acq_rel);
    dsp::PeqStudioState next_studio;
    {
        std::lock_guard<std::mutex> lock(snapshot_mutex_);
        auto next = std::make_shared<UiSnapshot>(*current_snapshot_);
        for (auto& b : next->peq_studio.bands) {
            if (b.id == band_id) {
                b.frequency_hz = std::clamp(freq_hz, 20.0f, 20000.0f);
                b.gain_db = std::clamp(std::round(gain_db * 10.0f) / 10.0f, -15.0f, 15.0f);
                if (q.has_value()) {
                    b.q = std::clamp(std::round(*q * 100.0f) / 100.0f, 0.1f, 24.0f);
                }
                break;
            }
        }
        next->peq_studio.selected_band_id = band_id;
        next->peq_studio.ram_dirty = true;
        next->peq_studio.recompute_preamp();
        next->sync_status = next->using_simulator
            ? dsp::ConnectionSyncStatus::Demo
            : dsp::ConnectionSyncStatus::Syncing;
        next_studio = next->peq_studio;
        current_snapshot_ = std::move(next);
    }
    notify_snapshot_updated();

    {
        std::lock_guard<std::mutex> lock(cmd_mutex_);
        if (!stop_worker_) {
            coalesced_pro_peq_ = std::move(next_studio);
        }
    }
    cmd_cv_.notify_one();
    schedule_pro_peq_autosave();
}

void CoreController::post_commit_pro_peq_ram() {
    auto snap = snapshot();
    auto studio = snap->peq_studio;
    {
        std::lock_guard<std::mutex> lock(cmd_mutex_);
        if (!stop_worker_) {
            coalesced_pro_peq_ = std::move(studio);
        }
    }
    cmd_cv_.notify_one();
    if (snap->peq_studio.ram_dirty) {
        schedule_pro_peq_autosave();
    }
}

void CoreController::post_add_pro_peq_band(
    float freq_hz,
    float gain_db,
    phon::PhonFilterType type,
    dsp::PeqLayerKind layer) {
    bool added = false;
    dsp::PeqStudioState next_studio;
    peq_edit_epoch_.fetch_add(1, std::memory_order_acq_rel);
    {
        std::lock_guard<std::mutex> lock(snapshot_mutex_);
        auto next = std::make_shared<UiSnapshot>(*current_snapshot_);
        dsp::PeqLayerKind target_layer = layer;
        if (target_layer == dsp::PeqLayerKind::Base || !next->peq_studio.is_layer_enabled(target_layer)) {
            target_layer = dsp::PeqLayerKind::User;
        }
        next->peq_studio.layers[static_cast<size_t>(target_layer)].enabled = true;

        const size_t max_editable = next->peq_studio.max_editable_bands();
        if (next->peq_studio.editable_band_count() < max_editable) {
            dsp::ProPeqBand b{};
            b.id = next->peq_studio.next_band_id++;
            b.layer = target_layer;
            b.enabled = true;
            b.type = type;
            b.frequency_hz = std::clamp(freq_hz, 20.0f, 20000.0f);
            b.q = 1.41f;
            b.gain_db = std::clamp(std::round(gain_db * 10.0f) / 10.0f, -15.0f, 15.0f);
            next->peq_studio.bands.push_back(b);
            next->peq_studio.selected_band_id = b.id;
            next->peq_studio.active_edit_layer = target_layer;
            next->peq_studio.ram_dirty = true;
            next->peq_studio.recompute_preamp();
            next_studio = next->peq_studio;
            added = true;
        } else {
            next->status_message = std::to_string(max_editable) + "-band editable hardware limit reached";
            next->status_is_error = true;
        }
        current_snapshot_ = std::move(next);
    }
    notify_snapshot_updated();
    if (added) {
        enqueue_task([this, studio = std::move(next_studio)]() {
            worker_push_pro_peq_ram(studio, false);
        });
        schedule_pro_peq_autosave();
    }
}

void CoreController::post_update_pro_peq_band_type(uint32_t band_id, phon::PhonFilterType type) {
    peq_edit_epoch_.fetch_add(1, std::memory_order_acq_rel);
    dsp::PeqStudioState next_studio;
    mutate_snapshot([&](UiSnapshot& s) {
        for (auto& b : s.peq_studio.bands) {
            if (b.id == band_id) {
                b.type = type;
                break;
            }
        }
        s.peq_studio.ram_dirty = true;
        s.peq_studio.recompute_preamp();
        next_studio = s.peq_studio;
    });
    enqueue_task([this, studio = std::move(next_studio)]() {
        worker_push_pro_peq_ram(studio, false);
    });
    schedule_pro_peq_autosave();
}

void CoreController::post_toggle_pro_peq_band_enabled(uint32_t band_id) {
    peq_edit_epoch_.fetch_add(1, std::memory_order_acq_rel);
    dsp::PeqStudioState next_studio;
    mutate_snapshot([&](UiSnapshot& s) {
        for (auto& b : s.peq_studio.bands) {
            if (b.id == band_id) {
                b.enabled = !b.enabled;
                break;
            }
        }
        s.peq_studio.ram_dirty = true;
        s.peq_studio.recompute_preamp();
        next_studio = s.peq_studio;
    });
    enqueue_task([this, studio = std::move(next_studio)]() {
        worker_push_pro_peq_ram(studio, false);
    });
    schedule_pro_peq_autosave();
}

void CoreController::post_delete_pro_peq_band(uint32_t band_id) {
    peq_edit_epoch_.fetch_add(1, std::memory_order_acq_rel);
    dsp::PeqStudioState next_studio;
    mutate_snapshot([&](UiSnapshot& s) {
        auto& vec = s.peq_studio.bands;
        vec.erase(
            std::remove_if(vec.begin(), vec.end(), [band_id](const dsp::ProPeqBand& b) {
                return b.id == band_id;
            }),
            vec.end());
        if (s.peq_studio.selected_band_id == band_id) {
            s.peq_studio.selected_band_id = vec.empty() ? std::nullopt : std::optional<uint32_t>(vec.back().id);
        }
        if (s.peq_studio.solo_band_id == band_id) {
            s.peq_studio.solo_band_id.reset();
        }
        s.peq_studio.ram_dirty = true;
        s.peq_studio.recompute_preamp();
        next_studio = s.peq_studio;
    });
    enqueue_task([this, studio = std::move(next_studio)]() {
        worker_push_pro_peq_ram(studio, false);
    });
    schedule_pro_peq_autosave();
}

void CoreController::post_select_pro_peq_band(std::optional<uint32_t> band_id) {
    mutate_snapshot([band_id](UiSnapshot& s) {
        s.peq_studio.selected_band_id = band_id;
    });
}

void CoreController::post_toggle_pro_peq_solo(std::optional<uint32_t> band_id) {
    dsp::PeqStudioState next_studio;
    mutate_snapshot([&](UiSnapshot& s) {
        if (!band_id.has_value() || s.peq_studio.solo_band_id == band_id) {
            s.peq_studio.solo_band_id.reset();
        } else {
            s.peq_studio.solo_band_id = band_id;
        }
        s.peq_studio.recompute_preamp();
        next_studio = s.peq_studio;
    });
    enqueue_task([this, studio = std::move(next_studio)]() {
        worker_push_pro_peq_ram(studio, false);
    });
}

void CoreController::post_toggle_pro_peq_layer(dsp::PeqLayerKind layer) {
    if (layer == dsp::PeqLayerKind::Base) {
        bool next_enabled = true;
        dsp::PeqStudioState next_studio;
        mutate_snapshot([&](UiSnapshot& s) {
            const size_t idx = static_cast<size_t>(dsp::PeqLayerKind::Base);
            next_enabled = !s.peq_studio.layers[idx].enabled;
            s.peq_studio.layers[idx].enabled = next_enabled;
            s.phon_factory_comp_enabled = next_enabled;
            if (s.peq_studio.active_edit_layer == dsp::PeqLayerKind::Base) {
                s.peq_studio.active_edit_layer = dsp::PeqLayerKind::User;
            }
            s.peq_studio.recompute_preamp();
            next_studio = s.peq_studio;
        });
        enqueue_task([this, next_enabled, studio = std::move(next_studio)]() {
            if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
                const auto res = phon_client_->set_factory_compensation(next_enabled);
                if (res.ok()) {
                    worker_phon_factory_comp_ = next_enabled;
                }
            }
            worker_push_pro_peq_ram(studio, false);
        });
        return;
    }

    dsp::PeqStudioState next_studio;
    peq_edit_epoch_.fetch_add(1, std::memory_order_acq_rel);
    mutate_snapshot([&](UiSnapshot& s) {
        const size_t idx = static_cast<size_t>(layer);
        if (idx < s.peq_studio.layers.size()) {
            s.peq_studio.layers[idx].enabled = !s.peq_studio.layers[idx].enabled;
            if (!s.peq_studio.layers[idx].enabled && s.peq_studio.active_edit_layer == layer) {
                s.peq_studio.active_edit_layer = dsp::PeqLayerKind::User;
                if (!s.peq_studio.is_layer_enabled(dsp::PeqLayerKind::User)) {
                    for (size_t k = 1; k < s.peq_studio.layers.size(); ++k) {
                        if (s.peq_studio.layers[k].enabled) {
                            s.peq_studio.active_edit_layer = static_cast<dsp::PeqLayerKind>(k);
                            break;
                        }
                    }
                }
            }
        }
        s.peq_studio.ram_dirty = true;
        s.peq_studio.recompute_preamp();
        next_studio = s.peq_studio;
    });
    enqueue_task([this, studio = std::move(next_studio)]() {
        worker_push_pro_peq_ram(studio, false);
    });
    schedule_pro_peq_autosave();
}

void CoreController::post_set_pro_peq_active_layer(dsp::PeqLayerKind layer) {
    if (layer == dsp::PeqLayerKind::Base) {
        return;
    }
    mutate_snapshot([layer](UiSnapshot& s) {
        s.peq_studio.active_edit_layer = layer;
    });
}

void CoreController::post_toggle_pro_peq_auto_preamp(bool enabled) {
    peq_edit_epoch_.fetch_add(1, std::memory_order_acq_rel);
    dsp::PeqStudioState next_studio;
    mutate_snapshot([&](UiSnapshot& s) {
        s.peq_studio.auto_preamp_enabled = enabled;
        if (!enabled) {
            s.peq_studio.manual_preamp_db = 0.0f;
        }
        s.peq_studio.ram_dirty = true;
        s.peq_studio.recompute_preamp();
        next_studio = s.peq_studio;
    });
    enqueue_task([this, studio = std::move(next_studio)]() {
        worker_push_pro_peq_ram(studio, false);
    });
    schedule_pro_peq_autosave();
}

void CoreController::stage_pro_peq_manual_preamp(float preamp_db) {
    peq_edit_epoch_.fetch_add(1, std::memory_order_acq_rel);
    const float clamped = std::clamp(std::round(preamp_db * 10.0f) / 10.0f, -18.0f, 0.0f);
    dsp::PeqStudioState next_studio;
    {
        std::lock_guard<std::mutex> lock(snapshot_mutex_);
        auto next = std::make_shared<UiSnapshot>(*current_snapshot_);
        next->peq_studio.auto_preamp_enabled = false;
        next->peq_studio.manual_preamp_db = clamped;
        next->peq_studio.ram_dirty = true;
        next->peq_studio.recompute_preamp();
        next->sync_status = next->using_simulator
            ? dsp::ConnectionSyncStatus::Demo
            : dsp::ConnectionSyncStatus::Syncing;
        next_studio = next->peq_studio;
        current_snapshot_ = std::move(next);
    }
    notify_snapshot_updated();
    {
        std::lock_guard<std::mutex> lock(cmd_mutex_);
        if (!stop_worker_) {
            coalesced_pro_peq_ = std::move(next_studio);
        }
    }
    cmd_cv_.notify_one();
    schedule_pro_peq_autosave();
}

void CoreController::post_set_pro_peq_manual_preamp(float preamp_db) {
    peq_edit_epoch_.fetch_add(1, std::memory_order_acq_rel);
    const float clamped = std::clamp(std::round(preamp_db * 10.0f) / 10.0f, -18.0f, 0.0f);
    dsp::PeqStudioState next_studio;
    mutate_snapshot([&](UiSnapshot& s) {
        s.peq_studio.auto_preamp_enabled = false;
        s.peq_studio.manual_preamp_db = clamped;
        s.peq_studio.ram_dirty = true;
        s.peq_studio.recompute_preamp();
        next_studio = s.peq_studio;
    });
    enqueue_task([this, studio = std::move(next_studio)]() {
        worker_push_pro_peq_ram(studio, false);
    });
    schedule_pro_peq_autosave();
}

void CoreController::post_toggle_pro_peq_bypass(bool bypass) {
    dsp::PeqStudioState next_studio;
    mutate_snapshot([&](UiSnapshot& s) {
        s.peq_studio.global_bypass = bypass;
        s.peq_studio.recompute_preamp();
        next_studio = s.peq_studio;
    });
    enqueue_task([this, studio = std::move(next_studio)]() {
        worker_push_pro_peq_ram(studio, false);
    });
}

void CoreController::post_import_autoeq_text(std::string raw_text, std::string preset_name) {
    peq_edit_epoch_.fetch_add(1, std::memory_order_acq_rel);
    dsp::PeqStudioState next_studio;
    bool imported = false;
    mutate_snapshot([&](UiSnapshot& s) {
        // Calculate remaining editable budget after removing previous AutoEQ layer bands
        size_t other_count = 0;
        for (const auto& b : s.peq_studio.bands) {
            if (b.layer != dsp::PeqLayerKind::AutoEq && b.layer != dsp::PeqLayerKind::Base) {
                ++other_count;
            }
        }
        const size_t max_editable = s.peq_studio.max_editable_bands();
        const size_t budget = (other_count < max_editable)
            ? (max_editable - other_count)
            : 0;
        const auto parsed = dsp::parse_autoeq_text(raw_text, budget, dsp::PeqLayerKind::AutoEq);
        if (!parsed.ok) {
            s.status_message = parsed.error;
            s.status_is_error = true;
            return;
        }
        auto& vec = s.peq_studio.bands;
        vec.erase(
            std::remove_if(vec.begin(), vec.end(), [](const dsp::ProPeqBand& b) {
                return b.layer == dsp::PeqLayerKind::AutoEq;
            }),
            vec.end());
        for (auto b : parsed.bands) {
            b.id = s.peq_studio.next_band_id++;
            vec.push_back(b);
        }
        s.peq_studio.layers[static_cast<size_t>(dsp::PeqLayerKind::AutoEq)].enabled = true;
        s.peq_studio.active_edit_layer = dsp::PeqLayerKind::AutoEq;
        s.peq_studio.active_autoeq_name = !preset_name.empty()
            ? preset_name
            : (!parsed.preset_name.empty() ? parsed.preset_name : "AutoEQ Import");
        if (parsed.preamp_db.has_value() && !s.peq_studio.auto_preamp_enabled) {
            s.peq_studio.manual_preamp_db = std::clamp(*parsed.preamp_db, -18.0f, 0.0f);
        }
        if (!parsed.bands.empty()) {
            s.peq_studio.selected_band_id = vec.back().id;
        }
        s.peq_studio.ram_dirty = true;
        s.peq_studio.recompute_preamp();
        s.status_message = "Imported " + std::to_string(parsed.bands.size()) + " AutoEQ filters";
        s.status_is_error = false;
        next_studio = s.peq_studio;
        imported = true;
    });
    if (imported) {
        enqueue_task([this, studio = std::move(next_studio)]() {
            worker_push_pro_peq_ram(studio, false);
        });
        schedule_pro_peq_autosave();
    }
}

void CoreController::post_apply_target_emulation(std::string preset_id) {
    const auto presets = dsp::builtin_target_emulations();
    const dsp::TargetEmulationPreset* found = nullptr;
    for (const auto& pr : presets) {
        if (preset_id == pr.id) {
            found = &pr;
            break;
        }
    }
    if (!found) {
        return;
    }
    dsp::PeqStudioState next_studio;
    peq_edit_epoch_.fetch_add(1, std::memory_order_acq_rel);
    mutate_snapshot([&](UiSnapshot& s) {
        auto& vec = s.peq_studio.bands;
        vec.erase(
            std::remove_if(vec.begin(), vec.end(), [](const dsp::ProPeqBand& b) {
                return b.layer == dsp::PeqLayerKind::Emulation;
            }),
            vec.end());
        const size_t max_editable = s.peq_studio.max_editable_bands();
        for (auto b : found->bands) {
            if (s.peq_studio.editable_band_count() >= max_editable) {
                break;
            }
            b.id = s.peq_studio.next_band_id++;
            vec.push_back(b);
        }
        s.peq_studio.layers[static_cast<size_t>(dsp::PeqLayerKind::Emulation)].enabled = true;
        s.peq_studio.active_emulation_name = found->name;
        s.peq_studio.ram_dirty = true;
        s.peq_studio.recompute_preamp();
        s.status_message = std::string("Applied target: ") + found->name;
        s.status_is_error = false;
        next_studio = s.peq_studio;
    });
    enqueue_task([this, studio = std::move(next_studio)]() {
        worker_push_pro_peq_ram(studio, false);
    });
    schedule_pro_peq_autosave();
}

void CoreController::post_clear_pro_peq_layer(dsp::PeqLayerKind layer) {
    peq_edit_epoch_.fetch_add(1, std::memory_order_acq_rel);
    dsp::PeqStudioState next_studio;
    mutate_snapshot([&](UiSnapshot& s) {
        auto& vec = s.peq_studio.bands;
        vec.erase(
            std::remove_if(vec.begin(), vec.end(), [layer](const dsp::ProPeqBand& b) {
                return b.layer == layer;
            }),
            vec.end());
        if (layer == dsp::PeqLayerKind::AutoEq) {
            s.peq_studio.active_autoeq_name.clear();
        } else if (layer == dsp::PeqLayerKind::Emulation) {
            s.peq_studio.active_emulation_name.clear();
        }
        s.peq_studio.ram_dirty = true;
        s.peq_studio.recompute_preamp();
        next_studio = s.peq_studio;
    });
    enqueue_task([this, studio = std::move(next_studio)]() {
        worker_push_pro_peq_ram(studio, false);
    });
    schedule_pro_peq_autosave();
}

void CoreController::post_save_pro_peq_to_flash() {
    cancel_pro_peq_autosave();
    const uint64_t save_epoch = peq_edit_epoch_.load(std::memory_order_acquire);
    auto studio = snapshot()->peq_studio;
    mutate_snapshot([](UiSnapshot& s) {
        s.sync_status = s.using_simulator
            ? dsp::ConnectionSyncStatus::Demo
            : dsp::ConnectionSyncStatus::Syncing;
        s.status_message = "Saving PEQ to flash...";
        s.status_is_error = false;
    });
    enqueue_task([this, studio = std::move(studio), save_epoch]() {
        worker_push_pro_peq_ram(studio, true, save_epoch);
    });
}

void CoreController::post_revert_pro_peq_to_saved() {
    cancel_pro_peq_autosave();
    dsp::PeqStudioState next_studio;
    mutate_snapshot([&](UiSnapshot& s) {
        s.peq_studio.bands = s.peq_studio.saved_flash_bands;
        s.peq_studio.solo_band_id.reset();
        s.peq_studio.ram_dirty = false;
        s.peq_studio.recompute_preamp();
        s.status_message = "Reverted to saved flash profile";
        s.status_is_error = false;
        next_studio = s.peq_studio;
    });
    enqueue_task([this, studio = std::move(next_studio)]() {
        if (phon_client_ && worker_phon_caps_.has_value() &&
            worker_phon_caps_->has_feature(phon::PhonFeatureFlags::PeqStudioFastDelta)) {
            auto rev = phon_client_->revert_peq_studio(3000);
            if (rev.ok()) {
                mutate_snapshot([](UiSnapshot& s) {
                    s.peq_studio.ram_dirty = false;
                    s.sync_status = s.using_simulator
                        ? dsp::ConnectionSyncStatus::Demo
                        : dsp::ConnectionSyncStatus::Connected;
                });
                if (!worker_phon_cache_key_.empty()) {
                    worker_save_pro_peq_cache(worker_phon_cache_key_, studio, !worker_using_sim_);
                }
                return;
            }
        }
        worker_push_pro_peq_ram(studio, false);
    });
}

void CoreController::stage_psychoacoustics(const dsp::PsychoacousticsState& config) {
    const phon::PsychoacousticsConfig core_cfg = to_core_psycho(config);
    const bool valid = phon::validate_psychoacoustics_config(core_cfg).ok();
    bool is_busy = false;
    mutate_snapshot([&config, &is_busy](UiSnapshot& s) {
        is_busy = s.busy;
        s.psychoacoustics = config;
    });
    if (valid && !is_busy) {
        enqueue_task([this, core_cfg]() {
            if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
                phon_client_->set_psychoacoustics_config_optimistic(core_cfg);
            }
        });
    }
}

void CoreController::post_set_psychoacoustics(const dsp::PsychoacousticsState& config) {
    const phon::PsychoacousticsConfig core_cfg = to_core_psycho(config);
    const auto valid = phon::validate_psychoacoustics_config(core_cfg);

    mutate_snapshot([&config, ok = valid.ok(), err = valid.error.message](UiSnapshot& s) {
        if (ok) {
            s.psychoacoustics = config;
            s.status_message = "Psychoacoustics updated";
            s.status_is_error = false;
        } else {
            s.status_message = err.empty() ? "Invalid psychoacoustics setting" : err;
            s.status_is_error = true;
        }
    });
    if (!valid.ok()) {
        return;
    }
    enqueue_task([this, core_cfg]() {
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            phon_client_->set_psychoacoustics_config_optimistic(core_cfg);
        }
    });
}

void CoreController::stage_convolver(const dsp::ConvolverState& config) {
    const uint8_t safe_wet = std::min<uint8_t>(config.wet_pct, 100u);
    const int8_t safe_gain = std::clamp<int8_t>(config.gain_db_x10, -120, 60);
    bool is_busy = false;
    mutate_snapshot([&config, safe_wet, safe_gain, &is_busy](UiSnapshot& s) {
        is_busy = s.busy;
        s.convolver = config;
        s.convolver.wet_pct = safe_wet;
        s.convolver.gain_db_x10 = safe_gain;
    });
    if (!is_busy) {
        enqueue_task([this, en = config.enabled, safe_wet, safe_gain]() {
            if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
                phon_client_->set_convolver_params_optimistic(en, safe_wet, safe_gain);
            }
        });
    }
}

void CoreController::post_set_convolver_params(bool enabled, uint8_t wet_pct, int8_t gain_db_x10) {
    const uint8_t safe_wet = std::min<uint8_t>(wet_pct, 100u);
    const int8_t safe_gain = std::clamp<int8_t>(gain_db_x10, -120, 60);
    mutate_snapshot([enabled, safe_wet, safe_gain](UiSnapshot& s) {
        s.convolver.enabled = enabled;
        s.convolver.wet_pct = safe_wet;
        s.convolver.gain_db_x10 = safe_gain;
        s.status_message = "Convolver updated";
        s.status_is_error = false;
    });
    enqueue_task([this, enabled, safe_wet, safe_gain]() {
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            phon_client_->set_convolver_params_optimistic(enabled, safe_wet, safe_gain);
        }
    });
}

void CoreController::post_upload_convolver_wav_bytes(std::vector<uint8_t> wav_bytes, std::string display_name) {
    if (wav_bytes.empty()) {
        return;
    }
    enqueue_task([this, wav_bytes = std::move(wav_bytes), display_name = std::move(display_name)]() {
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            const auto res = phon_client_->upload_convolver_wav(wav_bytes, phon::kConvolverMaxTaps);
            mutate_snapshot([&res, &display_name](UiSnapshot& s) {
                if (res.ok()) {
                    const auto& st = *res.value;
                    s.convolver.enabled = st.enabled;
                    s.convolver.channels = st.channels;
                    s.convolver.wet_pct = st.wet_pct;
                    s.convolver.gain_db_x10 = st.gain_db_x10;
                    s.convolver.loaded_taps = st.loaded_taps;
                    s.convolver.max_taps = st.max_taps;
                    s.convolver.sample_rate_hz = st.sample_rate_hz;
                    s.convolver.loaded_ir_name = display_name;
                    s.status_message = "Loaded IR: " + display_name + " (" + std::to_string(st.loaded_taps) + " taps)";
                    s.status_is_error = false;
                } else {
                    s.status_message = res.error.message.empty() ? "Could not upload impulse response" : res.error.message;
                    s.status_is_error = true;
                }
            });
            return;
        }
        // Preview mode: parse with core IR parser so UI validates real WAV/IRS bytes
        const auto parsed = phon::parse_impulse_response_wav(wav_bytes, phon::kConvolverMaxTaps);
        mutate_snapshot([&parsed, &display_name](UiSnapshot& s) {
            if (parsed.ok()) {
                s.convolver.enabled = true;
                s.convolver.channels = parsed.value->channels;
                s.convolver.loaded_taps = parsed.value->taps;
                s.convolver.sample_rate_hz = parsed.value->sample_rate_hz;
                s.convolver.loaded_ir_name = display_name;
                s.status_message = "Loaded IR: " + display_name;
                s.status_is_error = false;
            } else {
                s.status_message = parsed.error.message.empty() ? "Invalid WAV/IRS impulse file" : parsed.error.message;
                s.status_is_error = true;
            }
        });
    });
}

void CoreController::post_upload_convolver_wav_file(std::string file_path) {
    enqueue_task([this, file_path = std::move(file_path)]() {
        std::ifstream ifs(file_path, std::ios::binary);
        if (!ifs) {
            mutate_snapshot([](UiSnapshot& s) {
                s.status_message = "Could not open impulse file";
                s.status_is_error = true;
            });
            return;
        }
        std::vector<uint8_t> data((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
        const std::string name = std::filesystem::path(file_path).filename().string();
        post_upload_convolver_wav_bytes(std::move(data), name.empty() ? "impulse.wav" : name);
    });
}

void CoreController::post_load_convolver_builtin_preset(uint8_t preset_id) {
    if (preset_id > 2u) {
        return;
    }
    static constexpr const char* kPresetNames[3] = {
        "Studio Nearfield",
        "Warm Room",
        "Tight Monitor",
    };
    const std::string name = kPresetNames[preset_id];
    mutate_snapshot([&name](UiSnapshot& s) {
        s.convolver.enabled = true;
        s.convolver.channels = 2;
        s.convolver.sample_rate_hz = 48000;
        if (s.convolver.loaded_taps == 0) {
            s.convolver.loaded_taps = 128;
        }
        s.convolver.loaded_ir_name = name;
        s.status_message = "Loaded convolver preset: " + name;
        s.status_is_error = false;
    });
    enqueue_task([this, preset_id, name]() {
        if (worker_firmware_flavor_ != phon::FirmwareFlavor::Phon || !phon_client_) {
            return;
        }
        const auto res = phon_client_->load_convolver_builtin_preset(preset_id);
        if (!res.ok()) {
            if (!worker_using_sim_) {
                mutate_snapshot([](UiSnapshot& s) {
                    s.status_message = "Could not load built-in convolver preset";
                    s.status_is_error = true;
                });
            }
            return;
        }
        if (auto conv = phon_client_->get_convolver_status(2000); conv.ok()) {
            const auto& st = *conv.value;
            mutate_snapshot([&st, &name](UiSnapshot& s) {
                s.convolver.enabled = st.enabled;
                s.convolver.channels = st.channels;
                s.convolver.wet_pct = st.wet_pct;
                s.convolver.gain_db_x10 = st.gain_db_x10;
                s.convolver.loaded_taps = st.loaded_taps;
                s.convolver.max_taps = st.max_taps;
                s.convolver.sample_rate_hz = st.sample_rate_hz;
                s.convolver.loaded_ir_name = name;
            });
        }
    });
}

void CoreController::post_load_demo_convolver_ir() {
    // Synthesize a clean 128-tap 48 kHz stereo studio near-field WAV impulse in memory
    constexpr uint32_t kRate = 48000u;
    constexpr uint16_t kChannels = 2u;
    constexpr uint16_t kTaps = 128u;
    constexpr uint32_t kDataBytes = kTaps * kChannels * 2u;
    std::vector<uint8_t> wav(44u + kDataBytes, 0u);
    auto wr16 = [&](size_t o, uint16_t v) { wav[o] = static_cast<uint8_t>(v & 0xFFu); wav[o + 1] = static_cast<uint8_t>(v >> 8); };
    auto wr32 = [&](size_t o, uint32_t v) {
        for (int i = 0; i < 4; ++i) wav[o + i] = static_cast<uint8_t>((v >> (8 * i)) & 0xFFu);
    };
    std::memcpy(&wav[0], "RIFF", 4);
    wr32(4, 36u + kDataBytes);
    std::memcpy(&wav[8], "WAVEfmt ", 8);
    wr32(16, 16u);
    wr16(20, 1u); // PCM
    wr16(22, kChannels);
    wr32(24, kRate);
    wr32(28, kRate * kChannels * 2u);
    wr16(32, kChannels * 2u);
    wr16(34, 16u);
    std::memcpy(&wav[36], "data", 4);
    wr32(40, kDataBytes);
    for (uint16_t i = 0; i < kTaps; ++i) {
        const double decay = std::exp(-static_cast<double>(i) / 18.0);
        const double l_val = (i == 0) ? 0.85 : (decay * 0.18 * std::cos(static_cast<double>(i) * 0.31));
        const double r_val = (i == 0) ? 0.85 : (decay * 0.18 * std::sin(static_cast<double>(i) * 0.27 + 0.4));
        const int16_t l_i16 = static_cast<int16_t>(std::clamp(l_val, -1.0, 1.0) * 32000.0);
        const int16_t r_i16 = static_cast<int16_t>(std::clamp(r_val, -1.0, 1.0) * 32000.0);
        wr16(44u + i * 4u, static_cast<uint16_t>(l_i16));
        wr16(44u + i * 4u + 2u, static_cast<uint16_t>(r_i16));
    }
    post_upload_convolver_wav_bytes(std::move(wav), "Studio Nearfield 48k.irs");
}

void CoreController::post_clear_convolver_ir() {
    mutate_snapshot([](UiSnapshot& s) {
        s.convolver.enabled = false;
        s.convolver.loaded_taps = 0;
        s.convolver.loaded_ir_name.clear();
        s.status_message = "Convolver impulse cleared";
        s.status_is_error = false;
    });
    enqueue_task([this]() {
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            (void)phon_client_->clear_convolver_ir();
        }
    });
}

void CoreController::stage_peripherals(const dsp::PeripheralsConfigState& config) {
    auto healed = config;
    dsp::heal_led_color_mask(healed);
    mutate_snapshot([&healed](UiSnapshot& s) {
        s.peripherals = healed;
    });
}

void CoreController::post_set_peripherals(const dsp::PeripheralsConfigState& config) {
    auto healed = config;
    dsp::heal_led_color_mask(healed);

    phon::PhonPeripheralConfig pc{};
    pc.idle_to_standby_sec = healed.idle_to_standby_sec;
    pc.layflat_to_deep_sec = healed.layflat_to_deep_sec;
    pc.wom_threshold_mg = healed.wom_threshold_mg;
    pc.gestures_mask = healed.gestures_mask;
    pc.touch_flags =
        (healed.touch_enabled ? phon::PhonTouchFlags::TouchEnabled : 0u) |
        (healed.palm_transparency_enabled ? phon::PhonTouchFlags::PalmTransparency : 0u) |
        (healed.tap_enabled ? phon::PhonTouchFlags::TouchTapEnabled : 0u) |
        (healed.palm_duck_media ? phon::PhonTouchFlags::PalmDuckMedia : 0u);
    pc.palm_hold_ms_x10 = static_cast<uint8_t>(std::clamp<int>(healed.palm_hold_ms / 10, 10, 200));
    pc.palm_duck_pct = std::min<uint8_t>(healed.palm_duck_pct, 100u);
    pc.led_mode = static_cast<phon::PhonLedMode>(healed.led_mode);
    pc.led_brightness_pct = std::min<uint8_t>(healed.led_brightness_pct, 100u);
    pc.led_color_mask =
        (healed.led_red_enabled ? phon::PhonLedColorMask::Red : 0u) |
        (healed.led_white_enabled ? phon::PhonLedColorMask::White : 0u);
    pc.imu_flags =
        (healed.imu_wear_enabled ? phon::PhonImuFlags::WearDetectEnabled : 0u) |
        (healed.imu_wear_pause ? phon::PhonImuFlags::WearAutoPause : 0u) |
        (healed.imu_wear_anc ? phon::PhonImuFlags::WearAutoAnc : 0u) |
        (healed.imu_head_shake_stc_gate ? phon::PhonImuFlags::HeadShakeSpeakGate : 0u);
    pc.auto_off_minutes = std::min<uint8_t>(healed.auto_off_minutes, 240u);

    mutate_snapshot([&healed](UiSnapshot& s) {
        s.peripherals = healed;
        if (s.firmware_flavor == phon::FirmwareFlavor::Phon) {
            s.device_state.wear_detection_enabled = healed.imu_wear_enabled;
        }
        s.status_message = "Hardware controls updated";
        s.status_is_error = false;
    });
    enqueue_task([this, pc]() {
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            phon_client_->set_peripheral_config_optimistic(pc);
        }
    });
}

void CoreController::post_set_phon_multipoint_config(bool enabled, phon::PhonMultipointPolicy policy) {
    mutate_snapshot([enabled, policy](UiSnapshot& s) {
        s.multipoint_state.enabled = enabled;
        s.multipoint_state.policy = policy;
        s.device_state.multipoint_enabled = enabled;
        s.status_message = enabled ? "Multipoint updated" : "Multipoint disabled";
        s.status_is_error = false;
    });
    enqueue_task([this, enabled, policy]() {
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            if (auto res = phon_client_->set_multipoint_config(enabled, policy, 2500); res.ok()) {
                const auto st = *res.value;
                mutate_snapshot([&st](UiSnapshot& s) {
                    s.multipoint_state = st;
                    s.device_state.multipoint_enabled = st.enabled;
                });
            }
        }
    });
}

void CoreController::post_switch_phon_multipoint_active(uint8_t slot_index) {
    mutate_snapshot([slot_index](UiSnapshot& s) {
        s.multipoint_state.active_slot = slot_index;
        for (size_t i = 0; i < s.multipoint_state.hosts.size(); ++i) {
            if (i == slot_index) {
                s.multipoint_state.hosts[i].flags |= phon::PhonMultipointHostFlags::ActiveAudioSource;
            } else {
                s.multipoint_state.hosts[i].flags &= static_cast<uint8_t>(~phon::PhonMultipointHostFlags::ActiveAudioSource);
            }
        }
        s.status_message = "Switched active audio source";
        s.status_is_error = false;
    });
    enqueue_task([this, slot_index]() {
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            if (auto res = phon_client_->switch_multipoint_active_host(slot_index, 2500); res.ok()) {
                const auto st = *res.value;
                mutate_snapshot([&st](UiSnapshot& s) { s.multipoint_state = st; });
            }
        }
    });
}

void CoreController::post_disconnect_phon_multipoint_host(uint8_t slot_index) {
    enqueue_task([this, slot_index]() {
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            if (auto res = phon_client_->disconnect_multipoint_host(slot_index, 2500); res.ok()) {
                const auto st = *res.value;
                mutate_snapshot([&st](UiSnapshot& s) {
                    s.multipoint_state = st;
                    s.status_message = "Disconnected host";
                    s.status_is_error = false;
                });
            }
        }
    });
}

void CoreController::stage_phon_pairing_proto(const phon::PhonPairingProtoConfig& config) {
    mutate_snapshot([&config](UiSnapshot& s) {
        const bool was_key_loaded = s.pairing_proto.fast_pair_key_loaded;
        s.pairing_proto = config;
        s.pairing_proto.fast_pair_key_loaded = was_key_loaded;
    });
}

void CoreController::post_set_phon_pairing_proto(const phon::PhonPairingProtoConfig& config) {
    mutate_snapshot([&config](UiSnapshot& s) {
        const bool was_key_loaded = s.pairing_proto.fast_pair_key_loaded;
        s.pairing_proto = config;
        s.pairing_proto.fast_pair_key_loaded = was_key_loaded;
        s.status_message = "Fast Pair / Swift Pair updated";
        s.status_is_error = false;
    });
    enqueue_task([this, config]() {
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            if (auto res = phon_client_->set_pairing_proto_config(config, 2500); res.ok()) {
                const auto cfg = *res.value;
                mutate_snapshot([&cfg](UiSnapshot& s) { s.pairing_proto = cfg; });
            }
        }
    });
}

void CoreController::post_set_phon_fast_pair_key(std::vector<uint8_t> key_32_or_empty_to_clear) {
    enqueue_task([this, key = std::move(key_32_or_empty_to_clear)]() {
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            std::array<uint8_t, 32> payload{};
            if (key.size() == 32u) {
                std::copy_n(key.begin(), 32u, payload.begin());
            }
            if (auto res = phon_client_->set_fast_pair_anti_spoofing_key(payload, 2500); res.ok()) {
                const auto cfg = *res.value;
                mutate_snapshot([&cfg](UiSnapshot& s) {
                    s.pairing_proto = cfg;
                    s.status_message = cfg.fast_pair_key_loaded
                        ? "Fast Pair Anti-Spoofing key stored (write-only)"
                        : "Fast Pair key cleared";
                    s.status_is_error = false;
                });
            }
        }
    });
}

void CoreController::post_generate_demo_fast_pair_key() {
    std::vector<uint8_t> key(32u);
    std::random_device rd;
    for (auto& b : key) { b = static_cast<uint8_t>(rd() & 0xFFu); }
    key[0] |= 1u; // guarantee non-zero key
    post_set_phon_fast_pair_key(std::move(key));
}

void CoreController::stage_phon_find_my_siren_volume(uint8_t volume_pct) {
    const uint8_t safe_vol = std::clamp<uint8_t>(volume_pct, 10u, 100u);
    mutate_snapshot([safe_vol](UiSnapshot& s) {
        s.find_my_state.siren_volume_pct = safe_vol;
    });
}

void CoreController::post_set_phon_find_my_siren(bool active, uint8_t volume_pct, uint8_t timeout_s) {
    const uint8_t safe_vol = std::clamp<uint8_t>(volume_pct, 10u, 100u);
    mutate_snapshot([active, safe_vol, timeout_s](UiSnapshot& s) {
        s.find_my_state.siren_active = active;
        s.find_my_state.siren_volume_pct = safe_vol;
        s.find_my_state.siren_remaining_s = active ? (timeout_s == 0 ? 60 : timeout_s) : 0;
        s.device_state.find_my_ringing_left = active;
        s.device_state.find_my_ringing_right = active;
        s.status_message = active ? "Find-My siren active" : "Find-My siren stopped";
        s.status_is_error = false;
    });
    enqueue_task([this, active, safe_vol, timeout_s]() {
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            if (auto res = phon_client_->set_find_my_siren(active, safe_vol, timeout_s, 2500); res.ok()) {
                const auto st = *res.value;
                mutate_snapshot([&st](UiSnapshot& s) {
                    s.find_my_state = st;
                    s.device_state.find_my_ringing_left = st.siren_active;
                    s.device_state.find_my_ringing_right = st.siren_active;
                });
            }
        }
    });
}

void CoreController::post_set_phon_find_my_beacon_config(const phon::PhonFindMyBeaconConfig& config) {
    mutate_snapshot([&config](UiSnapshot& s) {
        s.find_my_state.apple_haystack_enabled = config.apple_haystack_enabled;
        s.find_my_state.google_fmdn_enabled = config.google_fmdn_enabled;
        s.find_my_state.periodic_wake_enabled = config.periodic_wake_enabled;
        s.find_my_state.wake_interval_s = config.wake_interval_s;
        s.find_my_state.burst_duration_s = config.burst_duration_s;
        s.find_my_state.beacon_tx_power_dbm = config.beacon_tx_power_dbm;
        s.find_my_state.key_rotation_min = config.key_rotation_min;
        s.status_message = "Offline beacon settings updated";
        s.status_is_error = false;
    });
    enqueue_task([this, config]() {
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            if (auto res = phon_client_->set_find_my_beacon_config(config, 2500); res.ok()) {
                const auto st = *res.value;
                mutate_snapshot([&st](UiSnapshot& s) { s.find_my_state = st; });
            }
        }
    });
}

void CoreController::post_set_phon_find_my_beacon_key(
    phon::PhonFindMyNetwork network,
    std::vector<uint8_t> key_or_empty_to_clear) {
    enqueue_task([this, network, key = std::move(key_or_empty_to_clear)]() {
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && phon_client_) {
            if (auto res = phon_client_->set_find_my_beacon_key(network, key, 2500); res.ok()) {
                const auto st = *res.value;
                mutate_snapshot([&st, network, cleared = key.empty()](UiSnapshot& s) {
                    s.find_my_state = st;
                    const char* label = (network == phon::PhonFindMyNetwork::AppleHaystack)
                        ? "MaclessHaystack key"
                        : "Google FMDN key";
                    s.status_message = std::string(label) + (cleared ? " cleared" : " stored (write-only)");
                    s.status_is_error = false;
                });
            }
        }
    });
}

void CoreController::post_generate_find_my_beacon_key(phon::PhonFindMyNetwork network) {
    const size_t key_len = (network == phon::PhonFindMyNetwork::AppleHaystack) ? 28u : 32u;
    std::vector<uint8_t> key(key_len);
    std::random_device rd;
    for (auto& b : key) { b = static_cast<uint8_t>(rd() & 0xFFu); }
    key[0] |= 1u;
    post_set_phon_find_my_beacon_key(network, std::move(key));
}

void CoreController::post_export_crash_dump(std::string output_path) {
    const auto notice = snapshot()->crash_dump;
    if (!notice.present || notice.formatted_report.empty()) {
        return;
    }
    if (!notice.fingerprint.empty()) {
        std::lock_guard<std::mutex> lk(settings_mutex_);
        settings_.dismissed_crash_fingerprint = notice.fingerprint;
    }
    enqueue_task([this, notice, output_path = std::move(output_path)]() {
        if (!notice.fingerprint.empty()) {
            DesktopSettings copy{};
            {
                std::lock_guard<std::mutex> lk(settings_mutex_);
                settings_.dismissed_crash_fingerprint = notice.fingerprint;
                copy = settings_;
            }
            save_desktop_settings_to_disk(copy);
        }
        std::filesystem::path target = output_path.empty()
            ? (std::filesystem::current_path() / "phon_crash_report.txt")
            : std::filesystem::path(output_path);
        std::error_code ec;
        if (target.has_parent_path()) {
            std::filesystem::create_directories(target.parent_path(), ec);
        }
        std::ofstream ofs(target, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            mutate_snapshot([](UiSnapshot& s) {
                s.status_message = "Could not export crash report";
                s.status_is_error = true;
            });
            return;
        }
        ofs << notice.formatted_report;
        ofs.flush();
        mutate_snapshot([p = target.filename().string()](UiSnapshot& s) {
            s.crash_dump.last_exported_path = p;
            s.crash_dump.dismissed = true;
            s.status_message = "Exported crash report: " + p;
            s.status_is_error = false;
        });
    });
}

void CoreController::post_dismiss_crash_dump() {
    std::string fp;
    mutate_snapshot([&fp](UiSnapshot& s) {
        s.crash_dump.dismissed = true;
        fp = s.crash_dump.fingerprint;
    });
    if (!fp.empty()) {
        DesktopSettings copy{};
        {
            std::lock_guard<std::mutex> lk(settings_mutex_);
            settings_.dismissed_crash_fingerprint = fp;
            copy = settings_;
        }
        enqueue_task([copy = std::move(copy)]() {
            save_desktop_settings_to_disk(copy);
        });
    }
}

void CoreController::post_inject_demo_crash_dump_for_preview() {
    phon::PhonCrashDump demo{};
    demo.present = true;
    demo.total_bytes = 128;
    demo.crc_valid = true;
    demo.active_bank_base = 0x04100000u;
    demo.uptime_ms = 412800u;
    demo.reti = 0x04021A8Cu;
    demo.rets = 0x04018410u;
    demo.psr = 0x00000021u;
    demo.last_log = "dsp_peq_commit ok -> silent watchdog reset";
    auto notice = dsp::format_crash_dump_notice(demo);
    {
        std::lock_guard<std::mutex> lk(settings_mutex_);
        if (!settings_.dismissed_crash_fingerprint.empty() &&
            notice.fingerprint == settings_.dismissed_crash_fingerprint) {
            notice.dismissed = true;
        }
    }
    mutate_snapshot([&notice](UiSnapshot& s) {
        s.crash_dump = std::move(notice);
    });
}

void CoreController::post_switch_phon_bank(uint8_t target_bank) {
    if (target_bank != 1u && target_bank != 2u) {
        return;
    }
    enqueue_task([this, target_bank]() {
        if (worker_firmware_flavor_ != phon::FirmwareFlavor::Phon || !phon_client_) {
            mutate_snapshot([](UiSnapshot& s) {
                s.status_message = "Connect a Phon headset to switch firmware banks";
                s.status_is_error = true;
            });
            return;
        }
        const auto res = phon_client_->switch_bank(target_bank, 3000);
        if (!res.ok()) {
            mutate_snapshot([&res](UiSnapshot& s) {
                s.status_message = res.error.message.empty()
                    ? "Could not switch firmware bank"
                    : res.error.message;
                s.status_is_error = true;
            });
            return;
        }
        if (phon_client_->is_connected()) {
            (void)phon_client_->get_build_info(2000);
            if (auto st = phon_client_->get_device_state(2000); st.ok()) {
                worker_phon_state_ = *st.value;
            }
            worker_sync_from_phon("Switched to Bank " + std::to_string(target_bank));
        } else {
            mutate_snapshot([target_bank](UiSnapshot& s) {
                s.phon_active_bank = target_bank;
                s.status_message = "Switching to Bank " + std::to_string(target_bank) + " (headset restarting)";
                s.status_is_error = false;
            });
        }
    });
}

void CoreController::post_reboot_phon_dfu() {
    enqueue_task([this]() {
        if (worker_firmware_flavor_ != phon::FirmwareFlavor::Phon || !phon_client_) {
            mutate_snapshot([](UiSnapshot& s) {
                s.status_message = "Connect a Phon headset to reboot into USB DFU";
                s.status_is_error = true;
            });
            return;
        }
        const auto res = phon_client_->reboot_maskrom_dfu(3000);
        if (!res.ok()) {
            mutate_snapshot([&res](UiSnapshot& s) {
                s.status_message = res.error.message.empty()
                    ? "Could not reboot into USB DFU"
                    : res.error.message;
                s.status_is_error = true;
            });
            return;
        }
        mutate_snapshot([](UiSnapshot& s) {
            s.status_message = "Headphones rebooting to USB DFU mode";
            s.status_is_error = false;
        });
    });
}

void CoreController::post_fetch_device_logs() {
    mutate_snapshot([](UiSnapshot& s) {
        s.device_logs_loading = true;
        s.device_logs_error.clear();
    });
    enqueue_task([this]() {
        if (worker_firmware_flavor_ != phon::FirmwareFlavor::Phon || !phon_client_) {
            mutate_snapshot([](UiSnapshot& s) {
                s.device_logs.clear();
                s.device_logs_loading = false;
                s.device_logs_error = "Connect a Phon headset to read logs";
            });
            return;
        }

        const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        const int64_t now_s = std::max<int64_t>(1, now_ms / 1000);
        const std::string now_str = format_epoch_ms_timestamp(now_ms);

        std::vector<DeviceLogEntry> entries;
        uint64_t next_id = 1;
        uint32_t seq_order = 0;
        std::string err_msg;

        auto crash_res = phon_client_->read_all_crash_dumps(3000);
        if (crash_res.ok()) {
            bool settings_dirty = false;
            std::optional<DesktopSettings> settings_to_save;
            {
                std::lock_guard<std::mutex> lk(settings_mutex_);
                for (const auto& slot : *crash_res.value) {
                    const std::string fp = make_crash_slot_fingerprint(slot);
                    const int64_t first_seen_s = upsert_crash_first_seen(settings_, fp, now_s, settings_dirty);
                    const int64_t first_seen_ms = first_seen_s * 1000;

                    DeviceLogEntry e{};
                    e.id = next_id++;
                    e.kind = DeviceLogKind::Crash;
                    e.captured_epoch_ms = first_seen_ms;
                    e.first_seen_epoch_s = first_seen_s;
                    e.captured_at = "First seen " + format_epoch_ms_timestamp(first_seen_ms);
                    e.fingerprint = fp;
                    e.uptime_ms = slot.uptime_ms;
                    e.sort_order = seq_order++;
                    e.bank = slot.bank;
                    e.crc_valid = slot.crc_valid;
                    e.summary = "Crash slot #" + std::to_string(slot.slot_index) +
                                " · " + (slot.reason.empty() ? std::string("Reset") : slot.reason) +
                                " · Bank " + std::to_string(slot.bank) +
                                " · +" + format_uptime_short(slot.uptime_ms);
                    e.full_text = slot.formatted;
                    entries.push_back(std::move(e));
                }
                if (settings_dirty) {
                    settings_to_save = settings_;
                }
            }
            if (settings_to_save.has_value()) {
                save_desktop_settings_to_disk(*settings_to_save);
            }
        } else {
            err_msg = crash_res.error.message;
        }

        auto log_res = phon_client_->read_device_logs(3000);
        if (log_res.ok()) {
            std::istringstream iss(*log_res.value);
            std::string line;
            while (std::getline(iss, line)) {
                if (!line.empty() && line.back() == '\r') {
                    line.pop_back();
                }
                const std::string trimmed = trim_copy(line);
                if (trimmed.empty()) {
                    continue;
                }
                DeviceLogEntry e{};
                e.id = next_id++;
                e.kind = DeviceLogKind::Runtime;
                e.captured_epoch_ms = now_ms;
                e.captured_at = now_str;
                e.uptime_ms = parse_uptime_prefix_ms(trimmed);
                e.sort_order = seq_order++;
                e.summary = trimmed;
                e.full_text = trimmed;
                entries.push_back(std::move(e));
            }
        } else if (err_msg.empty()) {
            err_msg = log_res.error.message;
        }

        const bool failed_both = !crash_res.ok() && !log_res.ok();
        mutate_snapshot([&](UiSnapshot& s) {
            s.device_logs = std::move(entries);
            s.device_logs_loading = false;
            s.device_logs_error = failed_both ? err_msg : std::string{};
            if (!failed_both) {
                s.status_message = "Loaded " + std::to_string(s.device_logs.size()) + " device log entries";
                s.status_is_error = false;
            }
        });
    });
}

void CoreController::post_export_device_logs(std::string output_path) {
    const auto logs = snapshot()->device_logs;
    if (logs.empty()) {
        mutate_snapshot([](UiSnapshot& s) {
            s.status_message = "No device logs loaded to export";
            s.status_is_error = true;
        });
        return;
    }
    enqueue_task([this, logs, output_path = std::move(output_path)]() {
        std::filesystem::path target = output_path.empty()
            ? (std::filesystem::current_path() / "phon_device_logs.txt")
            : std::filesystem::path(output_path);
        std::error_code ec;
        if (target.has_parent_path()) {
            std::filesystem::create_directories(target.parent_path(), ec);
        }
        std::ofstream ofs(target, std::ios::binary | std::ios::trunc);
        if (!ofs) {
            mutate_snapshot([](UiSnapshot& s) {
                s.status_message = "Could not export device logs";
                s.status_is_error = true;
            });
            return;
        }
        for (const auto& entry : logs) {
            ofs << "[" << entry.captured_at << "] "
                << (entry.kind == DeviceLogKind::Crash ? "[CRASH] " : "[LOG] ")
                << entry.full_text << "\n";
        }
        ofs.flush();
        mutate_snapshot([p = target.filename().string()](UiSnapshot& s) {
            s.last_logs_exported_path = p;
            s.status_message = "Exported device logs: " + p;
            s.status_is_error = false;
        });
    });
}

void CoreController::set_auto_update_checks_enabled(bool enabled) {
    auto_update_checks_enabled_.store(enabled, std::memory_order_release);
}

void CoreController::post_check_for_updates(bool manual) {
    mutate_snapshot([](UiSnapshot& s) {
        s.update_check_in_progress = true;
        s.update_banner_dismissed = false;
    });
    enqueue_task([this, manual]() {
        worker_run_github_update_check(manual);
    });
}

void CoreController::post_set_update_check_interval(UpdateCheckInterval interval) {
    DesktopSettings copy{};
    {
        std::lock_guard<std::mutex> lk(settings_mutex_);
        settings_.update_check_interval = interval;
        copy = settings_;
    }
    mutate_snapshot([interval](UiSnapshot& s) {
        s.update_check_interval = interval;
        s.status_message = std::string("Update checks set to ") + update_interval_label(interval);
        s.status_is_error = false;
    });
    enqueue_task([copy = std::move(copy)]() {
        save_desktop_settings_to_disk(copy);
    });
}

void CoreController::post_skip_update_tags(std::string app_tag, std::string fw_tag) {
    DesktopSettings copy{};
    {
        std::lock_guard<std::mutex> lk(settings_mutex_);
        settings_.skipped_app_tag = app_tag;
        settings_.skipped_fw_tag = fw_tag;
        copy = settings_;
    }
    mutate_snapshot([&app_tag, &fw_tag](UiSnapshot& s) {
        s.skipped_app_tag = app_tag;
        s.skipped_fw_tag = fw_tag;
        s.update_banner_dismissed = true;
    });
    enqueue_task([copy = std::move(copy)]() {
        save_desktop_settings_to_disk(copy);
    });
}

void CoreController::post_dismiss_update_banner() {
    mutate_snapshot([](UiSnapshot& s) {
        s.update_banner_dismissed = true;
    });
}

void CoreController::post_load_phonota_bytes(
    std::vector<uint8_t> bytes,
    std::string filename,
    bool auto_install) {
    enqueue_task([this, bytes = std::move(bytes), filename = std::move(filename), auto_install]() mutable {
        worker_inspect_firmware_bytes(std::move(bytes), std::move(filename), false);
        if (auto_install && worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && worker_ufw_valid_for_phon_) {
            post_execute_ota();
        }
    });
}

void CoreController::post_install_github_firmware_update(
    std::string asset_download_url,
    std::string sha256sums_url,
    std::string asset_name) {
    mutate_snapshot([](UiSnapshot& s) {
        s.update_downloading_fw = true;
        s.status_message = "Downloading & verifying firmware update...";
        s.status_is_error = false;
    });
    enqueue_task([this, asset_download_url = std::move(asset_download_url),
                  sha256sums_url = std::move(sha256sums_url),
                  asset_name = std::move(asset_name)]() {
        GitHubReleaseChecker checker;
        auto dl = checker.download_and_verify_firmware(asset_download_url, sha256sums_url, asset_name);
        if (!dl.ok()) {
            mutate_snapshot([&dl](UiSnapshot& s) {
                s.update_downloading_fw = false;
                s.status_message = dl.error.message.empty()
                    ? "Firmware verification failed — update aborted"
                    : dl.error.message;
                s.status_is_error = true;
            });
            return;
        }
        worker_inspect_firmware_bytes(std::move(*dl.value), asset_name, false);
        mutate_snapshot([](UiSnapshot& s) {
            s.update_downloading_fw = false;
        });
        if (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon && worker_ufw_valid_for_phon_) {
            post_execute_ota();
        }
    });
}

void CoreController::worker_run_github_update_check(bool manual) {
    DesktopSettings cfg_copy{};
    {
        std::lock_guard<std::mutex> lk(settings_mutex_);
        cfg_copy = settings_;
    }

    const int64_t now_s = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();

    if (!manual) {
        if (!auto_update_checks_enabled_.load(std::memory_order_acquire)) {
            mutate_snapshot([](UiSnapshot& s) { s.update_check_in_progress = false; });
            return;
        }
        if (cfg_copy.update_check_interval == UpdateCheckInterval::Off ||
            cfg_copy.update_check_interval == UpdateCheckInterval::ManualOnly) {
            mutate_snapshot([](UiSnapshot& s) { s.update_check_in_progress = false; });
            return;
        }
        if (cfg_copy.last_update_check_epoch_s > 0) {
            const int64_t elapsed = now_s - cfg_copy.last_update_check_epoch_s;
            if (cfg_copy.update_check_interval == UpdateCheckInterval::Daily && elapsed < 86400) {
                mutate_snapshot([](UiSnapshot& s) { s.update_check_in_progress = false; });
                return;
            }
            if (cfg_copy.update_check_interval == UpdateCheckInterval::Weekly && elapsed < 604800) {
                mutate_snapshot([](UiSnapshot& s) { s.update_check_in_progress = false; });
                return;
            }
        }
    }

    const auto snap_now = snapshot();
    const bool phon_connected =
        (worker_firmware_flavor_ == phon::FirmwareFlavor::Phon) &&
        phon_client_ && phon_client_->is_connected();
    std::string fw_ver;
    bool fw_is_rel = false;
    std::string fw_model_prefix;
    if (phon_connected) {
        if (snap_now->phon_has_build_info) {
            const auto& bi = snap_now->phon_build_info;
            fw_is_rel = bi.is_release;
            fw_ver = bi.is_release && !bi.version_string.empty()
                ? bi.version_string
                : (std::to_string(bi.major) + "." + std::to_string(bi.minor) + "." + std::to_string(bi.patch));
        } else {
            fw_ver = snap_now->device_state.firmware_version;
        }
        const phon::ModelId model_id = snap_now->phon_capabilities
            ? static_cast<phon::ModelId>(snap_now->phon_capabilities->model_id)
            : snap_now->device_profile.model_id;
        std::string slug;
        if (snap_now->phon_has_build_info && !snap_now->phon_build_info.model_name.empty()) {
            slug = resolve_phon_ota_board_slug(model_id, snap_now->phon_build_info.model_name);
        } else {
            slug = resolve_phon_ota_board_slug(model_id, snap_now->device_state.bluetooth_name);
            if (slug.empty() && !snap_now->device_profile.display_name.empty() &&
                snap_now->device_profile.model_id != phon::ModelId::Unknown) {
                slug = resolve_phon_ota_board_slug(
                    snap_now->device_profile.model_id, snap_now->device_profile.display_name);
            }
        }
        if (!slug.empty()) {
            fw_model_prefix = "phon-" + slug + "-";
        }
    }

    GitHubReleaseChecker checker;
    UpdateCheckSummary sum = checker.check_for_updates(
        OPENHAYLOU_DESKTOP_VERSION,
        phon_connected,
        fw_ver,
        fw_is_rel,
        fw_model_prefix);

    if (sum.ok) {
        std::lock_guard<std::mutex> lk(settings_mutex_);
        settings_.last_update_check_epoch_s = sum.checked_epoch_s;
        cfg_copy = settings_;
        save_desktop_settings_to_disk(cfg_copy);
    }

    const bool matches_skipped =
        (!sum.app_update.available && !sum.fw_update.available) ||
        (sum.app_update.tag_name == cfg_copy.skipped_app_tag &&
         sum.fw_update.tag_name == cfg_copy.skipped_fw_tag);

    mutate_snapshot([&](UiSnapshot& s) {
        s.update_check_in_progress = false;
        s.update_summary = sum;
        if (sum.ok) {
            s.last_update_check_epoch_s = sum.checked_epoch_s;
        }
        if (manual) {
            s.update_banner_dismissed = false;
            if (!sum.ok) {
                s.status_message = sum.error_message.empty() ? "Could not check for updates" : sum.error_message;
                s.status_is_error = true;
            } else if (sum.app_update.available || sum.fw_update.available) {
                s.status_message = "Update available";
                s.status_is_error = false;
            } else {
                s.status_message = "Everything is up to date";
                s.status_is_error = false;
            }
        } else if (matches_skipped) {
            s.update_banner_dismissed = true;
        } else {
            s.update_banner_dismissed = false;
        }
    });
}

DesktopSettings CoreController::load_desktop_settings_from_disk() {
    DesktopSettings out{};
    const auto file = pro_eq_cache_dir().parent_path() / "settings.ini";
    std::ifstream ifs(file, std::ios::binary);
    if (!ifs) {
        return out;
    }
    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const size_t eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string key = trim_copy(std::string_view(line).substr(0, eq));
        const std::string val = trim_copy(std::string_view(line).substr(eq + 1));
        if (key == "auto_reconnect_last_device") {
            out.auto_reconnect_last_device = (val != "0" && val != "false" && val != "False");
        } else if (key == "last_device_token") {
            if (val.find(':') == std::string::npos && val.find('-') == std::string::npos) {
                out.last_device.last_device_token = val;
            }
        } else if (key == "last_device_name") {
            out.last_device.last_device_name = platform::sanitize_device_label(val, "");
        } else if (key == "last_device_flavor") {
            out.last_device.last_device_flavor =
                (val == "phon") ? phon::FirmwareFlavor::Phon : phon::FirmwareFlavor::OpenHaylou;
        } else if (key == "last_device_transport") {
            if (val == "ble_gatt") {
                out.last_device.last_device_transport = LastDeviceTransport::BleGatt;
            } else if (val == "classic_rfcomm") {
                out.last_device.last_device_transport = LastDeviceTransport::ClassicRfcomm;
            } else {
                out.last_device.last_device_transport = LastDeviceTransport::Unknown;
            }
        } else if (key == "dismissed_crash_fingerprint") {
            out.dismissed_crash_fingerprint = val;
        } else if (key == "update_check_interval") {
            out.update_check_interval = parse_update_interval_key(val);
        } else if (key == "last_update_check_epoch_s") {
            out.last_update_check_epoch_s = std::strtoll(val.c_str(), nullptr, 10);
        } else if (key == "skipped_app_tag") {
            out.skipped_app_tag = val;
        } else if (key == "skipped_fw_tag") {
            out.skipped_fw_tag = val;
        } else if (key == "crash_first_seen") {
            const size_t comma = val.find(',');
            if (comma != std::string::npos) {
                const std::string epoch_str = trim_copy(std::string_view(val).substr(0, comma));
                const std::string fp = trim_copy(std::string_view(val).substr(comma + 1));
                char* endp = nullptr;
                const int64_t epoch_s = std::strtoll(epoch_str.c_str(), &endp, 10);
                if (endp != epoch_str.c_str() && *endp == '\0' && epoch_s > 0 && !fp.empty()) {
                    auto it = std::find_if(
                        out.crash_first_seen.begin(),
                        out.crash_first_seen.end(),
                        [&fp](const CrashFirstSeenEntry& item) { return item.fingerprint == fp; });
                    if (it == out.crash_first_seen.end()) {
                        out.crash_first_seen.push_back(CrashFirstSeenEntry{fp, epoch_s});
                    } else if (epoch_s < it->first_seen_epoch_s) {
                        it->first_seen_epoch_s = epoch_s;
                    }
                }
            }
        }
    }
    while (out.crash_first_seen.size() > DesktopSettings::kMaxCrashFirstSeenEntries) {
        auto oldest = std::min_element(
            out.crash_first_seen.begin(),
            out.crash_first_seen.end(),
            [](const CrashFirstSeenEntry& a, const CrashFirstSeenEntry& b) {
                return a.first_seen_epoch_s < b.first_seen_epoch_s;
            });
        out.crash_first_seen.erase(oldest);
    }
    return out;
}

void CoreController::save_desktop_settings_to_disk(const DesktopSettings& settings) {
    std::error_code ec;
    const auto dir = pro_eq_cache_dir().parent_path();
    std::filesystem::create_directories(dir, ec);
    const auto file = dir / "settings.ini";
    const auto tmp = dir / "settings.ini.tmp";
    std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        return;
    }
    auto sanitize_val = [](std::string s) {
        std::replace(s.begin(), s.end(), '\n', ' ');
        std::replace(s.begin(), s.end(), '\r', ' ');
        return s;
    };
    auto transport_key = [](LastDeviceTransport t) -> const char* {
        switch (t) {
            case LastDeviceTransport::ClassicRfcomm: return "classic_rfcomm";
            case LastDeviceTransport::BleGatt:       return "ble_gatt";
            case LastDeviceTransport::Unknown:       return "unknown";
        }
        return "unknown";
    };
    const std::string clean_last_name = settings.last_device.last_device_name.empty()
        ? std::string{}
        : platform::sanitize_device_label(settings.last_device.last_device_name, "Haylou Headphones");
    ofs << "auto_reconnect_last_device=" << (settings.auto_reconnect_last_device ? "1" : "0") << "\n"
        << "last_device_token=" << sanitize_val(settings.last_device.last_device_token) << "\n"
        << "last_device_name=" << sanitize_val(clean_last_name) << "\n"
        << "last_device_flavor="
        << (settings.last_device.last_device_flavor == phon::FirmwareFlavor::Phon ? "phon" : "openhaylou") << "\n"
        << "last_device_transport=" << transport_key(settings.last_device.last_device_transport) << "\n"
        << "dismissed_crash_fingerprint=" << sanitize_val(settings.dismissed_crash_fingerprint) << "\n"
        << "update_check_interval=" << update_interval_key(settings.update_check_interval) << "\n"
        << "last_update_check_epoch_s=" << settings.last_update_check_epoch_s << "\n"
        << "skipped_app_tag=" << sanitize_val(settings.skipped_app_tag) << "\n"
        << "skipped_fw_tag=" << sanitize_val(settings.skipped_fw_tag) << "\n";
    for (size_t i = 0; i < settings.crash_first_seen.size() && i < DesktopSettings::kMaxCrashFirstSeenEntries; ++i) {
        const auto& entry = settings.crash_first_seen[i];
        if (!entry.fingerprint.empty() && entry.first_seen_epoch_s > 0) {
            ofs << "crash_first_seen=" << entry.first_seen_epoch_s << ","
                << sanitize_val(entry.fingerprint) << "\n";
        }
    }
    ofs.close();
    std::filesystem::rename(tmp, file, ec);
}

} // namespace openhaylou::desktop
