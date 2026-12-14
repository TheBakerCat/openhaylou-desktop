/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include "dsp/eq_response.hpp"
#include "phon/crash_report.hpp"
#include "phon/phon_gatt.hpp"
#include "phon/peq_studio.hpp"
#include "phon/ufw.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace openhaylou::desktop::dsp {

enum class PeqLayerKind : uint8_t {
    Base = 0,
    User = 1,
    AutoEq = 2,
    Emulation = 3,
};

inline constexpr size_t kPeqLayerCount = 4;
inline constexpr size_t kStockBaseBandCount = 10;
inline constexpr float kStockBaseGlobalGainDb = 0.0f;

struct StockBaseBandSpec {
    phon::PhonFilterType type;
    float frequency_hz;
    float q;
    float gain_db;
};

// Verbatim stock v1.0.3.0 mode 5 (Custom EQ base, 0.00 dB global gain),
// firmware-owned in hardware slots 54..63 (read-only, excluded from 0x14 user payload).
inline constexpr std::array<StockBaseBandSpec, kStockBaseBandCount> kStockBaseProfile = {{
    {phon::PhonFilterType::HighPass,  30.0f,    0.70f,  0.0f},
    {phon::PhonFilterType::LowShelf,  130.0f,   1.50f,  2.0f},
    {phon::PhonFilterType::Peaking,   130.0f,   0.45f, -5.5f},
    {phon::PhonFilterType::Peaking,   265.0f,   0.70f, -5.5f},
    {phon::PhonFilterType::Peaking,   700.0f,   1.00f, -2.0f},
    {phon::PhonFilterType::Peaking,   1100.0f,  1.10f, -2.5f},
    {phon::PhonFilterType::Peaking,   2500.0f,  2.20f, -2.0f},
    {phon::PhonFilterType::Peaking,   6200.0f,  3.00f, -8.0f},
    {phon::PhonFilterType::Peaking,   8000.0f,  4.00f, -1.5f},
    {phon::PhonFilterType::Peaking,   10000.0f, 4.00f, -5.0f},
}};

inline const char* peq_layer_name(PeqLayerKind kind) noexcept {
    switch (kind) {
        case PeqLayerKind::Base:      return "Base";
        case PeqLayerKind::User:      return "User";
        case PeqLayerKind::AutoEq:    return "AutoEQ";
        case PeqLayerKind::Emulation: return "Emulation";
    }
    return "User";
}

struct ProPeqBand {
    uint32_t id = 0;
    PeqLayerKind layer = PeqLayerKind::User;
    bool enabled = true;
    phon::PhonFilterType type = phon::PhonFilterType::Peaking;
    float frequency_hz = 1000.0f;
    float q = 1.41f;
    float gain_db = 0.0f;
};

struct PeqLayerMeta {
    PeqLayerKind kind = PeqLayerKind::User;
    bool enabled = true;
    std::string label;
};

struct PeqStudioState {
    std::array<PeqLayerMeta, kPeqLayerCount> layers = {{
        {PeqLayerKind::Base, true, "Base"},
        {PeqLayerKind::User, true, "User"},
        {PeqLayerKind::AutoEq, true, "AutoEQ"},
        {PeqLayerKind::Emulation, true, "Emulation"},
    }};
    std::vector<ProPeqBand> bands;
    std::vector<ProPeqBand> saved_flash_bands;
    uint32_t next_band_id = 1;

    bool auto_preamp_enabled = true;
    float manual_preamp_db = 0.0f;
    float effective_preamp_db = 0.0f;
    bool global_bypass = false;
    std::optional<uint32_t> solo_band_id;
    std::optional<uint32_t> selected_band_id;
    PeqLayerKind active_edit_layer = PeqLayerKind::User;
    std::string active_autoeq_name;
    std::string active_emulation_name;
    bool ram_dirty = false;

    [[nodiscard]] size_t max_editable_bands() const noexcept {
        return is_layer_enabled(PeqLayerKind::Base)
            ? (kMaxProPeqBands - kStockBaseBandCount)
            : kMaxProPeqBands;
    }

