/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "ui/text_engine.hpp"

#include <cairo-ft.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MULTIPLE_MASTERS_H
#include <hb-ft.h>
#include <hb.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <vector>

namespace openhaylou::desktop::ui {

namespace {

struct LoadedFaceSlot {
    FT_Face ft_face = nullptr;
    FT_MM_Var* mm_var = nullptr;
    cairo_font_face_t* cairo_face = nullptr;
    hb_face_t* hb_face = nullptr;
    hb_font_t* hb_font = nullptr;
    unsigned int upem = 1000;
    double ascender_em = 0.80;
    double descender_em = 0.20;
    bool valid = false;

    void destroy() {
        if (hb_font) {
            hb_font_destroy(hb_font);
            hb_font = nullptr;
        }
        if (hb_face) {
            hb_face_destroy(hb_face);
            hb_face = nullptr;
        }
        if (cairo_face) {
            cairo_font_face_destroy(cairo_face);
            cairo_face = nullptr;
        }
        if (ft_face && mm_var) {
            FT_Done_MM_Var(ft_face->glyph->library, mm_var);
            mm_var = nullptr;
        }
        if (ft_face) {
            FT_Done_Face(ft_face);
            ft_face = nullptr;
        }
        valid = false;
    }
};

bool load_face_slot(
    FT_Library ft_lib,
    const std::string& path,
    float weight_value,
    LoadedFaceSlot* slot) {
    if (path.empty() || !std::filesystem::exists(path)) {
        return false;
    }
    FT_Face face = nullptr;
    if (FT_New_Face(ft_lib, path.c_str(), 0, &face) != 0 || !face) {
        return false;
    }

    // Apply OpenType variable font `wght` axis when supported (e.g. SFNS.ttf, SFNSMono.ttf, Inter)
    FT_MM_Var* mm = nullptr;
    if (FT_HAS_MULTIPLE_MASTERS(face) && FT_Get_MM_Var(face, &mm) == 0 && mm) {
        std::vector<FT_Fixed> coords(mm->num_axis, 0);
        for (FT_UInt i = 0; i < mm->num_axis; ++i) {
            coords[i] = mm->axis[i].def;
            if (mm->axis[i].tag == FT_MAKE_TAG('w', 'g', 'h', 't')) {
                const FT_Fixed desired = static_cast<FT_Fixed>(weight_value * 65536.0f);
                coords[i] = std::clamp(desired, mm->axis[i].minimum, mm->axis[i].maximum);
            } else if (mm->axis[i].tag == FT_MAKE_TAG('o', 'p', 's', 'z')) {
                const FT_Fixed opsz = static_cast<FT_Fixed>(16.0f * 65536.0f);
                coords[i] = std::clamp(opsz, mm->axis[i].minimum, mm->axis[i].maximum);
            }
        }
        FT_Set_Var_Design_Coordinates(face, static_cast<FT_UInt>(coords.size()), coords.data());
    }

    slot->ft_face = face;
    slot->mm_var = mm;
    slot->cairo_face = cairo_ft_font_face_create_for_ft_face(face, FT_LOAD_NO_HINTING);
    slot->hb_face = hb_ft_face_create_referenced(face);
    slot->hb_font = hb_font_create(slot->hb_face);

    slot->upem = std::max<unsigned int>(1, hb_face_get_upem(slot->hb_face));
    hb_font_set_scale(
        slot->hb_font,
        static_cast<int>(slot->upem),
        static_cast<int>(slot->upem));

    hb_variation_t variations[2] = {
        {HB_TAG('w', 'g', 'h', 't'), weight_value},
        {HB_TAG('o', 'p', 's', 'z'), 16.0f},
    };
    hb_font_set_variations(slot->hb_font, variations, 2);

    if (face->units_per_EM > 0) {
        slot->ascender_em = static_cast<double>(face->ascender) / static_cast<double>(face->units_per_EM);
        slot->descender_em = static_cast<double>(-face->descender) / static_cast<double>(face->units_per_EM);
    }
    slot->valid = true;
    return true;
}

std::string pick_existing_font(const std::vector<std::string>& paths) {
    for (const auto& p : paths) {
        if (!p.empty() && std::filesystem::exists(p)) {
            return p;
        }
    }
    return {};
}

size_t role_index(FontRole role) {
    switch (role) {
        case FontRole::SansRegular:  return 0;
        case FontRole::SansMedium:   return 1;
        case FontRole::SansSemibold: return 2;
        case FontRole::MonoRegular:  return 3;
        case FontRole::MonoMedium:   return 4;
    }
    return 0;
}

} // namespace

struct TextEngine::Impl {
    FT_Library ft_lib = nullptr;
    std::array<LoadedFaceSlot, 5> slots{};
    hb_buffer_t* scratch_buf = nullptr;

