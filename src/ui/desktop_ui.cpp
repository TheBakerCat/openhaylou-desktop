/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "ui/desktop_ui.hpp"

#include "dsp/eq_response.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <sstream>

namespace openhaylou::desktop::ui {

namespace {

constexpr double kPi = 3.14159265358979323846;

std::string format_single_log_clipboard(const DeviceLogEntry& e) {
    std::ostringstream oss;
    oss << "[" << e.captured_at << "] "
        << (e.kind == DeviceLogKind::Crash ? "[CRASH] " : "[LOG] ")
        << e.full_text;
    return oss.str();
}

std::string format_khz(uint32_t hz) {
    char buf[32];
    if (hz % 1000 == 0) {
        std::snprintf(buf, sizeof(buf), "%u kHz", hz / 1000);
    } else {
        std::snprintf(buf, sizeof(buf), "%.1f kHz", static_cast<double>(hz) / 1000.0);
    }
    return buf;
}

const char* eq_preset_consumer_label(phon::EqPreset preset) {
    switch (preset) {
        case phon::EqPreset::Default:   return "Balanced";
        case phon::EqPreset::Subwoofer: return "Bass boost";
        case phon::EqPreset::Bass:      return "Deep bass";
        case phon::EqPreset::Rock:      return "Rock";
        case phon::EqPreset::Classical: return "Classical";
        case phon::EqPreset::Soft:      return "Soft";
        case phon::EqPreset::Vocal:     return "Vocal";
        case phon::EqPreset::Pop:       return "Pop";
        case phon::EqPreset::Outdoor:   return "Outdoor";
        case phon::EqPreset::Custom:    return "Custom";
    }
    return "Balanced";
}

const char* gesture_trigger_label(phon::TouchGestureTrigger t) {
    switch (t) {
        case phon::TouchGestureTrigger::SingleTap: return "Single tap";
        case phon::TouchGestureTrigger::DoubleTap: return "Double tap";
        case phon::TouchGestureTrigger::TripleTap: return "Triple tap";
        case phon::TouchGestureTrigger::LongPress: return "Touch & hold";
    }
    return "Tap";
}

const char* gesture_action_label(phon::TouchGestureAction a) {
    switch (a) {
        case phon::TouchGestureAction::None:           return "Off";
        case phon::TouchGestureAction::PlayPause:      return "Play / Pause";
        case phon::TouchGestureAction::NextTrack:      return "Next track";
        case phon::TouchGestureAction::PreviousTrack:  return "Previous track";
        case phon::TouchGestureAction::VolumeUp:       return "Volume up";
        case phon::TouchGestureAction::VolumeDown:     return "Volume down";
        case phon::TouchGestureAction::VoiceAssistant: return "Voice assistant";
        case phon::TouchGestureAction::CycleAncMode:   return "Noise control";
        case phon::TouchGestureAction::ToggleGameMode: return "Game mode";
    }
    return "Play / Pause";
}

const char* form_factor_label(phon::DeviceFormFactor ff) {
    switch (ff) {
        case phon::DeviceFormFactor::OverEarHeadphone:      return "Over-ear";
        case phon::DeviceFormFactor::TwsInEar:              return "Earbuds";
        case phon::DeviceFormFactor::OpenEarBoneConduction: return "Bone conduction";
        case phon::DeviceFormFactor::OpenEarHookOrClip:     return "Open-ear";
    }
    return "Audio";
}

bool matches_catalog_filter(const phon::DeviceProfile& prof, CatalogFilter filter) {
    switch (filter) {
        case CatalogFilter::All:
            return true;
        case CatalogFilter::OverEar:
            return prof.form_factor == phon::DeviceFormFactor::OverEarHeadphone;
        case CatalogFilter::Earbuds:
            return prof.form_factor == phon::DeviceFormFactor::TwsInEar;
        case CatalogFilter::OpenEar:
            return prof.form_factor == phon::DeviceFormFactor::OpenEarBoneConduction ||
                   prof.form_factor == phon::DeviceFormFactor::OpenEarHookOrClip;
    }
    return true;
}

const char* friendly_ota_stage(phon::OtaPhase phase) {
    switch (phase) {
        case phon::OtaPhase::Idle:               return "Ready to install";
        case phon::OtaPhase::ValidatingUfw:      return "Checking package...";
        case phon::OtaPhase::PrimingSppSlot:
        case phon::OtaPhase::Authenticating:
        case phon::OtaPhase::QueryingTargetInfo: return "Connecting to headphones...";
        case phon::OtaPhase::ReadingFileOffset:
        case phon::OtaPhase::InquiringCanUpdate:
        case phon::OtaPhase::EnteringUpdateMode: return "Preparing update...";
        case phon::OtaPhase::TransferringBlocks: return "Installing update...";
        case phon::OtaPhase::VerifyingOnDevice:  return "Verifying installation...";
        case phon::OtaPhase::Rebooting:          return "Restarting headphones...";
        case phon::OtaPhase::Succeeded:          return "Update complete";
        case phon::OtaPhase::Failed:             return "Update did not complete";
        case phon::OtaPhase::Cancelled:          return "Update cancelled";
    }
    return "Ready";
}

void pop_last_utf8_codepoint(std::string& s) {
    if (s.empty()) {
        return;
    }
    size_t i = s.size() - 1;
    while (i > 0 && (static_cast<unsigned char>(s[i]) & 0xC0u) == 0x80u) {
        --i;
    }
    s.erase(i);
}

size_t utf8_codepoint_length(unsigned char lead) noexcept {
    if ((lead & 0x80u) == 0x00u) return 1;
    if ((lead & 0xE0u) == 0xC0u) return 2;
    if ((lead & 0xF0u) == 0xE0u) return 3;
    if ((lead & 0xF8u) == 0xF0u) return 4;
    return 1;
}

std::string trim_ascii_whitespace(std::string_view sv) {
    auto is_ws = [](char c) noexcept {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    };
    while (!sv.empty() && is_ws(sv.front())) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && is_ws(sv.back())) {
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

bool supports_smart_anc_lab(const UiSnapshot& snap) noexcept {
    if (snap.firmware_flavor != phon::FirmwareFlavor::Phon || !snap.phon_capabilities) {
        return false;
    }
    constexpr uint64_t kMask =
        phon::PhonFeatureFlags::QuietRoomAnc |
        phon::PhonFeatureFlags::HoodMode |
        phon::PhonFeatureFlags::FitSealCalib |
        phon::PhonFeatureFlags::AntiShockDrc |
        phon::PhonFeatureFlags::HumNotchTracker |
        phon::PhonFeatureFlags::SpeakToChat |
        phon::PhonFeatureFlags::TransparencyProfiles;
    return (snap.phon_capabilities->feature_flags.raw & kMask) != 0ULL;
}

const char* fit_state_label(phon::PhonFitState s) noexcept {
    switch (s) {
        case phon::PhonFitState::Idle:         return "Idle";
        case phon::PhonFitState::CapturingRef: return "Capturing ref…";
        case phon::PhonFitState::Checking:     return "Checking seal…";
        case phon::PhonFitState::Ready:        return "Ready";
        case phon::PhonFitState::NoisyEnv:     return "Noisy environment";
        case phon::PhonFitState::AncRequired:  return "ANC required";
        case phon::PhonFitState::RefMissing:   return "Ref missing";
        case phon::PhonFitState::Error:        return "Error";
    }
    return "Unknown";
}

std::string format_db_x10(int32_t db_x10) {
    const bool neg = db_x10 < 0;
    const int32_t abs_v = neg ? -db_x10 : db_x10;
    return std::string(neg ? "-" : "+") +
           std::to_string(abs_v / 10) + "." + std::to_string(abs_v % 10) + " dB";
}

std::string phon_codec_rate_label(const UiSnapshot& snap) {
    const char* cname = nullptr;
    switch (snap.phon_codec) {
        case 7: cname = "USB-C Audio (UAC)"; break;
        case 4: cname = "LC3 Unicast"; break;
        case 5: cname = "Auracast BIS"; break;
        case 3: cname = "LDAC"; break;
        case 2: cname = "AAC"; break;
        case 1: cname = "SBC"; break;
        case 6: cname = "HFP mSBC"; break;
        default:
            switch (snap.phon_audio_mode) {
                case 0: cname = "LDAC"; break;
                case 1: cname = "AAC/SBC"; break;
                case 2: cname = "LC3 Unicast"; break;
                case 3: cname = "Auracast BIS"; break;
                default: cname = "Idle"; break;
            }
            break;
    }
    std::string out(cname);
    if (snap.phon_sample_rate_hz > 0) {
        out += " · ";
        out += format_khz(snap.phon_sample_rate_hz);
    }
    return out;
}

const char* auracast_state_label(uint8_t state) noexcept {
    switch (state) {
        case 0: return "Idle";
        case 1: return "Scanning";
        case 2: return "PA Synced";
        case 3: return "Code Required";
        case 4: return "Synced";
        default: return "Idle";
    }
}

} // namespace

DesktopStudioUi::DesktopStudioUi(CoreController& controller)
    : controller_(controller) {}

bool DesktopStudioUi::initialize() {
    return text_.initialize(controller_.font_candidates());
}

void DesktopStudioUi::switch_tab_animated(NavTab tab) noexcept {
    if (active_tab_ != tab) {
        active_tab_ = tab;
        tab_transition_progress_ = 0.0;
        animating_now_ = true;
    }
}

bool DesktopStudioUi::is_animating() const noexcept {
    return animating_now_;
}

double DesktopStudioUi::collapsible_progress(std::string_view id, bool default_expanded) {
    auto it = collapsibles_.find(std::string(id));
    if (it == collapsibles_.end()) {
        CollapsibleState st{};
        st.initialized = true;
        st.expanded = default_expanded;
        st.progress = default_expanded ? 1.0 : 0.0;
        it = collapsibles_.emplace(std::string(id), st).first;
    }
    const double target = it->second.expanded ? 1.0 : 0.0;
    const double diff = target - it->second.progress;
    if (std::abs(diff) < 0.002) {
        it->second.progress = target;
    } else {
        const double alpha = 1.0 - std::exp(-18.0 * std::clamp(last_dt_, 0.001, 0.05));
        it->second.progress += diff * alpha;
        animating_now_ = true;
    }
    return it->second.progress;
}

bool DesktopStudioUi::is_collapsible_expanded(std::string_view id, bool default_expanded) const {
    auto it = collapsibles_.find(std::string(id));
    if (it == collapsibles_.end()) {
        return default_expanded;
    }
    return it->second.expanded;
}

void DesktopStudioUi::toggle_collapsible(std::string_view id, bool default_expanded) {
    auto it = collapsibles_.find(std::string(id));
    if (it == collapsibles_.end()) {
        CollapsibleState st{};
        st.initialized = true;
        st.expanded = !default_expanded;
        st.progress = default_expanded ? 1.0 : 0.0;
        collapsibles_.emplace(std::string(id), st);
    } else {
        it->second.expanded = !it->second.expanded;
    }
    animating_now_ = true;
}

void DesktopStudioUi::draw_collapsible_header(
    cairo_t* cr,
    std::string id,
    Rect header_r,
    std::string_view title,
    std::string_view status_pill,
    double progress,
    bool default_expanded,
    const ThemePalette& p) {
    const std::string hit_id = "coll_hdr_" + id;
    const bool hovered = is_hovered(hit_id);
    if (hovered) {
        draw_rounded_rect(cr, {header_r.x + 2.0, header_r.y + 2.0, header_r.w - 4.0, header_r.h - 4.0},
                          LayoutMetrics::kCardRadius - 2.0);
        set_source(cr, p.bg_hover.with_alpha(0.32));
        cairo_fill(cr);
    }

    const double pad = LayoutMetrics::kCardPadding;
    const double chev_size = 16.0;
    const double chev_cx = header_r.x + header_r.w - pad - chev_size * 0.5;
    const double chev_cy = header_r.y + header_r.h * 0.5;

    cairo_save(cr);
    cairo_translate(cr, chev_cx, chev_cy);
    cairo_rotate(cr, (progress - 1.0) * (0.5 * kPi));
    draw_icon(cr, IconId::ChevronDown, -chev_size * 0.5, -chev_size * 0.5, chev_size, p.text_secondary);
    cairo_restore(cr);

    double title_max_w = header_r.w - 2.0 * pad - 28.0;
    if (!status_pill.empty()) {
        const TextStyle pill_ts{FontRole::SansMedium, 11.5, false, 0.0};
        const std::string fit_pill = text_.ellipsize(status_pill, pill_ts, std::min(160.0, header_r.w * 0.36));
        const double pw = text_.measure(fit_pill, pill_ts).width + 18.0;
        const Rect pill_r{header_r.x + header_r.w - pad - 26.0 - pw, header_r.y + (header_r.h - 24.0) * 0.5, pw, 24.0};
        draw_rounded_rect(cr, pill_r, LayoutMetrics::kBadgeRadius);
        set_source(cr, p.bg_raised);
        cairo_fill(cr);
        text_.draw_in_row(cr, fit_pill, pill_r.x + 9.0, pill_r.y, pill_r.h, pill_ts, p.text_secondary);
        title_max_w = std::max(80.0, pill_r.x - (header_r.x + pad) - 12.0);
    }

    const TextStyle title_ts{FontRole::SansMedium, 15.5, false, 0.0};
    const std::string fit_title = text_.ellipsize(title, title_ts, title_max_w);
    text_.draw_in_row(cr, fit_title, header_r.x + pad, header_r.y, header_r.h, title_ts, p.text_primary);

    if (progress > 0.01) {
        cairo_move_to(cr, header_r.x + pad, header_r.y + header_r.h);
        cairo_line_to(cr, header_r.x + header_r.w - pad, header_r.y + header_r.h);
        set_source(cr, p.hairline.with_alpha(p.hairline.a * progress));
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
    }

    register_hit(hit_id, header_r, [this, key = std::move(id), default_expanded]() {
        toggle_collapsible(key, default_expanded);
    });
}

void DesktopStudioUi::cancel_drag() {
    if (dragging_band_.has_value()) {
        dragging_band_.reset();
        controller_.post_commit_staged_custom_eq();
    }
    if (dragging_pro_band_id_.has_value()) {
        dragging_pro_band_id_.reset();
        controller_.post_commit_pro_peq_ram();
    }
    if (!dragging_slider_id_.empty()) {
        update_slider_drag(mouse_x_, true);
        dragging_slider_id_.clear();
    }
}

void DesktopStudioUi::register_hit(std::string id, Rect r, std::function<void()> on_click) {
    hit_regions_.push_back(HitRegion{std::move(id), r, std::move(on_click)});
}

bool DesktopStudioUi::is_hovered(std::string_view id) const {
    return !hovered_id_.empty() && hovered_id_ == id;
}

void DesktopStudioUi::draw_rounded_rect(cairo_t* cr, Rect r, double radius) const {
    const double rad = std::min({radius, r.w * 0.5, r.h * 0.5});
    if (rad <= 0.0) {
        cairo_rectangle(cr, r.x, r.y, r.w, r.h);
        return;
    }
    cairo_new_sub_path(cr);
    cairo_arc(cr, r.x + r.w - rad, r.y + rad, rad, -0.5 * kPi, 0.0);
    cairo_arc(cr, r.x + r.w - rad, r.y + r.h - rad, rad, 0.0, 0.5 * kPi);
    cairo_arc(cr, r.x + rad, r.y + r.h - rad, rad, 0.5 * kPi, kPi);
    cairo_arc(cr, r.x + rad, r.y + rad, rad, kPi, 1.5 * kPi);
    cairo_close_path(cr);
}

void DesktopStudioUi::draw_card(cairo_t* cr, Rect r, const ThemePalette& p) const {
    if (p.mode == ThemeMode::Light) {
        draw_rounded_rect(cr, {r.x, r.y + 1.0, r.w, r.h}, LayoutMetrics::kCardRadius);
        set_source(cr, Color::hex(0x000000, 0.035));
        cairo_fill(cr);
    }
    draw_rounded_rect(cr, r, LayoutMetrics::kCardRadius);
    set_source(cr, p.bg_card);
    cairo_fill_preserve(cr);
    set_source(cr, p.hairline);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
}

void DesktopStudioUi::draw_button(
    cairo_t* cr,
    std::string id,
    Rect r,
    std::string_view label,
    ButtonVisual visual,
    const ThemePalette& p,
    std::function<void()> on_click,
    std::optional<IconId> icon) {
    const bool hovered = is_hovered(id);
    draw_rounded_rect(cr, r, LayoutMetrics::kControlRadius);

    Color bg = p.bg_raised;
    Color fg = p.text_secondary;
    Color border = p.hairline;
    bool draw_border = true;

    if (visual == ButtonVisual::PrimaryAccent) {
        bg = p.accent;
        if (hovered) {
            bg = Color{
                std::min(1.0, bg.r * 1.06),
                std::min(1.0, bg.g * 1.06),
                std::min(1.0, bg.b * 1.06),
                1.0
            };
        }
        fg = p.accent_fg;
        draw_border = false;
    } else if (visual == ButtonVisual::SelectedNeutral) {
        if (p.mode == ThemeMode::Dark) {
            bg = hovered ? Color::hex(0x423320) : Color::hex(0x362A1B);
            fg = Color::hex(0xFDE6C4);
            border = Color::hex(0xE59934, 0.72);
        } else {
            bg = Color::hex(0x18181B);
            fg = Color::hex(0xFFFFFF);
            draw_border = false;
        }
    } else {
        fg = p.text_primary;
        if (hovered) {
            bg = p.bg_hover;
        }
    }

    set_source(cr, bg);
    cairo_fill_preserve(cr);
    if (draw_border) {
        set_source(cr, border);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
    } else {
        cairo_new_path(cr);
    }

    if (label.empty() && icon.has_value()) {
        draw_icon(cr, *icon, r.x + (r.w - 15.0) * 0.5, r.y + (r.h - 15.0) * 0.5, 15.0, fg);
    } else {
        const TextStyle ts{
            visual == ButtonVisual::Secondary ? FontRole::SansRegular : FontRole::SansMedium,
            13.5,
            false,
            0.0
        };
        const std::string fit_label = text_.ellipsize(label, ts, std::max(16.0, r.w - (icon.has_value() ? 34.0 : 16.0)));
        const double text_w = text_.measure(fit_label, ts).width;
        const double icon_space = icon.has_value() ? 22.0 : 0.0;
        const double total_w = icon_space + text_w;
        const double start_x = r.x + std::max(8.0, (r.w - total_w) * 0.5);

        if (icon.has_value()) {
            draw_icon(cr, *icon, start_x, r.y + (r.h - 15.0) * 0.5, 15.0, fg);
        }
        text_.draw_in_row(cr, fit_label, start_x + icon_space, r.y, r.h, ts, fg);
    }

    register_hit(std::move(id), r, std::move(on_click));
}

void DesktopStudioUi::draw_toggle_row(
    cairo_t* cr,
    std::string id,
    Rect r,
    std::string_view title,
    std::string_view subtitle,
    bool enabled,
    const ThemePalette& p,
    std::function<void()> on_toggle) {
    const bool hovered = is_hovered(id);
    if (hovered) {
        draw_rounded_rect(cr, r, LayoutMetrics::kControlRadius);
        set_source(cr, p.bg_raised.with_alpha(0.7));
        cairo_fill(cr);
    }

    const double pad_x = 8.0;
    const double switch_w = 40.0;
    const double switch_h = 22.0;
    const double switch_x = r.x + r.w - pad_x - switch_w;
    const double switch_y = r.y + (r.h - switch_h) * 0.5;

    const TextStyle title_ts{FontRole::SansMedium, 14.0, false, 0.0};
    const TextStyle sub_ts{FontRole::SansRegular, 12.5, false, 0.0};

    if (subtitle.empty()) {
        text_.draw_in_row(cr, title, r.x + pad_x, r.y, r.h, title_ts, p.text_primary);
    } else {
        text_.draw(cr, title, r.x + pad_x, r.y + 20.0, title_ts, p.text_primary);
        const std::string trimmed = text_.ellipsize(subtitle, sub_ts, switch_x - (r.x + pad_x) - 16.0);
        text_.draw(cr, trimmed, r.x + pad_x, r.y + 38.0, sub_ts, p.text_secondary);
    }

    draw_rounded_rect(cr, {switch_x, switch_y, switch_w, switch_h}, 11.0);
    set_source(cr, enabled ? p.accent : p.bg_hover);
    cairo_fill_preserve(cr);
    set_source(cr, p.hairline);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    const double knob_r = 8.5;
    const double knob_cx = enabled ? (switch_x + switch_w - 11.0) : (switch_x + 11.0);
    const double knob_cy = switch_y + switch_h * 0.5;
    cairo_arc(cr, knob_cx, knob_cy, knob_r, 0.0, 2.0 * kPi);
    set_source(cr, enabled ? p.accent_fg : Color::hex(0xFFFFFF));
    cairo_fill(cr);

    register_hit(std::move(id), r, std::move(on_toggle));
}

void DesktopStudioUi::draw_slider(
    cairo_t* cr,
    std::string id,
    Rect r,
    std::string_view label,
    std::string_view value_text,
    double value,
    double min_val,
    double max_val,
    const ThemePalette& p,
    std::function<void(double value, bool commit)> on_change) {
    const double span = std::max(1e-6, max_val - min_val);
    const double frac = std::clamp((value - min_val) / span, 0.0, 1.0);

    text_.draw(cr, label, r.x, r.y + 13.0, {FontRole::SansRegular, 12.5, false, 0.0}, p.text_secondary);
    text_.draw_right_in_row(
        cr, value_text, r.x + r.w, r.y, 18.0, {FontRole::SansMedium, 12.5, false, 0.0}, p.text_primary);

    const Rect track{r.x, r.y + 22.0, r.w, 6.0};
    draw_rounded_rect(cr, track, 3.0);
    set_source(cr, p.bg_hover);
    cairo_fill(cr);

    const double fill_w = std::max(0.0, track.w * frac);
    if (fill_w > 1.0) {
        draw_rounded_rect(cr, {track.x, track.y, fill_w, track.h}, 3.0);
        set_source(cr, p.accent);
        cairo_fill(cr);
    }

    const double knob_x = track.x + fill_w;
    const double knob_y = track.y + track.h * 0.5;
    const bool active = (dragging_slider_id_ == id) || is_hovered(id);
    cairo_arc(cr, knob_x, knob_y, active ? 7.0 : 6.0, 0.0, 2.0 * kPi);
    set_source(cr, p.bg_card);
    cairo_fill_preserve(cr);
    set_source(cr, p.accent);
    cairo_set_line_width(cr, 2.0);
    cairo_stroke(cr);

    slider_zones_.push_back(SliderDragZone{
        std::move(id),
        track,
        min_val,
        max_val,
        std::move(on_change),
    });
}

void DesktopStudioUi::render(cairo_t* cr, double logical_w, double logical_h) {
    const auto now = std::chrono::steady_clock::now();
    if (has_frame_time_) {
        const double raw_dt = std::chrono::duration<double>(now - last_frame_time_).count();
        last_dt_ = std::clamp(raw_dt, 0.001, 0.05);
    } else {
        has_frame_time_ = true;
        last_dt_ = 1.0 / 60.0;
    }
    last_frame_time_ = now;
    animating_now_ = false;

    if (tab_transition_progress_ < 0.999) {
        const double alpha = 1.0 - std::exp(-20.0 * last_dt_);
        tab_transition_progress_ += (1.0 - tab_transition_progress_) * alpha;
        if (tab_transition_progress_ >= 0.995) {
            tab_transition_progress_ = 1.0;
        } else {
            animating_now_ = true;
        }
    }

    const bool any_modal_open =
        logs_modal_open_ || update_modal_open_ || (confirm_dialog_ != ConfirmDialogKind::None);
    if (copied_log_id_.has_value()) {
        if (now - copied_log_time_ >= std::chrono::milliseconds(1500)) {
            copied_log_id_.reset();
        } else if (logs_modal_open_) {
            animating_now_ = true;
        }
    }
    if (!transient_copy_notice_.empty()) {
        if (now - transient_copy_notice_time_ >= std::chrono::milliseconds(2500)) {
            transient_copy_notice_.clear();
        } else if (logs_modal_open_) {
            animating_now_ = true;
        }
    }
    const double modal_target = any_modal_open ? 1.0 : 0.0;
    if (std::abs(modal_target - modal_transition_progress_) < 0.005) {
        modal_transition_progress_ = modal_target;
    } else {
        const double alpha = 1.0 - std::exp(-22.0 * last_dt_);
        modal_transition_progress_ += (modal_target - modal_transition_progress_) * alpha;
        animating_now_ = true;
    }

    hit_regions_.clear();
    slider_zones_.clear();
    eq_zone_ = EqDragZone{};
    pro_peq_zone_ = ProPeqCanvasZone{};
    rename_box_rect_ = Rect{};
    auracast_code_box_rect_ = Rect{};
    auracast_list_rect_ = Rect{};
    pending_tooltip_text_.clear();
    pending_tooltip_anchor_ = Rect{};

    const auto snap_ptr = controller_.snapshot();
    const UiSnapshot& snap = *snap_ptr;
    if (active_tab_ == NavTab::SmartAnc && !supports_smart_anc_lab(snap)) {
        active_tab_ = NavTab::Sound;
    }
    const ThemePalette p = make_palette(theme_mode_);

    cairo_rectangle(cr, 0.0, 0.0, logical_w, logical_h);
    set_source(cr, p.bg_page);
    cairo_fill(cr);

    const double sidebar_w = LayoutMetrics::kSidebarWidth;
    const double topbar_h = LayoutMetrics::kTopbarHeight;

    render_sidebar(cr, {0.0, 0.0, sidebar_w, logical_h}, snap, p);
    render_topbar(cr, {sidebar_w, 0.0, logical_w - sidebar_w, topbar_h}, snap, p);

    double content_y = topbar_h + 12.0;
    const double content_x = sidebar_w + LayoutMetrics::kPagePadding;
    const double content_w = logical_w - sidebar_w - 2.0 * LayoutMetrics::kPagePadding;

    // Non-intrusive inline silent crash dump banner (F3)
    if (snap.crash_dump.present && !snap.crash_dump.dismissed) {
        const Rect banner_rect{content_x, content_y, content_w, 44.0};
        render_crash_dump_banner(cr, banner_rect, snap, p);
        content_y += 56.0;
    }

    // Dismissible GitHub Releases update available banner
    const bool has_update_offer =
        (snap.update_summary.app_update.available || snap.update_summary.fw_update.available) &&
        !snap.update_banner_dismissed &&
        !(snap.update_summary.app_update.tag_name == snap.skipped_app_tag &&
          snap.update_summary.fw_update.tag_name == snap.skipped_fw_tag);
    if (has_update_offer) {
        const Rect upd_banner{content_x, content_y, content_w, 44.0};
        render_update_available_banner(cr, upd_banner, snap, p);
        content_y += 56.0;
    }

    const Rect content_rect{
        content_x,
        content_y,
        content_w,
        std::max(120.0, logical_h - content_y - 24.0)
    };

    if (snap.firmware_flavor != phon::FirmwareFlavor::Phon &&
        (active_tab_ == NavTab::Studio || active_tab_ == NavTab::SmartAnc)) {
        active_tab_ = NavTab::Sound;
    }

    const bool animate_tab = (tab_transition_progress_ < 0.999);
    if (animate_tab) {
        cairo_save(cr);
        cairo_push_group(cr);
        cairo_translate(cr, 0.0, (1.0 - tab_transition_progress_) * 6.0);
    }

    switch (active_tab_) {
        case NavTab::Sound:
            render_sound_tab(cr, content_rect, snap, p);
            break;
        case NavTab::Studio:
            render_studio_tab(cr, content_rect, snap, p);
            break;
        case NavTab::SmartAnc:
            render_smart_anc_tab(cr, content_rect, snap, p);
            break;
        case NavTab::Controls:
            render_controls_tab(cr, content_rect, snap, p);
            break;
        case NavTab::Devices:
            render_devices_tab(cr, content_rect, snap, p);
            break;
        case NavTab::Update:
            render_update_tab(cr, content_rect, snap, p);
            break;
    }

    if (animate_tab) {
        cairo_pop_group_to_source(cr);
        cairo_paint_with_alpha(cr, 0.72 + 0.28 * tab_transition_progress_);
        cairo_restore(cr);
    }

    if (any_modal_open) {
        hit_regions_.clear();
        slider_zones_.clear();
        if (confirm_dialog_ != ConfirmDialogKind::None) {
            render_confirm_modal(cr, logical_w, logical_h, snap, p);
        } else if (logs_modal_open_) {
            render_device_logs_modal(cr, logical_w, logical_h, snap, p);
        } else if (update_modal_open_) {
            render_update_modal(cr, logical_w, logical_h, snap, p);
        }
    }

    if (!pending_tooltip_text_.empty() && !any_modal_open) {
        const TextStyle tt_ts{FontRole::SansRegular, 12.0, false, 0.0};
        const double tw = text_.measure(pending_tooltip_text_, tt_ts).width + 16.0;
        const double th = 24.0;
        double tx = pending_tooltip_anchor_.x;
        if (tx + tw > logical_w - 12.0) {
            tx = std::max(12.0, logical_w - 12.0 - tw);
        }
        double ty = pending_tooltip_anchor_.y + pending_tooltip_anchor_.h + 6.0;
        if (ty + th > logical_h - 12.0) {
            ty = std::max(12.0, pending_tooltip_anchor_.y - th - 6.0);
        }
        const Rect tr{tx, ty, tw, th};
        if (p.mode == ThemeMode::Light) {
            draw_rounded_rect(cr, {tr.x, tr.y + 1.0, tr.w, tr.h}, LayoutMetrics::kBadgeRadius);
            set_source(cr, Color::hex(0x000000, 0.06));
            cairo_fill(cr);
        }
        draw_rounded_rect(cr, tr, LayoutMetrics::kBadgeRadius);
        set_source(cr, p.mode == ThemeMode::Dark ? p.bg_raised : p.bg_card);
        cairo_fill_preserve(cr);
        set_source(cr, p.hairline);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
        text_.draw_in_row(cr, pending_tooltip_text_, tr.x + 8.0, tr.y, tr.h, tt_ts, p.text_secondary);
    }
}

void DesktopStudioUi::render_sidebar(cairo_t* cr, Rect r, const UiSnapshot& snap, const ThemePalette& p) {
    cairo_rectangle(cr, r.x, r.y, r.w, r.h);
    set_source(cr, p.bg_sidebar);
    cairo_fill(cr);

    cairo_move_to(cr, r.x + r.w - 0.5, r.y);
    cairo_line_to(cr, r.x + r.w - 0.5, r.y + r.h);
    set_source(cr, p.hairline);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    const double pad = LayoutMetrics::kCompactPadding;

    // Clean brand header (no hex codes, no sparkles, no technical tags)
    draw_icon(cr, IconId::Headphones, r.x + pad + 4.0, r.y + 23.0, 18.0, p.text_primary);
    text_.draw(
        cr,
        "OpenHaylou",
        r.x + pad + 30.0,
        r.y + 37.0,
        {FontRole::SansSemibold, 16.5, false, 0.0},
        p.text_primary);

    struct NavItem {
        NavTab tab;
        IconId icon;
        const char* label;
    };
    std::vector<NavItem> items{
        {NavTab::Sound,    IconId::SoundWave,     "Sound"},
    };
    if (snap.firmware_flavor == phon::FirmwareFlavor::Phon) {
        items.push_back({NavTab::Studio, IconId::StudioSliders, "Pro Studio"});
    }
    if (supports_smart_anc_lab(snap)) {
        items.push_back({NavTab::SmartAnc, IconId::AncShield, "Smart ANC"});
    }
    items.push_back({NavTab::Controls, IconId::ControlsTouch, "Controls"});
    items.push_back({NavTab::Devices,  IconId::DevicesLink,   "Devices"});
    items.push_back({NavTab::Update,   IconId::UpdateArrow,   "Update"});

    double y = r.y + 76.0;
    for (const auto& item : items) {
        const Rect row{r.x + pad, y, r.w - 2.0 * pad, LayoutMetrics::kNavRowHeight};
        const std::string id = "nav_" + std::to_string(static_cast<int>(item.tab));
        const bool active = (active_tab_ == item.tab);
        const bool hovered = is_hovered(id);

        if (active || hovered) {
            draw_rounded_rect(cr, row, LayoutMetrics::kControlRadius);
            set_source(cr, active ? p.bg_card : p.bg_hover.with_alpha(0.6));
            cairo_fill_preserve(cr);
            if (active) {
                set_source(cr, p.hairline);
                cairo_set_line_width(cr, 1.0);
                cairo_stroke(cr);
            } else {
                cairo_new_path(cr);
            }
        }

        if (active) {
            cairo_arc(cr, row.x + row.w - 14.0, row.y + row.h * 0.5, 3.0, 0.0, 2.0 * kPi);
            set_source(cr, p.accent);
            cairo_fill(cr);
        }

        draw_icon(cr, item.icon, row.x + 12.0, row.y + 12.0, 16.0, active ? p.text_primary : p.text_muted);
        text_.draw_in_row(
            cr,
            item.label,
            row.x + 38.0,
            row.y,
            row.h,
            {active ? FontRole::SansMedium : FontRole::SansRegular, 14.5, false, 0.0},
            active ? p.text_primary : p.text_secondary);

        const NavTab target = item.tab;
        register_hit(id, row, [this, target]() {
            editing_name_ = false;
            switch_tab_animated(target);
        });
        y += LayoutMetrics::kNavRowHeight + LayoutMetrics::kNavRowGap;
    }

    // Bottom active device card — click to switch device
    const auto& st = snap.device_state;
    const auto& prof = snap.device_profile;
    const Rect dev_box{r.x + pad, r.y + r.h - 116.0, r.w - 2.0 * pad, 96.0};
    const bool dev_hover = is_hovered("sidebar_device_card");
    draw_rounded_rect(cr, dev_box, LayoutMetrics::kCardRadius);
    set_source(cr, dev_hover ? p.bg_hover : p.bg_card);
    cairo_fill_preserve(cr);
    set_source(cr, p.hairline);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    const bool connected = (st.connection == phon::ConnectionState::Connected);
    cairo_arc(cr, dev_box.x + 16.0, dev_box.y + 24.0, 3.5, 0.0, 2.0 * kPi);
    set_source(cr, connected ? p.positive : p.text_muted);
    cairo_fill(cr);

    const std::string dev_name = st.bluetooth_name.empty() ? prof.display_name : st.bluetooth_name;
    const std::string fit_name = text_.ellipsize(dev_name, {FontRole::SansMedium, 13.5, false, 0.0}, dev_box.w - 38.0);
    text_.draw(cr, fit_name, dev_box.x + 26.0, dev_box.y + 28.0, {FontRole::SansMedium, 13.5, false, 0.0}, p.text_primary);

    text_.draw(
        cr,
        form_factor_label(prof.form_factor),
        dev_box.x + 16.0,
        dev_box.y + 48.0,
        {FontRole::SansRegular, 12.0, false, 0.0},
        p.text_muted);

    std::optional<uint8_t> primary_pct = st.battery.single_percent;
    if (prof.capabilities.supports_tws_battery) {
        if (st.battery.left_percent.has_value() && st.battery.right_percent.has_value()) {
            primary_pct = std::min(*st.battery.left_percent, *st.battery.right_percent);
        } else if (st.battery.left_percent.has_value()) {
            primary_pct = st.battery.left_percent;
        } else if (st.battery.right_percent.has_value()) {
            primary_pct = st.battery.right_percent;
        }
    }
    const std::string pct_str = (connected && primary_pct.has_value())
        ? (std::to_string(*primary_pct) + "%")
        : "—";
    text_.draw_right_in_row(
        cr, pct_str, dev_box.x + dev_box.w - 14.0, dev_box.y + 34.0, 20.0,
        {FontRole::MonoMedium, 12.0, true, 0.0}, p.text_secondary);

    const Rect bar_bg{dev_box.x + 16.0, dev_box.y + 68.0, dev_box.w - 32.0, 5.0};
    draw_rounded_rect(cr, bar_bg, 2.5);
    set_source(cr, p.bg_raised);
    cairo_fill(cr);

    if (connected && primary_pct.has_value()) {
        const uint8_t clamped_pct = std::min<uint8_t>(*primary_pct, 100u);
        const Rect bar_fg{bar_bg.x, bar_bg.y, bar_bg.w * (static_cast<double>(clamped_pct) / 100.0), 5.0};
        if (bar_fg.w > 1.0) {
            draw_rounded_rect(cr, bar_fg, 2.5);
            const bool any_chg = st.battery.left_charging || st.battery.right_charging || st.battery.case_charging;
            set_source(cr, (any_chg || clamped_pct >= 20) ? p.positive : p.danger);
            cairo_fill(cr);
        }
    }

    register_hit("sidebar_device_card", dev_box, [this]() {
        editing_name_ = false;
        switch_tab_animated(NavTab::Devices);
    });
}

void DesktopStudioUi::render_topbar(cairo_t* cr, Rect r, const UiSnapshot& snap, const ThemePalette& p) {
    const char* title = "Sound";
    switch (active_tab_) {
        case NavTab::Sound:    title = "Sound"; break;
        case NavTab::Studio:   title = "Pro PEQ Studio"; break;
        case NavTab::SmartAnc: title = "Smart ANC Lab"; break;
        case NavTab::Controls: title = "Controls"; break;
        case NavTab::Devices:  title = "Devices"; break;
        case NavTab::Update:   title = "Software update"; break;
    }

    text_.draw_in_row(
        cr,
        title,
        r.x + LayoutMetrics::kPagePadding,
        r.y,
        r.h,
        {FontRole::SansMedium, 20.0, false, 0.0},
        p.text_primary);

    // Subtle status feedback & live non-blocking connection indicator
    double right_x = r.x + r.w - LayoutMetrics::kPagePadding;

    const Rect theme_btn{right_x - 88.0, r.y + 15.0, 88.0, 34.0};
    draw_button(
        cr,
        "top_theme_btn",
        theme_btn,
        p.mode == ThemeMode::Dark ? "Light" : "Dark",
        ButtonVisual::Secondary,
        p,
        [this]() { toggle_theme(); },
        IconId::ThemeToggle);
    right_x -= 100.0;

    // Live connection/sync pill (signature detail: 7px live status dot + quiet tabular label, never blocking)
    const char* sync_label = "Offline";
    Color dot_color = p.text_muted;
    switch (snap.sync_status) {
        case dsp::ConnectionSyncStatus::Connected:
            sync_label = "Connected";
            dot_color = p.positive;
            break;
        case dsp::ConnectionSyncStatus::Demo:
            sync_label = "Preview";
            dot_color = p.positive;
            break;
        case dsp::ConnectionSyncStatus::Syncing:
            sync_label = "Syncing";
            dot_color = p.warning;
            break;
        case dsp::ConnectionSyncStatus::Reconnecting:
            sync_label = "Reconnecting";
            dot_color = p.warning;
            break;
        case dsp::ConnectionSyncStatus::Connecting:
            sync_label = "Connecting";
            dot_color = p.warning;
            break;
        case dsp::ConnectionSyncStatus::Disconnected:
            sync_label = "Offline";
            dot_color = p.danger;
            break;
    }
    const TextStyle sync_ts{FontRole::SansMedium, 12.0, false, 0.0};
    const double pill_w = text_.measure(sync_label, sync_ts).width + 28.0;
    const Rect sync_pill{right_x - pill_w, r.y + 18.0, pill_w, 28.0};
    draw_rounded_rect(cr, sync_pill, LayoutMetrics::kBadgeRadius);
    set_source(cr, p.bg_card);
    cairo_fill_preserve(cr);
    set_source(cr, p.hairline);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    cairo_arc(cr, sync_pill.x + 12.0, sync_pill.y + sync_pill.h * 0.5, LayoutMetrics::kStatusDotRadius, 0.0, 2.0 * kPi);
    set_source(cr, dot_color);
    cairo_fill(cr);
    text_.draw_in_row(cr, sync_label, sync_pill.x + 21.0, sync_pill.y, sync_pill.h, sync_ts, p.text_secondary);
    right_x = sync_pill.x - 12.0;

    if (!snap.status_message.empty()) {
        const TextStyle st_ts{FontRole::SansRegular, 13.0, false, 0.0};
        const std::string msg = text_.ellipsize(snap.status_message, st_ts, std::max(100.0, right_x - (r.x + 240.0)));
        text_.draw_right_in_row(
            cr,
            msg,
            right_x,
            r.y,
            r.h,
            st_ts,
            snap.status_is_error ? p.danger : p.text_muted);
    }
}

void DesktopStudioUi::render_device_hero_strip(
    cairo_t* cr,
    Rect r,
    const UiSnapshot& snap,
    const ThemePalette& p) {
    draw_card(cr, r, p);

    const auto& st = snap.device_state;
    const auto& prof = snap.device_profile;
    const auto& caps = prof.capabilities;

    // Left sculpted illustration tile
    const Rect art_box{r.x + 20.0, r.y + (r.h - 68.0) * 0.5, 68.0, 68.0};
    draw_rounded_rect(cr, art_box, 14.0);
    set_source(cr, p.bg_raised);
    cairo_fill(cr);
    draw_device_illustration(
        cr,
        prof.form_factor,
        art_box.x + art_box.w * 0.5,
        art_box.y + art_box.h * 0.5,
        52.0,
        p);

    // Right: Switch device button (positioned first so header title width never overlaps)
    const Rect switch_btn{r.x + r.w - 156.0, r.y + (r.h - 36.0) * 0.5, 136.0, 36.0};
    const bool connected = (st.connection == phon::ConnectionState::Connected);
    const bool can_rename = connected && caps.supports_bluetooth_rename;
    if (!can_rename && editing_name_) {
        cancel_device_rename();
    }

    const std::string title = st.bluetooth_name.empty() ? prof.display_name : st.bluetooth_name;
    const double title_x = art_box.x + art_box.w + 20.0;
    const double max_title_w = std::max(120.0, switch_btn.x - 16.0 - title_x);

    if (editing_name_) {
        const double btn_size = 32.0;
        const double btn_gap = 6.0;
        const double input_gap = 8.0;
        const double input_w = std::clamp(max_title_w - (input_gap + btn_size * 2.0 + btn_gap), 140.0, 320.0);
        const Rect input_r{title_x, r.y + 13.0, input_w, 32.0};
        rename_box_rect_ = input_r;

        draw_rounded_rect(cr, input_r, 8.0);
        set_source(cr, p.bg_page);
        cairo_fill_preserve(cr);
        set_source(cr, p.accent);
        cairo_set_line_width(cr, 1.5);
        cairo_stroke(cr);

        const TextStyle edit_ts{FontRole::SansMedium, 15.5, false, 0.0};
        const double inner_w = std::max(24.0, input_r.w - 20.0);
        const TextMetrics dm = text_.measure(draft_name_, edit_ts);
        const double draw_x = (dm.width > inner_w)
            ? (input_r.x + input_r.w - 10.0 - dm.width)
            : (input_r.x + 10.0);

        cairo_save(cr);
        cairo_rectangle(cr, input_r.x + 6.0, input_r.y + 2.0, input_r.w - 12.0, input_r.h - 4.0);
        cairo_clip(cr);

        if (name_select_all_ && !draft_name_.empty()) {
            draw_rounded_rect(cr, {draw_x - 2.0, input_r.y + 5.0, dm.width + 4.0, input_r.h - 10.0}, 4.0);
            set_source(cr, p.accent.with_alpha(0.24));
            cairo_fill(cr);
        }

        if (draft_name_.empty()) {
            text_.draw_in_row(cr, "Device name", input_r.x + 10.0, input_r.y, input_r.h, edit_ts, p.text_muted);
        } else {
            text_.draw_in_row(cr, draft_name_, draw_x, input_r.y, input_r.h, edit_ts, p.text_primary);
        }

        if (!name_select_all_) {
            const double caret_x = std::clamp(draw_x + dm.width + 1.0, input_r.x + 10.0, input_r.x + input_r.w - 8.0);
            cairo_move_to(cr, caret_x, input_r.y + 7.0);
            cairo_line_to(cr, caret_x, input_r.y + input_r.h - 7.0);
            set_source(cr, p.accent);
            cairo_set_line_width(cr, 1.5);
            cairo_stroke(cr);
        }
        cairo_restore(cr);

        register_hit("rename_input_box", input_r, [this]() {
            name_select_all_ = false;
        });

        const Rect save_r{input_r.x + input_r.w + input_gap, input_r.y, btn_size, btn_size};
        draw_button(
            cr,
            "rename_save_btn",
            save_r,
            "",
            ButtonVisual::PrimaryAccent,
            p,
            [this, title]() { commit_device_rename(title); },
            IconId::Check);

        const Rect cancel_r{save_r.x + btn_size + btn_gap, input_r.y, btn_size, btn_size};
        draw_button(
            cr,
            "rename_cancel_btn",
            cancel_r,
            "",
            ButtonVisual::Secondary,
            p,
            [this]() { cancel_device_rename(); },
            IconId::Close);
    } else {
        const TextStyle title_ts{FontRole::SansMedium, 19.0, false, 0.0};
        const std::string fit_title = text_.ellipsize(title, title_ts, max_title_w);
        const TextMetrics tm = text_.measure(fit_title, title_ts);
        const Rect title_hit_r{
            title_x - 6.0,
            r.y + 16.0,
            std::min(max_title_w + 12.0, tm.width + 12.0),
            28.0
        };

        if (can_rename && is_hovered("hero_device_title")) {
            draw_rounded_rect(cr, title_hit_r, LayoutMetrics::kBadgeRadius);
            set_source(cr, p.bg_raised.with_alpha(0.85));
            cairo_fill(cr);

            cairo_move_to(cr, title_x, r.y + 42.5);
            cairo_line_to(cr, title_x + tm.width, r.y + 42.5);
            set_source(cr, p.text_muted.with_alpha(0.7));
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);

            pending_tooltip_text_ = "Click to rename";
            pending_tooltip_anchor_ = title_hit_r;
        }

        text_.draw(cr, fit_title, title_x, r.y + 38.0, title_ts, p.text_primary);

        if (can_rename) {
            register_hit("hero_device_title", title_hit_r, [this, title]() {
                editing_name_ = true;
                name_select_all_ = true;
                editing_auracast_code_ = false;
                editing_eq_preset_name_ = false;
                draft_name_ = title;
            });
        }
    }