    [[nodiscard]] size_t editable_band_count() const noexcept {
        size_t count = 0;
        for (const auto& b : bands) {
            if (b.layer != PeqLayerKind::Base) {
                ++count;
            }
        }
        return count;
    }

    [[nodiscard]] size_t total_band_count() const noexcept {
        return editable_band_count() + (is_layer_enabled(PeqLayerKind::Base) ? kStockBaseBandCount : 0u);
    }

    [[nodiscard]] size_t layer_band_count(PeqLayerKind kind) const noexcept {
        if (kind == PeqLayerKind::Base) {
            return kStockBaseBandCount;
        }
        size_t count = 0;
        for (const auto& b : bands) {
            if (b.layer == kind) {
                ++count;
            }
        }
        return count;
    }

    [[nodiscard]] bool is_layer_enabled(PeqLayerKind kind) const noexcept {
        const size_t idx = static_cast<size_t>(kind);
        return idx < layers.size() ? layers[idx].enabled : true;
    }

    [[nodiscard]] std::vector<phon::PhonPeqBand> flatten_hw_bands(
        std::optional<uint8_t>* out_solo_slot = nullptr) const {
        if (out_solo_slot) {
            out_solo_slot->reset();
        }
        std::vector<phon::PhonPeqBand> out;
        if (global_bypass) {
            return out;
        }
        const size_t cap = max_editable_bands();
        out.reserve(std::min(bands.size(), cap));
        uint8_t idx = 0;
        for (const auto& b : bands) {
            if (idx >= cap) {
                break;
            }
            if (b.layer == PeqLayerKind::Base) {
                continue;
            }
            if (!b.enabled || !is_layer_enabled(b.layer)) {
                continue;
            }
            if (out_solo_slot && solo_band_id.has_value() && b.id == *solo_band_id) {
                *out_solo_slot = idx;
            }
            phon::PhonPeqBand hw{};
            hw.index = idx++;
            hw.channel_mask = 3;
            hw.enabled = true;
            hw.type = b.type;
            hw.frequency_hz = std::clamp(b.frequency_hz, 20.0f, 20000.0f);
            hw.q = std::clamp(b.q, 0.1f, 24.0f);
            hw.gain_db = std::clamp(b.gain_db, -15.0f, 15.0f);
            hw.layer = static_cast<uint8_t>(b.layer);
            out.push_back(hw);
        }
        return out;
    }

    [[nodiscard]] std::vector<phon::PhonPeqBand> flatten_active_bands() const {
        std::vector<phon::PhonPeqBand> out;
        if (global_bypass) {
            return out;
        }
        const size_t cap = max_editable_bands();
        out.reserve(std::min(bands.size(), cap));
        uint8_t idx = 0;
        for (const auto& b : bands) {
            if (idx >= cap) {
                break;
            }
            if (b.layer == PeqLayerKind::Base) {
                continue;
            }
            if (!b.enabled || !is_layer_enabled(b.layer)) {
                continue;
            }
            if (solo_band_id.has_value() && b.id != *solo_band_id) {
                continue;
            }
            phon::PhonPeqBand hw{};
            hw.index = idx++;
            hw.channel_mask = 3;
            hw.enabled = true;
            hw.type = b.type;
            hw.frequency_hz = std::clamp(b.frequency_hz, 20.0f, 20000.0f);
            hw.q = std::clamp(b.q, 0.1f, 24.0f);
            hw.gain_db = std::clamp(b.gain_db, -15.0f, 15.0f);
            hw.layer = static_cast<uint8_t>(b.layer);
            out.push_back(hw);
        }
        return out;
    }

    void recompute_preamp() {
        if (global_bypass) {
            effective_preamp_db = 0.0f;
            return;
        }
        if (auto_preamp_enabled) {
            const auto flat = flatten_active_bands();
            effective_preamp_db = phon::compute_auto_preamp_db(flat);
        } else {
            effective_preamp_db = std::clamp(manual_preamp_db, -18.0f, 0.0f);
        }
    }
};

enum class Bs2bPreset : uint8_t {
    Off = 0,
    Default700 = 1,
    Cmoy = 2,
    JMeier = 3,
};

