/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "ui/desktop_ui.hpp"

#include "dsp/eq_response.hpp"
#include "dsp/peq_studio_model.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <iomanip>
#include <sstream>
#include <string>

namespace openhaylou::desktop::ui {

namespace {

constexpr double kPi = 3.14159265358979323846;

std::string fmt_freq(float hz) {
    char buf[32];
    if (hz >= 1000.0f) {
        std::snprintf(buf, sizeof(buf), "%.2f kHz", static_cast<double>(hz) / 1000.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%.0f Hz", static_cast<double>(hz));
    }
    return buf;
}

std::string fmt_db(float db) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "%+.1f dB", static_cast<double>(db));
    return buf;
}

std::string fmt_q(float q) {
    char buf[24];
    std::snprintf(buf, sizeof(buf), "Q %.2f", static_cast<double>(q));
    return buf;
}

Color layer_color(dsp::PeqLayerKind kind, const ThemePalette& p) {
    switch (kind) {
        case dsp::PeqLayerKind::Base:      return p.layer_base;
        case dsp::PeqLayerKind::User:      return p.accent;
        case dsp::PeqLayerKind::AutoEq:    return p.layer_autoeq;
        case dsp::PeqLayerKind::Emulation: return p.layer_emulation;
    }
    return p.accent;
}

// Clean sample ParametricEQ `.txt` profile for 1-click AutoEQ demonstration & testing
constexpr const char* kSampleAutoEqProfile =
    "Preamp: -4.6 dB\n"
    "Filter 1: ON LSC Fc 105 Hz Gain 4.2 dB Q 0.71\n"
    "Filter 2: ON PK Fc 210 Hz Gain -2.4 dB Q 1.30\n"
    "Filter 3: ON PK Fc 1650 Hz Gain 2.1 dB Q 1.90\n"
    "Filter 4: ON PK Fc 3200 Hz Gain 3.4 dB Q 2.20\n"
    "Filter 5: ON PK Fc 5900 Hz Gain -3.8 dB Q 3.60\n"
    "Filter 6: ON HSC Fc 10000 Hz Gain 1.5 dB Q 0.70\n";

} // namespace

void DesktopStudioUi::render_crash_dump_banner(
    cairo_t* cr,
    Rect r,
    const UiSnapshot& snap,
    const ThemePalette& p) {
    const Color surface_bg = (p.mode == ThemeMode::Dark)
        ? Color::hex(0x2B2118)
        : Color::hex(0xFDF3E7);
    const Color border_col = p.warning.with_alpha(p.mode == ThemeMode::Dark ? 0.65 : 0.55);

    draw_rounded_rect(cr, r, LayoutMetrics::kControlRadius);
    set_source(cr, surface_bg);
    cairo_fill_preserve(cr);
    set_source(cr, border_col);
    cairo_set_line_width(cr, 1.25);
    cairo_stroke(cr);

    // Crisp 3px left warning bar (nested inside 10px radius)
    draw_rounded_rect(cr, {r.x + 1.0, r.y + 6.0, 3.0, r.h - 12.0}, 1.5);
    set_source(cr, p.warning);
    cairo_fill(cr);

    const double dismiss_w = 76.0;
    const double export_w = 112.0;
    const double view_w = 92.0;
    const Rect dismiss_rect{r.x + r.w - 12.0 - dismiss_w, r.y + (r.h - 28.0) * 0.5, dismiss_w, 28.0};
    const Rect export_rect{dismiss_rect.x - 8.0 - export_w, r.y + (r.h - 28.0) * 0.5, export_w, 28.0};
    const Rect view_rect{export_rect.x - 8.0 - view_w, r.y + (r.h - 28.0) * 0.5, view_w, 28.0};

    const TextStyle msg_ts{FontRole::SansMedium, 13.0, false, 0.0};
    const double max_msg_w = std::max(120.0, view_rect.x - (r.x + 20.0) - 12.0);
    const std::string fit_msg = text_.ellipsize(snap.crash_dump.summary, msg_ts, max_msg_w);
    text_.draw_in_row(cr, fit_msg, r.x + 18.0, r.y, r.h, msg_ts, p.text_primary);

    draw_button(
        cr,
        "crash_view_logs_btn",
        view_rect,
        "View logs",
        ButtonVisual::Secondary,
        p,
        [this]() {
            logs_modal_open_ = true;
            logs_filter_ = LogFilterKind::Crashes;
            logs_scroll_offset_ = 0;
            copied_log_id_.reset();
            transient_copy_notice_.clear();
            controller_.post_fetch_device_logs();
        });

    draw_button(
        cr,
        "crash_export_btn",
        export_rect,
        "Export report",
        ButtonVisual::PrimaryAccent,
        p,
        [this]() { controller_.post_export_crash_dump(); });

    draw_button(
        cr,
        "crash_dismiss_btn",
        dismiss_rect,
        "Dismiss",
        ButtonVisual::Secondary,
        p,
        [this]() { controller_.post_dismiss_crash_dump(); });
}