    // Battery pills — automatically adapts between TWS (Left / Right / Case) and Over-Ear / Open-Ear
    double pill_x = art_box.x + art_box.w + 20.0;
    const double pill_y = r.y + 50.0;

    auto draw_battery_pill = [&](std::string_view prefix, std::optional<uint8_t> pct, bool charging) {
        std::string txt(prefix);
        if (pct.has_value()) {
            txt += " " + std::to_string(*pct) + "%";
            if (charging) {
                txt += " · Charging";
            }
        } else {
            txt += " —";
        }
        const TextStyle ts{FontRole::SansMedium, 12.5, true, 0.0};
        const double w = text_.measure(txt, ts).width + 24.0;
        const Rect pr{pill_x, pill_y, w, 26.0};
        draw_rounded_rect(cr, pr, LayoutMetrics::kBadgeRadius);
        set_source(cr, p.bg_raised);
        cairo_fill(cr);

        cairo_arc(cr, pr.x + 10.0, pr.y + 13.0, 3.0, 0.0, 2.0 * kPi);
        if (!pct.has_value()) {
            set_source(cr, p.text_muted);
        } else {
            set_source(cr, (charging || *pct >= 20) ? p.positive : p.danger);
        }
        cairo_fill(cr);

        text_.draw_in_row(cr, txt, pr.x + 17.0, pr.y, pr.h, ts, p.text_secondary);
        pill_x += w + 8.0;
    };

    if (caps.supports_tws_battery) {
        draw_battery_pill("Left", st.battery.left_percent, st.battery.left_charging);
        draw_battery_pill("Right", st.battery.right_percent, st.battery.right_charging);
        if (st.battery.case_percent.has_value() && *st.battery.case_percent > 0) {
            draw_battery_pill("Case", st.battery.case_percent, st.battery.case_charging);
        }
    } else {
        draw_battery_pill("Battery", st.battery.single_percent, st.battery.left_charging || st.battery.right_charging);
    }

    if (snap.firmware_flavor == phon::FirmwareFlavor::Phon && snap.phon_vbus_present) {
        const char* vbus_txt = (snap.phon_codec == 7u)
            ? "USB-C Audio"
            : (snap.phon_full_latched ? "USB-C Charged" : "USB-C Power");
        const TextStyle ts{FontRole::SansMedium, 12.0, false, 0.0};
        const double w = text_.measure(vbus_txt, ts).width + 22.0;
        const Rect pr{pill_x, pill_y, w, 26.0};
        draw_rounded_rect(cr, pr, LayoutMetrics::kBadgeRadius);
        set_source(cr, p.bg_raised);
        cairo_fill(cr);
        cairo_arc(cr, pr.x + 10.0, pr.y + 13.0, 3.0, 0.0, 2.0 * kPi);
        set_source(cr, p.positive);
        cairo_fill(cr);
        text_.draw_in_row(cr, vbus_txt, pr.x + 17.0, pr.y, pr.h, ts, p.text_secondary);
    }