inline const char* bs2b_preset_label(Bs2bPreset preset) noexcept {
    switch (preset) {
        case Bs2bPreset::Off:        return "Off";
        case Bs2bPreset::Default700: return "Default 700 Hz";
        case Bs2bPreset::Cmoy:       return "CMoy";
        case Bs2bPreset::JMeier:     return "JMeier";
    }
    return "Off";
}

struct PsychoacousticsState {
    // C1: Fletcher-Munson equal-loudness compensation (ISO 226)
    bool fletcher_munson_enabled = false;
    uint8_t reference_spl_db = 80;       // 65..95 dB SPL
    uint8_t loudness_strength_pct = 55;  // 0..100 %

    // C2: BS2B Crossfeed + Mid/Side stereo stage
    Bs2bPreset bs2b_preset = Bs2bPreset::Off;
    uint8_t mid_side_width_pct = 100;    // 50..150 % (100% = neutral)

    // C3: Warm Tube even harmonics & Psycho-Bass sub-harmonic generator
    bool warm_tube_enabled = false;
    uint8_t warm_tube_drive_pct = 30;    // 0..100 %
    bool psycho_bass_enabled = false;
    uint8_t psycho_bass_blend_pct = 35;  // 0..100 %
    uint16_t psycho_bass_cutoff_hz = 90; // 60..140 Hz
};

// C4: Short 48 kHz Partitioned Stereo Convolver (`0x16`)
struct ConvolverState {
    bool enabled = false;
    uint8_t wet_pct = 100;          // 0..100 %
    int8_t gain_db_x10 = 0;         // -120..+60 (-12.0..+6.0 dB)
    uint8_t channels = 2;           // 1 or 2
    uint16_t loaded_taps = 0;       // 0..1024
    uint16_t max_taps = 1024;
    uint32_t sample_rate_hz = 48000;
    std::string loaded_ir_name;
};

// E1/E2/E3/F2: Extended Peripherals (`0x20`: PB00 Touch, PC02/PB04 LED, ICM-42607-P IMU, Auto-Sleep)
enum class LedIndicatorMode : uint8_t {
    OffSilent = 0,
    Minimal = 1,
    Standard = 2,
    ChargingOnly = 3,
};

inline const char* led_mode_label(LedIndicatorMode m) noexcept {
    switch (m) {
        case LedIndicatorMode::OffSilent:    return "Off (Silent)";
        case LedIndicatorMode::Minimal:      return "Minimal";
        case LedIndicatorMode::Standard:     return "Standard";
        case LedIndicatorMode::ChargingOnly: return "Charging only";
    }
    return "Off (Silent)";
}

struct PeripheralsConfigState {
    uint16_t idle_to_standby_sec = 60;
    uint16_t layflat_to_deep_sec = 1800;
    uint8_t wom_threshold_mg = 62;
    uint8_t gestures_mask = 0x0F;

    // PB00 Right-cup Touch Panel
    bool touch_enabled = true;
    bool palm_transparency_enabled = true;
    bool tap_enabled = true;
    bool palm_duck_media = true;
    uint16_t palm_hold_ms = 250;
    uint8_t palm_duck_pct = 70;

    // PC02 White + PC03 Red LED (Standard mode with both channels enabled by default)
    LedIndicatorMode led_mode = LedIndicatorMode::Standard;
    uint8_t led_brightness_pct = 40;
    bool led_red_enabled = true;
    bool led_white_enabled = true;

    // ICM-42607-P IMU & Auto-Off
    bool imu_wear_enabled = true;
    bool imu_wear_pause = true;
    bool imu_wear_anc = true;
    bool imu_head_shake_stc_gate = true;
    uint8_t auto_off_minutes = 30;
};

// Auto-heal LED color mask & brightness so non-silent modes never send blank LED config.
inline void heal_led_color_mask(PeripheralsConfigState& cfg) noexcept {
    if (cfg.led_mode != LedIndicatorMode::OffSilent) {
        if (!cfg.led_red_enabled && !cfg.led_white_enabled) {
            cfg.led_white_enabled = true;
            cfg.led_red_enabled = true;
        }
        if (cfg.led_brightness_pct == 0) {
            cfg.led_brightness_pct = 40;
        }
    }
}

