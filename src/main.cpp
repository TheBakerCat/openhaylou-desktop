/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "core_controller.hpp"
#include "ui/desktop_ui.hpp"

#include <SDL3/SDL.h>
#include <cairo.h>
#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#endif

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>

namespace {

constexpr int kDefaultLogicalWidth  = 1280;
constexpr int kDefaultLogicalHeight = 820;

#if OPENHAYLOU_ENABLE_DEMO_MODELS
bool render_offscreen_png(
    openhaylou::desktop::ui::DesktopStudioUi& ui,
    int logical_w,
    int logical_h,
    double dpi_scale,
    const std::filesystem::path& out_png) {
    const int pixel_w = static_cast<int>(std::lround(logical_w * dpi_scale));
    const int pixel_h = static_cast<int>(std::lround(logical_h * dpi_scale));

    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pixel_w, pixel_h);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surface);
        return false;
    }
    cairo_surface_set_device_scale(surface, dpi_scale, dpi_scale);

    cairo_t* cr = cairo_create(surface);
    ui.render(cr, static_cast<double>(logical_w), static_cast<double>(logical_h));
    cairo_surface_flush(surface);

    if (out_png.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(out_png.parent_path(), ec);
    }

    const cairo_status_t write_st = cairo_surface_write_to_png(surface, out_png.string().c_str());
    cairo_destroy(cr);
    cairo_surface_destroy(surface);
    return write_st == CAIRO_STATUS_SUCCESS;
}

std::filesystem::path locate_stock_ufw(std::string_view cli_override) {
    if (!cli_override.empty() && std::filesystem::exists(cli_override)) {
        return std::filesystem::path(cli_override);
    }
    const std::filesystem::path candidates[] = {
        "firmware/S40/v1.0.3.0/update_s40_1030.ufw",
        "../firmware/S40/v1.0.3.0/update_s40_1030.ufw",
        "../../firmware/S40/v1.0.3.0/update_s40_1030.ufw",
        "../../../firmware/S40/v1.0.3.0/update_s40_1030.ufw",
    };
    for (const auto& c : candidates) {
        if (std::filesystem::exists(c)) {
            return c;
        }
    }
    return {};
}