    // Right: Switch device button
    draw_button(
        cr,
        "hero_switch_device",
        switch_btn,
        "Switch device",
        ButtonVisual::Secondary,
        p,
        [this]() { switch_tab_animated(NavTab::Devices); });
}

void DesktopStudioUi::render_equalizer_card(
    cairo_t* cr,
    Rect r,
    const UiSnapshot& snap,
    const ThemePalette& p) {
    draw_card(cr, r, p);

    const double pad = LayoutMetrics::kCardPadding;
    const auto& st = snap.device_state;
    const auto& prof = snap.device_profile;
    const auto& caps = prof.capabilities;

    text_.draw(
        cr,
        "Equalizer",
        r.x + pad,
        r.y + pad + 14.0,
        {FontRole::SansMedium, 16.0, false, 0.0},
        p.text_primary);

    if (caps.supports_custom_eq_10band) {
        double right_x = r.x + r.w - pad;
        if (editing_eq_preset_name_) {
            const Rect save_ok{right_x - 68.0, r.y + 18.0, 68.0, 30.0};
            draw_button(cr, "eq_save_confirm_btn", save_ok, "Confirm", ButtonVisual::PrimaryAccent, p, [this]() {
                const std::string to_save = draft_eq_preset_name_;
                editing_eq_preset_name_ = false;
                draft_eq_preset_name_.clear();
                controller_.post_save_custom_eq_preset(to_save);
            });
            right_x -= 76.0;
            const Rect name_box{right_x - 156.0, r.y + 18.0, 156.0, 30.0};
            draw_rounded_rect(cr, name_box, LayoutMetrics::kControlRadius);
            set_source(cr, p.bg_page);
            cairo_fill_preserve(cr);
            set_source(cr, p.accent);
            cairo_set_line_width(cr, 1.2);
            cairo_stroke(cr);
            const std::string shown = draft_eq_preset_name_.empty() ? "Preset name" : draft_eq_preset_name_;
            text_.draw_in_row(
                cr,
                shown,
                name_box.x + 10.0,
                name_box.y,
                name_box.h,
                {FontRole::SansRegular, 12.5, false, 0.0},
                draft_eq_preset_name_.empty() ? p.text_muted : p.text_primary);
            right_x -= 164.0;
        } else {
            const Rect save_btn{right_x - 96.0, r.y + 18.0, 96.0, 30.0};
            draw_button(cr, "eq_save_preset_btn", save_btn, "Save preset", ButtonVisual::Secondary, p, [this, &snap]() {
                editing_name_ = false;
                editing_auracast_code_ = false;
                editing_eq_preset_name_ = true;
                draft_eq_preset_name_ = "Preset " + std::to_string(snap.saved_custom_eq_presets.size() + 1u);
            });
            right_x -= 104.0;
        }
        if (st.eq_preset == phon::EqPreset::Custom && st.sound_market_preset == phon::SoundMarketPreset::None) {
            const Rect reset_btn{right_x - 84.0, r.y + 18.0, 84.0, 30.0};
            draw_button(cr, "eq_reset_btn", reset_btn, "Reset flat", ButtonVisual::Secondary, p, [this]() {
                controller_.post_reset_custom_eq_flat();
            });
        }
    }

    // Preset pills row (built dynamically from supported presets + Sound Profiles if supported)
    struct PresetChoice {
        std::string label;
        phon::EqPreset preset;
        phon::SoundMarketPreset market;
    };
    std::vector<PresetChoice> choices;
    if (caps.supports_eq_presets || snap.firmware_flavor == phon::FirmwareFlavor::Phon) {
        if (!prof.supported_eq_presets.empty()) {
            for (auto ep : prof.supported_eq_presets) {
                if (ep == phon::EqPreset::Custom) {
                    continue;
                }
                choices.push_back({eq_preset_consumer_label(ep), ep, phon::SoundMarketPreset::None});
            }
        } else {
            choices.push_back({"Balanced", phon::EqPreset::Default, phon::SoundMarketPreset::None});
            choices.push_back({"Bass boost", phon::EqPreset::Subwoofer, phon::SoundMarketPreset::None});
            choices.push_back({"Rock", phon::EqPreset::Rock, phon::SoundMarketPreset::None});
            choices.push_back({"Soft", phon::EqPreset::Soft, phon::SoundMarketPreset::None});
            choices.push_back({"Classical", phon::EqPreset::Classical, phon::SoundMarketPreset::None});
        }
    }
    if (caps.supports_custom_eq_10band) {
        choices.push_back({"Custom", phon::EqPreset::Custom, phon::SoundMarketPreset::None});
    }
    if (caps.supports_sound_market) {
        choices.push_back({"Warm vocal", phon::EqPreset::Custom, phon::SoundMarketPreset::MarketMode6});
        choices.push_back({"Clear treble", phon::EqPreset::Custom, phon::SoundMarketPreset::MarketMode7});
        choices.push_back({"Cinema", phon::EqPreset::Custom, phon::SoundMarketPreset::MarketMode8});
    }

    double px = r.x + pad;
    const double py = r.y + 56.0;
    for (size_t i = 0; i < choices.size(); ++i) {
        const TextStyle pts{FontRole::SansMedium, 13.0, false, 0.0};
        const double w = text_.measure(choices[i].label, pts).width + 26.0;
        if (px + w > r.x + r.w - pad) {
            break;
        }
        const bool is_sel = (choices[i].market != phon::SoundMarketPreset::None)
            ? (st.sound_market_preset == choices[i].market)
            : (st.sound_market_preset == phon::SoundMarketPreset::None && st.eq_preset == choices[i].preset);
        const auto ep = choices[i].preset;
        const auto mk = choices[i].market;
        draw_button(
            cr,
            "eq_preset_" + std::to_string(i),
            {px, py, w, 32.0},
            choices[i].label,
            is_sel ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
            p,
            [this, ep, mk]() {
                if (mk != phon::SoundMarketPreset::None) {
                    controller_.post_select_sound_market_preset(mk);
                } else {
                    controller_.post_select_eq_preset(ep);
                }
            });
        px += w + 8.0;
    }

    double saved_row_h = 0.0;
    if (caps.supports_custom_eq_10band && !snap.saved_custom_eq_presets.empty()) {
        saved_row_h = 38.0;
        double sx = r.x + pad;
        const double sy = py + 38.0;
        for (size_t i = 0; i < snap.saved_custom_eq_presets.size(); ++i) {
            const auto& sp = snap.saved_custom_eq_presets[i];
            const TextStyle pts{FontRole::SansMedium, 12.5, false, 0.0};
            const double w = text_.measure(sp.name, pts).width + 22.0;
            if (sx + w + 28.0 > r.x + r.w - pad) {
                break;
            }
            bool matches = (st.eq_preset == phon::EqPreset::Custom &&
                            st.sound_market_preset == phon::SoundMarketPreset::None);
            for (size_t b = 0; matches && b < 10; ++b) {
                if (static_cast<int>(std::lround(st.custom_eq.bands[b].gain_db)) != static_cast<int>(sp.gains_db[b])) {
                    matches = false;
                }
            }
            const std::string pid = sp.id;
            draw_button(
                cr,
                "eq_saved_preset_" + std::to_string(i),
                {sx, sy, w, 28.0},
                sp.name,
                matches ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
                p,
                [this, pid]() { controller_.post_apply_saved_custom_eq_preset(pid); });
            draw_button(
                cr,
                "eq_del_preset_" + std::to_string(i),
                {sx + w + 2.0, sy, 24.0, 28.0},
                "x",
                ButtonVisual::Secondary,
                p,
                [this, pid]() { controller_.post_delete_saved_custom_eq_preset(pid); });
            sx += w + 32.0;
        }
    }

    const double plot_top = py + 48.0 + saved_row_h;
    const Rect plot{
        r.x + pad + 36.0,
        plot_top,
        r.w - 2.0 * pad - 44.0,
        std::max(140.0, r.y + r.h - plot_top - 40.0)
    };

    eq_zone_.interactive = caps.supports_custom_eq_10band;
    eq_zone_.plot_rect = plot;
    eq_zone_.min_db = -12.0;
    eq_zone_.max_db = 12.0;

    auto db_to_y = [&](double db) {
        const double clamped = std::clamp(db, eq_zone_.min_db, eq_zone_.max_db);
        const double norm = (eq_zone_.max_db - clamped) / (eq_zone_.max_db - eq_zone_.min_db);
        return plot.y + norm * plot.h;
    };

    draw_rounded_rect(cr, plot, 12.0);
    set_source(cr, p.bg_page);
    cairo_fill_preserve(cr);
    set_source(cr, p.hairline);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    const TextStyle axis_ts{FontRole::MonoRegular, 11.0, true, 0.0};
    for (int db : {12, 6, 0, -6, -12}) {
        const double gy = db_to_y(static_cast<double>(db));
        if (db == 0 || db == 6 || db == -6) {
            cairo_move_to(cr, plot.x, gy);
            cairo_line_to(cr, plot.x + plot.w, gy);
            set_source(cr, db == 0 ? p.text_muted.with_alpha(0.28) : p.hairline);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
        }
        if (db == 12 || db == 0 || db == -12) {
            char lbl[16];
            std::snprintf(lbl, sizeof(lbl), db > 0 ? "+%d" : "%d", db);
            text_.draw_right_in_row(cr, lbl, plot.x - 8.0, gy - 8.0, 16.0, axis_ts, p.text_muted);
        }
    }

    for (size_t i = 0; i < dsp::kS40BandCount; ++i) {
        const double nx = dsp::freq_to_norm_x(dsp::kS40BandFrequenciesHz[i]);
        const double gx = plot.x + nx * plot.w;
        if (caps.supports_custom_eq_10band) {
            cairo_move_to(cr, gx, plot.y);
            cairo_line_to(cr, gx, plot.y + plot.h);
            set_source(cr, p.hairline);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);
        }
        const std::string_view flbl = dsp::kS40BandShortLabels[i];
        const double fw = text_.measure(flbl, axis_ts).width;
        text_.draw(cr, flbl, gx - fw * 0.5, plot.y + plot.h + 20.0, axis_ts, p.text_muted);
    }

    const auto gains = CoreController::display_eq_gains_for(snap);
    const double zero_y = db_to_y(0.0);

    cairo_save(cr);
    draw_rounded_rect(cr, plot, 12.0);
    cairo_clip(cr);

    constexpr int kSamples = 220;
    cairo_new_path(cr);
    cairo_move_to(cr, plot.x, zero_y);
    for (int s = 0; s <= kSamples; ++s) {
        const double t = static_cast<double>(s) / static_cast<double>(kSamples);
        const double freq = dsp::norm_x_to_freq(t);
        const double mag_db = dsp::evaluate_10band_response_db(gains, freq, 0.0);
        cairo_line_to(cr, plot.x + t * plot.w, db_to_y(mag_db));
    }
    cairo_line_to(cr, plot.x + plot.w, zero_y);
    cairo_close_path(cr);
    set_source(cr, p.accent_subtle);
    cairo_fill(cr);

    cairo_new_path(cr);
    for (int s = 0; s <= kSamples; ++s) {
        const double t = static_cast<double>(s) / static_cast<double>(kSamples);
        const double freq = dsp::norm_x_to_freq(t);
        const double mag_db = dsp::evaluate_10band_response_db(gains, freq, 0.0);
        const double px_pt = plot.x + t * plot.w;
        const double py_pt = db_to_y(mag_db);
        if (s == 0) {
            cairo_move_to(cr, px_pt, py_pt);
        } else {
            cairo_line_to(cr, px_pt, py_pt);
        }
    }
    set_source(cr, p.accent);
    cairo_set_line_width(cr, 2.2);
    cairo_stroke(cr);
    cairo_restore(cr);

    if (caps.supports_custom_eq_10band) {
        for (size_t i = 0; i < dsp::kS40BandCount; ++i) {
            const double nx = dsp::freq_to_norm_x(dsp::kS40BandFrequenciesHz[i]);
            const double cx = plot.x + nx * plot.w;
            const double cy = db_to_y(gains[i]);
            const bool active_drag = (dragging_band_.has_value() && *dragging_band_ == i);

            if (std::abs(cy - zero_y) > 4.0) {
                cairo_move_to(cr, cx, zero_y);
                cairo_line_to(cr, cx, cy);
                set_source(cr, p.accent.with_alpha(0.30));
                cairo_set_line_width(cr, 1.25);
                cairo_stroke(cr);
            }

            cairo_arc(cr, cx, cy, active_drag ? 7.0 : 5.5, 0.0, 2.0 * kPi);
            set_source(cr, p.bg_card);
            cairo_fill_preserve(cr);
            set_source(cr, p.accent);
            cairo_set_line_width(cr, 2.2);
            cairo_stroke(cr);
        }
    }
}

void DesktopStudioUi::render_sound_tab(
    cairo_t* cr,
    Rect r,
    const UiSnapshot& snap,
    const ThemePalette& p) {
    const auto& st = snap.device_state;
    const auto& caps = snap.device_profile.capabilities;
    const double gap = LayoutMetrics::kSectionGap;

    double cursor_y = r.y;

    // 1. Device Hero Card (96px)
    const double hero_h = 96.0;
    render_device_hero_strip(cr, {r.x, cursor_y, r.w, hero_h}, snap, p);
    cursor_y += hero_h + gap;

    // 2. Noise Control Card (only shown when the connected Haylou device supports ANC or Transparency)
    if (caps.supports_anc || caps.supports_transparency) {
        const bool show_subrow = (st.anc_mode == phon::AncMode::AncOn && caps.supports_anc_depth) ||
                                 caps.supports_wind_noise_reduction;
        const double nc_h = show_subrow ? 148.0 : 100.0;
        const Rect nc_card{r.x, cursor_y, r.w, nc_h};
        draw_card(cr, nc_card, p);

        const double pad = LayoutMetrics::kCardPadding;
        text_.draw(cr, "Noise control", nc_card.x + pad, nc_card.y + 32.0, {FontRole::SansMedium, 16.0, false, 0.0}, p.text_primary);
        if (supports_smart_anc_lab(snap)) {
            draw_button(
                cr,
                "snd_open_smart_anc",
                {nc_card.x + nc_card.w - pad - 138.0, nc_card.y + 12.0, 138.0, 28.0},
                "Smart ANC Lab",
                ButtonVisual::Secondary,
                p,
                [this]() { switch_tab_animated(NavTab::SmartAnc); });
        }

        struct ModeBtn {
            phon::AncMode mode;
            const char* label;
        };
        std::vector<ModeBtn> modes;
        if (caps.supports_anc) {
            modes.push_back({phon::AncMode::AncOn, "Noise cancellation"});
        }
        if (caps.supports_transparency) {
            modes.push_back({phon::AncMode::Transparency, "Transparency"});
        }
        if (caps.supports_adaptive_anc) {
            modes.push_back({phon::AncMode::Adaptive, "Adaptive"});
        }
        modes.push_back({phon::AncMode::Off, "Off"});

        const double seg_w = (nc_card.w - 2.0 * pad - static_cast<double>(modes.size() - 1) * 8.0) /
                             static_cast<double>(modes.size());
        for (size_t i = 0; i < modes.size(); ++i) {
            const Rect mb{nc_card.x + pad + static_cast<double>(i) * (seg_w + 8.0), nc_card.y + 46.0, seg_w, 38.0};
            const auto m = modes[i].mode;
            draw_button(
                cr,
                "snd_anc_" + std::to_string(i),
                mb,
                modes[i].label,
                st.anc_mode == m ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
                p,
                [this, m]() { controller_.post_set_anc_mode(m); });
        }

        if (show_subrow) {
            const double sub_y = nc_card.y + 98.0;
            if (st.anc_mode == phon::AncMode::AncOn && caps.supports_anc_depth) {
                text_.draw_in_row(
                    cr, "Strength", nc_card.x + pad, sub_y, 34.0,
                    {FontRole::SansRegular, 13.5, false, 0.0}, p.text_secondary);

                const uint8_t vis = phon::anc_depth_to_visible_level(st.anc_depth);
                const char* names[3] = {"Gentle", "Balanced", "Strong"};
                for (uint8_t lv = 1; lv <= 3; ++lv) {
                    const Rect db{nc_card.x + pad + 72.0 + (lv - 1) * 92.0, sub_y + 2.0, 84.0, 30.0};
                    draw_button(
                        cr,
                        "snd_depth_" + std::to_string(lv),
                        db,
                        names[lv - 1],
                        vis == lv ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
                        p,
                        [this, lv]() { controller_.post_set_anc_visible_depth(lv); });
                }
            }

            if (caps.supports_wind_noise_reduction) {
                const Rect wind_r{nc_card.x + nc_card.w - pad - 248.0, sub_y - 2.0, 248.0, 38.0};
                draw_toggle_row(
                    cr,
                    "snd_wind_toggle",
                    wind_r,
                    "Wind noise reduction",
                    "",
                    st.wind_noise_reduction,
                    p,
                    [this, cur = st.wind_noise_reduction]() {
                        controller_.post_set_wind_noise_reduction(!cur);
                    });
            }
        }

        cursor_y += nc_h + gap;
    }

    // 3. Equalizer Card (or quick listening modes for minimal models without EQ)
    const double rem_h = std::max(240.0, r.y + r.h - cursor_y);
    if (caps.supports_eq_presets || caps.supports_custom_eq_10band) {
        render_equalizer_card(cr, {r.x, cursor_y, r.w, rem_h}, snap, p);
    } else {
        const Rect quick_card{r.x, cursor_y, r.w, rem_h};
        draw_card(cr, quick_card, p);
        const double pad = LayoutMetrics::kCardPadding;
        text_.draw(cr, "Listening preferences", quick_card.x + pad, quick_card.y + 34.0, {FontRole::SansMedium, 16.0, false, 0.0}, p.text_primary);
        if (caps.supports_game_mode) {
            draw_toggle_row(
                cr, "snd_quick_game",
                {quick_card.x + pad - 8.0, quick_card.y + 52.0, quick_card.w - 2.0 * pad + 16.0, 52.0},
                "Low-latency game mode",
                "Keeps audio in sync with games and videos",
                st.game_mode_enabled,
                p,
                [this, cur = st.game_mode_enabled]() { controller_.post_set_game_mode(!cur); });
        }
    }

    if (snap.firmware_flavor == phon::FirmwareFlavor::Phon &&
        snap.phon_capabilities &&
        snap.phon_capabilities->has_feature(phon::PhonFeatureFlags::FactoryCurveToggle)) {
        draw_button(
            cr,
            "snd_phon_fcomp",
            {r.x + r.w - 220.0, cursor_y + 12.0, 200.0, 30.0},
            snap.phon_factory_comp_enabled ? "Factory curve: On" : "Factory curve: Off",
            snap.phon_factory_comp_enabled ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
            p,
            [this, cur = snap.phon_factory_comp_enabled]() {
                controller_.post_set_phon_factory_comp(!cur);
            });
    }
}