enum class ConnectionSyncStatus : uint8_t {
    Disconnected = 0,
    Connecting = 1,
    Reconnecting = 2,
    Syncing = 3,
    Connected = 4,
    Demo = 5,
};

struct CrashDumpNotice {
    bool present = false;
    bool dismissed = false;
    bool crc_valid = false;
    uint32_t uptime_ms = 0;
    uint32_t active_bank_base = 0;
    std::string fingerprint;
    std::string summary;
    std::string formatted_report;
    std::string last_exported_path;
};

struct TargetEmulationPreset {
    const char* id;
    const char* name;
    const char* subtitle;
    std::vector<ProPeqBand> bands;
};

inline std::vector<TargetEmulationPreset> builtin_target_emulations() {
    auto mk = [](phon::PhonFilterType t, float f, float q, float g) {
        ProPeqBand b{};
        b.layer = PeqLayerKind::Emulation;
        b.enabled = true;
        b.type = t;
        b.frequency_hz = f;
        b.q = q;
        b.gain_db = g;
        return b;
    };
    return {
        {
            "harman_2018",
            "Harman Over-Ear 2018",
            "Controlled sub-bass shelf with balanced upper-mid presence",
            {
                mk(phon::PhonFilterType::LowShelf, 105.0f, 0.71f, 3.2f),
                mk(phon::PhonFilterType::Peaking, 220.0f, 1.10f, -1.8f),
                mk(phon::PhonFilterType::Peaking, 2900.0f, 1.40f, 2.4f),
                mk(phon::PhonFilterType::HighShelf, 9500.0f, 0.75f, 1.1f),
            },
        },
        {
            "studio_diffuse",
            "Studio Reference Diffuse",
            "Flat midband with restrained bass for analytical mixing",
            {
                mk(phon::PhonFilterType::LowShelf, 85.0f, 0.70f, -1.5f),
                mk(phon::PhonFilterType::Peaking, 340.0f, 1.20f, -1.0f),
                mk(phon::PhonFilterType::Peaking, 3600.0f, 1.80f, 1.5f),
                mk(phon::PhonFilterType::HighShelf, 11000.0f, 0.80f, 0.8f),
            },
        },
        {
            "warm_audiophile",
            "Warm Reference",
            "Gentle low-mid warmth and relaxed 6 kHz sibilance",
            {
                mk(phon::PhonFilterType::LowShelf, 120.0f, 0.65f, 2.5f),
                mk(phon::PhonFilterType::Peaking, 1800.0f, 1.10f, 0.8f),
                mk(phon::PhonFilterType::Peaking, 6200.0f, 2.40f, -2.6f),
                mk(phon::PhonFilterType::HighShelf, 12000.0f, 0.70f, -1.0f),
            },
        },
        {
            "vocal_monitor",
            "Vocal Monitor",
            "Intimate presence band with clean sub-bass roll-off",
            {
                mk(phon::PhonFilterType::HighPass, 35.0f, 0.71f, 0.0f),
                mk(phon::PhonFilterType::Peaking, 250.0f, 1.30f, -2.0f),
                mk(phon::PhonFilterType::Peaking, 2400.0f, 1.20f, 3.0f),
                mk(phon::PhonFilterType::Peaking, 5200.0f, 2.00f, 1.2f),
            },
        },
    };
}

inline PeqStudioState make_default_peq_studio_state() {
    PeqStudioState st;
    // Base (10) is firmware-owned (kStockBaseProfile, slots 54..63); default User layer starts flat/empty.
    st.active_edit_layer = PeqLayerKind::User;
    st.selected_band_id.reset();
    st.saved_flash_bands = st.bands;
    st.ram_dirty = false;
    st.recompute_preamp();
    return st;
}

struct AutoEqParseOutput {
    bool ok = false;
    std::string error;
    std::string preset_name;
    std::optional<float> preamp_db;
    std::vector<ProPeqBand> bands;
};

