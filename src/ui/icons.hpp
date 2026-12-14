/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include "phon/device_registry.hpp"
#include "ui/theme.hpp"
#include <cairo.h>

namespace openhaylou::desktop::ui {

enum class IconId {
    SoundWave,
    StudioSliders,
    AncShield,
    ControlsTouch,
    DevicesLink,
    UpdateArrow,
    Headphones,
    Bluetooth,
    ThemeToggle,
    Refresh,
    RingBell,
    Check,
    Close,
    Lock,
    ChevronDown,
    Download,
    Logs,
};

// Crisp 16x16 (1.5px stroke, round cap/join) navigation and action icons.
void draw_icon(cairo_t* cr, IconId id, double x, double y, double size, const Color& color);

// Sculpted product silhouette matching the connected Haylou device's physical form factor
// (Over-Ear Headphone, True Wireless Earbuds + Case, Bone Conduction, or Open-Ear Clip/Hook).
void draw_device_illustration(
    cairo_t* cr,
    phon::DeviceFormFactor form_factor,
    double center_x,
    double center_y,
    double box_size,
    const ThemePalette& p);

} // namespace openhaylou::desktop::ui