void DesktopStudioUi::render_smart_anc_tab(
    cairo_t* cr,
    Rect r,
    const UiSnapshot& snap,
    const ThemePalette& p) {
    if (!snap.phon_capabilities || !supports_smart_anc_lab(snap)) {
        return;
    }
    const auto& caps = *snap.phon_capabilities;
    const auto cfg = snap.phon_smart_anc_config;
    const auto& telem = snap.phon_smart_anc_telemetry;
    const auto& fit = snap.phon_fit_calib_result;

    const bool has_quiet = caps.has_feature(phon::PhonFeatureFlags::QuietRoomAnc);
    const bool has_wind  = caps.has_feature(phon::PhonFeatureFlags::AncWindCancel);
    const bool has_hood  = caps.has_feature(phon::PhonFeatureFlags::HoodMode);
    const bool has_fit   = caps.has_feature(phon::PhonFeatureFlags::FitSealCalib);
    const bool has_shock = caps.has_feature(phon::PhonFeatureFlags::AntiShockDrc);
    const bool has_hum   = caps.has_feature(phon::PhonFeatureFlags::HumNotchTracker);
    const bool has_speak = caps.has_feature(phon::PhonFeatureFlags::SpeakToChat);
    const bool has_trans = caps.has_feature(phon::PhonFeatureFlags::TransparencyProfiles);

    const double gap = 10.0;
    const double pad = 16.0;
    const double half_w = (r.w - gap) * 0.5;

    auto draw_meter = [&](double x, double y, double w, double frac, const Color& fill) {
        draw_rounded_rect(cr, {x, y, w, 6.0}, 3.0);
        set_source(cr, p.bg_hover);
        cairo_fill(cr);
        const double fw = std::clamp(frac, 0.0, 1.0) * w;
        if (fw > 1.0) {
            draw_rounded_rect(cr, {x, y, fw, 6.0}, 3.0);
            set_source(cr, fill);
            cairo_fill(cr);
        }
    };

    auto commit_cfg = [this](const phon::PhonSmartAncConfig& next, bool commit) {
        if (commit) {
            controller_.post_set_smart_anc_config(next);
        } else {
            controller_.stage_smart_anc_config(next);
        }
    };

    cairo_save(cr);
    cairo_rectangle(cr, r.x - 2.0, r.y - 2.0, r.w + 4.0, r.h + 4.0);
    cairo_clip(cr);

    double left_y = r.y - smart_anc_scroll_y_;
    double right_y = r.y - smart_anc_scroll_y_;

    // --- LEFT COLUMN ---
    const double hdr_h = 44.0;
    // 1. Quiet Room & Adaptive Gain (primary Smart ANC card: expanded by default)
    if (has_quiet) {
        const double prog = collapsible_progress("sa_quiet", true);
        const double body_h = 180.0;
        const double card_h = hdr_h + prog * body_h;
        const Rect card{r.x, left_y, half_w, card_h};
        draw_card(cr, card, p);
        const int eff_ff_pct = static_cast<int>(std::lround((telem.eff_ff_q14 * 100.0) / 16384.0));
        const int eff_fb_pct = static_cast<int>(std::lround((telem.eff_fb_q14 * 100.0) / 16384.0));
        const std::string telem_str = "FF " + std::to_string(eff_ff_pct) + "% · FB " + std::to_string(eff_fb_pct) + "%";
        draw_collapsible_header(cr, "sa_quiet", {card.x, card.y, card.w, hdr_h},
                                "Quiet Room & Gain", telem_str, prog, true, p);

        if (prog > 0.005) {
            const size_t hit_mark = hit_regions_.size();
            const size_t slider_mark = slider_zones_.size();
            cairo_save(cr);
            cairo_rectangle(cr, card.x + 1.0, card.y + hdr_h, card.w - 2.0, std::max(0.0, card.h - hdr_h - 1.0));
            cairo_clip(cr);
            if (prog < 0.995) {
                cairo_push_group(cr);
            }

            const double by = card.y + hdr_h + 8.0;
            struct QRBtn { phon::PhonQuietRoomMode mode; const char* lbl; };
            const QRBtn presets[5] = {
                {phon::PhonQuietRoomMode::Auto, "Auto"},
                {phon::PhonQuietRoomMode::Deep, "Deep"},
                {phon::PhonQuietRoomMode::Balanced, "Balanced"},
                {phon::PhonQuietRoomMode::QuietRoom, "Quiet"},
                {phon::PhonQuietRoomMode::ManualGeek, "Geek"},
            };
            const double bw = (card.w - 2.0 * pad - 4.0 * 6.0) / 5.0;
            for (int i = 0; i < 5; ++i) {
                const auto pm = presets[i].mode;
                draw_button(
                    cr, "sa_qr_" + std::to_string(i),
                    {card.x + pad + i * (bw + 6.0), by, bw, 30.0},
                    presets[i].lbl,
                    cfg.quiet_room_mode == pm ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
                    p,
                    [this, cfg, pm]() {
                        auto next = cfg;
                        next.quiet_room_mode = pm;
                        controller_.post_set_smart_anc_config(next);
                    });
            }

            const double ff_pct = (cfg.manual_ff_q14 * 100.0) / 16384.0;
            const double fb_pct = (cfg.manual_fb_q14 * 100.0) / 16384.0;
            draw_slider(
                cr, "sa_ff_gain", {card.x + pad, by + 40.0, card.w - 2.0 * pad, 34.0},
                "Manual FF Gain (Geek)", std::to_string(static_cast<int>(std::lround(ff_pct))) + "%",
                ff_pct, 0.0, 100.0, p,
                [cfg, commit_cfg](double val, bool commit) {
                    auto next = cfg;
                    next.quiet_room_mode = phon::PhonQuietRoomMode::ManualGeek;
                    next.manual_ff_q14 = static_cast<uint16_t>(std::clamp(std::lround((val / 100.0) * 16384.0), 0L, 16384L));
                    commit_cfg(next, commit);
                });
            draw_slider(
                cr, "sa_fb_gain", {card.x + pad, by + 82.0, card.w - 2.0 * pad, 34.0},
                "Manual FB Gain (Geek)", std::to_string(static_cast<int>(std::lround(fb_pct))) + "%",
                fb_pct, 0.0, 100.0, p,
                [cfg, commit_cfg](double val, bool commit) {
                    auto next = cfg;
                    next.quiet_room_mode = phon::PhonQuietRoomMode::ManualGeek;
                    next.manual_fb_q14 = static_cast<uint16_t>(std::clamp(std::lround((val / 100.0) * 16384.0), 0L, 16384L));
                    commit_cfg(next, commit);
                });
            draw_slider(
                cr, "sa_min_fb", {card.x + pad, by + 124.0, card.w - 2.0 * pad, 34.0},
                "Quiet Room Min FB Floor", std::to_string(cfg.quiet_min_fb_pct) + "%",
                static_cast<double>(cfg.quiet_min_fb_pct), 10.0, 100.0, p,
                [cfg, commit_cfg](double val, bool commit) {
                    auto next = cfg;
                    next.quiet_min_fb_pct = static_cast<uint8_t>(std::clamp(std::lround(val), 10L, 100L));
                    commit_cfg(next, commit);
                });

            if (prog < 0.995) {
                cairo_pop_group_to_source(cr);
                cairo_paint_with_alpha(cr, prog);
            }
            cairo_restore(cr);
            if (prog < 0.5) {
                hit_regions_.resize(hit_mark);
                slider_zones_.resize(slider_mark);
            }
        }

        left_y += card_h + gap;
    }

    // 2. Wind & Hood Mitigation (advanced tuning: collapsed by default)
    if (has_wind || has_hood) {
        const double prog = collapsible_progress("sa_wind_hood", false);
        const double body_h = (has_wind && has_hood) ? 176.0 : 90.0;
        const double card_h = hdr_h + prog * body_h;
        const Rect card{r.x, left_y, half_w, card_h};
        draw_card(cr, card, p);
        const char* wh_pill = (cfg.wind_mode == phon::PhonWindMode::Off && cfg.hood_mode == phon::PhonHoodMode::Off)
            ? "Off"
            : "Active";
        draw_collapsible_header(cr, "sa_wind_hood", {card.x, card.y, card.w, hdr_h},
                                "Wind & Hood Mitigation", wh_pill, prog, false, p);

        if (prog > 0.005) {
            const size_t hit_mark = hit_regions_.size();
            const size_t slider_mark = slider_zones_.size();
            cairo_save(cr);
            cairo_rectangle(cr, card.x + 1.0, card.y + hdr_h, card.w - 2.0, std::max(0.0, card.h - hdr_h - 1.0));
            cairo_clip(cr);
            if (prog < 0.995) {
                cairo_push_group(cr);
            }

            double cy = card.y + hdr_h + 8.0;
            if (has_wind) {
                const double bw = 58.0;
                const char* wlbl[3] = {"Off", "Auto", "Cut"};
                for (int i = 0; i < 3; ++i) {
                    const auto wm = static_cast<phon::PhonWindMode>(i);
                    draw_button(
                        cr, "sa_wind_m_" + std::to_string(i),
                        {card.x + pad + i * (bw + 6.0), cy, bw, 28.0},
                        wlbl[i],
                        cfg.wind_mode == wm ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
                        p,
                        [this, cfg, wm]() {
                            auto next = cfg;
                            next.wind_mode = wm;
                            controller_.post_set_smart_anc_config(next);
                        });
                }
                const double gx = card.x + pad + 3.0 * (bw + 6.0) + 10.0;
                const double gw = card.x + card.w - pad - gx;
                text_.draw(cr, "Wind " + std::to_string(telem.wind_level_pct) + "%",
                           gx, cy + 11.0, {FontRole::SansRegular, 12.0, false, 0.0}, p.text_secondary);
                draw_meter(gx, cy + 19.0, gw, telem.wind_level_pct / 100.0, p.accent);

                draw_slider(
                    cr, "sa_wind_sens", {card.x + pad, cy + 34.0, card.w - 2.0 * pad, 34.0},
                    "Wind Sensitivity", std::to_string(cfg.wind_sens) + "%",
                    static_cast<double>(cfg.wind_sens), 0.0, 100.0, p,
                    [cfg, commit_cfg](double val, bool commit) {
                        auto next = cfg;
                        next.wind_sens = static_cast<uint8_t>(std::clamp(std::lround(val), 0L, 100L));
                        commit_cfg(next, commit);
                    });
                cy += 84.0;
            }
            if (has_hood) {
                const double bw = 58.0;
                const char* hlbl[3] = {"Off", "Auto", "On"};
                for (int i = 0; i < 3; ++i) {
                    const auto hm = static_cast<phon::PhonHoodMode>(i);
                    draw_button(
                        cr, "sa_hood_m_" + std::to_string(i),
                        {card.x + pad + i * (bw + 6.0), cy, bw, 28.0},
                        hlbl[i],
                        cfg.hood_mode == hm ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
                        p,
                        [this, cfg, hm]() {
                            auto next = cfg;
                            next.hood_mode = hm;
                            controller_.post_set_smart_anc_config(next);
                        });
                }
                const double gx = card.x + pad + 3.0 * (bw + 6.0) + 10.0;
                const double gw = card.x + card.w - pad - gx;
                text_.draw(cr, "Hood " + std::to_string(telem.hood_level_pct) + "%",
                           gx, cy + 11.0, {FontRole::SansRegular, 12.0, false, 0.0}, p.text_secondary);
                draw_meter(gx, cy + 19.0, gw, telem.hood_level_pct / 100.0, p.accent);

                draw_slider(
                    cr, "sa_hood_sens", {card.x + pad, cy + 34.0, card.w - 2.0 * pad, 34.0},
                    "Hood Rustle Sensitivity", std::to_string(cfg.hood_sens) + "%",
                    static_cast<double>(cfg.hood_sens), 0.0, 100.0, p,
                    [cfg, commit_cfg](double val, bool commit) {
                        auto next = cfg;
                        next.hood_sens = static_cast<uint8_t>(std::clamp(std::lround(val), 0L, 100L));
                        commit_cfg(next, commit);
                    });
            }

            if (prog < 0.995) {
                cairo_pop_group_to_source(cr);
                cairo_paint_with_alpha(cr, prog);
            }
            cairo_restore(cr);
            if (prog < 0.5) {
                hit_regions_.resize(hit_mark);
                slider_zones_.resize(slider_mark);
            }
        }
        left_y += card_h + gap;
    }

    // 3. Transparency 2.0 & Speak-to-Chat (advanced tuning: collapsed by default)
    if (has_trans || has_speak) {
        const double prog = collapsible_progress("sa_transparency", false);
        const double body_h = (has_trans && has_speak) ? 204.0 : 104.0;
        const double card_h = hdr_h + prog * body_h;
        const Rect card{r.x, left_y, half_w, card_h};
        draw_card(cr, card, p);
        const char* tr_pill = cfg.speak_to_chat_en
            ? "Speak-to-Chat"
            : (cfg.trans_profile == phon::PhonTransProfile::VoiceBoost ? "Voice Boost"
                : (cfg.trans_profile == phon::PhonTransProfile::CustomGain ? "Custom" : "Natural"));
        draw_collapsible_header(cr, "sa_transparency", {card.x, card.y, card.w, hdr_h},
                                "Transparency 2.0 & Speak-to-Chat", tr_pill, prog, false, p);

        if (prog > 0.005) {
            const size_t hit_mark = hit_regions_.size();
            const size_t slider_mark = slider_zones_.size();
            cairo_save(cr);
            cairo_rectangle(cr, card.x + 1.0, card.y + hdr_h, card.w - 2.0, std::max(0.0, card.h - hdr_h - 1.0));
            cairo_clip(cr);
            if (prog < 0.995) {
                cairo_push_group(cr);
            }

            double cy = card.y + hdr_h + 8.0;
            if (has_trans) {
                const char* tlbl[3] = {"Natural", "Voice Boost", "Custom Gain"};
                const double bw = (card.w - 2.0 * pad - 12.0) / 3.0;
                for (int i = 0; i < 3; ++i) {
                    const auto tp = static_cast<phon::PhonTransProfile>(i);
                    draw_button(
                        cr, "sa_tp_" + std::to_string(i),
                        {card.x + pad + i * (bw + 6.0), cy, bw, 28.0},
                        tlbl[i],
                        cfg.trans_profile == tp ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
                        p,
                        [this, cfg, tp]() {
                            auto next = cfg;
                            next.trans_profile = tp;
                            controller_.post_set_smart_anc_config(next);
                        });
                }
                const double tg_pct = (cfg.trans_gain_q14 * 100.0) / 16384.0;
                draw_slider(
                    cr, "sa_trans_gain", {card.x + pad, cy + 34.0, card.w - 2.0 * pad, 34.0},
                    "Transparency Gain", std::to_string(static_cast<int>(std::lround(tg_pct))) + "%",
                    tg_pct, 0.0, 150.0, p,
                    [cfg, commit_cfg](double val, bool commit) {
                        auto next = cfg;
                        next.trans_profile = phon::PhonTransProfile::CustomGain;
                        next.trans_gain_q14 = static_cast<uint16_t>(std::clamp(std::lround((val / 100.0) * 16384.0), 0L, 24576L));
                        commit_cfg(next, commit);
                    });
                cy += 76.0;
            }
            if (has_speak) {
                draw_toggle_row(
                    cr, "sa_speak_en", {card.x + pad - 6.0, cy, card.w - 2.0 * pad + 12.0, 34.0},
                    "Speak-to-Chat", "", cfg.speak_to_chat_en, p,
                    [this, cfg]() {
                        auto next = cfg;
                        next.speak_to_chat_en = !cfg.speak_to_chat_en;
                        controller_.post_set_smart_anc_config(next);
                    });
                const double col_w = (card.w - 2.0 * pad - 16.0) / 3.0;
                draw_slider(
                    cr, "sa_speak_sens", {card.x + pad, cy + 40.0, col_w, 34.0},
                    "Sens", std::to_string(cfg.speak_sens) + "%",
                    static_cast<double>(cfg.speak_sens), 0.0, 100.0, p,
                    [cfg, commit_cfg](double val, bool commit) {
                        auto next = cfg;
                        next.speak_sens = static_cast<uint8_t>(std::clamp(std::lround(val), 0L, 100L));
                        commit_cfg(next, commit);
                    });
                draw_slider(
                    cr, "sa_speak_hold", {card.x + pad + col_w + 8.0, cy + 40.0, col_w, 34.0},
                    "Hold", std::to_string(cfg.speak_hold_s) + " s",
                    static_cast<double>(cfg.speak_hold_s), 2.0, 20.0, p,
                    [cfg, commit_cfg](double val, bool commit) {
                        auto next = cfg;
                        next.speak_hold_s = static_cast<uint8_t>(std::clamp(std::lround(val), 2L, 20L));
                        commit_cfg(next, commit);
                    });
                draw_slider(
                    cr, "sa_speak_duck", {card.x + pad + 2.0 * (col_w + 8.0), cy + 40.0, col_w, 34.0},
                    "Duck", std::to_string(cfg.speak_duck_pct) + "%",
                    static_cast<double>(cfg.speak_duck_pct), 0.0, 90.0, p,
                    [cfg, commit_cfg](double val, bool commit) {
                        auto next = cfg;
                        next.speak_duck_pct = static_cast<uint8_t>(std::clamp(std::lround(val), 0L, 90L));
                        commit_cfg(next, commit);
                    });
            }

            if (prog < 0.995) {
                cairo_pop_group_to_source(cr);
                cairo_paint_with_alpha(cr, prog);
            }
            cairo_restore(cr);
            if (prog < 0.5) {
                hit_regions_.resize(hit_mark);
                slider_zones_.resize(slider_mark);
            }
        }
        left_y += card_h + gap;
    }

    // --- RIGHT COLUMN ---
    const double rx = r.x + half_w + gap;

    // 4. Fit / Seal Calibration & Bass Compensation (primary Smart ANC card: expanded by default)
    if (has_fit) {
        const double prog = collapsible_progress("sa_fit", true);
        const double body_h = 204.0;
        const double card_h = hdr_h + prog * body_h;
        const Rect card{rx, right_y, half_w, card_h};
        draw_card(cr, card, p);
        draw_collapsible_header(cr, "sa_fit", {card.x, card.y, card.w, hdr_h},
                                "Fit / Seal Calibration", fit_state_label(fit.fit_state), prog, true, p);

        if (prog > 0.005) {
            const size_t hit_mark = hit_regions_.size();
            const size_t slider_mark = slider_zones_.size();
            cairo_save(cr);
            cairo_rectangle(cr, card.x + 1.0, card.y + hdr_h, card.w - 2.0, std::max(0.0, card.h - hdr_h - 1.0));
            cairo_clip(cr);
            if (prog < 0.995) {
                cairo_push_group(cr);
            }

            const double by = card.y + hdr_h + 8.0;
            const double bw_cal = (card.w - 2.0 * pad - 14.0 - 68.0) * 0.5;
            draw_button(
                cr, "sa_fit_ref", {card.x + pad, by, bw_cal, 30.0},
                "Calibrate Reference", ButtonVisual::PrimaryAccent, p,
                [this, en = snap.phon_fit_comp_enabled, mb = snap.phon_fit_max_boost_db_x10]() {
                    controller_.post_run_fit_calibration(phon::PhonFitCalibAction::CaptureRef, en, mb);
                });
            draw_button(
                cr, "sa_fit_check", {card.x + pad + bw_cal + 7.0, by, bw_cal, 30.0},
                "Check Seal", ButtonVisual::Secondary, p,
                [this, en = snap.phon_fit_comp_enabled, mb = snap.phon_fit_max_boost_db_x10]() {
                    controller_.post_run_fit_calibration(phon::PhonFitCalibAction::RunCheck, en, mb);
                });
            draw_button(
                cr, "sa_fit_reset", {card.x + card.w - pad - 68.0, by, 68.0, 30.0},
                "Reset", ButtonVisual::Secondary, p,
                [this, en = snap.phon_fit_comp_enabled, mb = snap.phon_fit_max_boost_db_x10]() {
                    controller_.post_run_fit_calibration(phon::PhonFitCalibAction::ResetRef, en, mb);
                });

            const double gauge_w = (card.w - 2.0 * pad - 14.0) * 0.5;
            const std::string l_txt = "Left Seal: " + std::to_string(fit.seal_score_l_pct) + "% (" +
                                      format_db_x10(fit.leak_l_db_x10) + ")";
            const std::string r_txt = "Right Seal: " + std::to_string(fit.seal_score_r_pct) + "% (" +
                                      format_db_x10(fit.leak_r_db_x10) + ")";
            text_.draw(cr, l_txt, card.x + pad, by + 50.0, {FontRole::SansRegular, 12.5, false, 0.0}, p.text_primary);
            draw_meter(card.x + pad, by + 58.0, gauge_w, fit.seal_score_l_pct / 100.0, p.accent);
            text_.draw(cr, r_txt, card.x + pad + gauge_w + 14.0, by + 50.0, {FontRole::SansRegular, 12.5, false, 0.0}, p.text_primary);
            draw_meter(card.x + pad + gauge_w + 14.0, by + 58.0, gauge_w, fit.seal_score_r_pct / 100.0, p.accent);

            draw_toggle_row(
                cr, "sa_fit_comp_en", {card.x + pad - 6.0, by + 74.0, card.w - 2.0 * pad + 12.0, 36.0},
                "Bass Seal Compensation", "", snap.phon_fit_comp_enabled, p,
                [this, cur = snap.phon_fit_comp_enabled, mb = snap.phon_fit_max_boost_db_x10]() {
                    controller_.post_run_fit_calibration(phon::PhonFitCalibAction::SetCompCfg, !cur, mb);
                });

            draw_slider(
                cr, "sa_fit_boost", {card.x + pad, by + 118.0, card.w - 2.0 * pad, 34.0},
                "Max Fit Bass Boost", format_db_x10(snap.phon_fit_max_boost_db_x10),
                snap.phon_fit_max_boost_db_x10 / 10.0, 1.0, 6.0, p,
                [this, en = snap.phon_fit_comp_enabled](double val, bool commit) {
                    const uint8_t x10 = static_cast<uint8_t>(std::clamp(std::lround(val * 10.0), 10L, 60L));
                    if (commit) {
                        controller_.post_run_fit_calibration(phon::PhonFitCalibAction::SetCompCfg, en, x10);
                    } else {
                        controller_.stage_fit_comp_settings(en, x10);
                    }
                });

            const std::string comp_lbl = "Applied Comp: L " + format_db_x10(fit.applied_comp_l_db_x10) +
                                         " · R " + format_db_x10(fit.applied_comp_r_db_x10);
            text_.draw(cr, comp_lbl, card.x + pad, by + 184.0,
                       {FontRole::SansRegular, 12.0, false, 0.0}, p.text_secondary);

            if (prog < 0.995) {
                cairo_pop_group_to_source(cr);
                cairo_paint_with_alpha(cr, prog);
            }
            cairo_restore(cr);
            if (prog < 0.5) {
                hit_regions_.resize(hit_mark);
                slider_zones_.resize(slider_mark);
            }
        }
        right_y += card_h + gap;
    }

    // 5. Anti-Shock DRC (advanced tuning: collapsed by default)
    if (has_shock) {
        const double prog = collapsible_progress("sa_shock", false);
        const double body_h = 92.0;
        const double card_h = hdr_h + prog * body_h;
        const Rect card{rx, right_y, half_w, card_h};
        draw_card(cr, card, p);
        draw_collapsible_header(cr, "sa_shock", {card.x, card.y, card.w, hdr_h},
                                "Anti-Shock DRC", cfg.anti_shock_en ? "On" : "Off", prog, false, p);

        if (prog > 0.005) {
            const size_t hit_mark = hit_regions_.size();
            const size_t slider_mark = slider_zones_.size();
            cairo_save(cr);
            cairo_rectangle(cr, card.x + 1.0, card.y + hdr_h, card.w - 2.0, std::max(0.0, card.h - hdr_h - 1.0));
            cairo_clip(cr);
            if (prog < 0.995) {
                cairo_push_group(cr);
            }

            const double by = card.y + hdr_h + 4.0;
            draw_toggle_row(
                cr, "sa_shock_en", {card.x + pad - 6.0, by, card.w - 2.0 * pad + 12.0, 34.0},
                "Enable Anti-Shock DRC", "", cfg.anti_shock_en, p,
                [this, cfg]() {
                    auto next = cfg;
                    next.anti_shock_en = !cfg.anti_shock_en;
                    controller_.post_set_smart_anc_config(next);
                });
            draw_slider(
                cr, "sa_shock_sens", {card.x + pad, by + 40.0, card.w - 2.0 * pad, 34.0},
                "Transient Clamp Sensitivity", std::to_string(cfg.anti_shock_sens) + "%",
                static_cast<double>(cfg.anti_shock_sens), 0.0, 100.0, p,
                [cfg, commit_cfg](double val, bool commit) {
                    auto next = cfg;
                    next.anti_shock_sens = static_cast<uint8_t>(std::clamp(std::lround(val), 0L, 100L));
                    commit_cfg(next, commit);
                });

            if (prog < 0.995) {
                cairo_pop_group_to_source(cr);
                cairo_paint_with_alpha(cr, prog);
            }
            cairo_restore(cr);
            if (prog < 0.5) {
                hit_regions_.resize(hit_mark);
                slider_zones_.resize(slider_mark);
            }
        }
        right_y += card_h + gap;
    }

    // 6. Dynamic Hum Eliminator & Telemetry (advanced tuning: collapsed by default)
    if (has_hum) {
        const double prog = collapsible_progress("sa_hum", false);
        const double body_h = 282.0;
        const double card_h = hdr_h + prog * body_h;
        const Rect card{rx, right_y, half_w, card_h};
        draw_card(cr, card, p);
        const std::string hum_pill = cfg.hum_en
            ? (telem.hum_freq_hz > 0 ? (std::to_string(telem.hum_freq_hz) + " Hz") : "Tracking")
            : "Off";
        draw_collapsible_header(cr, "sa_hum", {card.x, card.y, card.w, hdr_h},
                                "Dynamic Hum Eliminator", hum_pill, prog, false, p);

        if (prog > 0.005) {
            const size_t hit_mark = hit_regions_.size();
            const size_t slider_mark = slider_zones_.size();
            cairo_save(cr);
            cairo_rectangle(cr, card.x + 1.0, card.y + hdr_h, card.w - 2.0, std::max(0.0, card.h - hdr_h - 1.0));
            cairo_clip(cr);
            if (prog < 0.995) {
                cairo_push_group(cr);
            }

            const double by = card.y + hdr_h + 4.0;
            draw_toggle_row(
                cr, "sa_hum_en", {card.x + pad - 6.0, by, card.w - 2.0 * pad + 12.0, 34.0},
                "Enable Hum Eliminator", "", cfg.hum_en, p,
                [this, cfg]() {
                    auto next = cfg;
                    next.hum_en = !cfg.hum_en;
                    controller_.post_set_smart_anc_config(next);
                });

            const std::string hum_lock = telem.hum_freq_hz > 0
                ? ("Locked: " + std::to_string(telem.hum_freq_hz) + " Hz (" +
                   format_db_x10(telem.hum_prominence_db_x10) + ")")
                : "Locked: Unlocked";
            text_.draw(cr, hum_lock, card.x + pad, by + 50.0,
                       {FontRole::SansMedium, 13.0, false, 0.0},
                       telem.hum_freq_hz > 0 ? p.accent : p.text_secondary);

            draw_slider(
                cr, "sa_hum_int", {card.x + pad, by + 66.0, card.w - 2.0 * pad, 34.0},
                "Tracker Interval", std::to_string(cfg.hum_interval_ms) + " ms",
                static_cast<double>(cfg.hum_interval_ms), 40.0, 2000.0, p,
                [cfg, commit_cfg](double val, bool commit) {
                    auto next = cfg;
                    next.hum_interval_ms = static_cast<uint16_t>(std::clamp(std::lround(val), 40L, 2000L));
                    commit_cfg(next, commit);
                });
            draw_slider(
                cr, "sa_hum_boost", {card.x + pad, by + 108.0, card.w - 2.0 * pad, 34.0},
                "Max Notch Boost", format_db_x10(cfg.hum_max_boost_db_x10),
                cfg.hum_max_boost_db_x10 / 10.0, 1.0, 6.0, p,
                [cfg, commit_cfg](double val, bool commit) {
                    auto next = cfg;
                    next.hum_max_boost_db_x10 = static_cast<uint8_t>(std::clamp(std::lround(val * 10.0), 10L, 60L));
                    commit_cfg(next, commit);
                });
            draw_slider(
                cr, "sa_hum_q", {card.x + pad, by + 150.0, card.w - 2.0 * pad, 34.0},
                "Notch Q Factor",
                std::to_string(cfg.hum_q_x10 / 10) + "." + std::to_string(cfg.hum_q_x10 % 10),
                cfg.hum_q_x10 / 10.0, 2.0, 10.0, p,
                [cfg, commit_cfg](double val, bool commit) {
                    auto next = cfg;
                    next.hum_q_x10 = static_cast<uint8_t>(std::clamp(std::lround(val * 10.0), 20L, 100L));
                    commit_cfg(next, commit);
                });

            const std::string dma_str = "DMA frames: " + std::to_string(telem.dma_frames) +
                                        ((telem.state_flags & phon::PhonSmartAncStateFlags::SpeakActive) ? " · Speaking" : "");
            text_.draw(cr, dma_str, card.x + pad, by + 216.0,
                       {FontRole::SansRegular, 12.0, false, 0.0}, p.text_muted);

            draw_button(
                cr, "sa_refresh_telem",
                {card.x + pad, by + 236.0, card.w - 2.0 * pad, 32.0},
                "Refresh Live Telemetry", ButtonVisual::Secondary, p,
                [this]() { controller_.post_refresh_smart_anc_telemetry(); },
                IconId::Refresh);

            if (prog < 0.995) {
                cairo_pop_group_to_source(cr);
                cairo_paint_with_alpha(cr, prog);
            }
            cairo_restore(cr);
            if (prog < 0.5) {
                hit_regions_.resize(hit_mark);
                slider_zones_.resize(slider_mark);
            }
        }
        right_y += card_h + gap;
    }

    cairo_restore(cr);
    const double total_bottom = std::max(left_y, right_y) + smart_anc_scroll_y_;
    smart_anc_max_scroll_ = std::max(0.0, total_bottom - (r.y + r.h));
    smart_anc_scroll_y_ = std::clamp(smart_anc_scroll_y_, 0.0, smart_anc_max_scroll_);
}

