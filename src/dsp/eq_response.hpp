/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include "phon/phon_gatt.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace openhaylou::desktop::dsp {

inline constexpr size_t kS40BandCount = 10;
inline constexpr size_t kMaxProPeqBands = 64;

// Exact Haylou S40 10-band center frequencies (docs/PROTOCOL.md §Custom EQ and sound-market file,
// firmware haylou_apply_custom_eq_biquads @ 0x040109f8: Q = 0.7f peaking sections).
inline constexpr std::array<double, kS40BandCount> kS40BandFrequenciesHz = {
    31.0, 62.0, 125.0, 250.0, 500.0, 1000.0, 2000.0, 4000.0, 8000.0, 16000.0
};

inline constexpr std::array<const char*, kS40BandCount> kS40BandShortLabels = {
    "31", "62", "125", "250", "500", "1k", "2k", "4k", "8k", "16k"
};

inline constexpr double kS40FirmwareDefaultQ = 0.70;
inline constexpr double kPi = 3.14159265358979323846;

struct BiquadCoeffs {
    double b0 = 1.0;
    double b1 = 0.0;
    double b2 = 0.0;
    double a1 = 0.0;
    double a2 = 0.0;
};

// Audio EQ Cookbook biquad synthesis supporting all 8 RBJ filter types matching PhonFilterType.
inline BiquadCoeffs make_rbj_biquad(
    phon::PhonFilterType type,
    double freq_hz,
    double gain_db,
    double q = kS40FirmwareDefaultQ,
    double sample_rate_hz = 48000.0) {
    const double safe_q = std::clamp(q, 0.1, 24.0);
    if (freq_hz <= 5.0 || freq_hz >= sample_rate_hz * 0.495) {
        return {};
    }
    const bool gain_dependent =
        (type == phon::PhonFilterType::Peaking ||
         type == phon::PhonFilterType::LowShelf ||
         type == phon::PhonFilterType::HighShelf);
    if (gain_dependent && std::abs(gain_db) < 1e-4) {
        return {};
    }

    const double a = std::pow(10.0, gain_db / 40.0);
    const double w0 = 2.0 * kPi * freq_hz / sample_rate_hz;
    const double cos_w0 = std::cos(w0);
    const double sin_w0 = std::sin(w0);
    const double alpha = sin_w0 / (2.0 * safe_q);

    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a0 = 1.0, a1 = 0.0, a2 = 0.0;

    switch (type) {
        case phon::PhonFilterType::Peaking:
            b0 = 1.0 + alpha * a;
            b1 = -2.0 * cos_w0;
            b2 = 1.0 - alpha * a;
            a0 = 1.0 + alpha / a;
            a1 = -2.0 * cos_w0;
            a2 = 1.0 - alpha / a;
            break;
        case phon::PhonFilterType::LowShelf: {
            const double two_sqrt_a_alpha = 2.0 * std::sqrt(a) * alpha;
            b0 = a * ((a + 1.0) - (a - 1.0) * cos_w0 + two_sqrt_a_alpha);
            b1 = 2.0 * a * ((a - 1.0) - (a + 1.0) * cos_w0);
            b2 = a * ((a + 1.0) - (a - 1.0) * cos_w0 - two_sqrt_a_alpha);
            a0 = (a + 1.0) + (a - 1.0) * cos_w0 + two_sqrt_a_alpha;
            a1 = -2.0 * ((a - 1.0) + (a + 1.0) * cos_w0);
            a2 = (a + 1.0) + (a - 1.0) * cos_w0 - two_sqrt_a_alpha;
            break;
        }
        case phon::PhonFilterType::HighShelf: {
            const double two_sqrt_a_alpha = 2.0 * std::sqrt(a) * alpha;
            b0 = a * ((a + 1.0) + (a - 1.0) * cos_w0 + two_sqrt_a_alpha);
            b1 = -2.0 * a * ((a - 1.0) + (a + 1.0) * cos_w0);
            b2 = a * ((a + 1.0) + (a - 1.0) * cos_w0 - two_sqrt_a_alpha);
            a0 = (a + 1.0) - (a - 1.0) * cos_w0 + two_sqrt_a_alpha;
            a1 = 2.0 * ((a - 1.0) - (a + 1.0) * cos_w0);
            a2 = (a + 1.0) - (a - 1.0) * cos_w0 - two_sqrt_a_alpha;
            break;
        }
        case phon::PhonFilterType::LowPass:
            b0 = (1.0 - cos_w0) * 0.5;
            b1 = 1.0 - cos_w0;
            b2 = (1.0 - cos_w0) * 0.5;
            a0 = 1.0 + alpha;
            a1 = -2.0 * cos_w0;
            a2 = 1.0 - alpha;
            break;
        case phon::PhonFilterType::HighPass:
            b0 = (1.0 + cos_w0) * 0.5;
            b1 = -(1.0 + cos_w0);
            b2 = (1.0 + cos_w0) * 0.5;
            a0 = 1.0 + alpha;
            a1 = -2.0 * cos_w0;
            a2 = 1.0 - alpha;
            break;
        case phon::PhonFilterType::Notch:
            b0 = 1.0;
            b1 = -2.0 * cos_w0;
            b2 = 1.0;
            a0 = 1.0 + alpha;
            a1 = -2.0 * cos_w0;
            a2 = 1.0 - alpha;
            break;
        case phon::PhonFilterType::BandPass:
            b0 = alpha;
            b1 = 0.0;
            b2 = -alpha;
            a0 = 1.0 + alpha;
            a1 = -2.0 * cos_w0;
            a2 = 1.0 - alpha;
            break;
        case phon::PhonFilterType::AllPass:
            b0 = 1.0 - alpha;
            b1 = -2.0 * cos_w0;
            b2 = 1.0 + alpha;
            a0 = 1.0 + alpha;
            a1 = -2.0 * cos_w0;
            a2 = 1.0 - alpha;
            break;
    }

    if (std::abs(a0) < 1e-12) {
        return {};
    }
    return {b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

// Audio EQ Cookbook peaking EQ filter matching JieLi/Haylou IIR section synthesis.
inline BiquadCoeffs make_peaking_biquad(
    double freq_hz,
    double gain_db,
    double q = kS40FirmwareDefaultQ,
    double sample_rate_hz = 48000.0) {
    return make_rbj_biquad(phon::PhonFilterType::Peaking, freq_hz, gain_db, q, sample_rate_hz);
}

// Evaluates |H(e^{jw})|^2 of a biquad section at `probe_freq_hz` using exact z-domain trig identity.
inline double biquad_magnitude_squared(
    const BiquadCoeffs& c,
    double probe_freq_hz,
    double sample_rate_hz = 48000.0) {
    const double w = 2.0 * kPi * probe_freq_hz / sample_rate_hz;
    const double phi = std::sin(w * 0.5);
    const double phi2 = phi * phi;

    const double num =
        std::pow(c.b0 + c.b1 + c.b2, 2.0) -
        4.0 * (c.b0 * c.b1 + 4.0 * c.b0 * c.b2 + c.b1 * c.b2) * phi2 +
        16.0 * c.b0 * c.b2 * phi2 * phi2;

    const double den =
        std::pow(1.0 + c.a1 + c.a2, 2.0) -
        4.0 * (c.a1 + 4.0 * c.a2 + c.a1 * c.a2) * phi2 +
        16.0 * c.a2 * phi2 * phi2;

    if (den <= 1e-18) {
        return 1.0;
    }
    if (num <= 1e-18) {
        return 1e-12;
    }
    return num / den;
}

// Evaluates a single parametric band response in dB at `probe_freq_hz`.
inline double evaluate_single_peq_band_db(
    const phon::PhonPeqBand& band,
    double probe_freq_hz,
    double sample_rate_hz = 48000.0) {
    if (!band.enabled) {
        return 0.0;
    }
    const auto coeff = make_rbj_biquad(band.type, band.frequency_hz, band.gain_db, band.q, sample_rate_hz);
    return 10.0 * std::log10(std::max(1e-12, biquad_magnitude_squared(coeff, probe_freq_hz, sample_rate_hz)));
}

// Computes composite response of up to 64 parametric bands (optionally soloing one band index).
inline double evaluate_peq_bands_response_db(
    std::span<const phon::PhonPeqBand> bands,
    double probe_freq_hz,
    double preamp_db = 0.0,
    int solo_index = -1,
    double sample_rate_hz = 48000.0) {
    double total_mag2 = 1.0;
    for (size_t i = 0; i < bands.size() && i < kMaxProPeqBands; ++i) {
        if (solo_index >= 0 && static_cast<int>(i) != solo_index) {
            continue;
        }
        const auto& b = bands[i];
        if (!b.enabled) {
            continue;
        }
        const auto coeff = make_rbj_biquad(b.type, b.frequency_hz, b.gain_db, b.q, sample_rate_hz);
        total_mag2 *= biquad_magnitude_squared(coeff, probe_freq_hz, sample_rate_hz);
    }
    return preamp_db + 10.0 * std::log10(std::max(1e-12, total_mag2));
}

// Computes automatic headroom attenuation (<= 0 dB) so peak boost across 20 Hz..20 kHz stays <= 0 dBFS.
inline double compute_auto_preamp_db(
    std::span<const phon::PhonPeqBand> bands,
    double sample_rate_hz = 48000.0) {
    double max_db = 0.0;
    constexpr int kSteps = 128;
    const double log_min = std::log10(20.0);
    const double log_max = std::log10(20000.0);
    for (int i = 0; i <= kSteps; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(kSteps);
        const double freq = std::pow(10.0, log_min + t * (log_max - log_min));
        const double resp = evaluate_peq_bands_response_db(bands, freq, 0.0, -1, sample_rate_hz);
        if (resp > max_db) {
            max_db = resp;
        }
    }
    return max_db > 0.05 ? -std::min(24.0, std::round(max_db * 10.0) / 10.0) : 0.0;
}

// Computes composite 10-band EQ magnitude in dB across `20 Hz .. 20 kHz`.
inline double evaluate_10band_response_db(
    const std::array<double, kS40BandCount>& gains_db,
    double probe_freq_hz,
    double preamp_db = 0.0,
    double q = kS40FirmwareDefaultQ,
    double sample_rate_hz = 48000.0) {
    double total_mag2 = 1.0;
    for (size_t i = 0; i < kS40BandCount; ++i) {
        if (std::abs(gains_db[i]) < 1e-4) {
            continue;
        }
        const auto coeff = make_peaking_biquad(kS40BandFrequenciesHz[i], gains_db[i], q, sample_rate_hz);
        total_mag2 *= biquad_magnitude_squared(coeff, probe_freq_hz, sample_rate_hz);
    }
    return preamp_db + 10.0 * std::log10(total_mag2);
}

inline double freq_to_norm_x(double freq_hz, double min_hz = 20.0, double max_hz = 24000.0) {
    const double clamped = freq_hz < min_hz ? min_hz : (freq_hz > max_hz ? max_hz : freq_hz);
    return std::log10(clamped / min_hz) / std::log10(max_hz / min_hz);
}

inline double norm_x_to_freq(double norm_x, double min_hz = 20.0, double max_hz = 24000.0) {
    const double t = norm_x < 0.0 ? 0.0 : (norm_x > 1.0 ? 1.0 : norm_x);
    return min_hz * std::pow(max_hz / min_hz, t);
}

inline const char* filter_type_short_label(phon::PhonFilterType t) noexcept {
    switch (t) {
        case phon::PhonFilterType::Peaking:   return "Peak";
        case phon::PhonFilterType::LowShelf:  return "Low Shelf";
        case phon::PhonFilterType::HighShelf: return "High Shelf";
        case phon::PhonFilterType::LowPass:   return "Low Pass";
        case phon::PhonFilterType::HighPass:  return "High Pass";
        case phon::PhonFilterType::Notch:     return "Notch";
        case phon::PhonFilterType::BandPass:  return "Band Pass";
        case phon::PhonFilterType::AllPass:   return "All Pass";
    }
    return "Peak";
}

inline const char* filter_type_code(phon::PhonFilterType t) noexcept {
    switch (t) {
        case phon::PhonFilterType::Peaking:   return "PK";
        case phon::PhonFilterType::LowShelf:  return "LS";
        case phon::PhonFilterType::HighShelf: return "HS";
        case phon::PhonFilterType::LowPass:   return "LP";
        case phon::PhonFilterType::HighPass:  return "HP";
        case phon::PhonFilterType::Notch:     return "NO";
        case phon::PhonFilterType::BandPass:  return "BP";
        case phon::PhonFilterType::AllPass:   return "AP";
    }
    return "PK";
}

} // namespace openhaylou::desktop::dsp
