/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include "platform/platform_bridge.hpp"
#include "ui/theme.hpp"

#include <cairo.h>
#include <string>
#include <string_view>

namespace openhaylou::desktop::ui {

enum class FontRole {
    SansRegular,   // weight 400
    SansMedium,    // weight 500
    SansSemibold,  // weight 600 (wordmark / primary stat figure only)
    MonoRegular,   // weight 400
    MonoMedium,    // weight 500
};

struct TextStyle {
    FontRole role = FontRole::SansRegular;
    double size_px = 14.0;
    bool tabular_nums = false;
    double letter_spacing_px = 0.0; // >= 0 for small text, subtle negative only >= 40px
};

struct TextMetrics {
    double width = 0.0;
    double ascent = 0.0;
    double descent = 0.0;
    double height = 0.0;
};

class TextEngine {
public:
    TextEngine();
    ~TextEngine();

    TextEngine(const TextEngine&) = delete;
    TextEngine& operator=(const TextEngine&) = delete;

    bool initialize(const platform::FontPaths& candidates);

    TextMetrics measure(std::string_view utf8, const TextStyle& style) const;

    // Draws UTF-8 text where (x, baseline_y) is the typographic baseline origin.
    void draw(
        cairo_t* cr,
        std::string_view utf8,
        double x,
        double baseline_y,
        const TextStyle& style,
        const Color& color) const;

    // Convenience helper centering text vertically inside [top_y, top_y + box_h].
    void draw_in_row(
        cairo_t* cr,
        std::string_view utf8,
        double x,
        double top_y,
        double box_h,
        const TextStyle& style,
        const Color& color) const;

    // Draws right-aligned text ending at `right_x`, vertically centered in [top_y, top_y + box_h].
    void draw_right_in_row(
        cairo_t* cr,
        std::string_view utf8,
        double right_x,
        double top_y,
        double box_h,
        const TextStyle& style,
        const Color& color) const;

    // Truncates with clean ellipsis "..." if wider than `max_width`.
    std::string ellipsize(std::string_view utf8, const TextStyle& style, double max_width) const;

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace openhaylou::desktop::ui