void DesktopStudioUi::render_controls_tab(
    cairo_t* cr,
    Rect r,
    const UiSnapshot& snap,
    const ThemePalette& p) {
    const auto& st = snap.device_state;
    const auto& prof = snap.device_profile;
    const auto& caps = prof.capabilities;
    const double gap = LayoutMetrics::kSectionGap;
    const double half_w = (r.w - gap) * 0.5;
    const double pad = LayoutMetrics::kCardPadding;

    const bool has_ecosystem =
        snap.firmware_flavor == phon::FirmwareFlavor::Phon &&
        snap.phon_capabilities &&
        (snap.phon_capabilities->has_feature(phon::PhonFeatureFlags::Multipoint) ||
         snap.phon_capabilities->has_feature(phon::PhonFeatureFlags::FastSwiftPair) ||
         snap.phon_capabilities->has_feature(phon::PhonFeatureFlags::FindMyBeacons));

    const bool has_phon_cues =
        snap.firmware_flavor == phon::FirmwareFlavor::Phon &&
        snap.phon_capabilities &&
        snap.phon_capabilities->has_feature(phon::PhonFeatureFlags::CustomCues);

    const double hdr_h = 48.0;
    const double mp_prog = has_ecosystem ? collapsible_progress("ctrl_multipoint", false) : 0.0;
    const double fp_prog = has_ecosystem ? collapsible_progress("ctrl_pairing_proto", false) : 0.0;
    const double fm_prog = has_ecosystem ? collapsible_progress("ctrl_find_my", false) : 0.0;

    const double mp_card_h = hdr_h + mp_prog * 168.0;
    const double fp_card_h = hdr_h + fp_prog * 324.0;
    const double fm_card_h = hdr_h + fm_prog * 324.0;
    const double eco_row3_h = std::max(fp_card_h, fm_card_h);

    const bool has_touch_ui = caps.supports_touch_gestures || caps.supports_touch_sleep_mode;
    const double touch_content_h = 72.0 +
        (caps.supports_touch_gestures ? (static_cast<double>(st.gestures.size()) * 58.0) : 0.0) +
        (caps.supports_touch_sleep_mode ? 62.0 : 0.0);
    const double smart_content_h = 72.0 +
        (caps.supports_wear_detection ? 64.0 : 0.0) +
        (caps.supports_auto_off_timer ? 80.0 : 0.0) +
        ((caps.supports_find_device && !has_ecosystem) ? 100.0 : 0.0) +
        (has_phon_cues ? 108.0 : 0.0);
    const bool compact_top = has_ecosystem && !has_touch_ui && !caps.supports_wear_detection && !caps.supports_auto_off_timer && !has_phon_cues;
    const double top_h = has_ecosystem
        ? (compact_top ? 136.0 : std::max(260.0, std::max(touch_content_h, smart_content_h)))
        : std::max(r.h, std::max(touch_content_h, smart_content_h));
    const double total_h = has_ecosystem ? (top_h + gap + mp_card_h + gap + eco_row3_h + 16.0) : top_h;
    controls_max_scroll_ = std::max(0.0, total_h - r.h);
    controls_scroll_y_ = std::clamp(controls_scroll_y_, 0.0, controls_max_scroll_);

    cairo_save(cr);
    cairo_rectangle(cr, r.x - 4.0, r.y - 4.0, r.w + 8.0, r.h + 8.0);
    cairo_clip(cr);

    const double y0 = r.y - controls_scroll_y_;

    // Left card: Touch gestures & Touch sleep mode
    const Rect touch_card{r.x, y0, half_w, top_h};
    draw_card(cr, touch_card, p);
    text_.draw(cr, "Touch controls", touch_card.x + pad, touch_card.y + 34.0, {FontRole::SansMedium, 17.0, false, 0.0}, p.text_primary);

    double gy = touch_card.y + 56.0;
    if (caps.supports_touch_gestures) {
        const bool is_over_ear = (prof.form_factor == phon::DeviceFormFactor::OverEarHeadphone);
        const char* left_word  = is_over_ear ? "Left earcup"  : "Left earbud";
        const char* right_word = is_over_ear ? "Right earcup" : "Right earbud";

        gy += 4.0;
        for (size_t i = 0; i < st.gestures.size(); ++i) {
            const auto& g = st.gestures[i];
            const Rect row{touch_card.x + pad, gy, touch_card.w - 2.0 * pad, 50.0};
            draw_rounded_rect(cr, row, LayoutMetrics::kControlRadius);
            set_source(cr, p.bg_page);
            cairo_fill_preserve(cr);
            set_source(cr, p.hairline);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);

            const std::string side_lbl = std::string(g.right_side ? right_word : left_word) + " · " +
                                         gesture_trigger_label(g.trigger);
            text_.draw_in_row(cr, side_lbl, row.x + 16.0, row.y, row.h, {FontRole::SansMedium, 13.5, false, 0.0}, p.text_primary);

            const Rect act_btn{row.x + row.w - 154.0, row.y + 8.0, 144.0, 34.0};
            const bool right = g.right_side;
            const auto trig = g.trigger;
            draw_button(
                cr, "ctrl_gest_" + std::to_string(i), act_btn,
                gesture_action_label(g.action), ButtonVisual::Secondary, p,
                [this, right, trig]() { controller_.post_cycle_touch_gesture(right, trig); });
            gy += 58.0;
        }
    }

    if (caps.supports_touch_sleep_mode) {
        draw_toggle_row(
            cr,
            "ctrl_touch_sleep",
            {touch_card.x + pad - 8.0, gy, touch_card.w - 2.0 * pad + 16.0, 54.0},
            "Disable touch panel (Sleep mode)",
            "Prevents accidental taps on the touch surface",
            st.touch_sleep_mode_enabled,
            p,
            [this, cur = st.touch_sleep_mode_enabled]() {
                controller_.post_set_touch_sleep_mode(!cur);
            });
        gy += 62.0;
    }

    if (!caps.supports_touch_gestures && !caps.supports_touch_sleep_mode) {
        text_.draw(
            cr,
            "Physical buttons use fixed playback and volume controls",
            touch_card.x + pad,
            touch_card.y + 68.0,
            {FontRole::SansRegular, 13.5, false, 0.0},
            p.text_secondary);
    }

    // Right card: Smart sensors, power timer & Find my headphones
    const Rect pref_card{r.x + half_w + gap, y0, half_w, top_h};
    draw_card(cr, pref_card, p);
    text_.draw(cr, "Smart features", pref_card.x + pad, pref_card.y + 34.0, {FontRole::SansMedium, 17.0, false, 0.0}, p.text_primary);

    double py = pref_card.y + 56.0;

    if (caps.supports_wear_detection) {
        draw_toggle_row(
            cr,
            "ctrl_wear",
            {pref_card.x + pad - 8.0, py, pref_card.w - 2.0 * pad + 16.0, 54.0},
            "Wearing detection",
            "Automatically pauses audio when taken off",
            st.wear_detection_enabled,
            p,
            [this, cur = st.wear_detection_enabled]() { controller_.post_set_wear_detection(!cur); });
        py += 64.0;
    }

    if (caps.supports_auto_off_timer) {
        text_.draw(cr, "Auto power-off", pref_card.x + pad, py + 16.0, {FontRole::SansMedium, 14.0, false, 0.0}, p.text_primary);
        const uint16_t steps[4] = {0, 15, 30, 60};
        const char* labels[4] = {"Never", "15 min", "30 min", "60 min"};
        const double sw = (pref_card.w - 2.0 * pad - 24.0) / 4.0;
        for (int i = 0; i < 4; ++i) {
            const uint16_t mins = steps[i];
            draw_button(
                cr,
                "ctrl_timer_" + std::to_string(i),
                {pref_card.x + pad + i * (sw + 8.0), py + 28.0, sw, 36.0},
                labels[i],
                st.auto_off_minutes == mins ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
                p,
                [this, mins]() { controller_.post_set_auto_off_minutes(mins); });
        }
        py += 80.0;
    }

    if (caps.supports_find_device && !has_ecosystem) {
        text_.draw(cr, "Find my headphones", pref_card.x + pad, py + 16.0, {FontRole::SansMedium, 14.0, false, 0.0}, p.text_primary);
        text_.draw(
            cr,
            "Plays a gentle sound to help locate them nearby",
            pref_card.x + pad,
            py + 36.0,
            {FontRole::SansRegular, 12.5, false, 0.0},
            p.text_secondary);

        const bool ringing = st.find_my_ringing_left || st.find_my_ringing_right;
        draw_button(
            cr,
            "ctrl_ring_btn",
            {pref_card.x + pad, py + 50.0, 180.0, 38.0},
            ringing ? "Stop sound" : "Play sound",
            ringing ? ButtonVisual::PrimaryAccent : ButtonVisual::Secondary,
            p,
            [this, ringing]() { controller_.post_set_find_device_ring(!ringing); },
            IconId::RingBell);
        py += 100.0;
    }

    if (has_phon_cues) {
        draw_toggle_row(
            cr,
            "ctrl_phon_cues",
            {pref_card.x + pad - 8.0, py, pref_card.w - 2.0 * pad + 16.0, 52.0},
            "Acoustic chimes & cues",
            "Soft musical chimes for power, ANC, and alerts",
            snap.phon_cue_config.enabled,
            p,
            [this, cfg = snap.phon_cue_config]() {
                auto next = cfg;
                next.enabled = !cfg.enabled;
                controller_.post_set_phon_cue_config(next);
            });
        py += 58.0;
        if (snap.phon_cue_config.enabled) {
            draw_slider(
                cr,
                "ctrl_phon_cue_vol",
                {pref_card.x + pad, py, pref_card.w - 2.0 * pad, 38.0},
                "Cue volume",
                std::to_string(snap.phon_cue_config.volume_percent) + "%",
                snap.phon_cue_config.volume_percent,
                0.0,
                100.0,
                p,
                [this, cfg = snap.phon_cue_config](double val, bool commit) {
                    auto next = cfg;
                    next.volume_percent = static_cast<uint8_t>(std::clamp(std::lround(val), 0L, 100L));
                    if (commit) controller_.post_set_phon_cue_config(next);
                    else controller_.stage_phon_cue_config(next);
                });
        }
    }

    if (!has_ecosystem) {
        cairo_restore(cr);
        return;
    }

    // =========================================================================
    // Wave 3 Phon Ecosystem: D1 Multipoint, D2 Fast/Swift Pair, D3 Find-My
    // =========================================================================
    const double eco_y1 = y0 + top_h + gap;

    // D1: Dual-Device Multipoint (full-width collapsible card)
    const Rect mp_card{r.x, eco_y1, r.w, mp_card_h};
    draw_card(cr, mp_card, p);
    const auto& mp = snap.multipoint_state;
    int mp_conn_count = 0;
    for (const auto& h : mp.hosts) {
        if ((h.flags & phon::PhonMultipointHostFlags::Connected) != 0) {
            ++mp_conn_count;
        }
    }
    const std::string mp_pill = mp.enabled
        ? ("Enabled · " + std::to_string(mp_conn_count) + " connected")
        : "Disabled";
    draw_collapsible_header(
        cr, "ctrl_multipoint", {mp_card.x, mp_card.y, mp_card.w, hdr_h},
        "Dual-device multipoint", mp_pill, mp_prog, false, p);

    if (mp_prog > 0.005) {
        const size_t hit_mark = hit_regions_.size();
        const size_t slider_mark = slider_zones_.size();
        cairo_save(cr);
        cairo_rectangle(cr, mp_card.x + 1.0, mp_card.y + hdr_h, mp_card.w - 2.0, std::max(0.0, mp_card.h - hdr_h - 1.0));
        cairo_clip(cr);
        if (mp_prog < 0.995) {
            cairo_push_group(cr);
        }

        const double mby = mp_card.y + hdr_h + 12.0;
        // Policy segmented pills + Enable pill
        const double mp_toggle_x = mp_card.x + mp_card.w - pad - 88.0;
        draw_button(
            cr, "eco_mp_enable", {mp_toggle_x, mby, 88.0, 30.0},
            mp.enabled ? "Enabled" : "Disabled",
            mp.enabled ? ButtonVisual::PrimaryAccent : ButtonVisual::Secondary, p,
            [this, mp]() { controller_.post_set_phon_multipoint_config(!mp.enabled, mp.policy); });

        const char* mp_pol_labels[3] = {"Call priority", "Last active", "Manual lock"};
        const double pol_w = 110.0;
        const double pol_start_x = mp_toggle_x - 16.0 - 3.0 * pol_w - 12.0;
        for (int i = 0; i < 3; ++i) {
            const auto pol = static_cast<phon::PhonMultipointPolicy>(i);
            draw_button(
                cr, "eco_mp_pol_" + std::to_string(i),
                {pol_start_x + i * (pol_w + 6.0), mby, pol_w, 30.0},
                mp_pol_labels[i],
                mp.policy == pol ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
                p,
                [this, mp, pol]() { controller_.post_set_phon_multipoint_config(mp.enabled, pol); });
        }
        text_.draw(cr, "Active host switching policy", mp_card.x + pad, mby + 20.0,
                   {FontRole::SansRegular, 12.5, false, 0.0}, p.text_secondary);

        // Two side-by-side host slots
        const double slot_w = (mp_card.w - 2.0 * pad - 14.0) * 0.5;
        const double slot_y = mby + 40.0;
        for (size_t i = 0; i < 2; ++i) {
            const Rect slot_r{mp_card.x + pad + static_cast<double>(i) * (slot_w + 14.0), slot_y, slot_w, 106.0};
            const bool present = i < mp.hosts.size();
            const bool is_connected = present &&
                (mp.hosts[i].flags & phon::PhonMultipointHostFlags::Connected) != 0;
            const bool is_active = is_connected && (mp.active_slot == i ||
                (mp.hosts[i].flags & phon::PhonMultipointHostFlags::ActiveAudioSource) != 0);

            draw_rounded_rect(cr, slot_r, LayoutMetrics::kControlRadius);
            set_source(cr, p.bg_page);
            cairo_fill_preserve(cr);
            set_source(cr, is_active ? p.accent : p.hairline);
            cairo_set_line_width(cr, is_active ? 1.4 : 1.0);
            cairo_stroke(cr);

            const std::string host_name = present && !mp.hosts[i].name.empty()
                ? mp.hosts[i].name
                : ("Slot " + std::to_string(i + 1) + " · Empty");
            text_.draw(cr, host_name, slot_r.x + 16.0, slot_r.y + 26.0, {FontRole::SansMedium, 14.0, false, 0.0}, p.text_primary);

            std::string badge_text = "Standby";
            if (is_active) {
                badge_text = (mp.hosts[i].flags & phon::PhonMultipointHostFlags::HfpCallActive) != 0
                    ? "Active call"
                    : "Active source";
            } else if (is_connected) {
                badge_text = "Connected";
            }
            text_.draw(cr, badge_text, slot_r.x + 16.0, slot_r.y + 46.0,
                       {FontRole::SansRegular, 12.0, false, 0.0}, is_active ? p.accent : p.text_secondary);

            if (present && is_connected) {
                const uint8_t slot_idx = static_cast<uint8_t>(i);
                draw_button(
                    cr, "eco_mp_sw_" + std::to_string(i),
                    {slot_r.x + 16.0, slot_r.y + 64.0, 128.0, 30.0},
                    is_active ? "Active" : "Switch audio",
                    is_active ? ButtonVisual::PrimaryAccent : ButtonVisual::Secondary,
                    p,
                    [this, slot_idx]() { controller_.post_switch_phon_multipoint_active(slot_idx); });
                draw_button(
                    cr, "eco_mp_dc_" + std::to_string(i),
                    {slot_r.x + 152.0, slot_r.y + 64.0, 96.0, 30.0},
                    "Disconnect",
                    ButtonVisual::Secondary,
                    p,
                    [this, slot_idx]() { controller_.post_disconnect_phon_multipoint_host(slot_idx); });
            }
        }

        if (mp_prog < 0.995) {
            cairo_pop_group_to_source(cr);
            cairo_paint_with_alpha(cr, mp_prog);
        }
        cairo_restore(cr);
        if (mp_prog < 0.5) {
            hit_regions_.resize(hit_mark);
            slider_zones_.resize(slider_mark);
        }
    }

    // Row 3: D2 Fast Pair & Swift Pair (left) | D3 Find-My Siren & Offline Beacons (right)
    const double eco_y2 = eco_y1 + mp_card.h + gap;

    // D2 Card: Fast Pair & Swift Pair
    const Rect pair_card{r.x, eco_y2, half_w, fp_card_h};
    draw_card(cr, pair_card, p);
    const auto& pp = snap.pairing_proto;
    std::string pp_pill = "Off";
    if (pp.swift_pair_enabled && pp.fast_pair_enabled) pp_pill = "Swift & Fast Pair";
    else if (pp.swift_pair_enabled) pp_pill = "Swift Pair";
    else if (pp.fast_pair_enabled) pp_pill = "Fast Pair";
    draw_collapsible_header(
        cr, "ctrl_pairing_proto", {pair_card.x, pair_card.y, pair_card.w, hdr_h},
        "Fast Pair & Swift Pair", pp_pill, fp_prog, false, p);

    if (fp_prog > 0.005) {
        const size_t hit_mark = hit_regions_.size();
        const size_t slider_mark = slider_zones_.size();
        cairo_save(cr);
        cairo_rectangle(cr, pair_card.x + 1.0, pair_card.y + hdr_h, pair_card.w - 2.0, std::max(0.0, pair_card.h - hdr_h - 1.0));
        cairo_clip(cr);
        if (fp_prog < 0.995) {
            cairo_push_group(cr);
        }

        double d2y = pair_card.y + hdr_h + 12.0;
        draw_toggle_row(
            cr, "eco_sp_en",
            {pair_card.x + pad - 8.0, d2y, pair_card.w - 2.0 * pad + 16.0, 44.0},
            "Microsoft Swift Pair",
            "Show quick-connect notification on Windows 10/11",
            pp.swift_pair_enabled, p,
            [this, pp]() {
                auto next = pp;
                next.swift_pair_enabled = !pp.swift_pair_enabled;
                controller_.post_set_phon_pairing_proto(next);
            });
        d2y += 52.0;

        // Swift Pair beacon interval pills
        text_.draw(cr, "Beacon interval", pair_card.x + pad, d2y + 18.0, {FontRole::SansRegular, 12.5, false, 0.0}, p.text_secondary);
        const uint16_t sp_ints[3] = {150, 250, 500};
        const char* sp_lbls[3] = {"150 ms", "250 ms", "500 ms"};
        for (int i = 0; i < 3; ++i) {
            const uint16_t iv = sp_ints[i];
            draw_button(
                cr, "eco_sp_int_" + std::to_string(i),
                {pair_card.x + pad + 120.0 + i * 82.0, d2y + 2.0, 76.0, 28.0},
                sp_lbls[i],
                pp.swift_pair_interval_ms == iv ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
                p,
                [this, pp, iv]() {
                    auto next = pp;
                    next.swift_pair_interval_ms = iv;
                    controller_.post_set_phon_pairing_proto(next);
                });
        }
        d2y += 42.0;

        draw_toggle_row(
            cr, "eco_fp_en",
            {pair_card.x + pad - 8.0, d2y, pair_card.w - 2.0 * pad + 16.0, 44.0},
            "Google Fast Pair (Developer)",
            "Custom Model ID & write-only Anti-Spoofing key",
            pp.fast_pair_enabled, p,
            [this, pp]() {
                auto next = pp;
                next.fast_pair_enabled = !pp.fast_pair_enabled;
                controller_.post_set_phon_pairing_proto(next);
            });
        d2y += 52.0;

        // Model ID display + write-only key row
        char mid_buf[16];
        std::snprintf(mid_buf, sizeof(mid_buf), "%02X%02X%02X",
                      pp.fast_pair_model_id[0], pp.fast_pair_model_id[1], pp.fast_pair_model_id[2]);
        text_.draw(cr, std::string("Model ID: ") + mid_buf, pair_card.x + pad, d2y + 16.0,
                   {FontRole::MonoMedium, 12.5, true, 0.0}, p.text_primary);
        text_.draw(cr, pp.fast_pair_key_loaded ? "Key: •••••••••••• (stored)" : "Key: Not loaded",
                   pair_card.x + pad + 148.0, d2y + 16.0,
                   {FontRole::SansRegular, 12.5, false, 0.0}, pp.fast_pair_key_loaded ? p.accent : p.text_secondary);
        d2y += 30.0;

        draw_button(
            cr, "eco_fp_genkey",
            {pair_card.x + pad, d2y, 176.0, 32.0},
            pp.fast_pair_key_loaded ? "Rotate 32B key" : "Generate 32B key",
            ButtonVisual::Secondary, p,
            [this]() { controller_.post_generate_demo_fast_pair_key(); });
        draw_button(
            cr, "eco_fp_clrkey",
            {pair_card.x + pad + 186.0, d2y, 92.0, 32.0},
            "Clear key",
            ButtonVisual::Secondary, p,
            [this]() { controller_.post_set_phon_fast_pair_key({}); });
        d2y += 44.0;

        const int fp_tx_clamped = std::clamp<int>(pp.fast_pair_tx_power_dbm, -40, 4);
        char fp_tx_buf[24];
        std::snprintf(fp_tx_buf, sizeof(fp_tx_buf), "%+d dBm", fp_tx_clamped);
        draw_slider(
            cr,
            "eco_fp_tx_power",
            {pair_card.x + pad, d2y, pair_card.w - 2.0 * pad, 38.0},
            "Fast Pair TX power",
            fp_tx_buf,
            static_cast<double>(fp_tx_clamped),
            -40.0,
            4.0,
            p,
            [this, pp](double val, bool commit) {
                auto next = pp;
                next.fast_pair_tx_power_dbm = static_cast<int8_t>(std::clamp(std::lround(val), -40L, 4L));
                if (commit) controller_.post_set_phon_pairing_proto(next);
                else controller_.stage_phon_pairing_proto(next);
            });

        if (fp_prog < 0.995) {
            cairo_pop_group_to_source(cr);
            cairo_paint_with_alpha(cr, fp_prog);
        }
        cairo_restore(cr);
        if (fp_prog < 0.5) {
            hit_regions_.resize(hit_mark);
            slider_zones_.resize(slider_mark);
        }
    }

    // D3 Card: Find-My Siren & Offline Beacons
    const Rect fm_card{r.x + half_w + gap, eco_y2, half_w, fm_card_h};
    draw_card(cr, fm_card, p);
    const auto& fm = snap.find_my_state;
    const std::string fm_pill = fm.siren_active
        ? "Siren active"
        : ((fm.apple_haystack_enabled || fm.google_fmdn_enabled) ? "Beacons on" : "Off");
    draw_collapsible_header(
        cr, "ctrl_find_my", {fm_card.x, fm_card.y, fm_card.w, hdr_h},
        "Find-My & offline beacons", fm_pill, fm_prog, false, p);

    if (fm_prog > 0.005) {
        const size_t hit_mark = hit_regions_.size();
        const size_t slider_mark = slider_zones_.size();
        cairo_save(cr);
        cairo_rectangle(cr, fm_card.x + 1.0, fm_card.y + hdr_h, fm_card.w - 2.0, std::max(0.0, fm_card.h - hdr_h - 1.0));
        cairo_clip(cr);
        if (fm_prog < 0.995) {
            cairo_push_group(cr);
        }

        double d3y = fm_card.y + hdr_h + 12.0;
        const double fm_inner_w = fm_card.w - 2.0 * pad;

        // Instant Siren button + Volume readout
        draw_button(
            cr, "eco_fm_siren",
            {fm_card.x + pad, d3y, 152.0, 34.0},
            fm.siren_active ? "Stop siren" : "Play siren",
            fm.siren_active ? ButtonVisual::PrimaryAccent : ButtonVisual::Secondary,
            p,
            [this, fm]() { controller_.post_set_phon_find_my_siren(!fm.siren_active, fm.siren_volume_pct, 60); },
            IconId::RingBell);
        const std::string siren_status = fm.siren_active
            ? ("Active · " + std::to_string(fm.siren_volume_pct) + "% vol")
            : ("Volume " + std::to_string(fm.siren_volume_pct) + "%");
        text_.draw(cr, siren_status, fm_card.x + pad + 164.0, d3y + 22.0,
                   {FontRole::SansMedium, 12.5, true, 0.0}, fm.siren_active ? p.accent : p.text_secondary);
        d3y += 42.0;

        const uint8_t siren_vol_clamped = std::clamp<uint8_t>(fm.siren_volume_pct, 10u, 100u);
        draw_slider(
            cr,
            "eco_fm_siren_vol",
            {fm_card.x + pad, d3y, fm_inner_w, 38.0},
            "Siren volume",
            std::to_string(siren_vol_clamped) + "%",
            static_cast<double>(siren_vol_clamped),
            10.0,
            100.0,
            p,
            [this, fm](double val, bool commit) {
                const uint8_t next_vol = static_cast<uint8_t>(std::clamp(std::lround(val), 10L, 100L));
                if (commit) {
                    controller_.post_set_phon_find_my_siren(fm.siren_active, next_vol, fm.siren_active ? 60 : 0);
                } else {
                    controller_.stage_phon_find_my_siren_volume(next_vol);
                }
            });
        d3y += 46.0;

        // Offline network toggles (MaclessHaystack + Google FMDN) side-by-side
        const double net_w = (fm_inner_w - 10.0) * 0.5;
        auto make_beacon_cfg = [&fm]() {
            phon::PhonFindMyBeaconConfig cfg{};
            cfg.apple_haystack_enabled = fm.apple_haystack_enabled;
            cfg.google_fmdn_enabled = fm.google_fmdn_enabled;
            cfg.periodic_wake_enabled = fm.periodic_wake_enabled;
            cfg.wake_interval_s = fm.wake_interval_s;
            cfg.burst_duration_s = fm.burst_duration_s;
            cfg.beacon_tx_power_dbm = fm.beacon_tx_power_dbm;
            cfg.key_rotation_min = fm.key_rotation_min;
            return cfg;
        };

        draw_button(
            cr, "eco_fm_apple",
            {fm_card.x + pad, d3y, net_w, 32.0},
            fm.apple_haystack_enabled ? "MaclessHaystack · On" : "MaclessHaystack · Off",
            fm.apple_haystack_enabled ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
            p,
            [this, cfg = make_beacon_cfg()]() mutable {
                cfg.apple_haystack_enabled = !cfg.apple_haystack_enabled;
                controller_.post_set_phon_find_my_beacon_config(cfg);
            });
        draw_button(
            cr, "eco_fm_google",
            {fm_card.x + pad + net_w + 10.0, d3y, net_w, 32.0},
            fm.google_fmdn_enabled ? "Google FMDN · On" : "Google FMDN · Off",
            fm.google_fmdn_enabled ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
            p,
            [this, cfg = make_beacon_cfg()]() mutable {
                cfg.google_fmdn_enabled = !cfg.google_fmdn_enabled;
                controller_.post_set_phon_find_my_beacon_config(cfg);
            });
        d3y += 44.0;

        // Periodic sleep wakeup toggle + interval pills
        draw_toggle_row(
            cr, "eco_fm_wake",
            {fm_card.x + pad - 8.0, d3y, fm_inner_w + 16.0, 40.0},
            "Periodic wakeup in sleep",
            "Briefly advertise offline beacon during soft power-off",
            fm.periodic_wake_enabled, p,
            [this, cfg = make_beacon_cfg()]() mutable {
                cfg.periodic_wake_enabled = !cfg.periodic_wake_enabled;
                controller_.post_set_phon_find_my_beacon_config(cfg);
            });
        d3y += 48.0;

        const uint16_t wake_secs[5] = {60, 300, 900, 1800, 3600};
        const char* wake_lbls[5] = {"1m", "5m", "15m", "30m", "60m"};
        const double ww = (fm_inner_w - 24.0) / 5.0;
        for (int i = 0; i < 5; ++i) {
            const uint16_t ws = wake_secs[i];
            draw_button(
                cr, "eco_fm_int_" + std::to_string(i),
                {fm_card.x + pad + i * (ww + 6.0), d3y, ww, 28.0},
                wake_lbls[i],
                fm.wake_interval_s == ws ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
                p,
                [this, cfg = make_beacon_cfg(), ws]() mutable {
                    cfg.wake_interval_s = ws;
                    controller_.post_set_phon_find_my_beacon_config(cfg);
                });
        }
        d3y += 38.0;

        // Offline beacon key controls (write-only)
        draw_button(
            cr, "eco_fm_akey",
            {fm_card.x + pad, d3y, net_w, 30.0},
            fm.apple_key_loaded ? "Apple key loaded · Clear" : "Generate Apple key",
            ButtonVisual::Secondary, p,
            [this, loaded = fm.apple_key_loaded]() {
                if (loaded) {
                    controller_.post_set_phon_find_my_beacon_key(phon::PhonFindMyNetwork::AppleHaystack, {});
                } else {
                    controller_.post_generate_find_my_beacon_key(phon::PhonFindMyNetwork::AppleHaystack);
                }
            });
        draw_button(
            cr, "eco_fm_gkey",
            {fm_card.x + pad + net_w + 10.0, d3y, net_w, 30.0},
            fm.google_key_loaded ? "Google key loaded · Clear" : "Generate Google key",
            ButtonVisual::Secondary, p,
            [this, loaded = fm.google_key_loaded]() {
                if (loaded) {
                    controller_.post_set_phon_find_my_beacon_key(phon::PhonFindMyNetwork::GoogleFmdn, {});
                } else {
                    controller_.post_generate_find_my_beacon_key(phon::PhonFindMyNetwork::GoogleFmdn);
                }
            });

        if (fm_prog < 0.995) {
            cairo_pop_group_to_source(cr);
            cairo_paint_with_alpha(cr, fm_prog);
        }
        cairo_restore(cr);
        if (fm_prog < 0.5) {
            hit_regions_.resize(hit_mark);
            slider_zones_.resize(slider_mark);
        }
    }

    cairo_restore(cr);
}