    ~Impl() {
        if (scratch_buf) {
            hb_buffer_destroy(scratch_buf);
            scratch_buf = nullptr;
        }
        for (auto& s : slots) {
            s.destroy();
        }
        if (ft_lib) {
            FT_Done_FreeType(ft_lib);
            ft_lib = nullptr;
        }
    }

    const LoadedFaceSlot* slot_for(FontRole role) const {
        const auto& s = slots[role_index(role)];
        if (s.valid) {
            return &s;
        }
        if (slots[0].valid) {
            return &slots[0];
        }
        return nullptr;
    }

    double shape_glyphs(
        const LoadedFaceSlot& slot,
        std::string_view utf8,
        const TextStyle& style,
        double origin_x,
        double baseline_y,
        std::vector<cairo_glyph_t>* out_glyphs) const {
        if (utf8.empty()) {
            return 0.0;
        }
        hb_buffer_reset(scratch_buf);
        hb_buffer_add_utf8(
            scratch_buf,
            utf8.data(),
            static_cast<int>(utf8.size()),
            0,
            static_cast<int>(utf8.size()));
        hb_buffer_guess_segment_properties(scratch_buf);

        hb_feature_t features[3]{};
        unsigned int num_features = 0;
        features[num_features++] = {HB_TAG('k', 'e', 'r', 'n'), 1, 0, static_cast<unsigned int>(-1)};
        features[num_features++] = {HB_TAG('l', 'i', 'g', 'a'), 1, 0, static_cast<unsigned int>(-1)};
        if (style.tabular_nums || style.role == FontRole::MonoRegular || style.role == FontRole::MonoMedium) {
            features[num_features++] = {HB_TAG('t', 'n', 'u', 'm'), 1, 0, static_cast<unsigned int>(-1)};
        }

        hb_shape(slot.hb_font, scratch_buf, features, num_features);

        unsigned int glyph_count = 0;
        const hb_glyph_info_t* infos = hb_buffer_get_glyph_infos(scratch_buf, &glyph_count);
        const hb_glyph_position_t* pos = hb_buffer_get_glyph_positions(scratch_buf, &glyph_count);

        const double scale = style.size_px / static_cast<double>(slot.upem);
        if (out_glyphs) {
            out_glyphs->resize(glyph_count);
        }

        double cursor_x = 0.0;
        double cursor_y = 0.0;
        for (unsigned int i = 0; i < glyph_count; ++i) {
            if (out_glyphs) {
                (*out_glyphs)[i].index = infos[i].codepoint;
                (*out_glyphs)[i].x = origin_x + cursor_x + static_cast<double>(pos[i].x_offset) * scale;
                (*out_glyphs)[i].y = baseline_y + cursor_y - static_cast<double>(pos[i].y_offset) * scale;
            }
            cursor_x += static_cast<double>(pos[i].x_advance) * scale + style.letter_spacing_px;
            cursor_y -= static_cast<double>(pos[i].y_advance) * scale;
        }
        if (glyph_count > 0) {
            cursor_x -= style.letter_spacing_px;
        }
        return cursor_x;
    }
};

TextEngine::TextEngine() : impl_(new Impl()) {}

TextEngine::~TextEngine() {
    delete impl_;
}

bool TextEngine::initialize(const platform::FontPaths& candidates) {
    if (!impl_->ft_lib) {
        if (FT_Init_FreeType(&impl_->ft_lib) != 0) {
            return false;
        }
    }
    if (!impl_->scratch_buf) {
        impl_->scratch_buf = hb_buffer_create();
    }

    const std::string sans_path = pick_existing_font(candidates.sans_regular_candidates);
    const std::string mono_path = pick_existing_font(candidates.mono_regular_candidates);
    const std::string effective_mono = mono_path.empty() ? sans_path : mono_path;

    bool any = false;
    if (!sans_path.empty()) {
        any |= load_face_slot(impl_->ft_lib, sans_path, 400.0f, &impl_->slots[0]);
        any |= load_face_slot(impl_->ft_lib, sans_path, 510.0f, &impl_->slots[1]);
        any |= load_face_slot(impl_->ft_lib, sans_path, 600.0f, &impl_->slots[2]);
    }
    if (!effective_mono.empty()) {
        any |= load_face_slot(impl_->ft_lib, effective_mono, 400.0f, &impl_->slots[3]);
        any |= load_face_slot(impl_->ft_lib, effective_mono, 520.0f, &impl_->slots[4]);
    }
    return any;
}

TextMetrics TextEngine::measure(std::string_view utf8, const TextStyle& style) const {
    TextMetrics m{};
    const auto* slot = impl_->slot_for(style.role);
    if (!slot) {
        m.width = static_cast<double>(utf8.size()) * style.size_px * 0.56;
        m.ascent = style.size_px * 0.78;
        m.descent = style.size_px * 0.22;
        m.height = style.size_px;
        return m;
    }
    m.width = impl_->shape_glyphs(*slot, utf8, style, 0.0, 0.0, nullptr);
    m.ascent = slot->ascender_em * style.size_px;
    m.descent = slot->descender_em * style.size_px;
    m.height = m.ascent + m.descent;
    return m;
}

void TextEngine::draw(
    cairo_t* cr,
    std::string_view utf8,
    double x,
    double baseline_y,
    const TextStyle& style,
    const Color& color) const {
    if (utf8.empty()) {
        return;
    }
    set_source(cr, color);

    const auto* slot = impl_->slot_for(style.role);
    if (!slot) {
        const bool is_mono = (style.role == FontRole::MonoRegular || style.role == FontRole::MonoMedium);
        cairo_select_font_face(
            cr,
            is_mono ? "monospace" : "sans-serif",
            CAIRO_FONT_SLANT_NORMAL,
            style.role == FontRole::SansSemibold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, style.size_px);
        cairo_move_to(cr, x, baseline_y);
        std::string tmp(utf8);
        cairo_show_text(cr, tmp.c_str());
        return;
    }

    std::vector<cairo_glyph_t> glyphs;
    impl_->shape_glyphs(*slot, utf8, style, x, baseline_y, &glyphs);
    if (glyphs.empty()) {
        return;
    }

    cairo_save(cr);
    cairo_font_options_t* opts = cairo_font_options_create();
    cairo_font_options_set_antialias(opts, CAIRO_ANTIALIAS_GRAY);
    cairo_font_options_set_hint_style(opts, CAIRO_HINT_STYLE_NONE);
    cairo_font_options_set_hint_metrics(opts, CAIRO_HINT_METRICS_OFF);
    cairo_set_font_options(cr, opts);
    cairo_font_options_destroy(opts);

    cairo_set_font_face(cr, slot->cairo_face);
    cairo_set_font_size(cr, style.size_px);
    cairo_show_glyphs(cr, glyphs.data(), static_cast<int>(glyphs.size()));
    cairo_restore(cr);
}

void TextEngine::draw_in_row(
    cairo_t* cr,
    std::string_view utf8,
    double x,
    double top_y,
    double box_h,
    const TextStyle& style,
    const Color& color) const {
    const TextMetrics m = measure(utf8, style);
    const double cap_optical = style.size_px * 0.72;
    const double baseline = top_y + (box_h + cap_optical) * 0.5;
    (void)m;
    draw(cr, utf8, x, baseline, style, color);
}

void TextEngine::draw_right_in_row(
    cairo_t* cr,
    std::string_view utf8,
    double right_x,
    double top_y,
    double box_h,
    const TextStyle& style,
    const Color& color) const {
    const TextMetrics m = measure(utf8, style);
    const double cap_optical = style.size_px * 0.72;
    const double baseline = top_y + (box_h + cap_optical) * 0.5;
    draw(cr, utf8, right_x - m.width, baseline, style, color);
}

std::string TextEngine::ellipsize(std::string_view utf8, const TextStyle& style, double max_width) const {
    if (max_width <= 0.0 || utf8.empty()) {
        return {};
    }
    if (measure(utf8, style).width <= max_width) {
        return std::string(utf8);
    }
    const std::string dots = "...";
    const double dots_w = measure(dots, style).width;
    if (dots_w >= max_width) {
        return dots;
    }
    size_t len = utf8.size();
    while (len > 0) {
        --len;
        // Step back over UTF-8 continuation bytes (`10xxxxxx`)
        while (len > 0 && (static_cast<unsigned char>(utf8[len]) & 0xC0) == 0x80) {
            --len;
        }
        std::string candidate(utf8.substr(0, len));
        candidate += dots;
        if (measure(candidate, style).width <= max_width) {
            return candidate;
        }
    }
    return dots;
}

} // namespace openhaylou::desktop::ui