int run_headless_smoke(
    openhaylou::desktop::ui::ThemeMode initial_theme,
    std::string_view ufw_override,
    std::string_view preview_out) {
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
    const bool sdl_ok = SDL_Init(SDL_INIT_VIDEO);

    int exit_code = 0;
    {
        openhaylou::desktop::CoreController controller(/*enable_bt_discovery=*/false);
        controller.set_auto_update_checks_enabled(false);
        controller.start(phon::ModelId::S40);
        if (!controller.wait_idle()) {
            std::cerr << "[smoke] Initial S40 startup timed out\n";
            exit_code = 1;
        }

        openhaylou::desktop::ui::DesktopStudioUi app_ui(controller);
        app_ui.set_theme(initial_theme);
        app_ui.initialize();

        // 1. Over-Ear Flagship (Haylou S40): ANC + Strength + Wind + 10-band Custom EQ + Firmware OTA
        if (exit_code == 0) {
            controller.post_set_anc_mode(phon::AncMode::AncOn);
            controller.post_set_anc_visible_depth(3);
            controller.post_set_wind_noise_reduction(true);

            constexpr float kCurve[10] = {3.0f, 4.0f, 2.0f, 0.0f, -1.0f, 0.0f, 2.0f, 3.0f, 4.0f, 2.0f};
            for (size_t i = 0; i < 10; ++i) {
                controller.stage_custom_eq_band_drag(i, kCurve[i]);
            }
            controller.post_commit_staged_custom_eq();

            const auto ufw_path = locate_stock_ufw(ufw_override);
            if (!ufw_path.empty()) {
                controller.post_inspect_ufw_path(ufw_path.string());
                controller.post_execute_ota();
            }
            if (!controller.wait_idle(20000)) {
                std::cerr << "[smoke] S40 command & OTA queue timed out\n";
                exit_code = 2;
            }

            const auto s40_snap = controller.snapshot();
            if (!ufw_path.empty() &&
                (!s40_snap->ufw_valid || s40_snap->ota_progress.phase != phon::OtaPhase::Succeeded)) {
                std::cerr << "[smoke] Firmware verification or simulated update failed\n";
                exit_code = 3;
            }

            // Re-stage sculpted EQ curve post-OTA reboot for clean consumer preview renders
            controller.post_set_anc_mode(phon::AncMode::AncOn);
            controller.post_set_anc_visible_depth(3);
            controller.post_set_wind_noise_reduction(true);
            for (size_t i = 0; i < 10; ++i) {
                controller.stage_custom_eq_band_drag(i, kCurve[i]);
            }
            controller.post_commit_staged_custom_eq();
            controller.wait_idle();
        }

        const std::filesystem::path main_png = preview_out.empty()
            ? std::filesystem::path(".agent-tmp/build-desktop/smoke_preview.png")
            : std::filesystem::path(preview_out);
        const std::filesystem::path out_dir = main_png.parent_path();

        if (exit_code == 0) {
            // Render S40 Dark & Light Sound screens + Devices catalog + Update screen
            app_ui.set_active_tab(openhaylou::desktop::ui::NavTab::Sound);
            app_ui.set_theme(openhaylou::desktop::ui::ThemeMode::Dark);
            if (!render_offscreen_png(app_ui, kDefaultLogicalWidth, kDefaultLogicalHeight, 2.0, main_png)) {
                exit_code = 4;
            }

            app_ui.set_theme(openhaylou::desktop::ui::ThemeMode::Light);
            render_offscreen_png(app_ui, kDefaultLogicalWidth, kDefaultLogicalHeight, 2.0, out_dir / "smoke_preview_light.png");

            app_ui.set_active_tab(openhaylou::desktop::ui::NavTab::Controls);
            render_offscreen_png(app_ui, kDefaultLogicalWidth, kDefaultLogicalHeight, 2.0, out_dir / "smoke_preview_controls.png");

            app_ui.set_active_tab(openhaylou::desktop::ui::NavTab::Devices);
            render_offscreen_png(app_ui, kDefaultLogicalWidth, kDefaultLogicalHeight, 2.0, out_dir / "smoke_preview_devices.png");

            app_ui.set_active_tab(openhaylou::desktop::ui::NavTab::Update);
            render_offscreen_png(app_ui, kDefaultLogicalWidth, kDefaultLogicalHeight, 2.0, out_dir / "smoke_preview_update.png");

            // Render Phon Smart ANC Lab & 64-Band Pro PEQ Studio screens
            controller.post_connect_demo_phon();
            controller.wait_idle();
            controller.post_set_anc_mode(phon::AncMode::Adaptive);
            controller.post_run_fit_calibration(phon::PhonFitCalibAction::CaptureRef, true, 40);
            controller.post_run_fit_calibration(phon::PhonFitCalibAction::RunCheck, true, 40);
            controller.post_apply_target_emulation("harman_2018");
            controller.post_inject_demo_crash_dump_for_preview();
            openhaylou::desktop::dsp::PsychoacousticsState psy{};
            psy.fletcher_munson_enabled = true;
            psy.reference_spl_db = 82;
            psy.loudness_strength_pct = 60;
            psy.bs2b_preset = openhaylou::desktop::dsp::Bs2bPreset::Default700;
            psy.mid_side_width_pct = 112;
            psy.warm_tube_enabled = true;
            psy.warm_tube_drive_pct = 35;
            controller.post_set_psychoacoustics(psy);
            controller.post_load_convolver_builtin_preset(0);
            openhaylou::desktop::dsp::PeripheralsConfigState periph{};
            periph.palm_transparency_enabled = true;
            periph.palm_duck_pct = 70;
            periph.led_mode = openhaylou::desktop::dsp::LedIndicatorMode::Standard;
            periph.led_white_enabled = true;
            periph.led_red_enabled = true;
            periph.imu_wear_enabled = true;
            periph.imu_head_shake_stc_gate = true;
            periph.auto_off_minutes = 30;
            controller.post_set_peripherals(periph);
            controller.wait_idle();

            app_ui.set_active_tab(openhaylou::desktop::ui::NavTab::Studio);
            app_ui.set_theme(openhaylou::desktop::ui::ThemeMode::Dark);
            render_offscreen_png(app_ui, kDefaultLogicalWidth, 1360, 2.0, out_dir / "smoke_preview_studio_dark.png");
            app_ui.set_theme(openhaylou::desktop::ui::ThemeMode::Light);
            render_offscreen_png(app_ui, kDefaultLogicalWidth, 1360, 2.0, out_dir / "smoke_preview_studio_light.png");
            controller.post_dismiss_crash_dump();
            controller.wait_idle();

            app_ui.set_active_tab(openhaylou::desktop::ui::NavTab::SmartAnc);
            app_ui.set_theme(openhaylou::desktop::ui::ThemeMode::Dark);
            render_offscreen_png(app_ui, kDefaultLogicalWidth, kDefaultLogicalHeight, 2.0, out_dir / "smoke_preview_smart_anc.png");

            // Render Wave 3 Ecosystem (D1 Multipoint, D2 Fast/Swift Pair, D3 Find-My Siren & Beacons)
            phon::PhonPairingProtoConfig pp{};
            pp.swift_pair_enabled = true;
            pp.swift_pair_interval_ms = 250;
            pp.fast_pair_enabled = true;
            pp.fast_pair_model_id = {0x11, 0x22, 0x33};
            controller.post_set_phon_pairing_proto(pp);
            controller.post_generate_demo_fast_pair_key();
            phon::PhonFindMyBeaconConfig fm_cfg{};
            fm_cfg.apple_haystack_enabled = true;
            fm_cfg.google_fmdn_enabled = true;
            fm_cfg.periodic_wake_enabled = true;
            fm_cfg.wake_interval_s = 300;
            controller.post_set_phon_find_my_beacon_config(fm_cfg);
            controller.post_generate_find_my_beacon_key(phon::PhonFindMyNetwork::AppleHaystack);
            controller.post_set_phon_find_my_siren(true, 90, 60);
            controller.wait_idle();

            app_ui.set_active_tab(openhaylou::desktop::ui::NavTab::Controls);
            app_ui.set_theme(openhaylou::desktop::ui::ThemeMode::Dark);
            render_offscreen_png(app_ui, kDefaultLogicalWidth, 860, 2.0, out_dir / "smoke_preview_controls_ecosystem_dark.png");
            app_ui.set_theme(openhaylou::desktop::ui::ThemeMode::Light);
            render_offscreen_png(app_ui, kDefaultLogicalWidth, 860, 2.0, out_dir / "smoke_preview_controls_ecosystem_light.png");
            controller.post_set_phon_find_my_siren(false, 90, 0);
            controller.wait_idle();
        }

        // 2. True Wireless Earbuds (Haylou MoriPods ANC): L/R/Case battery pods + preset-only EQ
        if (exit_code == 0) {
            controller.post_connect_demo_model(phon::ModelId::MoriPodsAnc);
            controller.post_select_eq_preset(phon::EqPreset::Rock);
            controller.wait_idle();

            const auto tws_snap = controller.snapshot();
            if (!tws_snap->device_profile.capabilities.supports_tws_battery ||
                tws_snap->device_profile.form_factor != phon::DeviceFormFactor::TwsInEar) {
                std::cerr << "[smoke] TWS multi-device capability switch failed\n";
                exit_code = 5;
            }

            app_ui.set_active_tab(openhaylou::desktop::ui::NavTab::Sound);
            app_ui.set_theme(openhaylou::desktop::ui::ThemeMode::Light);
            render_offscreen_png(app_ui, kDefaultLogicalWidth, kDefaultLogicalHeight, 2.0, out_dir / "smoke_preview_tws.png");
        }

        // 3. Open-Ear Bone Conduction (Haylou PurFree Lite): ANC card automatically hidden
        if (exit_code == 0) {
            controller.post_connect_demo_model(phon::ModelId::PurfreeLite);
            controller.wait_idle();

            const auto open_snap = controller.snapshot();
            if (open_snap->device_profile.capabilities.supports_anc) {
                std::cerr << "[smoke] Open-ear capability gating mismatch\n";
                exit_code = 6;
            }

            app_ui.set_active_tab(openhaylou::desktop::ui::NavTab::Sound);
            app_ui.set_theme(openhaylou::desktop::ui::ThemeMode::Dark);
            render_offscreen_png(app_ui, kDefaultLogicalWidth, kDefaultLogicalHeight, 2.0, out_dir / "smoke_preview_open_ear.png");

            std::cout << "[openhaylou-desktop --headless-smoke] PASS\n"
                      << "  catalog_models  : " << open_snap->catalog_profiles.size() << " official Haylou devices\n"
                      << "  host_audio      : " << open_snap->host_audio.endpoint_name << " ("
                      << open_snap->host_audio.sample_rate_hz << " Hz)\n"
                      << "  verified_views  : Over-Ear (S40), TWS Earbuds (MoriPods ANC), Open-Ear (PurFree Lite)\n"
                      << "  hidpi_previews  : " << main_png.string() << " + light/tws/devices/update/open_ear\n";
        }
    }

    if (sdl_ok) {
        SDL_Quit();
    }
    return exit_code;
}
#else
int run_headless_smoke(
    openhaylou::desktop::ui::ThemeMode initial_theme,
    std::string_view ufw_override,
    std::string_view preview_out) {
    (void)initial_theme;
    (void)ufw_override;
    (void)preview_out;
    std::cerr << "[openhaylou-desktop --headless-smoke] Demo models are disabled in this Release build\n";
    return 1;
}
#endif