void DesktopStudioUi::render_devices_tab(
    cairo_t* cr,
    Rect r,
    const UiSnapshot& snap,
    const ThemePalette& p) {
    const auto& st = snap.device_state;
    const auto& prof = snap.device_profile;
    const auto& caps = prof.capabilities;
    const auto& ha = snap.host_audio;
    const double gap = LayoutMetrics::kSectionGap;
    const double half_w = (r.w - gap) * 0.5;
    const double pad = LayoutMetrics::kCardPadding;

    // Left Card: Paired Bluetooth + Universal Official Haylou Catalog
    const Rect list_card{r.x, r.y, half_w, r.h};
    draw_card(cr, list_card, p);
    text_.draw(cr, "Your devices", list_card.x + pad, list_card.y + 34.0, {FontRole::SansMedium, 17.0, false, 0.0}, p.text_primary);

#if OPENHAYLOU_ENABLE_DEMO_MODELS
    draw_button(
        cr,
        "dev_phon_demo_btn",
        {list_card.x + list_card.w - pad - 216.0, list_card.y + 16.0, 112.0, 32.0},
        "Phon Demo",
        snap.firmware_flavor == phon::FirmwareFlavor::Phon && snap.using_simulator
            ? ButtonVisual::SelectedNeutral
            : ButtonVisual::Secondary,
        p,
        [this]() { controller_.post_connect_demo_phon(); });
#endif

    draw_button(
        cr,
        "dev_refresh_btn",
        {list_card.x + list_card.w - pad - 96.0, list_card.y + 16.0, 96.0, 32.0},
        "Refresh",
        ButtonVisual::Secondary,
        p,
        [this]() { controller_.post_refresh_system(); },
        IconId::Refresh);

    double y = list_card.y + 58.0;

    // Paired OS Bluetooth devices (if any)
    if (!snap.paired_devices.empty()) {
        text_.draw(cr, "Paired over Bluetooth", list_card.x + pad, y + 12.0, {FontRole::SansRegular, 12.5, false, 0.0}, p.text_muted);
        y += 22.0;
#if OPENHAYLOU_ENABLE_DEMO_MODELS
        const size_t n_bt = std::min<size_t>(2, snap.paired_devices.size());
#else
        const size_t max_bt_rows = std::max<size_t>(1, static_cast<size_t>(std::max(50.0, list_card.y + list_card.h - y - 24.0) / 50.0));
        const size_t n_bt = std::min(max_bt_rows, snap.paired_devices.size());
#endif
        for (size_t i = 0; i < n_bt; ++i) {
            const Rect br{list_card.x + pad, y, list_card.w - 2.0 * pad, 44.0};
            const bool active = (!snap.using_simulator && snap.active_paired_index == i);
            draw_rounded_rect(cr, br, LayoutMetrics::kControlRadius);
            set_source(cr, active ? p.bg_raised : p.bg_page);
            cairo_fill_preserve(cr);
            set_source(cr, active ? p.accent : p.hairline);
            cairo_set_line_width(cr, 1.0);
            cairo_stroke(cr);

            draw_icon(cr, IconId::Bluetooth, br.x + 14.0, br.y + 14.0, 16.0, active ? p.accent : p.text_secondary);
            text_.draw_in_row(cr, snap.paired_devices[i].display_name, br.x + 38.0, br.y, br.h, {FontRole::SansMedium, 13.5, false, 0.0}, p.text_primary);
            const char* state_lbl = (snap.paired_devices[i].firmware_flavor == phon::FirmwareFlavor::Phon)
                ? (snap.paired_devices[i].is_connected ? "Phon · Ready" : "Phon BLE")
                : (snap.paired_devices[i].is_connected ? "Connected" : "Paired");
            text_.draw_right_in_row(
                cr,
                state_lbl,
                br.x + br.w - 14.0, br.y, br.h,
                {FontRole::SansRegular, 12.5, false, 0.0}, p.text_muted);
            register_hit("bt_paired_" + std::to_string(i), br, [this, i]() {
                controller_.post_connect_paired_bluetooth(i);
            });
            y += 50.0;
        }
        y += 8.0;
    }
#if !OPENHAYLOU_ENABLE_DEMO_MODELS
    else {
        const Rect empty_r{list_card.x + pad, y + 8.0, list_card.w - 2.0 * pad, 92.0};
        draw_rounded_rect(cr, empty_r, LayoutMetrics::kControlRadius);
        set_source(cr, p.bg_page);
        cairo_fill_preserve(cr);
        set_source(cr, p.hairline);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
        text_.draw(cr, "No paired Haylou headphones found", empty_r.x + 16.0, empty_r.y + 34.0,
                   {FontRole::SansMedium, 14.0, false, 0.0}, p.text_primary);
        text_.draw(cr, "Pair your headphones in system Bluetooth settings, then click Refresh",
                   empty_r.x + 16.0, empty_r.y + 56.0,
                   {FontRole::SansRegular, 12.5, false, 0.0}, p.text_secondary);
    }
#endif

#if OPENHAYLOU_ENABLE_DEMO_MODELS
    // Category filter pills for all official Haylou models
    text_.draw(cr, "Haylou device lineup", list_card.x + pad, y + 14.0, {FontRole::SansMedium, 13.5, false, 0.0}, p.text_secondary);
    y += 24.0;

    const struct { CatalogFilter f; const char* lbl; } filters[4] = {
        {CatalogFilter::All,     "All"},
        {CatalogFilter::OverEar, "Over-ear"},
        {CatalogFilter::Earbuds, "Earbuds"},
        {CatalogFilter::OpenEar, "Open-ear"},
    };
    const double fw = (list_card.w - 2.0 * pad - 24.0) / 4.0;
    for (int i = 0; i < 4; ++i) {
        const auto target_f = filters[i].f;
        draw_button(
            cr,
            "cat_filter_" + std::to_string(i),
            {list_card.x + pad + i * (fw + 8.0), y, fw, 32.0},
            filters[i].lbl,
            catalog_filter_ == target_f ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
            p,
            [this, target_f]() {
                catalog_filter_ = target_f;
                catalog_scroll_offset_ = 0;
            });
    }
    y += 44.0;

    std::vector<phon::DeviceProfile> filtered;
    for (const auto& item : snap.catalog_profiles) {
        if (matches_catalog_filter(item, catalog_filter_)) {
            filtered.push_back(item);
        }
    }

    const double footer_pager_h = 40.0;
    const double avail_h = std::max(96.0, list_card.y + list_card.h - y - footer_pager_h - 16.0);
    const size_t rows_per_page = std::max<size_t>(2, static_cast<size_t>(avail_h / 48.0));
    if (catalog_scroll_offset_ >= filtered.size()) {
        catalog_scroll_offset_ = 0;
    }

    const size_t end_idx = std::min(filtered.size(), catalog_scroll_offset_ + rows_per_page);
    for (size_t idx = catalog_scroll_offset_; idx < end_idx; ++idx) {
        const auto& item = filtered[idx];
        const Rect mr{list_card.x + pad, y, list_card.w - 2.0 * pad, 42.0};
        const bool selected = (snap.using_simulator && prof.model_id == item.model_id);
        const bool hovered = is_hovered("cat_model_" + std::to_string(idx));

        draw_rounded_rect(cr, mr, LayoutMetrics::kControlRadius);
        set_source(cr, selected ? p.bg_raised : (hovered ? p.bg_hover.with_alpha(0.5) : p.bg_page));
        cairo_fill_preserve(cr);
        set_source(cr, selected ? p.accent : p.hairline);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        text_.draw_in_row(cr, item.display_name, mr.x + 14.0, mr.y, mr.h, {FontRole::SansMedium, 13.5, false, 0.0}, p.text_primary);
        text_.draw_right_in_row(
            cr,
            form_factor_label(item.form_factor),
            mr.x + mr.w - 14.0, mr.y, mr.h,
            {FontRole::SansRegular, 12.0, false, 0.0},
            selected ? p.accent : p.text_muted);

        const auto mid = item.model_id;
        register_hit("cat_model_" + std::to_string(idx), mr, [this, mid]() {
            controller_.post_connect_demo_model(mid);
        });
        y += 46.0;
    }

    if (filtered.size() > rows_per_page) {
        const double py_pager = list_card.y + list_card.h - 46.0;
        draw_button(
            cr, "cat_prev", {list_card.x + pad, py_pager, 84.0, 30.0},
            "Previous", ButtonVisual::Secondary, p,
            [this, rows_per_page]() {
                if (catalog_scroll_offset_ >= rows_per_page) {
                    catalog_scroll_offset_ -= rows_per_page;
                } else {
                    catalog_scroll_offset_ = 0;
                }
            });
        draw_button(
            cr, "cat_next", {list_card.x + list_card.w - pad - 84.0, py_pager, 84.0, 30.0},
            "More", ButtonVisual::Secondary, p,
            [this, rows_per_page, total = filtered.size()]() {
                if (catalog_scroll_offset_ + rows_per_page < total) {
                    catalog_scroll_offset_ += rows_per_page;
                }
            });
    }
#else
    (void)prof;
#endif

    // Right Card: Audio & Connection Settings
    const Rect conn_card{r.x + half_w + gap, r.y, half_w, r.h};
    draw_card(cr, conn_card, p);
    text_.draw(cr, "Audio & connection", conn_card.x + pad, conn_card.y + 34.0, {FontRole::SansMedium, 17.0, false, 0.0}, p.text_primary);

    double ry = conn_card.y + 56.0;

    if (caps.supports_multipoint && snap.firmware_flavor != phon::FirmwareFlavor::Phon) {
        draw_toggle_row(
            cr, "conn_mp",
            {conn_card.x + pad - 8.0, ry, conn_card.w - 2.0 * pad + 16.0, 52.0},
            "Dual-device connection",
            "Stay connected to two devices at the same time",
            st.multipoint_enabled, p,
            [this, cur = st.multipoint_enabled]() { controller_.post_set_multipoint_enabled(!cur); });
        ry += 58.0;
    }

    const bool has_phon_audio_mode =
        snap.firmware_flavor == phon::FirmwareFlavor::Phon &&
        snap.phon_capabilities &&
        snap.phon_capabilities->has_feature(phon::PhonFeatureFlags::AudioModeSwitch);
    if (caps.supports_ldac && !has_phon_audio_mode) {
        draw_toggle_row(
            cr, "conn_ldac",
            {conn_card.x + pad - 8.0, ry, conn_card.w - 2.0 * pad + 16.0, 52.0},
            "High-resolution LDAC audio",
            "Prioritizes maximum wireless sound quality",
            st.ldac_enabled, p,
            [this, cur = st.ldac_enabled]() { controller_.post_set_ldac_enabled(!cur); });
        ry += 58.0;
    }

    if (caps.supports_game_mode) {
        draw_toggle_row(
            cr, "conn_game",
            {conn_card.x + pad - 8.0, ry, conn_card.w - 2.0 * pad + 16.0, 52.0},
            "Low-latency game mode",
            "Reduces wireless audio delay for games and video",
            st.game_mode_enabled, p,
            [this, cur = st.game_mode_enabled]() { controller_.post_set_game_mode(!cur); });
        ry += 58.0;
    }

    if (caps.supports_spatial_audio) {
        text_.draw(cr, "Spatial audio", conn_card.x + pad, ry + 18.0, {FontRole::SansMedium, 14.0, false, 0.0}, p.text_primary);
        const struct { phon::SpatialAudioMode m; const char* lbl; } smodes[3] = {
            {phon::SpatialAudioMode::Off,     "Off"},
            {phon::SpatialAudioMode::Static,  "Fixed"},
            {phon::SpatialAudioMode::Dynamic, "Head tracked"},
        };
        const double sw = (conn_card.w - 2.0 * pad - 16.0) / 3.0;
        for (int i = 0; i < 3; ++i) {
            const auto sm = smodes[i].m;
            draw_button(
                cr, "conn_sp_" + std::to_string(i),
                {conn_card.x + pad + i * (sw + 8.0), ry + 28.0, sw, 34.0},
                smodes[i].lbl,
                st.spatial_mode == sm ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
                p,
                [this, sm, sc = st.spatial_scene]() { controller_.post_set_spatial_audio(sm, sc); });
        }
        ry += 76.0;
    }

    auto draw_phon_codec_pill = [&](double pill_y) {
        const std::string codec_label = phon_codec_rate_label(snap);
        const TextStyle cts{FontRole::SansMedium, 11.5, true, 0.0};
        const double max_pw = std::max(110.0, conn_card.w - 2.0 * pad - 168.0);
        const std::string fit_lbl = text_.ellipsize(codec_label, cts, max_pw - 24.0);
        const double pw = text_.measure(fit_lbl, cts).width + 24.0;
        const Rect pr{conn_card.x + conn_card.w - pad - pw, pill_y, pw, 24.0};
        draw_rounded_rect(cr, pr, LayoutMetrics::kBadgeRadius);
        set_source(cr, p.bg_raised);
        cairo_fill_preserve(cr);
        set_source(cr, p.hairline);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        Color dot = p.accent;
        if (snap.phon_codec == 7u || snap.phon_vbus_present) {
            dot = p.positive;
        } else if (snap.phon_codec == 0u) {
            dot = p.text_muted;
        }
        cairo_arc(cr, pr.x + 10.0, pr.y + pr.h * 0.5, 3.0, 0.0, 2.0 * kPi);
        set_source(cr, dot);
        cairo_fill(cr);
        text_.draw_in_row(cr, fit_lbl, pr.x + 17.0, pr.y, pr.h, cts, p.text_primary);
    };

    if (has_phon_audio_mode) {
        text_.draw(cr, "Audio transport mode", conn_card.x + pad, ry + 18.0, {FontRole::SansMedium, 14.0, false, 0.0}, p.text_primary);
        draw_phon_codec_pill(ry + 1.0);
        std::vector<std::pair<uint8_t, const char*>> modes{{0, "LDAC"}, {1, "AAC/SBC"}};
        if (snap.phon_capabilities->has_feature(phon::PhonFeatureFlags::LeAudioUnicast)) {
            modes.push_back({2, "LE Audio"});
        }
        if (snap.phon_capabilities->has_feature(phon::PhonFeatureFlags::AuracastSink)) {
            modes.push_back({3, "Auracast"});
        }
        const double mw = (conn_card.w - 2.0 * pad - (modes.size() - 1) * 8.0) / static_cast<double>(modes.size());
        for (size_t i = 0; i < modes.size(); ++i) {
            const uint8_t m = modes[i].first;
            draw_button(
                cr, "conn_of_mode_" + std::to_string(m),
                {conn_card.x + pad + i * (mw + 8.0), ry + 28.0, mw, 34.0},
                modes[i].second,
                snap.phon_audio_mode == m ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
                p,
                [this, m]() { controller_.post_set_phon_audio_mode(m); });
        }
        ry += 74.0;
    } else if (snap.firmware_flavor == phon::FirmwareFlavor::Phon &&
               (snap.phon_codec != 0u || snap.phon_sample_rate_hz != 0u || snap.phon_vbus_present)) {
        text_.draw(cr, "Active audio link", conn_card.x + pad, ry + 18.0, {FontRole::SansMedium, 14.0, false, 0.0}, p.text_primary);
        draw_phon_codec_pill(ry + 1.0);
        ry += 36.0;
    }

    const Rect host_box{conn_card.x + pad, conn_card.y + conn_card.h - 88.0, conn_card.w - 2.0 * pad, 64.0};
    const Rect autoreconn_r{conn_card.x + pad - 8.0, host_box.y - 60.0, conn_card.w - 2.0 * pad + 16.0, 52.0};
    draw_toggle_row(
        cr, "conn_auto_reconnect",
        autoreconn_r,
        "Auto-reconnect last device",
        "Reconnect automatically when your last headset is nearby or connected",
        snap.auto_reconnect_last_device, p,
        [this, cur = snap.auto_reconnect_last_device]() {
            controller_.post_set_auto_reconnect_last_device(!cur);
        });

    if (snap.firmware_flavor == phon::FirmwareFlavor::Phon &&
        snap.phon_capabilities &&
        snap.phon_capabilities->has_feature(phon::PhonFeatureFlags::AuracastSink)) {
        // Clear pending code prompt once target stream reaches BIG_SYNCED (4)
        if (auracast_code_target_bid_ != 0 &&
            snap.phon_broadcast_id == auracast_code_target_bid_ &&
            snap.phon_auracast_state == 4u) {
            auracast_code_target_bid_ = 0;
            editing_auracast_code_ = false;
            draft_auracast_code_.clear();
        }
        const uint32_t code_target_bid = (auracast_code_target_bid_ != 0)
            ? auracast_code_target_bid_
            : ((snap.phon_auracast_state == 3u) ? snap.phon_broadcast_id : 0u);

        // Header row: Title + auracast_state pill + Leave/Scan buttons
        const TextStyle hdr_ts{FontRole::SansMedium, 14.0, false, 0.0};
        text_.draw(cr, "Auracast broadcasts", conn_card.x + pad, ry + 18.0, hdr_ts, p.text_primary);
        const double title_w = text_.measure("Auracast broadcasts", hdr_ts).width;

        const char* st_lbl = auracast_state_label(snap.phon_auracast_state);
        const TextStyle st_ts{FontRole::SansMedium, 11.5, false, 0.0};
        const double st_w = text_.measure(st_lbl, st_ts).width + 22.0;
        const Rect st_pill{conn_card.x + pad + title_w + 10.0, ry + 2.0, st_w, 22.0};
        draw_rounded_rect(cr, st_pill, LayoutMetrics::kBadgeRadius);
        set_source(cr, p.bg_raised);
        cairo_fill(cr);
        Color st_dot = p.text_muted;
        Color st_fg = p.text_secondary;
        if (snap.phon_auracast_state == 4u) {
            st_dot = p.positive;
            st_fg = p.positive;
        } else if (snap.phon_auracast_state == 3u) {
            st_dot = p.warning;
            st_fg = p.warning;
        } else if (snap.phon_auracast_state == 1u || snap.phon_auracast_state == 2u) {
            st_dot = p.accent;
        }
        cairo_arc(cr, st_pill.x + 9.0, st_pill.y + st_pill.h * 0.5, 3.0, 0.0, 2.0 * kPi);
        set_source(cr, st_dot);
        cairo_fill(cr);
        text_.draw_in_row(cr, st_lbl, st_pill.x + 15.0, st_pill.y, st_pill.h, st_ts, st_fg);

        const double scan_w = 88.0;
        const Rect scan_btn{conn_card.x + conn_card.w - pad - scan_w, ry, scan_w, 28.0};
        draw_button(
            cr, "conn_auracast_scan",
            scan_btn,
            snap.auracast_scanning ? "Scanning…" : "Scan",
            ButtonVisual::Secondary,
            p,
            [this]() { controller_.post_scan_auracast(); });

        if (snap.phon_broadcast_id != 0 || snap.phon_auracast_state >= 2u) {
            const double leave_w = 64.0;
            draw_button(
                cr, "conn_auracast_stop",
                {scan_btn.x - 8.0 - leave_w, ry, leave_w, 28.0},
                "Leave",
                ButtonVisual::SelectedNeutral,
                p,
                [this]() {
                    auracast_code_target_bid_ = 0;
                    editing_auracast_code_ = false;
                    draft_auracast_code_.clear();
                    controller_.post_stop_auracast();
                });
        }
        ry += 34.0;

        const double max_bottom = autoreconn_r.y - 10.0;
        const double code_reserve = (code_target_bid != 0) ? 42.0 : 0.0;
        const double list_avail_h = std::max(0.0, max_bottom - ry - code_reserve);

        if (snap.auracast_sources.empty()) {
            if (list_avail_h >= 34.0) {
                const Rect empty_r{conn_card.x + pad, ry, conn_card.w - 2.0 * pad, 36.0};
                draw_rounded_rect(cr, empty_r, LayoutMetrics::kControlRadius);
                set_source(cr, p.bg_page);
                cairo_fill_preserve(cr);
                set_source(cr, p.hairline);
                cairo_set_line_width(cr, 1.0);
                cairo_stroke(cr);
                text_.draw_in_row(
                    cr,
                    "No broadcasts found — click Scan to discover streams",
                    empty_r.x + 12.0, empty_r.y, empty_r.h,
                    {FontRole::SansRegular, 12.5, false, 0.0},
                    p.text_muted);
                ry += 40.0;
            }
        } else if (list_avail_h >= 38.0) {
            const double row_h = 38.0;
            const double row_step = 42.0;
            const size_t max_rows = std::max<size_t>(1, static_cast<size_t>((list_avail_h + 4.0) / row_step));
            if (auracast_scroll_offset_ >= snap.auracast_sources.size()) {
                auracast_scroll_offset_ = 0;
            }
            const size_t end_idx = std::min(snap.auracast_sources.size(), auracast_scroll_offset_ + max_rows);
            auracast_list_rect_ = {
                conn_card.x + pad,
                ry,
                conn_card.w - 2.0 * pad,
                static_cast<double>(end_idx - auracast_scroll_offset_) * row_step - 4.0
            };

            for (size_t idx = auracast_scroll_offset_; idx < end_idx; ++idx) {
                const auto& src = snap.auracast_sources[idx];
                const Rect row{conn_card.x + pad, ry, conn_card.w - 2.0 * pad, row_h};
                const bool is_joined = (snap.phon_broadcast_id != 0 &&
                                        snap.phon_broadcast_id == src.broadcast_id &&
                                        snap.phon_auracast_state != 3u);
                const bool is_code_target = (code_target_bid != 0 && code_target_bid == src.broadcast_id);
                const std::string hit_id = "conn_auracast_src_" + std::to_string(idx);
                const bool hovered = is_hovered(hit_id);

                draw_rounded_rect(cr, row, LayoutMetrics::kControlRadius);
                set_source(
                    cr,
                    (is_joined || is_code_target)
                        ? p.bg_raised
                        : (hovered ? p.bg_hover.with_alpha(0.45) : p.bg_page));
                cairo_fill_preserve(cr);
                set_source(cr, is_joined ? p.positive : (is_code_target ? p.accent : p.hairline));
                cairo_set_line_width(cr, (is_joined || is_code_target) ? 1.4 : 1.0);
                cairo_stroke(cr);

                double name_x = row.x + 12.0;
                if (src.encrypted) {
                    draw_icon(
                        cr,
                        IconId::Lock,
                        row.x + 12.0,
                        row.y + (row.h - 14.0) * 0.5,
                        14.0,
                        is_code_target ? p.warning : p.text_secondary);
                    name_x += 20.0;
                }

                // Right-side action badge + tabular RSSI dBm
                const char* action_lbl = is_joined
                    ? "Joined"
                    : (is_code_target ? "Enter code" : (src.encrypted ? "Unlock" : "Join"));
                const double badge_w = 68.0;
                const Rect badge_r{row.x + row.w - 10.0 - badge_w, row.y + 8.0, badge_w, 22.0};
                draw_rounded_rect(cr, badge_r, LayoutMetrics::kBadgeRadius);
                set_source(
                    cr,
                    is_joined
                        ? p.positive.with_alpha(0.16)
                        : ((is_code_target || !src.encrypted) ? p.accent_subtle : p.bg_raised));
                cairo_fill(cr);
                const TextStyle badge_ts{FontRole::SansMedium, 11.0, false, 0.0};
                const double badge_tw = text_.measure(action_lbl, badge_ts).width;
                text_.draw_in_row(
                    cr,
                    action_lbl,
                    badge_r.x + (badge_r.w - badge_tw) * 0.5,
                    badge_r.y,
                    badge_r.h,
                    badge_ts,
                    is_joined ? p.positive : ((is_code_target || !src.encrypted) ? p.accent : p.text_secondary));

                const std::string rssi_str = std::to_string(static_cast<int>(src.rssi_dbm)) + " dBm";
                const TextStyle rssi_ts{FontRole::MonoRegular, 11.5, true, 0.0};
                const double rssi_right = badge_r.x - 10.0;
                text_.draw_right_in_row(cr, rssi_str, rssi_right, row.y, row.h, rssi_ts, p.text_muted);

                const double rssi_w = text_.measure(rssi_str, rssi_ts).width;
                const double max_name_w = std::max(60.0, (rssi_right - rssi_w - 10.0) - name_x);
                const std::string raw_name = src.broadcast_name.empty() ? "Auracast Stream" : src.broadcast_name;
                const TextStyle name_ts{FontRole::SansMedium, 13.0, false, 0.0};
                text_.draw_in_row(
                    cr,
                    text_.ellipsize(raw_name, name_ts, max_name_w),
                    name_x, row.y, row.h,
                    name_ts,
                    p.text_primary);

                const uint32_t bid = src.broadcast_id;
                const bool enc = src.encrypted;
                register_hit(hit_id, row, [this, bid, enc, is_joined]() {
                    if (is_joined) {
                        auracast_code_target_bid_ = 0;
                        editing_auracast_code_ = false;
                        draft_auracast_code_.clear();
                        controller_.post_stop_auracast();
                    } else if (enc) {
                        auracast_code_target_bid_ = bid;
                        editing_auracast_code_ = true;
                        editing_name_ = false;
                        draft_auracast_code_.clear();
                    } else {
                        auracast_code_target_bid_ = 0;
                        editing_auracast_code_ = false;
                        draft_auracast_code_.clear();
                        controller_.post_join_auracast(bid);
                    }
                });
                ry += row_step;
            }
        }

        if (code_target_bid != 0 && ry + 38.0 <= max_bottom) {
            const double btn_join_w = 64.0;
            const double btn_cancel_w = 62.0;
            const Rect code_r{
                conn_card.x + pad,
                ry + 4.0,
                conn_card.w - 2.0 * pad - btn_join_w - btn_cancel_w - 14.0,
                34.0
            };
            auracast_code_box_rect_ = code_r;

            draw_rounded_rect(cr, code_r, LayoutMetrics::kControlRadius);
            set_source(cr, p.bg_page);
            cairo_fill_preserve(cr);
            set_source(cr, editing_auracast_code_ ? p.accent : p.hairline);
            cairo_set_line_width(cr, editing_auracast_code_ ? 1.5 : 1.0);
            cairo_stroke(cr);

            const bool show_placeholder = draft_auracast_code_.empty() && !editing_auracast_code_;
            const std::string code_shown = show_placeholder
                ? "Broadcast code (1-16 chars)"
                : (editing_auracast_code_ ? (draft_auracast_code_ + "|") : draft_auracast_code_);
            text_.draw_in_row(
                cr,
                text_.ellipsize(code_shown, {FontRole::MonoRegular, 12.5, false, 0.0}, code_r.w - 20.0),
                code_r.x + 10.0, code_r.y, code_r.h,
                {FontRole::MonoRegular, 12.5, false, 0.0},
                show_placeholder ? p.text_muted : p.text_primary);

            register_hit("auracast_code_input_box", code_r, [this, code_target_bid]() {
                auracast_code_target_bid_ = code_target_bid;
                editing_auracast_code_ = true;
                editing_name_ = false;
            });

            draw_button(
                cr,
                "auracast_code_join_btn",
                {code_r.x + code_r.w + 8.0, ry + 4.0, btn_join_w, 34.0},
                "Join",
                ButtonVisual::PrimaryAccent,
                p,
                [this, code_target_bid]() {
                    if (draft_auracast_code_.empty()) {
                        editing_auracast_code_ = true;
                        editing_name_ = false;
                        return;
                    }
                    std::vector<uint8_t> code_bytes(draft_auracast_code_.begin(), draft_auracast_code_.end());
                    editing_auracast_code_ = false;
                    auracast_code_target_bid_ = 0;
                    draft_auracast_code_.clear();
                    controller_.post_join_auracast(code_target_bid, std::move(code_bytes));
                });

            draw_button(
                cr,
                "auracast_code_cancel_btn",
                {code_r.x + code_r.w + 8.0 + btn_join_w + 6.0, ry + 4.0, btn_cancel_w, 34.0},
                "Cancel",
                ButtonVisual::Secondary,
                p,
                [this]() {
                    editing_auracast_code_ = false;
                    auracast_code_target_bid_ = 0;
                    draft_auracast_code_.clear();
                });
        }
    }

    // Calm Computer Audio Output footer block inside right card
    draw_rounded_rect(cr, host_box, 12.0);
    set_source(cr, p.bg_page);
    cairo_fill_preserve(cr);
    set_source(cr, p.hairline);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    text_.draw(
        cr,
        "Computer audio output",
        host_box.x + 14.0,
        host_box.y + 24.0,
        {FontRole::SansMedium, 13.0, false, 0.0},
        p.text_primary);
    const std::string out_summary = ha.endpoint_name + " · " + format_khz(ha.sample_rate_hz) + " · " + ha.active_codec;
    text_.draw(
        cr,
        text_.ellipsize(out_summary, {FontRole::SansRegular, 12.5, true, 0.0}, host_box.w - 28.0),
        host_box.x + 14.0,
        host_box.y + 44.0,
        {FontRole::SansRegular, 12.5, true, 0.0},
        p.text_secondary);
}

