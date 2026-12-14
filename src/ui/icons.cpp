/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "ui/icons.hpp"

#include <cmath>
#include <initializer_list>

namespace openhaylou::desktop::ui {

namespace {
constexpr double kPi = 3.14159265358979323846;
}

void draw_icon(cairo_t* cr, IconId id, double x, double y, double size, const Color& color) {
    cairo_save(cr);
    cairo_translate(cr, x, y);
    const double s = size / 16.0;
    cairo_scale(cr, s, s);

    set_source(cr, color);
    cairo_set_line_width(cr, 1.5);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    switch (id) {
        case IconId::Headphones: {
            cairo_new_path(cr);
            cairo_arc(cr, 8.0, 8.5, 5.5, kPi, 2.0 * kPi);
            cairo_stroke(cr);
            cairo_move_to(cr, 2.5, 8.5);
            cairo_line_to(cr, 2.5, 12.0);
            cairo_arc(cr, 3.8, 12.0, 1.3, kPi, 0.0);
            cairo_line_to(cr, 5.1, 9.5);
            cairo_arc(cr, 3.8, 9.5, 1.3, 0.0, kPi);
            cairo_stroke(cr);
            cairo_move_to(cr, 13.5, 8.5);
            cairo_line_to(cr, 13.5, 12.0);
            cairo_arc_negative(cr, 12.2, 12.0, 1.3, 0.0, kPi);
            cairo_line_to(cr, 10.9, 9.5);
            cairo_arc_negative(cr, 12.2, 9.5, 1.3, kPi, 0.0);
            cairo_stroke(cr);
            break;
        }
        case IconId::SoundWave: {
            const double xs[4] = {3.2, 6.4, 9.6, 12.8};
            const double hs[4] = {4.5, 10.0, 7.5, 4.0};
            for (int i = 0; i < 4; ++i) {
                cairo_move_to(cr, xs[i], 8.0 - hs[i] * 0.5);
                cairo_line_to(cr, xs[i], 8.0 + hs[i] * 0.5);
            }
            cairo_stroke(cr);
            break;
        }
        case IconId::StudioSliders: {
            // Three parametric fader tracks with distinct node positions
            const double xs[3] = {3.8, 8.0, 12.2};
            const double ys[3] = {5.5, 10.5, 6.8};
            for (int i = 0; i < 3; ++i) {
                cairo_move_to(cr, xs[i], 2.5);
                cairo_line_to(cr, xs[i], ys[i] - 1.8);
                cairo_move_to(cr, xs[i], ys[i] + 1.8);
                cairo_line_to(cr, xs[i], 13.5);
                cairo_stroke(cr);
                cairo_new_sub_path(cr);
                cairo_arc(cr, xs[i], ys[i], 1.5, 0.0, 2.0 * kPi);
                cairo_stroke(cr);
            }
            break;
        }
        case IconId::AncShield: {
            // Clean acoustic isolation shield with inner calm arc
            cairo_move_to(cr, 8.0, 2.3);
            cairo_line_to(cr, 13.0, 4.3);
            cairo_line_to(cr, 13.0, 8.2);
            cairo_curve_to(cr, 13.0, 11.4, 10.7, 13.1, 8.0, 14.0);
            cairo_curve_to(cr, 5.3, 13.1, 3.0, 11.4, 3.0, 8.2);
            cairo_line_to(cr, 3.0, 4.3);
            cairo_close_path(cr);
            cairo_stroke(cr);
            cairo_new_sub_path(cr);
            cairo_arc(cr, 8.0, 8.2, 2.1, -0.75 * kPi, 0.75 * kPi);
            cairo_stroke(cr);
            break;
        }
        case IconId::ControlsTouch: {
            cairo_arc(cr, 8.0, 6.5, 2.3, 0.0, 2.0 * kPi);
            cairo_stroke(cr);
            cairo_new_sub_path(cr);
            cairo_arc(cr, 8.0, 6.5, 5.0, -0.85 * kPi, -0.15 * kPi);
            cairo_stroke(cr);
            cairo_move_to(cr, 8.0, 8.8);
            cairo_line_to(cr, 8.0, 13.8);
            cairo_stroke(cr);
            break;
        }
        case IconId::DevicesLink: {
            cairo_arc(cr, 5.8, 8.0, 3.3, 0.45 * kPi, 1.55 * kPi);
            cairo_stroke(cr);
            cairo_new_sub_path(cr);
            cairo_arc(cr, 10.2, 8.0, 3.3, -0.55 * kPi, 0.55 * kPi);
            cairo_stroke(cr);
            cairo_move_to(cr, 5.6, 8.0);
            cairo_line_to(cr, 10.4, 8.0);
            cairo_stroke(cr);
            break;
        }
        case IconId::UpdateArrow: {
            cairo_arc(cr, 8.0, 8.0, 5.8, 0.0, 2.0 * kPi);
            cairo_stroke(cr);
            cairo_move_to(cr, 8.0, 11.2);
            cairo_line_to(cr, 8.0, 5.0);
            cairo_move_to(cr, 5.5, 7.4);
            cairo_line_to(cr, 8.0, 4.9);
            cairo_line_to(cr, 10.5, 7.4);
            cairo_stroke(cr);
            break;
        }
        case IconId::Bluetooth: {
            cairo_move_to(cr, 5.0, 4.8);
            cairo_line_to(cr, 11.0, 10.8);
            cairo_line_to(cr, 8.0, 13.8);
            cairo_line_to(cr, 8.0, 2.2);
            cairo_line_to(cr, 11.0, 5.2);
            cairo_line_to(cr, 5.0, 11.2);
            cairo_stroke(cr);
            break;
        }
        case IconId::ThemeToggle: {
            cairo_arc(cr, 8.0, 8.0, 4.4, 0.0, 2.0 * kPi);
            cairo_stroke(cr);
            cairo_new_sub_path(cr);
            cairo_arc(cr, 8.0, 8.0, 4.4, -0.5 * kPi, 0.5 * kPi);
            cairo_close_path(cr);
            cairo_fill(cr);
            break;
        }
        case IconId::Refresh: {
            cairo_arc(cr, 8.0, 8.0, 5.0, -0.75 * kPi, 0.85 * kPi);
            cairo_stroke(cr);
            cairo_move_to(cr, 11.2, 2.4);
            cairo_line_to(cr, 11.8, 5.2);
            cairo_line_to(cr, 9.0, 4.8);
            cairo_stroke(cr);
            break;
        }
        case IconId::RingBell: {
            cairo_arc(cr, 8.0, 7.0, 3.8, kPi, 2.0 * kPi);
            cairo_line_to(cr, 12.6, 11.2);
            cairo_line_to(cr, 3.4, 11.2);
            cairo_close_path(cr);
            cairo_stroke(cr);
            cairo_new_sub_path(cr);
            cairo_arc(cr, 8.0, 12.5, 1.3, 0.0, kPi);
            cairo_stroke(cr);
            break;
        }
        case IconId::Check: {
            cairo_move_to(cr, 3.2, 8.4);
            cairo_line_to(cr, 6.5, 11.6);
            cairo_line_to(cr, 12.8, 4.6);
            cairo_stroke(cr);
            break;
        }
        case IconId::Close: {
            cairo_move_to(cr, 4.2, 4.2);
            cairo_line_to(cr, 11.8, 11.8);
            cairo_move_to(cr, 11.8, 4.2);
            cairo_line_to(cr, 4.2, 11.8);
            cairo_stroke(cr);
            break;
        }
        case IconId::Lock: {
            cairo_new_sub_path(cr);
            cairo_arc(cr, 8.0, 6.0, 2.7, kPi, 2.0 * kPi);
            cairo_move_to(cr, 5.3, 6.0);
            cairo_line_to(cr, 5.3, 7.6);
            cairo_move_to(cr, 10.7, 6.0);
            cairo_line_to(cr, 10.7, 7.6);
            cairo_stroke(cr);
            cairo_rectangle(cr, 3.8, 7.6, 8.4, 6.0);
            cairo_stroke(cr);
            break;
        }
        case IconId::ChevronDown: {
            cairo_move_to(cr, 4.2, 6.2);
            cairo_line_to(cr, 8.0, 10.0);
            cairo_line_to(cr, 11.8, 6.2);
            cairo_stroke(cr);
            break;
        }
        case IconId::Download: {
            cairo_move_to(cr, 8.0, 2.8);
            cairo_line_to(cr, 8.0, 10.2);
            cairo_move_to(cr, 5.2, 7.6);
            cairo_line_to(cr, 8.0, 10.4);
            cairo_line_to(cr, 10.8, 7.6);
            cairo_move_to(cr, 3.2, 12.8);
            cairo_line_to(cr, 12.8, 12.8);
            cairo_stroke(cr);
            break;
        }
        case IconId::Logs: {
            cairo_move_to(cr, 3.2, 4.2);
            cairo_line_to(cr, 12.8, 4.2);
            cairo_move_to(cr, 3.2, 8.0);
            cairo_line_to(cr, 12.8, 8.0);
            cairo_move_to(cr, 3.2, 11.8);
            cairo_line_to(cr, 9.8, 11.8);
            cairo_stroke(cr);
            break;
        }
    }

    cairo_restore(cr);
}

void draw_device_illustration(
    cairo_t* cr,
    phon::DeviceFormFactor form_factor,
    double center_x,
    double center_y,
    double box_size,
    const ThemePalette& p) {
    cairo_save(cr);
    cairo_translate(cr, center_x, center_y);
    const double s = box_size / 64.0;
    cairo_scale(cr, s, s);

    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    switch (form_factor) {
        case phon::DeviceFormFactor::OverEarHeadphone: {
            // Soft headband cushion + outer band
            set_source(cr, p.text_primary);
            cairo_set_line_width(cr, 2.4);
            cairo_new_path(cr);
            cairo_arc(cr, 0.0, 3.0, 20.0, kPi, 2.0 * kPi);
            cairo_stroke(cr);

            // Yoke stems
            cairo_move_to(cr, -20.0, 3.0);
            cairo_line_to(cr, -20.0, 11.0);
            cairo_move_to(cr, 20.0, 3.0);
            cairo_line_to(cr, 20.0, 11.0);
            cairo_stroke(cr);

            // Left & right cushioned over-ear cups
            for (double dir : {-1.0, 1.0}) {
                cairo_save(cr);
                cairo_translate(cr, dir * 17.5, 14.0);
                cairo_rotate(cr, dir * -0.10);
                cairo_scale(cr, 0.68, 1.15);
                cairo_arc(cr, 0.0, 0.0, 8.8, 0.0, 2.0 * kPi);
                cairo_restore(cr);

                set_source(cr, p.accent_subtle);
                cairo_fill_preserve(cr);
                set_source(cr, p.text_primary);
                cairo_set_line_width(cr, 2.0);
                cairo_stroke(cr);
            }
            break;
        }
        case phon::DeviceFormFactor::TwsInEar: {
            // Left & right wireless earbuds above rounded charging case
            for (double dir : {-1.0, 1.0}) {
                const double bx = dir * 11.0;
                const double by = -12.0;
                // Earbud head
                cairo_arc(cr, bx, by, 6.2, 0.0, 2.0 * kPi);
                set_source(cr, p.accent_subtle);
                cairo_fill_preserve(cr);
                set_source(cr, p.text_primary);
                cairo_set_line_width(cr, 1.9);
                cairo_stroke(cr);

                // Stem
                cairo_move_to(cr, bx + dir * 2.2, by + 5.2);
                cairo_line_to(cr, bx + dir * 2.2, by + 13.5);
                cairo_set_line_width(cr, 3.2);
                cairo_stroke(cr);
            }

            // Rounded charging case below
            const double cw = 36.0;
            const double ch = 18.0;
            const double r = 8.0;
            const double x0 = -cw * 0.5;
            const double y0 = 6.0;
            cairo_new_sub_path(cr);
            cairo_arc(cr, x0 + cw - r, y0 + r, r, -0.5 * kPi, 0.0);
            cairo_arc(cr, x0 + cw - r, y0 + ch - r, r, 0.0, 0.5 * kPi);
            cairo_arc(cr, x0 + r, y0 + ch - r, r, 0.5 * kPi, kPi);
            cairo_arc(cr, x0 + r, y0 + r, r, kPi, 1.5 * kPi);
            cairo_close_path(cr);
            set_source(cr, p.bg_card);
            cairo_fill_preserve(cr);
            set_source(cr, p.text_primary);
            cairo_set_line_width(cr, 1.9);
            cairo_stroke(cr);

            // Lid seam + LED dot
            cairo_move_to(cr, x0 + 2.0, y0 + 6.5);
            cairo_line_to(cr, x0 + cw - 2.0, y0 + 6.5);
            set_source(cr, p.hairline);
            cairo_set_line_width(cr, 1.2);
            cairo_stroke(cr);

            cairo_arc(cr, 0.0, y0 + 12.5, 1.8, 0.0, 2.0 * kPi);
            set_source(cr, p.positive);
            cairo_fill(cr);
            break;
        }
        case phon::DeviceFormFactor::OpenEarBoneConduction:
        case phon::DeviceFormFactor::OpenEarHookOrClip: {
            // Wrap-around open-ear arc + acoustic transducers
            set_source(cr, p.text_primary);
            cairo_set_line_width(cr, 2.2);
            cairo_arc(cr, 0.0, -1.0, 19.0, 0.82 * kPi, 2.18 * kPi);
            cairo_stroke(cr);

            for (double dir : {-1.0, 1.0}) {
                cairo_arc(cr, dir * 15.0, 11.0, 6.2, 0.0, 2.0 * kPi);
                set_source(cr, p.accent_subtle);
                cairo_fill_preserve(cr);
                set_source(cr, p.text_primary);
                cairo_set_line_width(cr, 2.0);
                cairo_stroke(cr);
            }
            break;
        }
    }

    cairo_restore(cr);
}

} // namespace openhaylou::desktop::ui
