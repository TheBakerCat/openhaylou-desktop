/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include "core_controller.hpp"
#include "ui/icons.hpp"
#include "ui/text_engine.hpp"
#include "ui/theme.hpp"

#include <cairo.h>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace openhaylou::desktop::ui {

enum class NavTab : uint8_t {
    Sound = 0,
    Studio = 1,
    Controls = 2,
    Devices = 3,
    Update = 4,
    SmartAnc = 5,
};

enum class CatalogFilter : uint8_t {
    All = 0,
    OverEar = 1,
    Earbuds = 2,
    OpenEar = 3,
};

enum class UiCursor : uint8_t {
    Default = 0,
    Pointer = 1,
    Text = 2,
};

struct Rect {
    double x = 0.0;
    double y = 0.0;
    double w = 0.0;
    double h = 0.0;

    [[nodiscard]] bool contains(double px, double py) const noexcept {
        return px >= x && px <= (x + w) && py >= y && py <= (y + h);
    }
};

class DesktopStudioUi {
public:
    explicit DesktopStudioUi(CoreController& controller);

    bool initialize();

    void set_theme(ThemeMode mode) noexcept { theme_mode_ = mode; }
    [[nodiscard]] ThemeMode theme() const noexcept { return theme_mode_; }
    void toggle_theme() noexcept {
        theme_mode_ = (theme_mode_ == ThemeMode::Dark) ? ThemeMode::Light : ThemeMode::Dark;
    }

    void set_active_tab(NavTab tab) noexcept { active_tab_ = tab; }
    [[nodiscard]] NavTab active_tab() const noexcept { return active_tab_; }

    void set_clipboard_handler(std::function<void(std::string_view)> cb) { clipboard_cb_ = std::move(cb); }
    void set_open_url_handler(std::function<void(std::string_view)> cb) { open_url_cb_ = std::move(cb); }
    [[nodiscard]] bool is_animating() const noexcept;

    [[nodiscard]] bool is_dragging() const noexcept {
        return dragging_band_.has_value() || dragging_pro_band_id_.has_value() || !dragging_slider_id_.empty();
    }
    [[nodiscard]] bool is_editing_text() const noexcept {
        return editing_name_ || editing_auracast_code_ || editing_eq_preset_name_;
    }
    [[nodiscard]] bool has_open_modal() const noexcept {
        return logs_modal_open_ || update_modal_open_ || (confirm_dialog_ != ConfirmDialogKind::None);
    }
    [[nodiscard]] UiCursor desired_cursor() const noexcept;
    void cancel_drag();

    // Pure snapshot-driven HiDPI vector render — never blocks on I/O or worker locks.
    void render(cairo_t* cr, double logical_w, double logical_h);

    // Input handlers (return true when UI needs redraw)
    bool on_mouse_move(double lx, double ly);
    bool on_mouse_down(double lx, double ly);
    bool on_mouse_up(double lx, double ly);
    bool on_mouse_wheel(double dy);
    bool on_text_input(std::string_view utf8_chunk);
    bool on_key_special(bool is_backspace, bool is_return, bool is_escape, bool is_deselect_nav = false);

private:
    enum class ButtonVisual {
        Secondary,
        SelectedNeutral,
        PrimaryAccent,
    };

    struct HitRegion {
        std::string id;
        Rect rect;
        std::function<void()> on_click;
    };

    struct EqDragZone {
        bool interactive = false;
        Rect plot_rect{};
        double min_db = -12.0;
        double max_db = 12.0;
    };

    struct ProPeqHandleHit {
        uint32_t band_id = 0;
        double cx = 0.0;
        double cy = 0.0;
    };

    struct ProPeqCanvasZone {
        bool interactive = false;
        Rect plot_rect{};
        double min_db = -15.0;
        double max_db = 15.0;
        double min_hz = 20.0;
        double max_hz = 20000.0;
        std::vector<ProPeqHandleHit> handles;
    };

    struct SliderDragZone {
        std::string id;
        Rect track{};
        double min_val = 0.0;
        double max_val = 100.0;
        std::function<void(double value, bool commit)> on_change;
    };

    enum class ConfirmDialogKind : uint8_t {
        None = 0,
        SwitchBank = 1,
        RebootDfu = 2,
    };

    enum class LogFilterKind : uint8_t {
        All = 0,
        Crashes = 1,
        Runtime = 2,
    };

    struct CollapsibleState {
        bool initialized = false;
        bool expanded = false;
        double progress = 0.0;
    };

    void switch_tab_animated(NavTab tab) noexcept;
    double collapsible_progress(std::string_view id, bool default_expanded);
    bool is_collapsible_expanded(std::string_view id, bool default_expanded) const;
    void toggle_collapsible(std::string_view id, bool default_expanded);
    void draw_collapsible_header(
        cairo_t* cr,
        std::string id,
        Rect header_r,
        std::string_view title,
        std::string_view status_pill,
        double progress,
        bool default_expanded,
        const ThemePalette& p);

    void register_hit(std::string id, Rect r, std::function<void()> on_click);
    [[nodiscard]] bool is_hovered(std::string_view id) const;