void DesktopStudioUi::render_update_tab(
    cairo_t* cr,
    Rect r,
    const UiSnapshot& snap,
    const ThemePalette& p) {
    const auto& st = snap.device_state;
    const auto& prof = snap.device_profile;
    const auto& caps = prof.capabilities;
    const double gap = LayoutMetrics::kSectionGap;
    const double half_w = (r.w - gap) * 0.5;
    const double pad = LayoutMetrics::kCardPadding;

    const bool is_phon = (snap.firmware_flavor == phon::FirmwareFlavor::Phon);
    const double hdr_h = 48.0;
    const double rec_prog = is_phon ? collapsible_progress("upd_recovery", false) : 0.0;
    const double rec_card_h = is_phon ? (hdr_h + rec_prog * 144.0) : 0.0;
    const double settings_card_h = 128.0;
    const double top_card_h = 376.0;
    const double total_h = top_card_h + gap + (is_phon ? (rec_card_h + gap) : 0.0) + settings_card_h + 12.0;

    update_max_scroll_ = std::max(0.0, total_h - r.h);
    update_scroll_y_ = std::clamp(update_scroll_y_, 0.0, update_max_scroll_);

    cairo_save(cr);
    cairo_rectangle(cr, r.x - 4.0, r.y - 4.0, r.w + 8.0, r.h + 8.0);
    cairo_clip(cr);

    double y = r.y - update_scroll_y_;

    // Left Card: Device Version, Model & Factory Reset
    const Rect info_card{r.x, y, half_w, top_card_h};
    draw_card(cr, info_card, p);

    const Rect art_box{info_card.x + pad, info_card.y + pad, 72.0, 72.0};
    draw_rounded_rect(cr, art_box, 16.0);
    set_source(cr, p.bg_raised);
    cairo_fill(cr);
    draw_device_illustration(cr, prof.form_factor, art_box.x + 36.0, art_box.y + 36.0, 54.0, p);

    const std::string dev_name = st.bluetooth_name.empty() ? prof.display_name : st.bluetooth_name;
    const std::string model_label = (is_phon && snap.phon_has_build_info && !snap.phon_build_info.model_name.empty())
        ? snap.phon_build_info.model_name
        : prof.display_name;
    const std::string ver_label = st.firmware_version.empty() ? std::string("Unknown") : st.firmware_version;

    const TextStyle title_ts{FontRole::SansMedium, 19.0, false, 0.0};
    text_.draw(
        cr,
        text_.ellipsize(dev_name, title_ts, info_card.w - pad - 108.0),
        art_box.x + 90.0,
        info_card.y + 48.0,
        title_ts,
        p.text_primary);
    text_.draw(
        cr,
        model_label + " · " + ver_label,
        art_box.x + 90.0,
        info_card.y + 72.0,
        {FontRole::SansRegular, 13.5, true, 0.0},
        p.text_secondary);

    if (is_phon && snap.phon_has_build_info && !snap.phon_build_info.is_release && snap.phon_build_info.is_dirty) {
        text_.draw(
            cr,
            "Development build (local modifications)",
            art_box.x + 90.0,
            info_card.y + 92.0,
            {FontRole::SansRegular, 11.5, false, 0.0},
            p.warning);
    }

    // Status & Active Bank badges
    double bx = info_card.x + pad;
    const double by = info_card.y + 114.0;
    const bool has_fw_upd = snap.update_summary.fw_update.available;
    const char* status_lbl = has_fw_upd ? "Update available" : "Up to date";
    const double status_bw = text_.measure(status_lbl, {FontRole::SansMedium, 12.5, false, 0.0}).width + 32.0;
    const Rect badge{bx, by, status_bw, 28.0};
    draw_rounded_rect(cr, badge, LayoutMetrics::kBadgeRadius);
    set_source(cr, p.bg_raised);
    cairo_fill(cr);
    cairo_arc(cr, badge.x + 13.0, badge.y + 14.0, 3.5, 0.0, 2.0 * kPi);
    set_source(cr, has_fw_upd ? p.accent : p.positive);
    cairo_fill(cr);
    text_.draw_in_row(cr, status_lbl, badge.x + 22.0, badge.y, badge.h, {FontRole::SansMedium, 12.5, false, 0.0}, p.text_primary);
    bx += status_bw + 8.0;

    if (is_phon) {
        const uint8_t active_bank = (snap.phon_has_build_info && (snap.phon_build_info.active_bank == 1u || snap.phon_build_info.active_bank == 2u))
            ? snap.phon_build_info.active_bank
            : std::clamp<uint8_t>(snap.phon_active_bank, 1u, 2u);
        const std::string bank_lbl = "Bank " + std::to_string(active_bank);
        const double bank_bw = text_.measure(bank_lbl, {FontRole::MonoMedium, 12.0, true, 0.0}).width + 18.0;
        const Rect bank_badge{bx, by, bank_bw, 28.0};
        draw_rounded_rect(cr, bank_badge, LayoutMetrics::kBadgeRadius);
        set_source(cr, p.bg_raised);
        cairo_fill(cr);
        text_.draw_in_row(cr, bank_lbl, bank_badge.x + 9.0, bank_badge.y, bank_badge.h,
                          {FontRole::MonoMedium, 12.0, true, 0.0}, p.text_secondary);
        bx += bank_bw + 8.0;

        if (snap.phon_has_build_info) {
            auto draw_valid_badge = [&](const char* lbl, bool valid) {
                const TextStyle bts{FontRole::SansRegular, 11.5, false, 0.0};
                const double w = text_.measure(lbl, bts).width + 24.0;
                if (bx + w > info_card.x + info_card.w - pad) return;
                const Rect r_b{bx, by, w, 28.0};
                draw_rounded_rect(cr, r_b, LayoutMetrics::kBadgeRadius);
                set_source(cr, p.bg_raised);
                cairo_fill(cr);
                cairo_arc(cr, r_b.x + 10.0, r_b.y + 14.0, 2.8, 0.0, 2.0 * kPi);
                set_source(cr, valid ? p.positive : p.text_muted);
                cairo_fill(cr);
                text_.draw_in_row(cr, lbl, r_b.x + 17.0, r_b.y, r_b.h, bts,
                                  valid ? p.text_secondary : p.text_muted);
                bx += w + 8.0;
            };
            draw_valid_badge("B1 valid", snap.phon_build_info.bank1_valid);
            draw_valid_badge("B2 valid", snap.phon_build_info.bank2_valid);
        }
    }

    const char* tips[3] = {
        "Keep battery charged above 50%",
        "Keep headphones powered on and out of the case",
        "Stay close to your computer until restart finishes",
    };
    double ty = info_card.y + 174.0;
    for (const char* tip : tips) {
        cairo_arc(cr, info_card.x + pad + 4.0, ty - 4.0, 2.2, 0.0, 2.0 * kPi);
        set_source(cr, p.text_muted);
        cairo_fill(cr);
        text_.draw(cr, tip, info_card.x + pad + 14.0, ty, {FontRole::SansRegular, 13.0, false, 0.0}, p.text_secondary);
        ty += 24.0;
    }

    if (caps.supports_factory_reset) {
        draw_button(
            cr,
            "upd_factory_reset",
            {info_card.x + pad, info_card.y + info_card.h - 62.0, 210.0, 38.0},
            "Restore factory settings",
            ButtonVisual::Secondary,
            p,
            [this]() { controller_.post_factory_reset(); });
    }

    // Right Card: Local Firmware Package Installer (clean consumer presentation, zero hex dumps)
    const Rect ota_card{r.x + half_w + gap, y, half_w, top_card_h};
    draw_card(cr, ota_card, p);
    text_.draw(cr, "Install update from file", ota_card.x + pad, ota_card.y + 34.0, {FontRole::SansMedium, 17.0, false, 0.0}, p.text_primary);

    if (caps.supports_jieli_ufw_ota || is_phon) {
        const Rect pkg_box{ota_card.x + pad, ota_card.y + 56.0, ota_card.w - 2.0 * pad, 76.0};
        draw_rounded_rect(cr, pkg_box, 12.0);
        set_source(cr, p.bg_page);
        cairo_fill_preserve(cr);
        set_source(cr, p.hairline);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        if (snap.ufw_loaded) {
            text_.draw(cr, snap.ufw_filename, pkg_box.x + 16.0, pkg_box.y + 30.0, {FontRole::SansMedium, 14.0, false, 0.0}, p.text_primary);
            const std::string invalid_pkg_msg =
                (snap.status_is_error && !snap.status_message.empty())
                    ? snap.status_message
                    : "This file is not a valid update package";
            text_.draw(
                cr,
                snap.ufw_valid ? "Verified and ready to install" : invalid_pkg_msg,
                pkg_box.x + 16.0,
                pkg_box.y + 52.0,
                {FontRole::SansRegular, 13.0, false, 0.0},
                snap.ufw_valid ? p.positive : p.danger);
        } else {
            text_.draw(cr, "No update file selected", pkg_box.x + 16.0, pkg_box.y + 32.0, {FontRole::SansMedium, 14.0, false, 0.0}, p.text_primary);
            text_.draw(cr, is_phon
                ? "Pass a signed .phonota package with --ufw to install locally"
                : "Pass a firmware package with --ufw to install locally",
                pkg_box.x + 16.0, pkg_box.y + 52.0, {FontRole::SansRegular, 12.5, false, 0.0}, p.text_muted);
        }

        const auto& prog = snap.ota_progress;
        const Rect prog_box{ota_card.x + pad, ota_card.y + 152.0, ota_card.w - 2.0 * pad, 98.0};
        draw_rounded_rect(cr, prog_box, 12.0);
        set_source(cr, p.bg_page);
        cairo_fill_preserve(cr);
        set_source(cr, p.hairline);
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);

        text_.draw(cr, friendly_ota_stage(prog.phase), prog_box.x + 16.0, prog_box.y + 26.0, {FontRole::SansMedium, 14.0, false, 0.0}, p.text_primary);
        char pct_buf[32];
        std::snprintf(pct_buf, sizeof(pct_buf), "%.0f%%", static_cast<double>(prog.percent));
        text_.draw_right_in_row(cr, pct_buf, prog_box.x + prog_box.w - 16.0, prog_box.y + 10.0, 20.0, {FontRole::MonoMedium, 13.0, true, 0.0}, p.text_secondary);

        const Rect pbar_bg{prog_box.x + 16.0, prog_box.y + 42.0, prog_box.w - 32.0, 8.0};
        draw_rounded_rect(cr, pbar_bg, 4.0);
        set_source(cr, p.bg_raised);
        cairo_fill(cr);

        const Rect pbar_fg{pbar_bg.x, pbar_bg.y, pbar_bg.w * std::clamp(prog.percent / 100.0f, 0.0f, 1.0f), 8.0};
        draw_rounded_rect(cr, pbar_fg, 4.0);
        set_source(cr, prog.phase == phon::OtaPhase::Failed ? p.danger : p.accent);
        cairo_fill(cr);

        if (prog.phase == phon::OtaPhase::Failed && !snap.status_message.empty()) {
            const TextStyle err_ts{FontRole::SansRegular, 12.5, false, 0.0};
            const double max_err_w = prog_box.w - 32.0;
            const std::string& full_err = snap.status_message;
            if (text_.measure(full_err, err_ts).width <= max_err_w) {
                text_.draw(cr, full_err, prog_box.x + 16.0, prog_box.y + 68.0, err_ts, p.danger);
            } else {
                size_t split = full_err.size() / 2;
                while (split > 0 && full_err[split] != ' ') {
                    --split;
                }
                if (split == 0) {
                    split = full_err.size() / 2;
                }
                std::string line1 = full_err.substr(0, split);
                while (!line1.empty() && line1.back() == ' ') line1.pop_back();
                while (split < full_err.size() && full_err[split] == ' ') ++split;
                std::string line2 = full_err.substr(split);
                text_.draw(cr, text_.ellipsize(line1, err_ts, max_err_w), prog_box.x + 16.0, prog_box.y + 66.0, err_ts, p.danger);
                text_.draw(cr, text_.ellipsize(line2, err_ts, max_err_w), prog_box.x + 16.0, prog_box.y + 84.0, err_ts, p.danger);
            }
        } else if (prog.phase == phon::OtaPhase::Cancelled) {
            text_.draw(cr, "Update cancelled before installation", prog_box.x + 16.0, prog_box.y + 68.0, {FontRole::SansRegular, 12.5, false, 0.0}, p.text_muted);
        }

        const bool is_pre_flash_connecting =
            prog.phase == phon::OtaPhase::ValidatingUfw ||
            prog.phase == phon::OtaPhase::PrimingSppSlot ||
            prog.phase == phon::OtaPhase::Authenticating ||
            prog.phase == phon::OtaPhase::QueryingTargetInfo ||
            prog.phase == phon::OtaPhase::ReadingFileOffset ||
            prog.phase == phon::OtaPhase::InquiringCanUpdate;
        const bool is_phon_cancellable_transfer =
            is_phon &&
            (prog.phase == phon::OtaPhase::EnteringUpdateMode ||
             prog.phase == phon::OtaPhase::TransferringBlocks);
        const bool is_cancellable_ota = is_pre_flash_connecting || is_phon_cancellable_transfer;
        const bool is_active_flashing =
            !is_cancellable_ota &&
            (prog.phase == phon::OtaPhase::EnteringUpdateMode ||
             prog.phase == phon::OtaPhase::TransferringBlocks ||
             prog.phase == phon::OtaPhase::VerifyingOnDevice ||
             prog.phase == phon::OtaPhase::Rebooting);

        if (is_cancellable_ota) {
            draw_button(
                cr,
                "upd_cancel_btn",
                {ota_card.x + pad, ota_card.y + ota_card.h - 62.0, ota_card.w - 2.0 * pad, 40.0},
                "Cancel update",
                ButtonVisual::Secondary,
                p,
                [this]() { controller_.post_cancel_ota(); });
        } else if (is_active_flashing) {
            draw_button(
                cr,
                "upd_busy_btn",
                {ota_card.x + pad, ota_card.y + ota_card.h - 62.0, ota_card.w - 2.0 * pad, 40.0},
                "Installing — keep power on",
                ButtonVisual::Secondary,
                p,
                []() {});
        } else {
            draw_button(
                cr,
                "upd_install_btn",
                {ota_card.x + pad, ota_card.y + ota_card.h - 62.0, ota_card.w - 2.0 * pad, 40.0},
                "Install update",
                ButtonVisual::PrimaryAccent,
                p,
                [this]() { controller_.post_execute_ota(); },
                IconId::Check);
        }
    } else {
        text_.draw(
            cr,
            "This model uses factory firmware and does not need manual updates",
            ota_card.x + pad,
            ota_card.y + 68.0,
            {FontRole::SansRegular, 13.5, false, 0.0},
            p.text_secondary);
    }

    y += top_card_h + gap;

    // Collapsible Phon Recovery & Diagnostics section
    if (is_phon) {
        const uint8_t active_bank = (snap.phon_has_build_info && (snap.phon_build_info.active_bank == 1u || snap.phon_build_info.active_bank == 2u))
            ? snap.phon_build_info.active_bank
            : std::clamp<uint8_t>(snap.phon_active_bank, 1u, 2u);
        const uint8_t other_bank = (active_bank == 1u) ? 2u : 1u;

        const Rect rec_card{r.x, y, r.w, rec_card_h};
        draw_card(cr, rec_card, p);
        draw_collapsible_header(
            cr,
            "upd_recovery",
            {rec_card.x, rec_card.y, rec_card.w, hdr_h},
            "Recovery & Diagnostics",
            "Bank " + std::to_string(active_bank),
            rec_prog,
            false,
            p);

        if (rec_prog > 0.005) {
            const size_t hit_mark = hit_regions_.size();
            const size_t slider_mark = slider_zones_.size();
            cairo_save(cr);
            cairo_rectangle(cr, rec_card.x + 1.0, rec_card.y + hdr_h, rec_card.w - 2.0, std::max(0.0, rec_card.h - hdr_h - 1.0));
            cairo_clip(cr);
            if (rec_prog < 0.995) {
                cairo_push_group(cr);
            }

            const double ry = rec_card.y + hdr_h + 14.0;
            std::string bank_detail = "Active slot: Bank " + std::to_string(active_bank);
            if (snap.phon_has_build_info) {
                bank_detail += "  ·  Bank 1 " +
                    std::string(snap.phon_build_info.bank1_valid ? "valid" : "empty") +
                    " (seq " + std::to_string(snap.phon_build_info.bank1_seq) + ")  ·  Bank 2 " +
                    std::string(snap.phon_build_info.bank2_valid ? "valid" : "empty") +
                    " (seq " + std::to_string(snap.phon_build_info.bank2_seq) + ")";
            }
            text_.draw(cr, bank_detail, rec_card.x + pad, ry + 14.0,
                       {FontRole::SansRegular, 13.0, true, 0.0}, p.text_secondary);
            text_.draw(cr, "Switch firmware slots, reboot to USB Maskrom DFU, or inspect device crash and runtime logs",
                       rec_card.x + pad, ry + 36.0,
                       {FontRole::SansRegular, 12.5, false, 0.0}, p.text_muted);

            const double btn_y = ry + 56.0;
            const double btn_w = (rec_card.w - 2.0 * pad - 24.0) / 3.0;

            draw_button(
                cr,
                "upd_switch_bank",
                {rec_card.x + pad, btn_y, btn_w, 38.0},
                "Switch to Bank " + std::to_string(other_bank),
                ButtonVisual::Secondary,
                p,
                [this, other_bank]() {
                    confirm_dialog_ = ConfirmDialogKind::SwitchBank;
                    confirm_target_bank_ = other_bank;
                },
                IconId::Refresh);

            draw_button(
                cr,
                "upd_reboot_dfu",
                {rec_card.x + pad + btn_w + 12.0, btn_y, btn_w, 38.0},
                "Reboot to USB DFU",
                ButtonVisual::Secondary,
                p,
                [this]() {
                    confirm_dialog_ = ConfirmDialogKind::RebootDfu;
                });

            draw_button(
                cr,
                "upd_device_logs",
                {rec_card.x + pad + 2.0 * (btn_w + 12.0), btn_y, btn_w, 38.0},
                "Device Logs",
                ButtonVisual::PrimaryAccent,
                p,
                [this]() {
                    logs_modal_open_ = true;
                    logs_filter_ = LogFilterKind::All;
                    logs_scroll_offset_ = 0;
                    copied_log_id_.reset();
                    transient_copy_notice_.clear();
                    controller_.post_fetch_device_logs();
                },
                IconId::Logs);

            if (rec_prog < 0.995) {
                cairo_pop_group_to_source(cr);
                cairo_paint_with_alpha(cr, rec_prog);
            }
            cairo_restore(cr);
            if (rec_prog < 0.5) {
                hit_regions_.resize(hit_mark);
                slider_zones_.resize(slider_mark);
            }
        }

        y += rec_card_h + gap;
    }

    // Software Update Settings Card (GitHub Releases Auto-OTA)
    const Rect cfg_card{r.x, y, r.w, settings_card_h};
    draw_card(cr, cfg_card, p);
    text_.draw(cr, "Software update checks", cfg_card.x + pad, cfg_card.y + 32.0,
               {FontRole::SansMedium, 15.5, false, 0.0}, p.text_primary);
    text_.draw(cr, "Checks GitHub Releases for OpenHaylou Studio and Phon firmware",
               cfg_card.x + pad, cfg_card.y + 52.0,
               {FontRole::SansRegular, 12.5, false, 0.0}, p.text_secondary);

    draw_button(
        cr,
        "upd_check_now",
        {cfg_card.x + cfg_card.w - pad - 132.0, cfg_card.y + 18.0, 132.0, 34.0},
        snap.update_check_in_progress ? "Checking…" : "Check now",
        ButtonVisual::Secondary,
        p,
        [this]() { controller_.post_check_for_updates(/*manual=*/true); },
        IconId::Refresh);

    const UpdateCheckInterval ivs[5] = {
        UpdateCheckInterval::OnLaunch,
        UpdateCheckInterval::Daily,
        UpdateCheckInterval::Weekly,
        UpdateCheckInterval::ManualOnly,
        UpdateCheckInterval::Off,
    };
    const double iv_w = (cfg_card.w - 2.0 * pad - 32.0) / 5.0;
    for (int i = 0; i < 5; ++i) {
        const auto iv = ivs[i];
        draw_button(
            cr,
            "upd_iv_" + std::to_string(i),
            {cfg_card.x + pad + i * (iv_w + 8.0), cfg_card.y + 72.0, iv_w, 34.0},
            update_interval_label(iv),
            snap.update_check_interval == iv ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
            p,
            [this, iv]() { controller_.post_set_update_check_interval(iv); });
    }

    cairo_restore(cr);
}

void DesktopStudioUi::render_update_available_banner(
    cairo_t* cr,
    Rect r,
    const UiSnapshot& snap,
    const ThemePalette& p) {
    draw_rounded_rect(cr, r, LayoutMetrics::kControlRadius);
    set_source(cr, p.accent_subtle);
    cairo_fill_preserve(cr);
    set_source(cr, p.accent.with_alpha(0.55));
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    cairo_arc(cr, r.x + 16.0, r.y + r.h * 0.5, LayoutMetrics::kStatusDotRadius, 0.0, 2.0 * kPi);
    set_source(cr, p.accent);
    cairo_fill(cr);

    const double dismiss_w = 80.0;
    const double review_w = 128.0;
    const Rect dismiss_rect{r.x + r.w - 12.0 - dismiss_w, r.y + (r.h - 28.0) * 0.5, dismiss_w, 28.0};
    const Rect review_rect{dismiss_rect.x - 8.0 - review_w, r.y + (r.h - 28.0) * 0.5, review_w, 28.0};

    std::string summary;
    if (snap.update_summary.app_update.available && snap.update_summary.fw_update.available) {
        summary = "Updates available: Studio " + snap.update_summary.app_update.tag_name +
                  " & Firmware " + snap.update_summary.fw_update.tag_name;
    } else if (snap.update_summary.fw_update.available) {
        summary = "Firmware update available: " + snap.update_summary.fw_update.tag_name;
    } else {
        summary = "OpenHaylou Studio update available: " + snap.update_summary.app_update.tag_name;
    }

    const TextStyle msg_ts{FontRole::SansMedium, 13.0, false, 0.0};
    const double max_msg_w = std::max(120.0, review_rect.x - (r.x + 30.0) - 12.0);
    text_.draw_in_row(cr, text_.ellipsize(summary, msg_ts, max_msg_w), r.x + 30.0, r.y, r.h, msg_ts, p.text_primary);

    draw_button(
        cr,
        "upd_banner_review",
        review_rect,
        "Review update",
        ButtonVisual::PrimaryAccent,
        p,
        [this, &snap]() {
            update_modal_open_ = true;
            update_select_app_ = snap.update_summary.app_update.available;
            update_select_fw_ = snap.update_summary.fw_update.available;
        },
        IconId::Download);

    draw_button(
        cr,
        "upd_banner_dismiss",
        dismiss_rect,
        "Not now",
        ButtonVisual::Secondary,
        p,
        [this]() { controller_.post_dismiss_update_banner(); });
}

void DesktopStudioUi::render_confirm_modal(
    cairo_t* cr,
    double logical_w,
    double logical_h,
    const UiSnapshot& snap,
    const ThemePalette& p) {
    (void)snap;
    const double alpha = std::clamp(modal_transition_progress_, 0.15, 1.0);
    cairo_rectangle(cr, 0.0, 0.0, logical_w, logical_h);
    set_source(cr, Color::hex(0x000000, 0.52 * alpha));
    cairo_fill(cr);

    const double mw = 460.0;
    const double mh = 200.0;
    const Rect modal{(logical_w - mw) * 0.5, (logical_h - mh) * 0.5 + (1.0 - alpha) * 8.0, mw, mh};
    draw_card(cr, modal, p);

    const double pad = LayoutMetrics::kCardPadding;
    const bool is_bank = (confirm_dialog_ == ConfirmDialogKind::SwitchBank);
    const std::string title = is_bank
        ? ("Switch to Bank " + std::to_string(confirm_target_bank_))
        : "Reboot to USB DFU mode";
    const std::string body = is_bank
        ? "Headphones will reboot into the alternate firmware slot. Bluetooth may briefly reconnect."
        : "Headphones will enter USB Maskrom DFU mode and disconnect Bluetooth until power-cycled.";

    text_.draw(cr, title, modal.x + pad, modal.y + 36.0, {FontRole::SansMedium, 17.0, false, 0.0}, p.text_primary);
    text_.draw(cr, text_.ellipsize(body, {FontRole::SansRegular, 13.0, false, 0.0}, mw - 2.0 * pad),
               modal.x + pad, modal.y + 72.0, {FontRole::SansRegular, 13.0, false, 0.0}, p.text_secondary);

    draw_button(
        cr,
        "confirm_modal_cancel",
        {modal.x + modal.w - pad - 196.0, modal.y + modal.h - 56.0, 92.0, 36.0},
        "Cancel",
        ButtonVisual::Secondary,
        p,
        [this]() { confirm_dialog_ = ConfirmDialogKind::None; });

    draw_button(
        cr,
        "confirm_modal_ok",
        {modal.x + modal.w - pad - 96.0, modal.y + modal.h - 56.0, 96.0, 36.0},
        "Confirm",
        ButtonVisual::PrimaryAccent,
        p,
        [this, is_bank]() {
            const uint8_t target = confirm_target_bank_;
            confirm_dialog_ = ConfirmDialogKind::None;
            if (is_bank) {
                controller_.post_switch_phon_bank(target);
            } else {
                controller_.post_reboot_phon_dfu();
            }
        });
}