void DesktopStudioUi::render_studio_tab(
    cairo_t* cr,
    Rect r,
    const UiSnapshot& snap,
    const ThemePalette& p) {
    const auto& studio = snap.peq_studio;
    const auto& psy = snap.psychoacoustics;
    const auto& conv = snap.convolver;
    const auto& per = snap.peripherals;

    const bool has_crash_banner = snap.crash_dump.present && !snap.crash_dump.dismissed;
    const double pad = LayoutMetrics::kCardPadding;
    const double gap = LayoutMetrics::kSectionGap;
    const double preamp_bar_h = studio.auto_preamp_enabled ? 0.0 : 48.0;
    const double peq_card_h = 492.0 + preamp_bar_h;

    const double hdr_h = 48.0;
    const double ae_prog = collapsible_progress("studio_autoeq", false);
    const double psy_prog = collapsible_progress("studio_psycho", false);
    const double conv_prog = collapsible_progress("studio_convolver", false);
    const double per_prog = collapsible_progress("studio_peripherals", false);

    const double ae_body_h = 324.0;
    const double psy_body_h = 336.0;
    const double conv_body_h = 280.0;
    const double per_body_h = 296.0;

    const double ae_card_h = hdr_h + ae_prog * ae_body_h;
    const double psy_card_h = hdr_h + psy_prog * psy_body_h;
    const double row2_h = std::max(ae_card_h, psy_card_h);

    const double conv_card_h = hdr_h + conv_prog * conv_body_h;
    const double per_card_h = hdr_h + per_prog * per_body_h;
    const double row3_h = std::max(conv_card_h, per_card_h);

    const double total_content_h =
        peq_card_h + gap + row2_h + gap + row3_h + (has_crash_banner ? 60.0 : 0.0) + 12.0;
    studio_max_scroll_ = std::max(0.0, total_content_h - r.h);
    studio_scroll_y_ = std::clamp(studio_scroll_y_, 0.0, studio_max_scroll_);

    cairo_save(cr);
    cairo_rectangle(cr, r.x - 4.0, r.y, r.w + 8.0, r.h);
    cairo_clip(cr);

    double y = r.y - studio_scroll_y_;

    // =========================================================================
    // 1. Primary Moment: 64-Band Pro PEQ Studio Card
    // =========================================================================
    const Rect peq_card{r.x, y, r.w, peq_card_h};
    draw_card(cr, peq_card, p);

    // Header Row: Title + Band Budget + Transport Controls
    text_.draw(
        cr,
        "Parametric EQ Studio",
        peq_card.x + pad,
        peq_card.y + 32.0,
        {FontRole::SansMedium, 16.0, false, 0.0},
        p.text_primary);

    const std::string budget_str =
        std::to_string(studio.editable_band_count()) + " / " +
        std::to_string(studio.max_editable_bands()) + " bands";
    const TextStyle mono_ts{FontRole::MonoMedium, 12.0, true, 0.0};
    const double budget_w = text_.measure(budget_str, mono_ts).width + 16.0;
    const Rect budget_rect{peq_card.x + pad + 180.0, peq_card.y + 15.0, budget_w, 24.0};
    draw_rounded_rect(cr, budget_rect, LayoutMetrics::kBadgeRadius);
    set_source(cr, p.bg_raised);
    cairo_fill(cr);
    text_.draw_in_row(cr, budget_str, budget_rect.x + 8.0, budget_rect.y, budget_rect.h, mono_ts, p.text_secondary);

    // Right-aligned studio transport buttons: Save to Flash | Revert | Bypass | Auto-Preamp
    double rx = peq_card.x + peq_card.w - pad;

    const double save_w = 112.0;
    const Rect save_rect{rx - save_w, peq_card.y + 12.0, save_w, 30.0};
    draw_button(
        cr,
        "peq_save_flash",
        save_rect,
        studio.ram_dirty ? "Save to Flash" : "Saved",
        studio.ram_dirty ? ButtonVisual::PrimaryAccent : ButtonVisual::Secondary,
        p,
        [this]() { controller_.post_save_pro_peq_to_flash(); });
    rx = save_rect.x - 8.0;

    const double rev_w = 68.0;
    const Rect rev_rect{rx - rev_w, peq_card.y + 12.0, rev_w, 30.0};
    draw_button(
        cr,
        "peq_revert",
        rev_rect,
        "Revert",
        ButtonVisual::Secondary,
        p,
        [this]() { controller_.post_revert_pro_peq_to_saved(); });
    rx = rev_rect.x - 8.0;

    const double byp_w = 76.0;
    const Rect byp_rect{rx - byp_w, peq_card.y + 12.0, byp_w, 30.0};
    draw_button(
        cr,
        "peq_bypass",
        byp_rect,
        studio.global_bypass ? "Bypassed" : "Bypass",
        studio.global_bypass ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
        p,
        [this, next = !studio.global_bypass]() { controller_.post_toggle_pro_peq_bypass(next); });
    rx = byp_rect.x - 8.0;

    const std::string pre_lbl =
        std::string(studio.auto_preamp_enabled ? "Auto-Preamp " : "Preamp ") + fmt_db(studio.effective_preamp_db);
    const double pre_w = std::clamp(text_.measure(pre_lbl, {FontRole::SansMedium, 13.5, true, 0.0}).width + 28.0, 152.0, 204.0);
    const Rect pre_rect{rx - pre_w, peq_card.y + 12.0, pre_w, 30.0};
    draw_button(
        cr,
        "peq_auto_preamp",
        pre_rect,
        pre_lbl,
        studio.auto_preamp_enabled ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
        p,
        [this, next = !studio.auto_preamp_enabled]() { controller_.post_toggle_pro_peq_auto_preamp(next); });

    const std::string connected_model_name =
        (snap.device_state.connection == phon::ConnectionState::Connected)
            ? ((snap.phon_has_build_info && !snap.phon_build_info.model_name.empty())
                   ? snap.phon_build_info.model_name
                   : (!snap.device_profile.display_name.empty()
                          ? snap.device_profile.display_name
                          : snap.device_state.bluetooth_name))
            : std::string{};
    const std::string autoeq_profile_label = connected_model_name.empty()
        ? "AutoEQ"
        : (connected_model_name + " AutoEQ");

    // Layer bar row
    double lx = peq_card.x + pad;
    const double ly = peq_card.y + 54.0;
    for (size_t i = 0; i < dsp::kPeqLayerCount; ++i) {
        const auto kind = static_cast<dsp::PeqLayerKind>(i);
        const bool enabled = studio.is_layer_enabled(kind);
        const size_t cnt = studio.layer_band_count(kind);
        const std::string lbl = std::string(dsp::peq_layer_name(kind)) + " (" + std::to_string(cnt) + ")";
        const TextStyle lts{FontRole::SansMedium, 12.5, true, 0.0};
        const double lw = text_.measure(lbl, lts).width + 32.0;
        const Rect lr{lx, ly, lw, 28.0};

        const bool is_active_edit = (kind != dsp::PeqLayerKind::Base && studio.active_edit_layer == kind);
        draw_rounded_rect(cr, lr, LayoutMetrics::kBadgeRadius);
        set_source(cr, enabled ? p.bg_raised : p.bg_page);
        cairo_fill_preserve(cr);
        set_source(cr, is_active_edit ? p.accent.with_alpha(0.55) : p.hairline);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        cairo_arc(cr, lr.x + 11.0, lr.y + lr.h * 0.5, 3.0, 0.0, 2.0 * kPi);
        set_source(cr, enabled ? layer_color(kind, p) : p.text_muted.with_alpha(0.35));
        cairo_fill(cr);

        text_.draw_in_row(
            cr, lbl, lr.x + 20.0, lr.y, lr.h, lts,
            enabled ? p.text_primary : p.text_muted);

        register_hit("peq_layer_" + std::to_string(i), lr, [this, kind, cnt, autoeq_profile_label]() {
            if (kind == dsp::PeqLayerKind::Base) {
                controller_.post_toggle_pro_peq_layer(dsp::PeqLayerKind::Base);
                return;
            }
            if (kind == dsp::PeqLayerKind::AutoEq && cnt == 0) {
                controller_.post_import_autoeq_text(kSampleAutoEqProfile, autoeq_profile_label);
                return;
            }
            controller_.post_set_pro_peq_active_layer(kind);
            controller_.post_toggle_pro_peq_layer(kind);
        });
        lx += lw + 8.0;
    }

    // "+ Add band" button on the right of the layer bar
    const Rect add_btn{peq_card.x + peq_card.w - pad - 104.0, ly, 104.0, 28.0};
    draw_button(
        cr,
        "peq_add_band",
        add_btn,
        "+ Add band",
        ButtonVisual::Secondary,
        p,
        [this, layer = studio.active_edit_layer]() {
            controller_.post_add_pro_peq_band(1000.0f, 2.0f, phon::PhonFilterType::Peaking, layer);
        });

    // Compact Manual Preamp slider (-18..0 dB) when Auto-Preamp is OFF
    if (!studio.auto_preamp_enabled) {
        draw_slider(
            cr,
            "peq_manual_preamp",
            {peq_card.x + pad, ly + 36.0, peq_card.w - 2.0 * pad, 38.0},
            "Manual preamp headroom",
            fmt_db(studio.manual_preamp_db),
            studio.manual_preamp_db,
            -18.0,
            0.0,
            p,
            [this](double val, bool commit) {
                const float db = static_cast<float>(std::clamp(val, -18.0, 0.0));
                if (commit) controller_.post_set_pro_peq_manual_preamp(db);
                else controller_.stage_pro_peq_manual_preamp(db);
            });
    }

    // =========================================================================
    // Interactive 64-Band Logarithmic Frequency Response Plot
    // =========================================================================
    const Rect plot_outer{peq_card.x + pad, ly + 38.0 + preamp_bar_h, peq_card.w - 2.0 * pad, 248.0};
    draw_rounded_rect(cr, plot_outer, 12.0);
    set_source(cr, p.bg_page);
    cairo_fill_preserve(cr);
    set_source(cr, p.hairline);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    const Rect plot{plot_outer.x + 44.0, plot_outer.y + 14.0, plot_outer.w - 60.0, plot_outer.h - 38.0};
    const double min_db = -15.0;
    const double max_db = 15.0;
    const double min_hz = 20.0;
    const double max_hz = 20000.0;

    auto db_to_y = [&](double db) {
        const double t = (max_db - std::clamp(db, min_db, max_db)) / (max_db - min_db);
        return plot.y + t * plot.h;
    };
    auto hz_to_x = [&](double hz) {
        return plot.x + dsp::freq_to_norm_x(hz, min_hz, max_hz) * plot.w;
    };

    // Horizontal dB grid lines
    const double db_ticks[] = {12.0, 6.0, 0.0, -6.0, -12.0};
    for (double db : db_ticks) {
        const double gy = db_to_y(db);
        cairo_move_to(cr, plot.x, gy);
        cairo_line_to(cr, plot.x + plot.w, gy);
        set_source(cr, db == 0.0 ? p.text_muted.with_alpha(0.32) : p.hairline);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        char lbl[12];
        std::snprintf(lbl, sizeof(lbl), "%+.0f", db);
        if (db == 0.0) {
            std::snprintf(lbl, sizeof(lbl), "0");
        }
        text_.draw_right_in_row(
            cr, lbl, plot.x - 8.0, gy - 8.0, 16.0,
            {FontRole::MonoRegular, 10.5, true, 0.0}, p.text_muted);
    }

    // Vertical log-frequency grid lines
    const struct { double hz; const char* lbl; } freq_ticks[] = {
        {20.0, "20"}, {50.0, "50"}, {100.0, "100"}, {200.0, "200"},
        {500.0, "500"}, {1000.0, "1k"}, {2000.0, "2k"}, {5000.0, "5k"},
        {10000.0, "10k"}, {20000.0, "20k"},
    };
    for (const auto& ft : freq_ticks) {
        const double gx = hz_to_x(ft.hz);
        cairo_move_to(cr, gx, plot.y);
        cairo_line_to(cr, gx, plot.y + plot.h);
        set_source(cr, p.hairline.with_alpha(0.65));
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        const TextStyle fts{FontRole::MonoRegular, 10.5, true, 0.0};
        const double tw = text_.measure(ft.lbl, fts).width;
        text_.draw(cr, ft.lbl, gx - tw * 0.5, plot.y + plot.h + 15.0, fts, p.text_muted);
    }

    // Preamp headroom dashed reference line + compact badge when non-zero
    if (!studio.global_bypass && studio.effective_preamp_db < -0.05f) {
        const double py_pre = db_to_y(studio.effective_preamp_db);
        const double dashes[] = {4.0, 4.0};
        cairo_set_dash(cr, dashes, 2, 0.0);
        cairo_move_to(cr, plot.x, py_pre);
        cairo_line_to(cr, plot.x + plot.w, py_pre);
        set_source(cr, p.warning.with_alpha(0.55));
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
        cairo_set_dash(cr, nullptr, 0, 0.0);

        const std::string pre_badge = "Preamp " + fmt_db(studio.effective_preamp_db);
        const TextStyle bts{FontRole::MonoMedium, 10.5, true, 0.0};
        const double bw = text_.measure(pre_badge, bts).width + 14.0;
        const double bh = 18.0;
        const double by = std::clamp(py_pre - bh - 3.0, plot.y + 4.0, plot.y + plot.h - bh - 4.0);
        const Rect br{plot.x + plot.w - bw - 6.0, by, bw, bh};
        draw_rounded_rect(cr, br, 6.0);
        set_source(cr, p.bg_card.with_alpha(0.92));
        cairo_fill_preserve(cr);
        set_source(cr, p.warning.with_alpha(0.45));
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
        text_.draw_in_row(cr, pre_badge, br.x + 7.0, br.y, br.h, bts, p.warning);
    }

    // Clip curves to plot region
    cairo_save(cr);
    cairo_rectangle(cr, plot.x, plot.y, plot.w, plot.h);
    cairo_clip(cr);

    const auto active_hw_bands = studio.flatten_active_bands();
    const double zero_y = db_to_y(0.0);
    constexpr int kSamples = 180;

    // Selected band individual shaded bell (FabFilter-style clarity)
    const dsp::ProPeqBand* selected_band = nullptr;
    if (studio.selected_band_id.has_value()) {
        for (const auto& b : studio.bands) {
            if (b.id == *studio.selected_band_id) {
                selected_band = &b;
                break;
            }
        }
    }
    if (selected_band && !studio.global_bypass && selected_band->enabled && studio.is_layer_enabled(selected_band->layer)) {
        phon::PhonPeqBand single{};
        single.enabled = true;
        single.type = selected_band->type;
        single.frequency_hz = selected_band->frequency_hz;
        single.q = selected_band->q;
        single.gain_db = selected_band->gain_db;

        cairo_new_path(cr);
        cairo_move_to(cr, plot.x, zero_y);
        for (int s = 0; s <= kSamples; ++s) {
            const double t = static_cast<double>(s) / static_cast<double>(kSamples);
            const double hz = dsp::norm_x_to_freq(t, min_hz, max_hz);
            const double db = dsp::evaluate_single_peq_band_db(single, hz);
            cairo_line_to(cr, plot.x + t * plot.w, db_to_y(db));
        }
        cairo_line_to(cr, plot.x + plot.w, zero_y);
        cairo_close_path(cr);
        set_source(cr, layer_color(selected_band->layer, p).with_alpha(0.14));
        cairo_fill(cr);
    }

    // Composite frequency response curve on 0 dB EQ transfer axis (preamp shown as dashed headroom line)
    const Color curve_color = studio.global_bypass ? p.text_muted.with_alpha(0.45) : p.accent;
    cairo_new_path(cr);
    cairo_move_to(cr, plot.x, zero_y);
    for (int s = 0; s <= kSamples; ++s) {
        const double t = static_cast<double>(s) / static_cast<double>(kSamples);
        const double hz = dsp::norm_x_to_freq(t, min_hz, max_hz);
        const double db = studio.global_bypass
            ? 0.0
            : dsp::evaluate_peq_bands_response_db(active_hw_bands, hz, 0.0);
        cairo_line_to(cr, plot.x + t * plot.w, db_to_y(db));
    }
    cairo_line_to(cr, plot.x + plot.w, zero_y);
    cairo_close_path(cr);
    set_source(cr, curve_color.with_alpha(0.10));
    cairo_fill(cr);

    cairo_new_path(cr);
    for (int s = 0; s <= kSamples; ++s) {
        const double t = static_cast<double>(s) / static_cast<double>(kSamples);
        const double hz = dsp::norm_x_to_freq(t, min_hz, max_hz);
        const double db = studio.global_bypass
            ? 0.0
            : dsp::evaluate_peq_bands_response_db(active_hw_bands, hz, 0.0);
        const double sx = plot.x + t * plot.w;
        const double sy = db_to_y(db);
        if (s == 0) {
            cairo_move_to(cr, sx, sy);
        } else {
            cairo_line_to(cr, sx, sy);
        }
    }
    set_source(cr, curve_color);
    cairo_set_line_width(cr, 2.2);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_stroke(cr);

    // Draw draggable nodes for all bands (up to 64)
    pro_peq_zone_.interactive = true;
    pro_peq_zone_.plot_rect = plot;
    pro_peq_zone_.min_db = min_db;
    pro_peq_zone_.max_db = max_db;
    pro_peq_zone_.min_hz = min_hz;
    pro_peq_zone_.max_hz = max_hz;
    pro_peq_zone_.handles.clear();

    for (size_t i = 0; i < studio.bands.size(); ++i) {
        const auto& b = studio.bands[i];
        if (!studio.is_layer_enabled(b.layer)) {
            continue;
        }
        const double cx = hz_to_x(b.frequency_hz);
        const double cy = db_to_y(b.gain_db);
        pro_peq_zone_.handles.push_back({b.id, cx, cy});

        const bool is_sel = (studio.selected_band_id == b.id);
        const bool is_solo = (studio.solo_band_id == b.id);
        const bool active = b.enabled && !studio.global_bypass;
        const Color node_col = active ? layer_color(b.layer, p) : p.text_muted;

        if (is_sel || is_solo) {
            cairo_arc(cr, cx, cy, 11.0, 0.0, 2.0 * kPi);
            set_source(cr, node_col.with_alpha(0.20));
            cairo_fill(cr);
        }

        cairo_arc(cr, cx, cy, is_sel ? 7.0 : 5.5, 0.0, 2.0 * kPi);
        set_source(cr, is_sel ? node_col : p.bg_card);
        cairo_fill_preserve(cr);
        set_source(cr, node_col);
        cairo_set_line_width(cr, is_sel ? 2.0 : 1.75);
        cairo_stroke(cr);
    }

    cairo_restore(cr);

    // =========================================================================
    // Selected Band Inspector Strip (all 8 RBJ Filter Types + Freq / Gain / Q / Solo / Delete)
    // =========================================================================
    const double insp_y = plot_outer.y + plot_outer.h + 14.0;
    const Rect insp_box{peq_card.x + pad, insp_y, peq_card.w - 2.0 * pad, 120.0};
    draw_rounded_rect(cr, insp_box, 12.0);
    set_source(cr, p.bg_page);
    cairo_fill_preserve(cr);
    set_source(cr, p.hairline);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    if (selected_band) {
        const auto band_copy = *selected_band;
        // Row 1: Filter Type Selector (all 8 RBJ types) + Solo / Enable / Delete
        double fx = insp_box.x + 12.0;
        const double fy = insp_box.y + 12.0;
        for (int t = 0; t < 8; ++t) {
            const auto ftype = static_cast<phon::PhonFilterType>(t);
            const char* code = dsp::filter_type_code(ftype);
            const double bw = 38.0;
            draw_button(
                cr,
                "peq_ftype_" + std::to_string(t),
                {fx, fy, bw, 28.0},
                code,
                band_copy.type == ftype ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
                p,
                [this, id = band_copy.id, ftype]() {
                    controller_.post_update_pro_peq_band_type(id, ftype);
                });
            fx += bw + 4.0;
        }

        // Right-aligned band actions: Solo | Active | Remove
        double brx = insp_box.x + insp_box.w - 12.0;
        const Rect del_r{brx - 72.0, fy, 72.0, 28.0};
        draw_button(cr, "peq_del_band", del_r, "Remove", ButtonVisual::Secondary, p,
            [this, id = band_copy.id]() { controller_.post_delete_pro_peq_band(id); });
        brx = del_r.x - 6.0;

        const Rect en_r{brx - 74.0, fy, 74.0, 28.0};
        draw_button(
            cr, "peq_en_band", en_r, band_copy.enabled ? "Active" : "Muted",
            band_copy.enabled ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary, p,
            [this, id = band_copy.id]() { controller_.post_toggle_pro_peq_band_enabled(id); });
        brx = en_r.x - 6.0;

        const bool is_solo = (studio.solo_band_id == band_copy.id);
        const Rect solo_r{brx - 64.0, fy, 64.0, 28.0};
        draw_button(
            cr, "peq_solo_band", solo_r, "Solo",
            is_solo ? ButtonVisual::PrimaryAccent : ButtonVisual::Secondary, p,
            [this, id = band_copy.id]() { controller_.post_toggle_pro_peq_solo(id); });

        // Row 2: Three aligned precision sliders — Frequency (log), Gain (dB), Q
        const double sl_y = insp_box.y + 58.0;
        const double sl_gap = 20.0;
        const double sl_w = (insp_box.w - 24.0 - 2.0 * sl_gap) / 3.0;
        const double log_min = std::log10(20.0);
        const double log_max = std::log10(20000.0);
        const double norm_f = std::clamp((std::log10(std::max(20.0f, band_copy.frequency_hz)) - log_min) / (log_max - log_min), 0.0, 1.0);

        draw_slider(
            cr,
            "peq_band_freq",
            {insp_box.x + 12.0, sl_y, sl_w, 40.0},
            std::string(dsp::filter_type_short_label(band_copy.type)) + " frequency",
            fmt_freq(band_copy.frequency_hz),
            norm_f * 1000.0,
            0.0,
            1000.0,
            p,
            [this, band_copy, log_min, log_max](double val, bool commit) {
                const double t = std::clamp(val / 1000.0, 0.0, 1.0);
                const float hz = static_cast<float>(std::pow(10.0, log_min + t * (log_max - log_min)));
                controller_.stage_pro_peq_band_drag(band_copy.id, hz, band_copy.gain_db, band_copy.q);
                if (commit) {
                    controller_.post_commit_pro_peq_ram();
                }
            });

        draw_slider(
            cr,
            "peq_band_gain",
            {insp_box.x + 12.0 + sl_w + sl_gap, sl_y, sl_w, 40.0},
            "Gain",
            fmt_db(band_copy.gain_db),
            band_copy.gain_db,
            -15.0,
            15.0,
            p,
            [this, band_copy](double val, bool commit) {
                controller_.stage_pro_peq_band_drag(band_copy.id, band_copy.frequency_hz, static_cast<float>(val), band_copy.q);
                if (commit) {
                    controller_.post_commit_pro_peq_ram();
                }
            });

        draw_slider(
            cr,
            "peq_band_q",
            {insp_box.x + 12.0 + 2.0 * (sl_w + sl_gap), sl_y, sl_w, 40.0},
            "Bandwidth (Q)",
            fmt_q(band_copy.q),
            band_copy.q,
            0.1,
            16.0,
            p,
            [this, band_copy](double val, bool commit) {
                controller_.stage_pro_peq_band_drag(band_copy.id, band_copy.frequency_hz, band_copy.gain_db, static_cast<float>(val));
                if (commit) {
                    controller_.post_commit_pro_peq_ram();
                }
            });
    } else {
        text_.draw_in_row(
            cr,
            "Click anywhere on the frequency plot to add a filter band, or select an existing node",
            insp_box.x + 16.0,
            insp_box.y,
            insp_box.h,
            {FontRole::SansRegular, 13.5, false, 0.0},
            p.text_muted);
    }

    y += peq_card_h + gap;

    // =========================================================================
    // 2. Asymmetric Secondary Row: AutoEQ / Target Emulation (44%) | Psychoacoustics (56%)
    // =========================================================================
    const double left_w = std::floor((r.w - gap) * 0.44);
    const double right_w = r.w - gap - left_w;

    const Rect autoeq_card{r.x, y, left_w, ae_card_h};
    const Rect psycho_card{r.x + left_w + gap, y, right_w, psy_card_h};
    draw_card(cr, autoeq_card, p);
    draw_card(cr, psycho_card, p);

    // --- Left Card: AutoEQ Import & Target Emulation ---
    std::string ae_pill = "None";
    if (!studio.active_emulation_name.empty()) {
        ae_pill = studio.active_emulation_name;
    } else if (!studio.active_autoeq_name.empty()) {
        ae_pill = studio.active_autoeq_name;
    }
    draw_collapsible_header(
        cr, "studio_autoeq", {autoeq_card.x, autoeq_card.y, autoeq_card.w, hdr_h},
        "AutoEQ & target emulation", ae_pill, ae_prog, false, p);

    if (ae_prog > 0.005) {
        const size_t hit_mark = hit_regions_.size();
        const size_t slider_mark = slider_zones_.size();
        cairo_save(cr);
        cairo_rectangle(cr, autoeq_card.x + 1.0, autoeq_card.y + hdr_h, autoeq_card.w - 2.0, std::max(0.0, autoeq_card.h - hdr_h - 1.0));
        cairo_clip(cr);
        if (ae_prog < 0.995) {
            cairo_push_group(cr);
        }

        const double ay = autoeq_card.y + hdr_h;
        const std::string ae_sub = studio.active_autoeq_name.empty()
            ? "Import ParametricEQ .txt or JSON into the AutoEQ layer"
            : ("Active AutoEQ: " + studio.active_autoeq_name);
        text_.draw(
            cr,
            text_.ellipsize(ae_sub, {FontRole::SansRegular, 12.5, false, 0.0}, autoeq_card.w - 2.0 * pad),
            autoeq_card.x + pad,
            ay + 20.0,
            {FontRole::SansRegular, 12.5, false, 0.0},
            p.text_secondary);

        const double import_btn_w = autoeq_card.w - 2.0 * pad - 84.0;
        draw_button(
            cr,
            "autoeq_import_sample",
            {autoeq_card.x + pad, ay + 34.0, import_btn_w, 34.0},
            "Import AutoEQ profile (.txt)",
            ButtonVisual::Secondary,
            p,
            [this, autoeq_profile_label]() {
                controller_.post_import_autoeq_text(kSampleAutoEqProfile, autoeq_profile_label);
            });

        draw_button(
            cr,
            "autoeq_clear",
            {autoeq_card.x + pad + import_btn_w + 8.0, ay + 34.0, 76.0, 34.0},
            "Clear",
            ButtonVisual::Secondary,
            p,
            [this]() {
                controller_.post_clear_pro_peq_layer(dsp::PeqLayerKind::AutoEq);
            });

        text_.draw(
            cr,
            "Target response emulation",
            autoeq_card.x + pad,
            ay + 92.0,
            {FontRole::SansMedium, 13.5, false, 0.0},
            p.text_secondary);

        const auto emulations = dsp::builtin_target_emulations();
        double ey = ay + 104.0;
        for (size_t i = 0; i < emulations.size(); ++i) {
            const auto& em = emulations[i];
            const bool active = (studio.active_emulation_name == em.name);
            const Rect er{autoeq_card.x + pad, ey, autoeq_card.w - 2.0 * pad, 36.0};
            draw_button(
                cr,
                std::string("emu_") + em.id,
                er,
                em.name,
                active ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
                p,
                [this, id = std::string(em.id), active]() {
                    if (active) {
                        controller_.post_clear_pro_peq_layer(dsp::PeqLayerKind::Emulation);
                    } else {
                        controller_.post_apply_target_emulation(id);
                    }
                });
            ey += 42.0;
        }

        if (ae_prog < 0.995) {
            cairo_pop_group_to_source(cr);
            cairo_paint_with_alpha(cr, ae_prog);
        }
        cairo_restore(cr);
        if (ae_prog < 0.5) {
            hit_regions_.resize(hit_mark);
            slider_zones_.resize(slider_mark);
        }
    }

    // --- Right Card: Psychoacoustics (C1-C3) ---
    int psy_active_count = 0;
    if (psy.fletcher_munson_enabled) ++psy_active_count;
    if (psy.bs2b_preset != dsp::Bs2bPreset::Off) ++psy_active_count;
    if (psy.mid_side_width_pct != 100) ++psy_active_count;
    if (psy.warm_tube_enabled) ++psy_active_count;
    if (psy.psycho_bass_enabled) ++psy_active_count;
    const std::string psy_pill = psy_active_count > 0
        ? (std::to_string(psy_active_count) + " active")
        : "Neutral";
    draw_collapsible_header(
        cr, "studio_psycho", {psycho_card.x, psycho_card.y, psycho_card.w, hdr_h},
        "Psychoacoustics", psy_pill, psy_prog, false, p);

    if (psy_prog > 0.005) {
        const size_t hit_mark = hit_regions_.size();
        const size_t slider_mark = slider_zones_.size();
        cairo_save(cr);
        cairo_rectangle(cr, psycho_card.x + 1.0, psycho_card.y + hdr_h, psycho_card.w - 2.0, std::max(0.0, psycho_card.h - hdr_h - 1.0));
        cairo_clip(cr);
        if (psy_prog < 0.995) {
            cairo_push_group(cr);
        }

        double py = psycho_card.y + hdr_h + 12.0;
        const double pw = psycho_card.w - 2.0 * pad;
    draw_toggle_row(
        cr,
        "psy_fm_toggle",
        {psycho_card.x + pad - 8.0, py, pw + 16.0, 44.0},
        "Fletcher-Munson loudness",
        "ISO 226 equal-loudness contour compensation",
        psy.fletcher_munson_enabled,
        p,
        [this, psy]() {
            auto next = psy;
            next.fletcher_munson_enabled = !next.fletcher_munson_enabled;
            controller_.post_set_psychoacoustics(next);
        });
    py += 54.0;

    const double half_w = (pw - 16.0) * 0.5;
    draw_slider(
        cr,
        "psy_fm_spl",
        {psycho_card.x + pad, py, half_w, 38.0},
        "Reference SPL",
        std::to_string(psy.reference_spl_db) + " dB",
        psy.reference_spl_db,
        65.0,
        95.0,
        p,
        [this, psy](double val, bool commit) {
            auto next = psy;
            next.reference_spl_db = static_cast<uint8_t>(std::clamp(std::lround(val), 65L, 95L));
            if (commit) controller_.post_set_psychoacoustics(next);
            else controller_.stage_psychoacoustics(next);
        });

    draw_slider(
        cr,
        "psy_fm_strength",
        {psycho_card.x + pad + half_w + 16.0, py, half_w, 38.0},
        "Contour strength",
        std::to_string(psy.loudness_strength_pct) + "%",
        psy.loudness_strength_pct,
        0.0,
        100.0,
        p,
        [this, psy](double val, bool commit) {
            auto next = psy;
            next.loudness_strength_pct = static_cast<uint8_t>(std::clamp(std::lround(val), 0L, 100L));
            if (commit) controller_.post_set_psychoacoustics(next);
            else controller_.stage_psychoacoustics(next);
        });
    py += 48.0;

    // C2: BS2B Crossfeed + Mid/Side Width
    text_.draw(
        cr,
        "BS2B crossfeed",
        psycho_card.x + pad,
        py + 12.0,
        {FontRole::SansMedium, 13.0, false, 0.0},
        p.text_primary);

    double cx = psycho_card.x + pad + 114.0;
    const double seg_w = (pw - 114.0 - 12.0) / 4.0;
    for (int i = 0; i < 4; ++i) {
        const auto preset = static_cast<dsp::Bs2bPreset>(i);
        const char* short_lbl = (i == 0) ? "Off" : (i == 1 ? "700 Hz" : (i == 2 ? "CMoy" : "JMeier"));
        draw_button(
            cr,
            "psy_bs2b_" + std::to_string(i),
            {cx, py - 4.0, seg_w, 28.0},
            short_lbl,
            psy.bs2b_preset == preset ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
            p,
            [this, psy, preset]() {
                auto next = psy;
                next.bs2b_preset = preset;
                controller_.post_set_psychoacoustics(next);
            });
        cx += seg_w + 4.0;
    }
    py += 34.0;

    draw_slider(
        cr,
        "psy_ms_width",
        {psycho_card.x + pad, py, pw, 38.0},
        "Mid / Side stereo width",
        std::to_string(psy.mid_side_width_pct) + "%",
        psy.mid_side_width_pct,
        50.0,
        150.0,
        p,
        [this, psy](double val, bool commit) {
            auto next = psy;
            next.mid_side_width_pct = static_cast<uint8_t>(std::clamp(std::lround(val), 50L, 150L));
            if (commit) controller_.post_set_psychoacoustics(next);
            else controller_.stage_psychoacoustics(next);
        });
    py += 44.0;

    // C3: Warm Tube & Psycho-Bass side-by-side compact rows
    draw_toggle_row(
        cr,
        "psy_tube_toggle",
        {psycho_card.x + pad - 8.0, py, half_w + 8.0, 32.0},
        "Warm tube",
        "",
        psy.warm_tube_enabled,
        p,
        [this, psy]() {
            auto next = psy;
            next.warm_tube_enabled = !next.warm_tube_enabled;
            controller_.post_set_psychoacoustics(next);
        });

    draw_toggle_row(
        cr,
        "psy_bass_toggle",
        {psycho_card.x + pad + half_w + 8.0, py, half_w + 8.0, 32.0},
        "Psycho-bass",
        "",
        psy.psycho_bass_enabled,
        p,
        [this, psy]() {
            auto next = psy;
            next.psycho_bass_enabled = !next.psycho_bass_enabled;
            controller_.post_set_psychoacoustics(next);
        });
    py += 34.0;

    draw_slider(
        cr,
        "psy_tube_drive",
        {psycho_card.x + pad, py, half_w, 38.0},
        "Tube drive",
        std::to_string(psy.warm_tube_drive_pct) + "%",
        psy.warm_tube_drive_pct,
        0.0,
        100.0,
        p,
        [this, psy](double val, bool commit) {
            auto next = psy;
            next.warm_tube_drive_pct = static_cast<uint8_t>(std::clamp(std::lround(val), 0L, 100L));
            if (commit) controller_.post_set_psychoacoustics(next);
            else controller_.stage_psychoacoustics(next);
        });

    draw_slider(
        cr,
        "psy_bass_blend",
        {psycho_card.x + pad + half_w + 16.0, py, half_w, 38.0},
        "Sub-harmonic blend",
        std::to_string(psy.psycho_bass_blend_pct) + "%",
        psy.psycho_bass_blend_pct,
        0.0,
        100.0,
        p,
        [this, psy](double val, bool commit) {
            auto next = psy;
            next.psycho_bass_blend_pct = static_cast<uint8_t>(std::clamp(std::lround(val), 0L, 100L));
            if (commit) controller_.post_set_psychoacoustics(next);
            else controller_.stage_psychoacoustics(next);
        });
    py += 44.0;

    draw_slider(
        cr,
        "psy_bass_cutoff",
        {psycho_card.x + pad + half_w + 16.0, py, half_w, 38.0},
        "Crossover cutoff",
        std::to_string(psy.psycho_bass_cutoff_hz) + " Hz",
        psy.psycho_bass_cutoff_hz,
        60.0,
        140.0,
        p,
        [this, psy](double val, bool commit) {
            auto next = psy;
            next.psycho_bass_cutoff_hz = static_cast<uint16_t>(std::clamp(std::lround(val), 60L, 140L));
            if (commit) controller_.post_set_psychoacoustics(next);
            else controller_.stage_psychoacoustics(next);
        });

        if (psy_prog < 0.995) {
            cairo_pop_group_to_source(cr);
            cairo_paint_with_alpha(cr, psy_prog);
        }
        cairo_restore(cr);
        if (psy_prog < 0.5) {
            hit_regions_.resize(hit_mark);
            slider_zones_.resize(slider_mark);
        }
    }

    y += row2_h + gap;

    // =========================================================================
    // 3. Wave 2 Hardware Row: 48 kHz Stereo Convolver (0x16) | Peripherals (0x20)
    // =========================================================================
    const Rect conv_card{r.x, y, left_w, conv_card_h};
    const Rect per_card{r.x + left_w + gap, y, right_w, per_card_h};
    draw_card(cr, conv_card, p);
    draw_card(cr, per_card, p);

    // --- Left Card: 48 kHz Partitioned Stereo Convolver (.wav / .irs) ---
    const std::string conv_pill = conv.enabled
        ? (conv.loaded_ir_name.empty() ? "Enabled" : conv.loaded_ir_name)
        : "Off";
    draw_collapsible_header(
        cr, "studio_convolver", {conv_card.x, conv_card.y, conv_card.w, hdr_h},
        "Convolver (48 kHz)", conv_pill, conv_prog, false, p);

    if (conv_prog > 0.005) {
        const size_t hit_mark = hit_regions_.size();
        const size_t slider_mark = slider_zones_.size();
        cairo_save(cr);
        cairo_rectangle(cr, conv_card.x + 1.0, conv_card.y + hdr_h, conv_card.w - 2.0, std::max(0.0, conv_card.h - hdr_h - 1.0));
        cairo_clip(cr);
        if (conv_prog < 0.995) {
            cairo_push_group(cr);
        }

        const double cy = conv_card.y + hdr_h + 4.0;
        draw_button(
            cr,
            "conv_clear_ir",
            {conv_card.x + conv_card.w - pad - 64.0, cy + 8.0, 64.0, 26.0},
            "Clear",
            ButtonVisual::Secondary,
            p,
            [this]() { controller_.post_clear_convolver_ir(); });

        const std::string ir_meta = conv.loaded_taps > 0
            ? (std::to_string(conv.loaded_taps) + " taps · " + std::to_string(conv.channels) + "ch · " +
               std::to_string(conv.sample_rate_hz / 1000) + " kHz")
            : "No impulse loaded (max 1024 taps)";
        text_.draw(
            cr,
            text_.ellipsize(conv.loaded_ir_name.empty() ? ir_meta : (conv.loaded_ir_name + " (" + ir_meta + ")"),
                            {FontRole::SansRegular, 12.0, true, 0.0}, conv_card.w - 2.0 * pad - 72.0),
            conv_card.x + pad,
            cy + 24.0,
            {FontRole::SansRegular, 12.0, true, 0.0},
            p.text_secondary);

        draw_toggle_row(
            cr,
            "conv_enable_toggle",
            {conv_card.x + pad - 8.0, cy + 38.0, conv_card.w - 2.0 * pad + 16.0, 34.0},
            "Enable convolver",
            "",
            conv.enabled,
            p,
            [this, conv]() {
                controller_.post_set_convolver_params(!conv.enabled, conv.wet_pct, conv.gain_db_x10);
            });

        static constexpr const char* kConvPresetNames[3] = {
            "Studio Nearfield",
            "Warm Room",
            "Tight Monitor",
        };
        const double conv_inner_w = conv_card.w - 2.0 * pad;
        const double conv_preset_w = (conv_inner_w - 12.0) / 3.0;
        for (uint8_t pi = 0; pi < 3u; ++pi) {
            const bool is_active = conv.loaded_ir_name == kConvPresetNames[pi];
            draw_button(
                cr,
                "conv_preset_" + std::to_string(pi),
                {conv_card.x + pad + pi * (conv_preset_w + 6.0), cy + 80.0, conv_preset_w, 32.0},
                kConvPresetNames[pi],
                is_active ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
                p,
                [this, pi]() { controller_.post_load_convolver_builtin_preset(pi); });
        }

        draw_slider(
            cr,
            "conv_wet_slider",
            {conv_card.x + pad, cy + 128.0, conv_inner_w, 38.0},
            "Wet / Dry mix",
            std::to_string(conv.wet_pct) + "%",
            conv.wet_pct,
            0.0,
            100.0,
            p,
            [this, conv](double val, bool commit) {
                auto next = conv;
                next.wet_pct = static_cast<uint8_t>(std::clamp(std::lround(val), 0L, 100L));
                if (commit) controller_.post_set_convolver_params(next.enabled, next.wet_pct, next.gain_db_x10);
                else controller_.stage_convolver(next);
            });

        char conv_gain_buf[24];
        std::snprintf(conv_gain_buf, sizeof(conv_gain_buf), "%+.1f dB", static_cast<double>(conv.gain_db_x10) / 10.0);
        draw_slider(
            cr,
            "conv_gain_slider",
            {conv_card.x + pad, cy + 182.0, conv_inner_w, 38.0},
            "Output trim",
            conv_gain_buf,
            static_cast<double>(conv.gain_db_x10) / 10.0,
            -12.0,
            6.0,
            p,
            [this, conv](double val, bool commit) {
                auto next = conv;
                next.gain_db_x10 = static_cast<int8_t>(std::clamp(std::lround(val * 10.0), -120L, 60L));
                if (commit) controller_.post_set_convolver_params(next.enabled, next.wet_pct, next.gain_db_x10);
                else controller_.stage_convolver(next);
            });

        if (conv_prog < 0.995) {
            cairo_pop_group_to_source(cr);
            cairo_paint_with_alpha(cr, conv_prog);
        }
        cairo_restore(cr);
        if (conv_prog < 0.5) {
            hit_regions_.resize(hit_mark);
            slider_zones_.resize(slider_mark);
        }
    }

    // --- Right Card: Hardware Peripherals (Touch PB00, Bi-Color LED, IMU, Sleep) ---
    const std::string per_pill = std::string(dsp::led_mode_label(per.led_mode)) +
        (per.palm_transparency_enabled ? " · Palm" : "");
    draw_collapsible_header(
        cr, "studio_peripherals", {per_card.x, per_card.y, per_card.w, hdr_h},
        "Sensors, palm touch & LED", per_pill, per_prog, false, p);

    if (per_prog > 0.005) {
        const size_t hit_mark = hit_regions_.size();
        const size_t slider_mark = slider_zones_.size();
        cairo_save(cr);
        cairo_rectangle(cr, per_card.x + 1.0, per_card.y + hdr_h, per_card.w - 2.0, std::max(0.0, per_card.h - hdr_h - 1.0));
        cairo_clip(cr);
        if (per_prog < 0.995) {
            cairo_push_group(cr);
        }

        double ppy = per_card.y + hdr_h + 12.0;
        const double ppw = per_card.w - 2.0 * pad;
        const double phalf = (ppw - 16.0) * 0.5;

    draw_toggle_row(
        cr,
        "per_palm_trans",
        {per_card.x + pad - 8.0, ppy, phalf + 8.0, 34.0},
        "Palm transparency",
        "",
        per.palm_transparency_enabled,
        p,
        [this, per]() {
            auto next = per;
            next.palm_transparency_enabled = !next.palm_transparency_enabled;
            controller_.post_set_peripherals(next);
        });

    draw_toggle_row(
        cr,
        "per_wear_detect",
        {per_card.x + pad + phalf + 8.0, ppy, phalf + 8.0, 34.0},
        "IMU wear detect",
        "",
        per.imu_wear_enabled,
        p,
        [this, per]() {
            auto next = per;
            next.imu_wear_enabled = !next.imu_wear_enabled;
            controller_.post_set_peripherals(next);
        });
    ppy += 38.0;

    draw_toggle_row(
        cr,
        "per_head_shake",
        {per_card.x + pad - 8.0, ppy, phalf + 8.0, 34.0},
        "Head-shake gate",
        "",
        per.imu_head_shake_stc_gate,
        p,
        [this, per]() {
            auto next = per;
            next.imu_head_shake_stc_gate = !next.imu_head_shake_stc_gate;
            controller_.post_set_peripherals(next);
        });

    draw_toggle_row(
        cr,
        "per_palm_duck",
        {per_card.x + pad + phalf + 8.0, ppy, phalf + 8.0, 34.0},
        "Duck media on palm",
        "",
        per.palm_duck_media,
        p,
        [this, per]() {
            auto next = per;
            next.palm_duck_media = !next.palm_duck_media;
            controller_.post_set_peripherals(next);
        });
    ppy += 44.0;

    text_.draw(
        cr,
        "Status LED",
        per_card.x + pad,
        ppy + 12.0,
        {FontRole::SansMedium, 13.0, false, 0.0},
        p.text_primary);
    double ldx = per_card.x + pad + 92.0;
    const double ldw = (ppw - 92.0 - 12.0) / 4.0;
    const char* led_lbls[4] = {"Silent", "Minimal", "Standard", "Charge"};
    for (int i = 0; i < 4; ++i) {
        const auto m = static_cast<dsp::LedIndicatorMode>(i);
        draw_button(
            cr,
            "per_led_mode_" + std::to_string(i),
            {ldx, ppy - 4.0, ldw, 28.0},
            led_lbls[i],
            per.led_mode == m ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
            p,
            [this, per, m]() {
                auto next = per;
                next.led_mode = m;
                dsp::heal_led_color_mask(next);
                controller_.post_set_peripherals(next);
            });
        ldx += ldw + 4.0;
    }
    ppy += 34.0;

    draw_toggle_row(
        cr,
        "per_led_white",
        {per_card.x + pad - 8.0, ppy, phalf + 8.0, 32.0},
        "White LED",
        "",
        per.led_white_enabled,
        p,
        [this, per]() {
            auto next = per;
            next.led_white_enabled = !next.led_white_enabled;
            if (next.led_mode != dsp::LedIndicatorMode::OffSilent &&
                !next.led_white_enabled && !next.led_red_enabled) {
                next.led_red_enabled = true;
            }
            controller_.post_set_peripherals(next);
        });

    draw_toggle_row(
        cr,
        "per_led_red",
        {per_card.x + pad + phalf + 8.0, ppy, phalf + 8.0, 32.0},
        "Red LED",
        "",
        per.led_red_enabled,
        p,
        [this, per]() {
            auto next = per;
            next.led_red_enabled = !next.led_red_enabled;
            if (next.led_mode != dsp::LedIndicatorMode::OffSilent &&
                !next.led_white_enabled && !next.led_red_enabled) {
                next.led_white_enabled = true;
            }
            controller_.post_set_peripherals(next);
        });
    ppy += 36.0;

    if (per.led_mode != dsp::LedIndicatorMode::OffSilent) {
        draw_slider(
            cr,
            "per_led_brightness",
            {per_card.x + pad, ppy, ppw, 38.0},
            "LED brightness",
            std::to_string(per.led_brightness_pct) + "%",
            std::clamp<int>(per.led_brightness_pct, 5, 100),
            5.0,
            100.0,
            p,
            [this, per](double val, bool commit) {
                auto next = per;
                next.led_brightness_pct = static_cast<uint8_t>(std::clamp(std::lround(val), 5L, 100L));
                if (commit) controller_.post_set_peripherals(next);
                else controller_.stage_peripherals(next);
            });
        ppy += 46.0;
    }

    draw_slider(
        cr,
        "per_palm_duck_pct",
        {per_card.x + pad, ppy, phalf, 38.0},
        "Palm duck level",
        std::to_string(per.palm_duck_pct) + "%",
        per.palm_duck_pct,
        0.0,
        100.0,
        p,
        [this, per](double val, bool commit) {
            auto next = per;
            next.palm_duck_pct = static_cast<uint8_t>(std::clamp(std::lround(val), 0L, 100L));
            if (commit) controller_.post_set_peripherals(next);
            else controller_.stage_peripherals(next);
        });

    draw_slider(
        cr,
        "per_auto_off",
        {per_card.x + pad + phalf + 16.0, ppy, phalf, 38.0},
        "Auto sleep",
        per.auto_off_minutes == 0 ? "Off" : (std::to_string(per.auto_off_minutes) + " min"),
        per.auto_off_minutes,
        0.0,
        120.0,
        p,
        [this, per](double val, bool commit) {
            auto next = per;
            next.auto_off_minutes = static_cast<uint8_t>(std::clamp(std::lround(val), 0L, 240L));
            if (commit) controller_.post_set_peripherals(next);
            else controller_.stage_peripherals(next);
        });

        if (per_prog < 0.995) {
            cairo_pop_group_to_source(cr);
            cairo_paint_with_alpha(cr, per_prog);
        }
        cairo_restore(cr);
        if (per_prog < 0.5) {
            hit_regions_.resize(hit_mark);
            slider_zones_.resize(slider_mark);
        }
    }

    cairo_restore(cr);
}

bool DesktopStudioUi::update_pro_peq_drag(double lx, double ly) {
    if (!dragging_pro_band_id_.has_value() || !pro_peq_zone_.interactive) {
        return false;
    }
    const Rect& plot = pro_peq_zone_.plot_rect;
    const double norm_x = std::clamp((lx - plot.x) / std::max(1.0, plot.w), 0.0, 1.0);
    const double norm_y = std::clamp((ly - plot.y) / std::max(1.0, plot.h), 0.0, 1.0);
    const double freq_hz = dsp::norm_x_to_freq(norm_x, pro_peq_zone_.min_hz, pro_peq_zone_.max_hz);
    const double gain_db = pro_peq_zone_.max_db - norm_y * (pro_peq_zone_.max_db - pro_peq_zone_.min_db);
    controller_.stage_pro_peq_band_drag(*dragging_pro_band_id_, static_cast<float>(freq_hz), static_cast<float>(gain_db));
    return true;
}

} // namespace openhaylou::desktop::ui