    void draw_rounded_rect(cairo_t* cr, Rect r, double radius) const;
    void draw_card(cairo_t* cr, Rect r, const ThemePalette& p) const;
    void draw_button(
        cairo_t* cr,
        std::string id,
        Rect r,
        std::string_view label,
        ButtonVisual visual,
        const ThemePalette& p,
        std::function<void()> on_click,
        std::optional<IconId> icon = std::nullopt);
    void draw_toggle_row(
        cairo_t* cr,
        std::string id,
        Rect r,
        std::string_view title,
        std::string_view subtitle,
        bool enabled,
        const ThemePalette& p,
        std::function<void()> on_toggle);
    void draw_slider(
        cairo_t* cr,
        std::string id,
        Rect r,
        std::string_view label,
        std::string_view value_text,
        double value,
        double min_val,
        double max_val,
        const ThemePalette& p,
        std::function<void(double value, bool commit)> on_change);

    void render_sidebar(cairo_t* cr, Rect r, const UiSnapshot& snap, const ThemePalette& p);
    void render_topbar(cairo_t* cr, Rect r, const UiSnapshot& snap, const ThemePalette& p);
    void render_device_hero_strip(cairo_t* cr, Rect r, const UiSnapshot& snap, const ThemePalette& p);
    void render_equalizer_card(cairo_t* cr, Rect r, const UiSnapshot& snap, const ThemePalette& p);

    void render_sound_tab(cairo_t* cr, Rect r, const UiSnapshot& snap, const ThemePalette& p);
    void render_studio_tab(cairo_t* cr, Rect r, const UiSnapshot& snap, const ThemePalette& p);
    void render_crash_dump_banner(cairo_t* cr, Rect r, const UiSnapshot& snap, const ThemePalette& p);
    void render_update_available_banner(cairo_t* cr, Rect r, const UiSnapshot& snap, const ThemePalette& p);
    void render_smart_anc_tab(cairo_t* cr, Rect r, const UiSnapshot& snap, const ThemePalette& p);
    void render_controls_tab(cairo_t* cr, Rect r, const UiSnapshot& snap, const ThemePalette& p);
    void render_devices_tab(cairo_t* cr, Rect r, const UiSnapshot& snap, const ThemePalette& p);
    void render_update_tab(cairo_t* cr, Rect r, const UiSnapshot& snap, const ThemePalette& p);
    void render_device_logs_modal(cairo_t* cr, double logical_w, double logical_h, const UiSnapshot& snap, const ThemePalette& p);
    void render_update_modal(cairo_t* cr, double logical_w, double logical_h, const UiSnapshot& snap, const ThemePalette& p);
    void render_confirm_modal(cairo_t* cr, double logical_w, double logical_h, const UiSnapshot& snap, const ThemePalette& p);

    bool update_eq_drag(double lx, double ly);
    bool update_pro_peq_drag(double lx, double ly);
    bool update_slider_drag(double lx, bool commit);
    void commit_device_rename(std::string_view current_name);
    void cancel_device_rename();

    CoreController& controller_;
    TextEngine text_;
    ThemeMode theme_mode_ = ThemeMode::Light;
    NavTab active_tab_ = NavTab::Sound;
    CatalogFilter catalog_filter_ = CatalogFilter::All;
    size_t catalog_scroll_offset_ = 0;

    bool editing_name_ = false;
    bool name_select_all_ = false;
    std::string draft_name_;
    Rect rename_box_rect_{};
    std::string pending_tooltip_text_;
    Rect pending_tooltip_anchor_{};

    bool editing_auracast_code_ = false;
    uint32_t auracast_code_target_bid_ = 0;
    std::string draft_auracast_code_;
    Rect auracast_code_box_rect_{};
    Rect auracast_list_rect_{};
    size_t auracast_scroll_offset_ = 0;

    bool editing_eq_preset_name_ = false;
    std::string draft_eq_preset_name_;

    double mouse_x_ = -1000.0;
    double mouse_y_ = -1000.0;
    std::string hovered_id_;

    std::vector<HitRegion> hit_regions_;
    std::vector<SliderDragZone> slider_zones_;
    EqDragZone eq_zone_{};
    ProPeqCanvasZone pro_peq_zone_{};
    std::optional<size_t> dragging_band_;
    std::optional<uint32_t> dragging_pro_band_id_;
    std::string dragging_slider_id_;
    double smart_anc_scroll_y_ = 0.0;
    double smart_anc_max_scroll_ = 0.0;
    double studio_scroll_y_ = 0.0;
    double studio_max_scroll_ = 0.0;
    double controls_scroll_y_ = 0.0;
    double controls_max_scroll_ = 0.0;
    double update_scroll_y_ = 0.0;
    double update_max_scroll_ = 0.0;

    std::chrono::steady_clock::time_point last_frame_time_{};
    bool has_frame_time_ = false;
    double last_dt_ = 1.0 / 60.0;
    double tab_transition_progress_ = 1.0;
    double modal_transition_progress_ = 0.0;
    bool animating_now_ = false;
    std::unordered_map<std::string, CollapsibleState> collapsibles_;

    bool logs_modal_open_ = false;
    LogFilterKind logs_filter_ = LogFilterKind::All;
    bool logs_sort_newest_first_ = true;
    size_t logs_scroll_offset_ = 0;
    std::optional<uint64_t> selected_log_id_;
    std::optional<uint64_t> copied_log_id_;
    std::chrono::steady_clock::time_point copied_log_time_{};
    std::string transient_copy_notice_;
    std::chrono::steady_clock::time_point transient_copy_notice_time_{};

    bool update_modal_open_ = false;
    bool update_select_app_ = true;
    bool update_select_fw_ = true;

    ConfirmDialogKind confirm_dialog_ = ConfirmDialogKind::None;
    uint8_t confirm_target_bank_ = 1;

    std::function<void(std::string_view)> clipboard_cb_;
    std::function<void(std::string_view)> open_url_cb_;
};

} // namespace openhaylou::desktop::ui