void DesktopStudioUi::render_device_logs_modal(
    cairo_t* cr,
    double logical_w,
    double logical_h,
    const UiSnapshot& snap,
    const ThemePalette& p) {
    const double alpha = std::clamp(modal_transition_progress_, 0.15, 1.0);
    cairo_rectangle(cr, 0.0, 0.0, logical_w, logical_h);
    set_source(cr, Color::hex(0x000000, 0.54 * alpha));
    cairo_fill(cr);

    const double mw = std::min(880.0, logical_w - 64.0);
    const double mh = std::min(620.0, logical_h - 64.0);
    const Rect modal{(logical_w - mw) * 0.5, (logical_h - mh) * 0.5 + (1.0 - alpha) * 8.0, mw, mh};
    draw_card(cr, modal, p);

    const double pad = LayoutMetrics::kCardPadding;
    text_.draw(cr, "Device logs & crash history", modal.x + pad, modal.y + 34.0,
               {FontRole::SansMedium, 17.5, false, 0.0}, p.text_primary);

    draw_button(
        cr,
        "logs_modal_close",
        {modal.x + modal.w - pad - 32.0, modal.y + 16.0, 32.0, 32.0},
        "",
        ButtonVisual::Secondary,
        p,
        [this]() {
            logs_modal_open_ = false;
            copied_log_id_.reset();
            transient_copy_notice_.clear();
        },
        IconId::Close);

    // Filter pills + Sort + Refresh + Copy + Export
    double tx = modal.x + pad;
    const double ty = modal.y + 54.0;
    const struct { LogFilterKind f; const char* lbl; } filters[3] = {
        {LogFilterKind::All,     "All"},
        {LogFilterKind::Crashes, "Crashes"},
        {LogFilterKind::Runtime, "Runtime"},
    };
    for (int i = 0; i < 3; ++i) {
        const auto fk = filters[i].f;
        draw_button(
            cr,
            "logs_filter_" + std::to_string(i),
            {tx, ty, 78.0, 30.0},
            filters[i].lbl,
            logs_filter_ == fk ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
            p,
            [this, fk]() {
                logs_filter_ = fk;
                logs_scroll_offset_ = 0;
            });
        tx += 84.0;
    }

    draw_button(
        cr,
        "logs_sort_btn",
        {tx + 8.0, ty, 120.0, 30.0},
        logs_sort_newest_first_ ? "Newest first" : "Oldest first",
        ButtonVisual::Secondary,
        p,
        [this]() {
            logs_sort_newest_first_ = !logs_sort_newest_first_;
            logs_scroll_offset_ = 0;
        });

    std::vector<const DeviceLogEntry*> filtered;
    filtered.reserve(snap.device_logs.size());
    for (const auto& entry : snap.device_logs) {
        if (logs_filter_ == LogFilterKind::Crashes && entry.kind != DeviceLogKind::Crash) continue;
        if (logs_filter_ == LogFilterKind::Runtime && entry.kind != DeviceLogKind::Runtime) continue;
        filtered.push_back(&entry);
    }
    std::sort(filtered.begin(), filtered.end(), [newest = logs_sort_newest_first_](const DeviceLogEntry* a, const DeviceLogEntry* b) {
        auto key = [](const DeviceLogEntry* e) {
            return std::tuple<int64_t, uint32_t, uint32_t>(e->captured_epoch_ms, e->sort_order, e->uptime_ms);
        };
        return newest ? (key(a) > key(b)) : (key(a) < key(b));
    });

    double rx = modal.x + modal.w - pad;
    draw_button(
        cr, "logs_export_btn", {rx - 84.0, ty, 84.0, 30.0}, "Export", ButtonVisual::PrimaryAccent, p,
        [this]() { controller_.post_export_device_logs(); });
    rx -= 92.0;

    draw_button(
        cr, "logs_copy_btn", {rx - 94.0, ty, 94.0, 30.0}, "Copy All", ButtonVisual::Secondary, p,
        [this, filtered]() {
            std::ostringstream oss;
            for (const auto* e : filtered) {
                oss << format_single_log_clipboard(*e) << "\n";
            }
            if (clipboard_cb_) {
                clipboard_cb_(oss.str());
            }
            copied_log_id_.reset();
            transient_copy_notice_ = filtered.empty() ? "Nothing to copy" : "Copied all to clipboard";
            transient_copy_notice_time_ = std::chrono::steady_clock::now();
        });
    rx -= 102.0;

    draw_button(
        cr, "logs_refresh_btn", {rx - 90.0, ty, 90.0, 30.0},
        snap.device_logs_loading ? "Loading…" : "Refresh",
        ButtonVisual::Secondary, p,
        [this]() {
            copied_log_id_.reset();
            transient_copy_notice_.clear();
            controller_.post_fetch_device_logs();
        },
        IconId::Refresh);

    const double list_y = ty + 42.0;
    const double detail_h = 132.0;
    const double list_h = std::max(140.0, modal.y + modal.h - pad - detail_h - 12.0 - list_y);
    const Rect list_box{modal.x + pad, list_y, modal.w - 2.0 * pad, list_h};
    draw_rounded_rect(cr, list_box, 12.0);
    set_source(cr, p.bg_page);
    cairo_fill_preserve(cr);
    set_source(cr, p.hairline);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    const DeviceLogEntry* selected_entry = nullptr;
    if (filtered.empty()) {
        const std::string empty_msg = snap.device_logs_loading
            ? "Reading crash slots and runtime logs from headphones..."
            : (!snap.device_logs_error.empty() ? snap.device_logs_error : "No log entries found");
        text_.draw_in_row(cr, empty_msg, list_box.x + 16.0, list_box.y, list_box.h,
                          {FontRole::SansRegular, 13.5, false, 0.0}, p.text_muted);
    } else {
        const double row_h = 38.0;
        const size_t visible_rows = std::max<size_t>(1, static_cast<size_t>((list_box.h - 16.0) / row_h));
        if (logs_scroll_offset_ >= filtered.size()) {
            logs_scroll_offset_ = 0;
        }
        const size_t end_i = std::min(filtered.size(), logs_scroll_offset_ + visible_rows);
        double ly = list_box.y + 8.0;
        for (size_t i = logs_scroll_offset_; i < end_i; ++i) {
            const auto* entry = filtered[i];
            const bool is_sel = selected_log_id_.has_value()
                ? (*selected_log_id_ == entry->id)
                : (i == logs_scroll_offset_);
            if (is_sel) {
                selected_entry = entry;
            }
            const Rect rr{list_box.x + 8.0, ly, list_box.w - 16.0, row_h - 4.0};
            const std::string hid = "log_row_" + std::to_string(i);
            if (is_sel || is_hovered(hid)) {
                draw_rounded_rect(cr, rr, 8.0);
                set_source(cr, is_sel ? p.bg_raised : p.bg_hover.with_alpha(0.45));
                cairo_fill(cr);
            }
            const bool is_crash = (entry->kind == DeviceLogKind::Crash);
            const Rect tag_r{rr.x + 8.0, rr.y + (rr.h - 20.0) * 0.5, 56.0, 20.0};
            draw_rounded_rect(cr, tag_r, 5.0);
            set_source(cr, is_crash ? p.danger.with_alpha(0.18) : p.bg_raised);
            cairo_fill(cr);
            text_.draw_in_row(cr, is_crash ? "CRASH" : "LOG", tag_r.x + 8.0, tag_r.y, tag_r.h,
                              {FontRole::MonoMedium, 10.5, true, 0.0}, is_crash ? p.danger : p.text_muted);

            const TextStyle ts_style{FontRole::MonoRegular, 11.5, true, 0.0};
            const double ts_x = tag_r.x + tag_r.w + 10.0;
            text_.draw_in_row(cr, entry->captured_at, ts_x, rr.y, rr.h,
                              ts_style, p.text_muted);

            const double ts_w = text_.measure(entry->captured_at, ts_style).width;
            const double msg_x = ts_x + std::max(148.0, ts_w + 14.0);
            const Rect copy_r{rr.x + rr.w - 68.0 - 6.0, rr.y + (rr.h - 24.0) * 0.5, 68.0, 24.0};
            const double max_w = std::max(60.0, copy_r.x - 10.0 - msg_x);
            const TextStyle sum_ts{FontRole::SansRegular, 12.5, false, 0.0};
            text_.draw_in_row(cr, text_.ellipsize(entry->summary, sum_ts, max_w),
                              msg_x, rr.y, rr.h, sum_ts, p.text_primary);

            register_hit(hid, rr, [this, eid = entry->id]() { selected_log_id_ = eid; });
            const bool just_copied = copied_log_id_.has_value() && (*copied_log_id_ == entry->id);
            draw_button(
                cr,
                "log_copy_entry_" + std::to_string(i),
                copy_r,
                just_copied ? "Copied" : "Copy",
                just_copied ? ButtonVisual::SelectedNeutral : ButtonVisual::Secondary,
                p,
                [this, eid = entry->id, payload = format_single_log_clipboard(*entry)]() {
                    if (clipboard_cb_) {
                        clipboard_cb_(payload);
                    }
                    copied_log_id_ = eid;
                    copied_log_time_ = std::chrono::steady_clock::now();
                    transient_copy_notice_ = "Copied entry";
                    transient_copy_notice_time_ = copied_log_time_;
                });
            ly += row_h;
        }
        if (!selected_entry && !filtered.empty()) {
            selected_entry = filtered.front();
        }
    }

    // Detail box at bottom
    const Rect detail_box{modal.x + pad, list_box.y + list_box.h + 10.0, modal.w - 2.0 * pad, detail_h};
    draw_rounded_rect(cr, detail_box, 12.0);
    set_source(cr, p.bg_page);
    cairo_fill_preserve(cr);
    set_source(cr, p.hairline);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    if (selected_entry) {
        std::istringstream iss(selected_entry->full_text);
        std::string line;
        double dy = detail_box.y + 22.0;
        int lines_drawn = 0;
        const TextStyle dts{FontRole::MonoRegular, 11.5, true, 0.0};
        while (lines_drawn < 6 && std::getline(iss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;
            text_.draw(cr, text_.ellipsize(line, dts, detail_box.w - 24.0),
                       detail_box.x + 12.0, dy, dts, p.text_secondary);
            dy += 18.0;
            ++lines_drawn;
        }
    } else if (!transient_copy_notice_.empty()) {
        text_.draw(cr, transient_copy_notice_, detail_box.x + 12.0, detail_box.y + 24.0,
                   {FontRole::SansRegular, 12.5, false, 0.0}, p.positive);
    }
    if (!transient_copy_notice_.empty()) {
        text_.draw_right_in_row(cr, transient_copy_notice_, detail_box.x + detail_box.w - 12.0,
                                detail_box.y + detail_box.h - 26.0, 20.0,
                                {FontRole::SansMedium, 12.0, false, 0.0}, p.positive);
    }
}

void DesktopStudioUi::render_update_modal(
    cairo_t* cr,
    double logical_w,
    double logical_h,
    const UiSnapshot& snap,
    const ThemePalette& p) {
    const double alpha = std::clamp(modal_transition_progress_, 0.15, 1.0);
    cairo_rectangle(cr, 0.0, 0.0, logical_w, logical_h);
    set_source(cr, Color::hex(0x000000, 0.54 * alpha));
    cairo_fill(cr);

    const double mw = std::min(620.0, logical_w - 64.0);
    const double mh = std::min(480.0, logical_h - 64.0);
    const Rect modal{(logical_w - mw) * 0.5, (logical_h - mh) * 0.5 + (1.0 - alpha) * 8.0, mw, mh};
    draw_card(cr, modal, p);

    const double pad = LayoutMetrics::kCardPadding;
    text_.draw(cr, "Software & firmware updates", modal.x + pad, modal.y + 34.0,
               {FontRole::SansMedium, 17.5, false, 0.0}, p.text_primary);
    draw_button(
        cr, "upd_modal_close", {modal.x + modal.w - pad - 32.0, modal.y + 16.0, 32.0, 32.0},
        "", ButtonVisual::Secondary, p, [this]() { update_modal_open_ = false; }, IconId::Close);

    double cy = modal.y + 62.0;
    const auto& app_u = snap.update_summary.app_update;
    const auto& fw_u = snap.update_summary.fw_update;

    auto draw_release_card = [&](std::string id, const char* kind_label, const AvailableReleaseUpdate& u, bool& selected) {
        const Rect box{modal.x + pad, cy, modal.w - 2.0 * pad, 146.0};
        draw_rounded_rect(cr, box, 12.0);
        set_source(cr, p.bg_page);
        cairo_fill_preserve(cr);
        set_source(cr, selected ? p.accent : p.hairline);
        cairo_set_line_width(cr, selected ? 1.4 : 1.0);
        cairo_stroke(cr);

        draw_toggle_row(
            cr, id, {box.x + 8.0, box.y + 4.0, box.w - 16.0, 40.0},
            std::string(kind_label) + " — " + u.tag_name,
            u.sha256sums_url.empty() ? u.title : (u.asset_name + " (SHA-256 verified)"),
            selected, p,
            [&selected]() { selected = !selected; });

        std::istringstream iss(u.changelog);
        std::string line;
        double ly = box.y + 62.0;
        int nlines = 0;
        const TextStyle cts{FontRole::SansRegular, 12.0, false, 0.0};
        while (nlines < 4 && std::getline(iss, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (line.empty()) continue;
            text_.draw(cr, text_.ellipsize(line, cts, box.w - 28.0), box.x + 14.0, ly, cts, p.text_secondary);
            ly += 19.0;
            ++nlines;
        }
        cy += 158.0;
    };

    if (app_u.available) {
        draw_release_card("upd_sel_app", "Update App", app_u, update_select_app_);
    }
    if (fw_u.available) {
        draw_release_card("upd_sel_fw", "Update Firmware", fw_u, update_select_fw_);
    }

    const double btn_y = modal.y + modal.h - 56.0;
    draw_button(
        cr, "upd_modal_skip", {modal.x + pad, btn_y, 128.0, 36.0},
        "Skip this version", ButtonVisual::Secondary, p,
        [this, app_tag = app_u.tag_name, fw_tag = fw_u.tag_name]() {
            update_modal_open_ = false;
            controller_.post_skip_update_tags(app_tag, fw_tag);
        });

    draw_button(
        cr, "upd_modal_later", {modal.x + modal.w - pad - 246.0, btn_y, 96.0, 36.0},
        "Not now", ButtonVisual::Secondary, p,
        [this]() {
            update_modal_open_ = false;
            controller_.post_dismiss_update_banner();
        });

    const bool can_install = (app_u.available && update_select_app_) || (fw_u.available && update_select_fw_);
    draw_button(
        cr, "upd_modal_install", {modal.x + modal.w - pad - 142.0, btn_y, 142.0, 36.0},
        "Install selected",
        can_install ? ButtonVisual::PrimaryAccent : ButtonVisual::Secondary,
        p,
        [this, can_install, app_u, fw_u]() {
            if (!can_install) return;
            update_modal_open_ = false;
            if (app_u.available && update_select_app_ && open_url_cb_ && !app_u.html_url.empty()) {
                open_url_cb_(app_u.html_url);
            }
            if (fw_u.available && update_select_fw_) {
                controller_.post_install_github_firmware_update(
                    fw_u.asset_download_url, fw_u.sha256sums_url, fw_u.asset_name);
                switch_tab_animated(NavTab::Update);
            }
        },
        IconId::Download);
}

bool DesktopStudioUi::update_eq_drag(double lx, double ly) {
    if (!dragging_band_.has_value() || !eq_zone_.interactive) {
        return false;
    }
    const Rect& plot = eq_zone_.plot_rect;
    const double norm_y = std::clamp((ly - plot.y) / std::max(1.0, plot.h), 0.0, 1.0);
    const double raw_db = eq_zone_.max_db - norm_y * (eq_zone_.max_db - eq_zone_.min_db);
    (void)lx;
    controller_.stage_custom_eq_band_drag(*dragging_band_, static_cast<float>(raw_db));
    return true;
}

bool DesktopStudioUi::update_slider_drag(double lx, bool commit) {
    if (dragging_slider_id_.empty()) {
        return false;
    }
    for (const auto& sz : slider_zones_) {
        if (sz.id == dragging_slider_id_) {
            const double frac = std::clamp((lx - sz.track.x) / std::max(1.0, sz.track.w), 0.0, 1.0);
            const double val = sz.min_val + frac * (sz.max_val - sz.min_val);
            if (sz.on_change) {
                sz.on_change(val, commit);
            }
            return true;
        }
    }
    return false;
}

bool DesktopStudioUi::on_mouse_move(double lx, double ly) {
    mouse_x_ = lx;
    mouse_y_ = ly;

    if (dragging_band_.has_value()) {
        return update_eq_drag(lx, ly);
    }
    if (dragging_pro_band_id_.has_value()) {
        return update_pro_peq_drag(lx, ly);
    }
    if (!dragging_slider_id_.empty()) {
        return update_slider_drag(lx, false);
    }

    std::string new_hover;
    for (auto it = slider_zones_.rbegin(); it != slider_zones_.rend(); ++it) {
        const Rect hit{it->track.x - 6.0, it->track.y - 10.0, it->track.w + 12.0, it->track.h + 20.0};
        if (hit.contains(lx, ly)) {
            new_hover = it->id;
            break;
        }
    }
    if (new_hover.empty()) {
        for (auto it = hit_regions_.rbegin(); it != hit_regions_.rend(); ++it) {
            if (it->rect.contains(lx, ly)) {
                new_hover = it->id;
                break;
            }
        }
    }
    if (new_hover != hovered_id_) {
        hovered_id_ = std::move(new_hover);
        return true;
    }
    return false;
}

bool DesktopStudioUi::on_mouse_down(double lx, double ly) {
    mouse_x_ = lx;
    mouse_y_ = ly;

    // Defocus rename input if user clicks outside the box and save/cancel buttons
    if (editing_name_ && !rename_box_rect_.contains(lx, ly)) {
        bool clicking_rename_ctl = false;
        for (const auto& hr : hit_regions_) {
            if ((hr.id == "rename_save_btn" || hr.id == "rename_cancel_btn") &&
                hr.rect.contains(lx, ly)) {
                clicking_rename_ctl = true;
                break;
            }
        }
        if (!clicking_rename_ctl) {
            cancel_device_rename();
        }
    }
    if (editing_auracast_code_ && !auracast_code_box_rect_.contains(lx, ly)) {
        bool clicking_code_ctl = false;
        for (const auto& hr : hit_regions_) {
            if ((hr.id == "auracast_code_join_btn" ||
                 hr.id == "auracast_code_cancel_btn" ||
                 hr.id.rfind("conn_auracast_src_", 0) == 0) &&
                hr.rect.contains(lx, ly)) {
                clicking_code_ctl = true;
                break;
            }
        }
        if (!clicking_code_ctl) {
            editing_auracast_code_ = false;
        }
    }

    if (pro_peq_zone_.interactive && pro_peq_zone_.plot_rect.contains(lx, ly)) {
        // Check if user clicked near an existing band handle first
        std::optional<uint32_t> hit_id;
        double best_dist2 = 18.0 * 18.0;
        for (const auto& h : pro_peq_zone_.handles) {
            const double dx = lx - h.cx;
            const double dy = ly - h.cy;
            const double d2 = dx * dx + dy * dy;
            if (d2 <= best_dist2) {
                best_dist2 = d2;
                hit_id = h.band_id;
            }
        }
        if (hit_id.has_value()) {
            dragging_pro_band_id_ = *hit_id;
            controller_.post_select_pro_peq_band(*hit_id);
            update_pro_peq_drag(lx, ly);
            return true;
        }
        // Clicked empty canvas space -> add a new peaking band at cursor coordinates
        const Rect& plot = pro_peq_zone_.plot_rect;
        const double norm_x = std::clamp((lx - plot.x) / std::max(1.0, plot.w), 0.0, 1.0);
        const double norm_y = std::clamp((ly - plot.y) / std::max(1.0, plot.h), 0.0, 1.0);
        const float freq_hz = static_cast<float>(dsp::norm_x_to_freq(norm_x, pro_peq_zone_.min_hz, pro_peq_zone_.max_hz));
        const float gain_db = static_cast<float>(pro_peq_zone_.max_db - norm_y * (pro_peq_zone_.max_db - pro_peq_zone_.min_db));
        const auto layer = controller_.snapshot()->peq_studio.active_edit_layer;
        controller_.post_add_pro_peq_band(freq_hz, gain_db, phon::PhonFilterType::Peaking, layer);
        return true;
    }

    if (eq_zone_.interactive && eq_zone_.plot_rect.contains(lx, ly)) {
        size_t nearest = 0;
        double best_dx = 1e9;
        for (size_t i = 0; i < dsp::kS40BandCount; ++i) {
            const double bx = eq_zone_.plot_rect.x +
                              dsp::freq_to_norm_x(dsp::kS40BandFrequenciesHz[i]) * eq_zone_.plot_rect.w;
            const double dx = std::abs(lx - bx);
            if (dx < best_dx) {
                best_dx = dx;
                nearest = i;
            }
        }
        if (best_dx <= 28.0) {
            dragging_band_ = nearest;
            update_eq_drag(lx, ly);
            return true;
        }
    }

    for (auto it = slider_zones_.rbegin(); it != slider_zones_.rend(); ++it) {
        const Rect hit{it->track.x - 6.0, it->track.y - 10.0, it->track.w + 12.0, it->track.h + 20.0};
        if (hit.contains(lx, ly)) {
            dragging_slider_id_ = it->id;
            update_slider_drag(lx, false);
            return true;
        }
    }

    for (auto it = hit_regions_.rbegin(); it != hit_regions_.rend(); ++it) {
        if (it->rect.contains(lx, ly)) {
            auto action = it->on_click;
            if (action) {
                action();
            }
            return true;
        }
    }
    return false;
}

bool DesktopStudioUi::on_mouse_up(double lx, double ly) {
    mouse_x_ = lx;
    mouse_y_ = ly;
    if (dragging_band_.has_value()) {
        dragging_band_.reset();
        controller_.post_commit_staged_custom_eq();
        return true;
    }
    if (dragging_pro_band_id_.has_value()) {
        dragging_pro_band_id_.reset();
        controller_.post_commit_pro_peq_ram();
        return true;
    }
    if (!dragging_slider_id_.empty()) {
        update_slider_drag(lx, true);
        dragging_slider_id_.clear();
        return true;
    }
    return false;
}

bool DesktopStudioUi::on_mouse_wheel(double dy) {
    if (std::abs(dy) < 0.01) {
        return false;
    }
    if (logs_modal_open_) {
        const auto snap = controller_.snapshot();
        if (dy < 0.0) {
            if (logs_scroll_offset_ + 1 < snap->device_logs.size()) {
                ++logs_scroll_offset_;
                return true;
            }
        } else if (logs_scroll_offset_ > 0) {
            --logs_scroll_offset_;
            return true;
        }
        return false;
    }
    if (active_tab_ == NavTab::Update && update_max_scroll_ > 0.0) {
        const double next = std::clamp(update_scroll_y_ - dy * 32.0, 0.0, update_max_scroll_);
        if (std::abs(next - update_scroll_y_) > 0.5) {
            update_scroll_y_ = next;
            return true;
        }
        return false;
    }
    if (active_tab_ == NavTab::Studio) {
        // Scroll over the PEQ canvas adjusts Q on the selected band (FabFilter workflow)
        if (pro_peq_zone_.interactive && pro_peq_zone_.plot_rect.contains(mouse_x_, mouse_y_)) {
            const auto snap = controller_.snapshot();
            if (snap->peq_studio.selected_band_id.has_value()) {
                for (const auto& b : snap->peq_studio.bands) {
                    if (b.id == *snap->peq_studio.selected_band_id) {
                        const float factor = dy > 0.0 ? 1.12f : (1.0f / 1.12f);
                        const float next_q = std::clamp(b.q * factor, 0.1f, 24.0f);
                        controller_.stage_pro_peq_band_drag(b.id, b.frequency_hz, b.gain_db, next_q);
                        return true;
                    }
                }
            }
        }
        if (studio_max_scroll_ > 0.0) {
            const double next = std::clamp(studio_scroll_y_ - dy * 32.0, 0.0, studio_max_scroll_);
            if (std::abs(next - studio_scroll_y_) > 0.5) {
                studio_scroll_y_ = next;
                return true;
            }
        }
        return false;
    }
    if (active_tab_ == NavTab::SmartAnc && smart_anc_max_scroll_ > 0.0) {
        const double next = std::clamp(smart_anc_scroll_y_ - dy * 32.0, 0.0, smart_anc_max_scroll_);
        if (std::abs(next - smart_anc_scroll_y_) > 0.5) {
            smart_anc_scroll_y_ = next;
            return true;
        }
        return false;
    }
    if (active_tab_ == NavTab::Controls && controls_max_scroll_ > 0.0) {
        const double next = std::clamp(controls_scroll_y_ - dy * 32.0, 0.0, controls_max_scroll_);
        if (std::abs(next - controls_scroll_y_) > 0.5) {
            controls_scroll_y_ = next;
            return true;
        }
        return false;
    }
    if (active_tab_ != NavTab::Devices) {
        return false;
    }
    const auto snap = controller_.snapshot();
    if (auracast_list_rect_.contains(mouse_x_, mouse_y_) && !snap->auracast_sources.empty()) {
        if (dy < 0.0) {
            if (auracast_scroll_offset_ + 1 < snap->auracast_sources.size()) {
                ++auracast_scroll_offset_;
                return true;
            }
        } else if (auracast_scroll_offset_ > 0) {
            --auracast_scroll_offset_;
            return true;
        }
        return false;
    }
    size_t total = 0;
    for (const auto& item : snap->catalog_profiles) {
        if (matches_catalog_filter(item, catalog_filter_)) {
            ++total;
        }
    }
    if (dy < 0.0) {
        if (catalog_scroll_offset_ + 1 < total) {
            ++catalog_scroll_offset_;
            return true;
        }
    } else if (catalog_scroll_offset_ > 0) {
        --catalog_scroll_offset_;
        return true;
    }
    return false;
}

bool DesktopStudioUi::on_text_input(std::string_view utf8_chunk) {
    if (utf8_chunk.empty()) {
        return false;
    }
    if (editing_eq_preset_name_) {
        for (unsigned char ch : utf8_chunk) {
            if (ch >= 0x20 && draft_eq_preset_name_.size() < 32) {
                draft_eq_preset_name_.push_back(static_cast<char>(ch));
            }
        }
        return true;
    }
    if (editing_auracast_code_) {
        for (unsigned char ch : utf8_chunk) {
            if (ch >= 0x20 && draft_auracast_code_.size() < 16) {
                draft_auracast_code_.push_back(static_cast<char>(ch));
            }
        }
        return true;
    }
    if (!editing_name_) {
        return false;
    }
    const auto snap = controller_.snapshot();
    const size_t max_bytes =
        (snap->firmware_flavor == phon::FirmwareFlavor::Phon) ? PHON_DEVICE_NAME_MAX_BYTES : 31u;
    bool replaced_selection = false;
    size_t i = 0;
    while (i < utf8_chunk.size()) {
        const auto ch = static_cast<unsigned char>(utf8_chunk[i]);
        if (ch < 0x20u || ch == 0x7Fu) {
            ++i;
            continue;
        }
        const size_t cp_len = utf8_codepoint_length(ch);
        if (i + cp_len > utf8_chunk.size()) {
            break;
        }
        if (name_select_all_ && !replaced_selection) {
            draft_name_.clear();
            name_select_all_ = false;
            replaced_selection = true;
        }
        if (draft_name_.size() + cp_len <= max_bytes) {
            draft_name_.append(utf8_chunk.data() + i, cp_len);
        }
        i += cp_len;
    }
    return true;
}

UiCursor DesktopStudioUi::desired_cursor() const noexcept {
    if (editing_name_ && rename_box_rect_.contains(mouse_x_, mouse_y_)) {
        return UiCursor::Text;
    }
    if (!editing_name_ && hovered_id_ == "hero_device_title") {
        return UiCursor::Pointer;
    }
    return UiCursor::Default;
}

void DesktopStudioUi::commit_device_rename(std::string_view current_name) {
    const std::string trimmed = trim_ascii_whitespace(draft_name_);
    editing_name_ = false;
    name_select_all_ = false;
    draft_name_.clear();
    if (!trimmed.empty() && trimmed != current_name) {
        controller_.post_rename_device(trimmed);
    }
}

void DesktopStudioUi::cancel_device_rename() {
    editing_name_ = false;
    name_select_all_ = false;
    draft_name_.clear();
}

bool DesktopStudioUi::on_key_special(bool is_backspace, bool is_return, bool is_escape, bool is_deselect_nav) {
    if (is_escape && has_open_modal()) {
        if (confirm_dialog_ != ConfirmDialogKind::None) {
            confirm_dialog_ = ConfirmDialogKind::None;
            return true;
        }
        if (logs_modal_open_) {
            logs_modal_open_ = false;
            return true;
        }
        if (update_modal_open_) {
            update_modal_open_ = false;
            return true;
        }
    }
    if (editing_eq_preset_name_) {
        if (is_backspace) {
            pop_last_utf8_codepoint(draft_eq_preset_name_);
            return true;
        }
        if (is_return) {
            const std::string to_save = draft_eq_preset_name_;
            editing_eq_preset_name_ = false;
            draft_eq_preset_name_.clear();
            controller_.post_save_custom_eq_preset(to_save);
            return true;
        }
        if (is_escape) {
            editing_eq_preset_name_ = false;
            draft_eq_preset_name_.clear();
            return true;
        }
        return false;
    }
    if (editing_auracast_code_) {
        if (is_backspace) {
            pop_last_utf8_codepoint(draft_auracast_code_);
            return true;
        }
        if (is_return) {
            const auto snap = controller_.snapshot();
            const uint32_t target_bid = (auracast_code_target_bid_ != 0)
                ? auracast_code_target_bid_
                : ((snap->phon_auracast_state == 3u) ? snap->phon_broadcast_id : 0u);
            if (!draft_auracast_code_.empty() && target_bid != 0) {
                std::vector<uint8_t> code_bytes(draft_auracast_code_.begin(), draft_auracast_code_.end());
                editing_auracast_code_ = false;
                auracast_code_target_bid_ = 0;
                draft_auracast_code_.clear();
                controller_.post_join_auracast(target_bid, std::move(code_bytes));
            }
            return true;
        }
        if (is_escape) {
            editing_auracast_code_ = false;
            auracast_code_target_bid_ = 0;
            draft_auracast_code_.clear();
            return true;
        }
        return false;
    }
    if (!editing_name_) {
        return false;
    }
    if (is_deselect_nav && name_select_all_) {
        name_select_all_ = false;
        return true;
    }
    if (is_backspace) {
        if (name_select_all_) {
            draft_name_.clear();
            name_select_all_ = false;
        } else {
            pop_last_utf8_codepoint(draft_name_);
        }
        return true;
    }
    if (is_return) {
        const auto snap = controller_.snapshot();
        const std::string current_name = snap->device_state.bluetooth_name.empty()
            ? snap->device_profile.display_name
            : snap->device_state.bluetooth_name;
        commit_device_rename(current_name);
        return true;
    }
    if (is_escape) {
        cancel_device_rename();
        return true;
    }
    return false;
}

} // namespace openhaylou::desktop::ui