inline phon::PhonFilterType parse_autoeq_filter_token(std::string_view token) noexcept {
    if (token == "LSC" || token == "LS" || token == "LSQ" || token == "LowShelf" || token == "lowshelf") {
        return phon::PhonFilterType::LowShelf;
    }
    if (token == "HSC" || token == "HS" || token == "HSQ" || token == "HighShelf" || token == "highshelf") {
        return phon::PhonFilterType::HighShelf;
    }
    if (token == "LP" || token == "LPQ" || token == "LowPass" || token == "lowpass") {
        return phon::PhonFilterType::LowPass;
    }
    if (token == "HP" || token == "HPQ" || token == "HighPass" || token == "highpass") {
        return phon::PhonFilterType::HighPass;
    }
    if (token == "NO" || token == "Notch" || token == "notch") {
        return phon::PhonFilterType::Notch;
    }
    if (token == "BP" || token == "BandPass" || token == "bandpass") {
        return phon::PhonFilterType::BandPass;
    }
    if (token == "AP" || token == "AllPass" || token == "allpass") {
        return phon::PhonFilterType::AllPass;
    }
    return phon::PhonFilterType::Peaking;
}

// Delegates AutoEQ ParametricEQ `.txt` & JSON/Squiglink parsing directly to `core/` (`phon::parse_autoeq_preset`)
// so Desktop uses the exact same validation & <=64-band budget fitting as `core/`.
inline AutoEqParseOutput parse_autoeq_text(
    std::string_view raw,
    size_t max_bands = kMaxProPeqBands,
    PeqLayerKind target_layer = PeqLayerKind::AutoEq) {
    AutoEqParseOutput res;
    if (raw.empty() || max_bands == 0) {
        res.error = "Empty AutoEQ input";
        return res;
    }
    const uint8_t limit = static_cast<uint8_t>(std::min<size_t>(max_bands, phon::kPeqStudioMaxBands));
    const auto parsed = phon::parse_autoeq_preset(raw, limit);
    if (!parsed.ok()) {
        res.error = parsed.error.message.empty() ? "No valid AutoEQ filters parsed" : parsed.error.message;
        return res;
    }
    res.ok = true;
    res.preset_name = parsed.value->name;
    if (parsed.value->has_preamp) {
        res.preamp_db = parsed.value->preamp_db;
    }
    res.bands.reserve(parsed.value->bands.size());
    for (const auto& hw : parsed.value->bands) {
        ProPeqBand b{};
        b.layer = target_layer;
        b.enabled = hw.enabled;
        b.type = hw.type;
        b.frequency_hz = std::clamp(hw.frequency_hz, 20.0f, 20000.0f);
        b.q = std::clamp(hw.q, 0.1f, 24.0f);
        b.gain_db = std::clamp(hw.gain_db, -15.0f, 15.0f);
        res.bands.push_back(b);
    }
    return res;
}

inline CrashDumpNotice format_crash_dump_notice(const phon::PhonCrashDump& dump) {
    CrashDumpNotice notice{};
    if (!dump.present) {
        return notice;
    }
    notice.present = true;
    notice.dismissed = false;
    notice.crc_valid = dump.crc_valid;
    notice.uptime_ms = dump.uptime_ms;
    notice.active_bank_base = dump.active_bank_base;

    const double uptime_s = static_cast<double>(dump.uptime_ms) / 1000.0;
    std::ostringstream sum;
    sum << "Silent recovery log captured (uptime " << std::fixed << std::setprecision(1)
        << uptime_s << " s, " << (dump.crc_valid ? "CRC verified" : "partial") << ")";
    notice.summary = sum.str();
    notice.formatted_report = phon::format_crash_dump_report(dump, false);

    std::ostringstream fp_src;
    fp_src << "v1|" << (dump.crc_valid ? 1 : 0) << "|"
           << dump.active_bank_base << "|" << dump.uptime_ms << "|"
           << dump.reti << "|" << dump.rets << "|" << dump.psr << "|"
           << dump.last_log << "|" << notice.formatted_report;
    const std::string fp_bytes = fp_src.str();
    notice.fingerprint = phon::sha256_hex(std::span<const uint8_t>(
        reinterpret_cast<const uint8_t*>(fp_bytes.data()), fp_bytes.size()));
    return notice;
}

} // namespace openhaylou::desktop::dsp
