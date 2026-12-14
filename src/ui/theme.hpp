/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include <cairo.h>
#include <cstdint>

namespace openhaylou::desktop::ui {

enum class ThemeMode {
    Dark,
    Light,
};

struct Color {
    double r = 0.0;
    double g = 0.0;
    double b = 0.0;
    double a = 1.0;

    static constexpr Color hex(uint32_t rgb, double alpha = 1.0) {
        return {
            static_cast<double>((rgb >> 16) & 0xFF) / 255.0,
            static_cast<double>((rgb >> 8) & 0xFF) / 255.0,
            static_cast<double>(rgb & 0xFF) / 255.0,
            alpha
        };
    }

    constexpr Color with_alpha(double alpha) const {
        return {r, g, b, alpha};
    }
};

inline void set_source(cairo_t* cr, const Color& c) {
    cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
}

// Airy 4px-grid consumer layout tokens (nested radii: 16px card -> 10px control -> 6px badge)
struct LayoutMetrics {
    static constexpr double kSidebarWidth   = 232.0;
    static constexpr double kTopbarHeight   = 64.0;
    static constexpr double kPagePadding    = 28.0;
    static constexpr double kSectionGap     = 20.0;
    static constexpr double kCardPadding    = 24.0;
    static constexpr double kCompactPadding = 16.0;
    static constexpr double kNavRowHeight   = 40.0;
    static constexpr double kNavRowGap      = 4.0;
    static constexpr double kControlHeight  = 36.0;
    static constexpr double kCardRadius     = 16.0;
    static constexpr double kControlRadius  = 10.0;
    static constexpr double kBadgeRadius    = 6.0;
    static constexpr double kStatusDotRadius = 3.5;
};

struct ThemePalette {
    ThemeMode mode = ThemeMode::Dark;

    Color bg_sidebar;
    Color bg_page;
    Color bg_card;
    Color bg_raised;
    Color bg_hover;
    Color hairline;

    Color text_primary;
    Color text_secondary;
    Color text_muted;

    Color accent;
    Color accent_fg;
    Color accent_subtle;

    Color positive;
    Color warning;
    Color danger;

    // Quiet secondary data-series tones for multi-layer PEQ canvas
    Color layer_base;
    Color layer_autoeq;
    Color layer_emulation;
};

inline ThemePalette make_palette(ThemeMode mode) {
    ThemePalette p;
    p.mode = mode;
    if (mode == ThemeMode::Dark) {
        p.bg_sidebar     = Color::hex(0x111113);
        p.bg_page        = Color::hex(0x161618);
        p.bg_card        = Color::hex(0x1E1E21);
        p.bg_raised      = Color::hex(0x27272B);
        p.bg_hover       = Color::hex(0x313136);
        p.hairline       = Color::hex(0xF4F4F5, 0.08);

        p.text_primary   = Color::hex(0xF4F4F5);
        p.text_secondary = Color::hex(0xA1A1AA);
        p.text_muted     = Color::hex(0x82828C);

        p.accent         = Color::hex(0xE59934);
        p.accent_fg      = Color::hex(0x161618);
        p.accent_subtle  = Color::hex(0xE59934, 0.14);

        p.positive       = Color::hex(0x4CC38A);
        p.warning        = Color::hex(0xE59934);
        p.danger         = Color::hex(0xE5484D);

        p.layer_base      = Color::hex(0xA1A1AA);
        p.layer_autoeq    = Color::hex(0x52B788);
        p.layer_emulation = Color::hex(0x6BA3D6);
    } else {
        p.bg_sidebar     = Color::hex(0xF4F3F1);
        p.bg_page        = Color::hex(0xFAF9F7);
        p.bg_card        = Color::hex(0xFFFFFF);
        p.bg_raised      = Color::hex(0xF1F0EE);
        p.bg_hover       = Color::hex(0xE6E4E0);
        p.hairline       = Color::hex(0x18181B, 0.08);

        p.text_primary   = Color::hex(0x18181B);
        p.text_secondary = Color::hex(0x52525B);
        p.text_muted     = Color::hex(0x71717A);

        p.accent         = Color::hex(0xC26A1B);
        p.accent_fg      = Color::hex(0xFFFFFF);
        p.accent_subtle  = Color::hex(0xC26A1B, 0.10);

        p.positive       = Color::hex(0x16A34A);
        p.warning        = Color::hex(0xC26A1B);
        p.danger         = Color::hex(0xDC2626);

        p.layer_base      = Color::hex(0x71717A);
        p.layer_autoeq    = Color::hex(0x16A34A);
        p.layer_emulation = Color::hex(0x2B6CB0);
    }
    return p;
}

} // namespace openhaylou::desktop::ui