int run_bluetooth_diagnostics() {
    auto bridge = openhaylou::desktop::platform::create_platform_system_bridge();
    if (!bridge) {
        std::cerr << "[openhaylou-desktop --bt-diag] FAIL: platform bridge unavailable\n";
        return 1;
    }

    std::atomic<bool> done{false};
    std::vector<openhaylou::desktop::platform::PairedBtDevice> paired;
    openhaylou::desktop::platform::HostAudioTelemetry audio;

    std::thread worker([&]() {
        audio = bridge->query_host_audio_telemetry();
        paired = bridge->list_paired_bluetooth_devices();
        done.store(true, std::memory_order_release);
    });

    while (!done.load(std::memory_order_acquire)) {
#if defined(__APPLE__)
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.01, true);
#else
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
#endif
    }
    worker.join();

    size_t haylou_count = 0;
    for (const auto& d : paired) {
        if (d.is_haylou_candidate) {
            ++haylou_count;
        }
    }

    std::cout << "[openhaylou-desktop --bt-diag] PASS\n"
              << "  platform       : " << bridge->platform_summary() << "\n"
              << "  audio_stack    : " << audio.audio_backend << " (" << audio.sample_rate_hz << " Hz, " << audio.active_codec << ")\n"
              << "  paired_devices : " << paired.size() << " total, " << haylou_count << " Haylou candidate(s)\n";
    for (size_t i = 0; i < paired.size(); ++i) {
        const auto& d = paired[i];
        // Print strictly generic category + redacted placeholder — never user/personal device names or raw MACs.
        const char* kind = d.is_haylou_candidate ? "Haylou Audio Device" : "Paired Audio Device";
        std::cout << "    [" << i << "] " << kind
                  << " (" << openhaylou::desktop::platform::redact_mac_address("") << ")"
                  << (d.is_connected ? " [connected]" : "") << "\n";
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    bool headless_smoke = false;
    bool bt_diag = false;
    uint32_t quit_after_ms = 0;
    openhaylou::desktop::ui::ThemeMode initial_theme = openhaylou::desktop::ui::ThemeMode::Light;
    std::string ufw_override;
    std::string preview_out;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--headless-smoke") {
            headless_smoke = true;
        } else if (arg == "--bt-diag") {
            bt_diag = true;
        } else if (arg == "--quit-after-ms" && i + 1 < argc) {
            const long parsed = std::strtol(argv[++i], nullptr, 10);
            if (parsed > 0) {
                quit_after_ms = static_cast<uint32_t>(parsed);
            }
        } else if (arg == "--theme" && i + 1 < argc) {
            const std::string_view t = argv[++i];
            initial_theme = (t == "dark")
                ? openhaylou::desktop::ui::ThemeMode::Dark
                : openhaylou::desktop::ui::ThemeMode::Light;
        } else if (arg == "--ufw" && i + 1 < argc) {
            ufw_override = argv[++i];
        } else if (arg == "--preview-out" && i + 1 < argc) {
            preview_out = argv[++i];
        } else if (arg == "--help" || arg == "-h") {
            std::cout << "Usage: openhaylou_desktop [--headless-smoke] [--bt-diag] [--quit-after-ms <ms>] [--theme light|dark] [--ufw <file.ufw>] [--preview-out <out.png>]\n";
            return 0;
        }
    }

    if (bt_diag) {
        return run_bluetooth_diagnostics();
    }

    if (headless_smoke) {
        return run_headless_smoke(initial_theme, ufw_override, preview_out);
    }

    if (!SDL_Init(SDL_INIT_VIDEO)) {
        std::cerr << "SDL_Init failed: " << SDL_GetError() << "\n";
        return 1;
    }

    SDL_Window* window = nullptr;
    SDL_Renderer* renderer = nullptr;
    if (!SDL_CreateWindowAndRenderer(
            "OpenHaylou Studio",
            kDefaultLogicalWidth,
            kDefaultLogicalHeight,
            SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY,
            &window,
            &renderer)) {
        std::cerr << "Window creation failed: " << SDL_GetError() << "\n";
        SDL_Quit();
        return 1;
    }
    SDL_SetWindowMinimumSize(window, 980, 660);
    SDL_SetRenderVSync(renderer, 1);

    const Uint32 wakeup_event_type = SDL_RegisterEvents(1);

    openhaylou::desktop::CoreController controller(/*enable_bt_discovery=*/true);
    controller.set_on_snapshot_updated([wakeup_event_type]() {
        if (wakeup_event_type != 0) {
            SDL_Event wake{};
            wake.type = wakeup_event_type;
            SDL_PushEvent(&wake);
        }
    });
    controller.start(openhaylou::desktop::CoreController::default_initial_demo_model());
    if (!ufw_override.empty()) {
        controller.post_inspect_ufw_path(ufw_override);
    }

    openhaylou::desktop::ui::DesktopStudioUi app_ui(controller);
    app_ui.set_theme(initial_theme);
    app_ui.set_clipboard_handler([](std::string_view text) {
        std::string tmp(text);
        SDL_SetClipboardText(tmp.c_str());
    });
    app_ui.set_open_url_handler([](std::string_view url) {
        std::string tmp(url);
        SDL_OpenURL(tmp.c_str());
    });
    app_ui.initialize();

    SDL_Texture* frame_tex = nullptr;
    cairo_surface_t* cairo_surf = nullptr;
    int tex_pixel_w = 0;
    int tex_pixel_h = 0;
    bool text_input_active = false;
    bool mouse_captured = false;
    bool dirty = true;
    bool running = true;
    SDL_Cursor* cursor_default = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
    SDL_Cursor* cursor_pointer = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
    SDL_Cursor* cursor_text = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_TEXT);
    auto current_cursor = openhaylou::desktop::ui::UiCursor::Default;
    const Uint64 launch_ticks_ms = SDL_GetTicks();

    while (running) {
        if (quit_after_ms > 0 && (SDL_GetTicks() - launch_ticks_ms) >= quit_after_ms) {
            break;
        }
        SDL_Event ev;
        if (SDL_WaitEventTimeout(&ev, dirty ? 0 : 100)) {
            do {
                if (wakeup_event_type != 0 && ev.type == wakeup_event_type) {
                    dirty = true;
                    continue;
                }
                switch (ev.type) {
                    case SDL_EVENT_QUIT:
                        running = false;
                        break;
                    case SDL_EVENT_WINDOW_RESIZED:
                    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
                    case SDL_EVENT_WINDOW_EXPOSED:
                        dirty = true;
                        break;
                    case SDL_EVENT_WINDOW_FOCUS_LOST:
                        if (app_ui.is_dragging()) {
                            app_ui.cancel_drag();
                            dirty = true;
                        }
                        break;
                    case SDL_EVENT_MOUSE_MOTION:
                        if (app_ui.on_mouse_move(ev.motion.x, ev.motion.y)) {
                            dirty = true;
                        }
                        break;
                    case SDL_EVENT_MOUSE_BUTTON_DOWN:
                        if (ev.button.button == SDL_BUTTON_LEFT &&
                            app_ui.on_mouse_down(ev.button.x, ev.button.y)) {
                            dirty = true;
                        }
                        break;
                    case SDL_EVENT_MOUSE_BUTTON_UP:
                        if (ev.button.button == SDL_BUTTON_LEFT &&
                            app_ui.on_mouse_up(ev.button.x, ev.button.y)) {
                            dirty = true;
                        }
                        break;
                    case SDL_EVENT_MOUSE_WHEEL:
                        if (app_ui.on_mouse_wheel(ev.wheel.y)) {
                            dirty = true;
                        }
                        break;
                    case SDL_EVENT_TEXT_INPUT:
                        if (ev.text.text && app_ui.on_text_input(ev.text.text)) {
                            dirty = true;
                        }
                        break;
                    case SDL_EVENT_KEY_DOWN:
                        if (app_ui.is_editing_text()) {
                            const bool is_nav =
                                ev.key.key == SDLK_LEFT ||
                                ev.key.key == SDLK_RIGHT ||
                                ev.key.key == SDLK_HOME ||
                                ev.key.key == SDLK_END;
                            if (app_ui.on_key_special(
                                    ev.key.key == SDLK_BACKSPACE,
                                    ev.key.key == SDLK_RETURN || ev.key.key == SDLK_KP_ENTER,
                                    ev.key.key == SDLK_ESCAPE,
                                    is_nav)) {
                                dirty = true;
                            }
                        } else if (ev.key.key == SDLK_ESCAPE) {
                            if (app_ui.has_open_modal()) {
                                if (app_ui.on_key_special(false, false, true, false)) {
                                    dirty = true;
                                }
                            } else {
                                running = false;
                            }
                        }
                        break;
                    default:
                        break;
                }
            } while (SDL_PollEvent(&ev));
        }

        if (!running) {
            break;
        }

        const bool want_capture = app_ui.is_dragging();
        if (want_capture != mouse_captured) {
            SDL_CaptureMouse(want_capture);
            mouse_captured = want_capture;
        }

        const bool want_text = app_ui.is_editing_text();
        if (want_text != text_input_active) {
            if (want_text) {
                SDL_StartTextInput(window);
            } else {
                SDL_StopTextInput(window);
            }
            text_input_active = want_text;
        }

        const auto want_cursor = app_ui.desired_cursor();
        if (want_cursor != current_cursor) {
            SDL_Cursor* target_cursor = cursor_default;
            if (want_cursor == openhaylou::desktop::ui::UiCursor::Pointer && cursor_pointer) {
                target_cursor = cursor_pointer;
            } else if (want_cursor == openhaylou::desktop::ui::UiCursor::Text && cursor_text) {
                target_cursor = cursor_text;
            }
            if (target_cursor) {
                SDL_SetCursor(target_cursor);
            }
            current_cursor = want_cursor;
        }

        int logical_w = kDefaultLogicalWidth;
        int logical_h = kDefaultLogicalHeight;
        int pixel_w = kDefaultLogicalWidth;
        int pixel_h = kDefaultLogicalHeight;
        SDL_GetWindowSize(window, &logical_w, &logical_h);
        SDL_GetWindowSizeInPixels(window, &pixel_w, &pixel_h);
        logical_w = std::max(320, logical_w);
        logical_h = std::max(240, logical_h);
        pixel_w = std::max(logical_w, pixel_w);
        pixel_h = std::max(logical_h, pixel_h);

        if (pixel_w != tex_pixel_w || pixel_h != tex_pixel_h || !frame_tex || !cairo_surf) {
            if (frame_tex) {
                SDL_DestroyTexture(frame_tex);
                frame_tex = nullptr;
            }
            if (cairo_surf) {
                cairo_surface_destroy(cairo_surf);
                cairo_surf = nullptr;
            }
            frame_tex = SDL_CreateTexture(
                renderer,
                SDL_PIXELFORMAT_ARGB8888,
                SDL_TEXTUREACCESS_STREAMING,
                pixel_w,
                pixel_h);
            cairo_surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pixel_w, pixel_h);
            tex_pixel_w = pixel_w;
            tex_pixel_h = pixel_h;
            dirty = true;
        }

        if (dirty && cairo_surf && frame_tex) {
            const double sx = static_cast<double>(pixel_w) / static_cast<double>(logical_w);
            const double sy = static_cast<double>(pixel_h) / static_cast<double>(logical_h);
            cairo_surface_set_device_scale(cairo_surf, sx, sy);

            cairo_t* cr = cairo_create(cairo_surf);
            app_ui.render(cr, static_cast<double>(logical_w), static_cast<double>(logical_h));
            cairo_destroy(cr);
            cairo_surface_flush(cairo_surf);

            SDL_UpdateTexture(
                frame_tex,
                nullptr,
                cairo_image_surface_get_data(cairo_surf),
                cairo_image_surface_get_stride(cairo_surf));
            dirty = app_ui.is_animating();
        }

        if (frame_tex) {
            SDL_RenderClear(renderer);
            SDL_RenderTexture(renderer, frame_tex, nullptr, nullptr);
            SDL_RenderPresent(renderer);
        }
    }

    // Silence async UI wakeup callback before destroying SDL window/textures
    controller.set_on_snapshot_updated(nullptr);
    if (mouse_captured) {
        SDL_CaptureMouse(false);
    }
    if (text_input_active) {
        SDL_StopTextInput(window);
    }
    if (cursor_default) {
        SDL_DestroyCursor(cursor_default);
    }
    if (cursor_pointer) {
        SDL_DestroyCursor(cursor_pointer);
    }
    if (cursor_text) {
        SDL_DestroyCursor(cursor_text);
    }
    if (cairo_surf) {
        cairo_surface_destroy(cairo_surf);
    }
    if (frame_tex) {
        SDL_DestroyTexture(frame_tex);
    }
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}
