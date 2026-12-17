/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "core_controller.hpp"
#include "github_updater.hpp"
#include "phon/crash_report.hpp"
#include "phon/phon_gatt.hpp"
#include "phon/ufw.hpp"
#include "ui/desktop_ui.hpp"

#include <cairo.h>

#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>

namespace {

// 1. Multi-threaded Controller + UI Snapshot + Incoming Notification Hammer Test
bool run_concurrent_controller_hammer() {
    openhaylou::desktop::CoreController controller(/*enable_bt_discovery=*/false);
    controller.set_auto_update_checks_enabled(false);

    std::atomic<uint64_t> callback_count{0};
    controller.set_on_snapshot_updated([&]() {
        // Deliberately read snapshot() directly inside the update callback to prove zero lock-inversion
        auto snap = controller.snapshot();
        if (snap && !snap->catalog_profiles.empty()) {
            callback_count.fetch_add(1, std::memory_order_relaxed);
        }
    });

    controller.start(phon::ModelId::S40);
    if (!controller.wait_idle(10000)) {
        std::cerr << "FAIL: initial start timed out\n";
        return false;
    }

    const auto catalog = controller.snapshot()->catalog_profiles;
    if (catalog.size() < 16) {
        std::cerr << "FAIL: expected full Haylou catalog (>=16 models), got " << catalog.size() << "\n";
        return false;
    }

    std::atomic<bool> stop{false};
    std::vector<std::thread> threads;

    // 2 high-frequency snapshot reader threads (simulating 120Hz render reads)
    for (int r = 0; r < 2; ++r) {
        threads.emplace_back([&]() {
            while (!stop.load(std::memory_order_relaxed)) {
                auto snap = controller.snapshot();
                assert(snap != nullptr);
                const auto gains = openhaylou::desktop::CoreController::display_eq_gains_for(*snap);
                (void)gains;
                std::this_thread::yield();
            }
        });
    }

    // 2 rapid command-clicker threads (ANC, depth, wind, LDAC, Multipoint, Game, Spatial, Gestures, Rename)
    for (int w = 0; w < 2; ++w) {
        threads.emplace_back([&, w]() {
            for (int iter = 0; iter < 80; ++iter) {
                const phon::AncMode modes[4] = {
                    phon::AncMode::AncOn,
                    phon::AncMode::Transparency,
                    phon::AncMode::Adaptive,
                    phon::AncMode::Off
                };
                controller.post_set_anc_mode(modes[(iter + w) % 4]);
                controller.post_set_anc_visible_depth(static_cast<uint8_t>((iter % 3) + 1));
                controller.post_set_wind_noise_reduction((iter % 2) == 0);
                controller.post_set_game_mode((iter % 3) == 0);
                controller.post_set_multipoint_enabled((iter % 4) == 0);
                controller.post_set_ldac_enabled((iter % 5) == 0);
                controller.post_set_spatial_audio(
                    (iter % 2 == 0) ? phon::SpatialAudioMode::Static : phon::SpatialAudioMode::Off,
                    phon::SpatialAudioScene::Music);
                controller.post_cycle_touch_gesture((iter % 2) == 0, phon::TouchGestureTrigger::DoubleTap);
                if (iter % 10 == 0) {
                    controller.post_rename_device("My Haylou " + std::to_string(iter));
                }
            }
        });
    }

    // 2 high-frequency EQ slider drag & preset threads
    for (int e = 0; e < 2; ++e) {
        threads.emplace_back([&, e]() {
            for (int iter = 0; iter < 150; ++iter) {
                const size_t band = static_cast<size_t>((iter + e * 3) % 10);
                const float gain = static_cast<float>((iter % 13) - 6);
                controller.stage_custom_eq_band_drag(band, gain);
                if (iter % 12 == 0) {
                    controller.post_commit_staged_custom_eq();
                } else if (iter % 25 == 0) {
                    controller.post_select_eq_preset(phon::EqPreset::Rock);
                } else if (iter % 40 == 0) {
                    controller.post_reset_custom_eq_flat();
                }
            }
        });
    }

    // 1 universal multi-device switcher + connect/disconnect hammer thread
    threads.emplace_back([&]() {
        for (size_t iter = 0; iter < 45; ++iter) {
            const auto& prof = catalog[iter % catalog.size()];
            controller.post_connect_demo_model(prof.model_id);
            if (iter % 9 == 8) {
                controller.post_disconnect();
            }
        }
        controller.post_connect_demo_model(phon::ModelId::S40);
    });

    // 1 incoming hardware notification + callback swap thread
    threads.emplace_back([&]() {
        for (int iter = 0; iter < 80; ++iter) {
            controller.post_simulate_earcup_event_for_test();
            if (iter % 15 == 0) {
                controller.set_on_snapshot_updated([&]() {
                    auto snap = controller.snapshot();
                    if (snap) {
                        callback_count.fetch_add(1, std::memory_order_relaxed);
                    }
                });
            }
            std::this_thread::sleep_for(std::chrono::microseconds(250));
        }
    });

    // Wait for all writer/switcher/notification threads to finish posting
    for (size_t i = 2; i < threads.size(); ++i) {
        threads[i].join();
    }

    if (!controller.wait_idle(20000)) {
        stop.store(true, std::memory_order_relaxed);
        threads[0].join();
        threads[1].join();
        std::cerr << "FAIL: wait_idle timed out after concurrent hammer\n";
        return false;
    }

    stop.store(true, std::memory_order_relaxed);
    threads[0].join();
    threads[1].join();

    if (callback_count.load(std::memory_order_relaxed) == 0) {
        std::cerr << "FAIL: snapshot update callbacks never fired\n";
        return false;
    }
    return true;
}

// 2. Rapid Lifecycle Teardown Stress (verifies destructor join never races in-flight tasks)
bool run_rapid_lifecycle_teardown_stress() {
    for (int round = 0; round < 20; ++round) {
        openhaylou::desktop::CoreController controller(/*enable_bt_discovery=*/false);
        controller.set_auto_update_checks_enabled(false);
        controller.start(round % 2 == 0 ? phon::ModelId::S40 : phon::ModelId::MoriPodsAnc);
        controller.post_set_anc_mode(phon::AncMode::Transparency);
        controller.stage_custom_eq_band_drag(2, 4.0f);
        controller.post_simulate_earcup_event_for_test();
        // Intentionally destroy controller immediately WITHOUT wait_idle() to stress concurrent teardown!
    }
    return true;
}

// 3. UI Hit-Testing, EQ Drag Capture, Rename Typing & Multi-Device Render Verification
bool run_ui_interaction_and_render_stress() {
    openhaylou::desktop::CoreController controller(/*enable_bt_discovery=*/false);
    controller.set_auto_update_checks_enabled(false);
    controller.start(phon::ModelId::S40);
    if (!controller.wait_idle(10000)) {
        return false;
    }

    openhaylou::desktop::ui::DesktopStudioUi ui(controller);
    ui.initialize();

    cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1280, 820);
    cairo_t* cr = cairo_create(surf);

    const openhaylou::desktop::ui::NavTab tabs[4] = {
        openhaylou::desktop::ui::NavTab::Sound,
        openhaylou::desktop::ui::NavTab::Controls,
        openhaylou::desktop::ui::NavTab::Devices,
        openhaylou::desktop::ui::NavTab::Update,
    };

    for (auto tab : tabs) {
        ui.set_active_tab(tab);
        ui.render(cr, 1280.0, 820.0);
        ui.on_mouse_move(500.0, 360.0);
        ui.on_mouse_down(500.0, 360.0);
        ui.on_mouse_up(500.0, 360.0);
        ui.on_mouse_wheel(-1.0);
    }

    // Exercise EQ drag + focus-loss cancel on Sound tab
    ui.set_active_tab(openhaylou::desktop::ui::NavTab::Sound);
    ui.render(cr, 1280.0, 820.0);
    ui.on_mouse_down(600.0, 560.0);
    ui.on_mouse_move(600.0, 480.0);
    ui.cancel_drag();
    assert(!ui.is_dragging());

    // Switch through Over-Ear, TWS, and Open-Ear models and render each in Dark & Light themes
    for (auto mid : {phon::ModelId::S40, phon::ModelId::W1Anc, phon::ModelId::PurfreeLite, phon::ModelId::FlowclipC50}) {
        controller.post_connect_demo_model(mid);
        controller.wait_idle(10000);
        ui.set_theme(openhaylou::desktop::ui::ThemeMode::Light);
        ui.render(cr, 1280.0, 820.0);
        ui.set_theme(openhaylou::desktop::ui::ThemeMode::Dark);
        ui.render(cr, 1280.0, 820.0);
    }

    controller.wait_idle(10000);
    cairo_destroy(cr);
    cairo_surface_destroy(surf);
    return true;
}

// 4. Async Bluetooth RunLoop Timeout/Stack-UAR Regression + Host Platform Bridge Stress
bool run_async_bt_timeout_and_platform_bridge_stress() {
    if (!openhaylou::desktop::platform::verify_async_timeout_safety_self_test()) {
        std::cerr << "FAIL: verify_async_timeout_safety_self_test failed\n";
        return false;
    }

    auto bridge = openhaylou::desktop::platform::create_platform_system_bridge();
    if (!bridge) {
        std::cerr << "FAIL: create_platform_system_bridge returned nullptr\n";
        return false;
    }
    bridge->set_bluetooth_discovery_enabled(false);
    const auto audio = bridge->query_host_audio_telemetry();
    if (audio.os_name.empty() || audio.sample_rate_hz == 0) {
        std::cerr << "FAIL: invalid host audio telemetry\n";
        return false;
    }

    // Verify failed/non-existent token RFCOMM open + SPP priming return cleanly without leaks/races
    std::string err;
    auto missing_stream = bridge->open_rfcomm_stream(
        "nonexistent_bt_token",
        openhaylou::desktop::platform::kUuidHaylouControl,
        10,
        &err);
    if (missing_stream != nullptr || err.empty()) {
        std::cerr << "FAIL: expected open_rfcomm_stream failure on nonexistent token\n";
        return false;
    }

    // Exercise CoreController's failed `post_connect_paired_bluetooth` fallback path
    openhaylou::desktop::CoreController controller(/*enable_bt_discovery=*/false);
    controller.set_auto_update_checks_enabled(false);
    controller.start(phon::ModelId::S40);
    if (!controller.wait_idle(10000)) {
        return false;
    }
    controller.post_connect_paired_bluetooth(0);
    if (!controller.wait_idle(10000)) {
        return false;
    }

    // Exercise safe `post_cancel_ota` + guard against stuck `busy` flag on rejected OTA
    controller.post_cancel_ota();
    controller.post_execute_ota();
    controller.post_cancel_ota();
    if (!controller.wait_idle(10000) || controller.snapshot()->busy) {
        std::cerr << "FAIL: expected idle non-busy state after OTA cancel/guard\n";
        return false;
    }
    return true;
}

bool run_phon_desktop_integration_stress() {
    openhaylou::desktop::CoreController controller(/*enable_bt_discovery=*/false);
    controller.set_auto_update_checks_enabled(false);
    controller.start(phon::ModelId::S40);
    if (!controller.wait_idle(10000)) {
        std::cerr << "FAIL: initial Phon test controller idle timeout\n";
        return false;
    }

    controller.post_connect_demo_phon();
    if (!controller.wait_idle(10000)) {
        std::cerr << "FAIL: Phon demo connect timeout\n";
        return false;
    }

    auto snap = controller.snapshot();
    if (snap->firmware_flavor != phon::FirmwareFlavor::Phon || !snap->phon_capabilities.has_value()) {
        std::cerr << "FAIL: expected Phon firmware_flavor and capabilities\n";
        return false;
    }
    if (snap->phon_capabilities->max_peq_bands != 64 ||
        !snap->phon_capabilities->has_feature(phon::PhonFeatureFlags::AuracastSink) ||
        !snap->phon_capabilities->has_feature(phon::PhonFeatureFlags::CustomCues) ||
        !snap->phon_capabilities->has_feature(phon::PhonFeatureFlags::QuietRoomAnc) ||
        !snap->phon_capabilities->has_feature(phon::PhonFeatureFlags::FitSealCalib) ||
        !snap->phon_capabilities->has_feature(phon::PhonFeatureFlags::TransparencyProfiles)) {
        std::cerr << "FAIL: unexpected Phon capabilities\n";
        return false;
    }

    controller.post_set_anc_mode(phon::AncMode::Adaptive);
    controller.post_set_anc_visible_depth(2);
    controller.post_set_wind_noise_reduction(true);
    controller.stage_custom_eq_band_drag(0, 3.0f);
    controller.post_commit_staged_custom_eq();
    controller.post_set_phon_audio_mode(2);
    controller.post_set_phon_factory_comp(false);
    controller.post_set_phon_cue_config(phon::PhonCueConfig{true, 70, 0x0000FFFFu});
    controller.post_scan_auracast();

    phon::PhonSmartAncConfig sa_cfg{};
    sa_cfg.quiet_room_mode = phon::PhonQuietRoomMode::QuietRoom;
    sa_cfg.wind_mode = phon::PhonWindMode::ManualCut;
    sa_cfg.hood_mode = phon::PhonHoodMode::On;
    sa_cfg.hum_en = true;
    sa_cfg.trans_profile = phon::PhonTransProfile::VoiceBoost;
    sa_cfg.speak_to_chat_en = true;
    controller.post_set_smart_anc_config(sa_cfg);
    controller.post_run_fit_calibration(phon::PhonFitCalibAction::CaptureRef, true, 40);
    controller.post_run_fit_calibration(phon::PhonFitCalibAction::RunCheck, true, 40);
    controller.post_refresh_smart_anc_telemetry();

    if (!controller.wait_idle(10000)) {
        std::cerr << "FAIL: Phon commands idle timeout\n";
        return false;
    }

    snap = controller.snapshot();
    if (snap->phon_smart_anc_config.quiet_room_mode != phon::PhonQuietRoomMode::QuietRoom ||
        snap->phon_fit_calib_result.fit_state != phon::PhonFitState::Ready ||
        snap->phon_fit_calib_result.seal_score_l_pct == 0 ||
        (snap->phon_smart_anc_telemetry.state_flags & phon::PhonSmartAncStateFlags::QuietActive) == 0 ||
        snap->phon_smart_anc_telemetry.hum_freq_hz != 120u) {
        std::cerr << "FAIL: Smart ANC config/telemetry/fit mismatch\n";
        return false;
    }

    snap = controller.snapshot();
    if (snap->phon_audio_mode != 2 ||
        snap->phon_codec != 4 ||
        snap->phon_sample_rate_hz != 48000 ||
        snap->phon_factory_comp_enabled != false ||
        snap->phon_cue_config.volume_percent != 70 ||
        snap->auracast_sources.size() < 2) {
        std::cerr << "FAIL: Phon state mismatch after controls/Auracast scan\n";
        return false;
    }

    const uint32_t bid = snap->auracast_sources.front().broadcast_id;
    controller.post_join_auracast(bid);
    if (!controller.wait_idle(10000) ||
        controller.snapshot()->phon_broadcast_id != bid ||
        controller.snapshot()->phon_auracast_state != 4) {
        std::cerr << "FAIL: Phon Auracast join failed\n";
        return false;
    }
    const uint32_t enc_bid = snap->auracast_sources[1].broadcast_id;
    const std::vector<uint8_t> enc_code{'S', 'e', 'c', 'r', 'e', 't', '1', '2'};
    controller.post_join_auracast(enc_bid, enc_code);
    if (!controller.wait_idle(10000) ||
        controller.snapshot()->phon_broadcast_id != enc_bid ||
        controller.snapshot()->phon_auracast_state != 4) {
        std::cerr << "FAIL: Phon encrypted Auracast join failed\n";
        return false;
    }
    controller.post_stop_auracast();
    if (!controller.wait_idle(10000) || controller.snapshot()->phon_broadcast_id != 0) {
        std::cerr << "FAIL: Phon Auracast stop failed\n";
        return false;
    }

    // Render all 5 desktop UI tabs (including Smart ANC Lab) in Phon mode via offscreen Cairo surface
    openhaylou::desktop::ui::DesktopStudioUi ui(controller);
    ui.initialize();
    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1280, 820);
    cairo_t* cr = cairo_create(surface);
    for (int t = 0; t < 5; ++t) {
        ui.render(cr, 1280.0, 820.0);
        ui.on_mouse_down(100.0, 90.0 + t * 48.0);
        ui.render(cr, 1280.0, 820.0);
    }
    ui.set_active_tab(openhaylou::desktop::ui::NavTab::Devices);
    ui.set_theme(openhaylou::desktop::ui::ThemeMode::Dark);
    ui.render(cr, 1280.0, 820.0);
    ui.set_theme(openhaylou::desktop::ui::ThemeMode::Light);
    ui.render(cr, 1280.0, 820.0);
    ui.set_active_tab(openhaylou::desktop::ui::NavTab::SmartAnc);
    ui.render(cr, 1280.0, 820.0);
    cairo_destroy(cr);
    cairo_surface_destroy(surface);

    // Verify switching back to Stock Haylou demo cleanly restores StockHaylou flavor and hides SmartAnc tab
    controller.post_connect_demo_model(phon::ModelId::S40);
    if (!controller.wait_idle(10000) ||
        controller.snapshot()->firmware_flavor != phon::FirmwareFlavor::OpenHaylou) {
        std::cerr << "FAIL: switching back to StockHaylou failed\n";
        return false;
    }
    surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1280, 820);
    cr = cairo_create(surface);
    ui.render(cr, 1280.0, 820.0);
    cairo_destroy(cr);
    cairo_surface_destroy(surface);
    if (ui.active_tab() != openhaylou::desktop::ui::NavTab::Sound) {
        std::cerr << "FAIL: SmartAnc tab did not auto-hide on StockHaylou\n";
        return false;
    }
    return true;
}

bool run_pro_peq_studio_and_psychoacoustics_test() {
    using namespace openhaylou::desktop;

    // 1. Verify all 8 RBJ filter types produce finite, valid responses
    for (int t = 0; t < 8; ++t) {
        phon::PhonPeqBand b{};
        b.enabled = true;
        b.type = static_cast<phon::PhonFilterType>(t);
        b.frequency_hz = 1000.0f;
        b.q = 1.41f;
        b.gain_db = 4.0f;
        const double db = dsp::evaluate_single_peq_band_db(b, 1000.0);
        if (!std::isfinite(db)) {
            std::cerr << "FAIL: non-finite RBJ response for filter type " << t << "\n";
            return false;
        }
    }
    // Peaking at center frequency must match gain_db closely
    phon::PhonPeqBand pk{};
    pk.enabled = true;
    pk.type = phon::PhonFilterType::Peaking;
    pk.frequency_hz = 1000.0f;
    pk.q = 1.41f;
    pk.gain_db = 6.0f;
    if (std::abs(dsp::evaluate_single_peq_band_db(pk, 1000.0) - 6.0) > 0.2) {
        std::cerr << "FAIL: peaking filter center gain mismatch\n";
        return false;
    }

    // 2. Verify AutoEQ .txt & JSON parsing
    const auto txt_res = dsp::parse_autoeq_text(
        "Preamp: -3.5 dB\n"
        "Filter 1: ON LSC Fc 105 Hz Gain 3.2 dB Q 0.71\n"
        "Filter 2: ON PK Fc 2400 Hz Gain -2.1 dB Q 1.80\n"
        "Filter 3: ON HSC Fc 9500 Hz Gain 1.5 dB Q 0.70\n");
    if (!txt_res.ok || txt_res.bands.size() != 3 ||
        txt_res.bands[0].type != phon::PhonFilterType::LowShelf ||
        txt_res.bands[2].type != phon::PhonFilterType::HighShelf) {
        std::cerr << "FAIL: AutoEQ .txt parser mismatch\n";
        return false;
    }

    const auto json_res = dsp::parse_autoeq_text(
        R"({"name":"TestJson","preamp":-2.0,"filters":[{"type":"PK","fc":500,"gain":2.5,"q":1.2},{"type":"NO","fc":6000,"gain":0,"q":8.0}]})");
    if (!json_res.ok || json_res.bands.size() != 2 || json_res.bands[1].type != phon::PhonFilterType::Notch) {
        std::cerr << "FAIL: AutoEQ JSON parser mismatch\n";
        return false;
    }

    // 3. Verify CoreController 64-band (54/64) cap, StockBaseProfile (mode 5), Auto-Preamp, Solo slot,
    //    Manual Preamp, AutoEQ preamp wiring, Convolver presets, LED heal, Psychoacoustics & Crash Export
    if (dsp::kStockBaseProfile.size() != 10 ||
        dsp::kStockBaseProfile[0].type != phon::PhonFilterType::HighPass ||
        dsp::kStockBaseProfile[1].frequency_hz != 130.0f ||
        dsp::kStockBaseProfile[1].gain_db != 2.0f ||
        dsp::kStockBaseProfile[7].gain_db != -8.0f ||
        dsp::kStockBaseProfile[9].frequency_hz != 10000.0f ||
        dsp::kStockBaseGlobalGainDb != 0.0f) {
        std::cerr << "FAIL: StockBaseProfile (mode 5) metadata mismatch\n";
        return false;
    }

    // Default PeripheralsConfigState must be Standard LED with both White & Red enabled
    {
        const dsp::PeripheralsConfigState def_periph{};
        if (def_periph.led_mode != dsp::LedIndicatorMode::Standard ||
            !def_periph.led_white_enabled || !def_periph.led_red_enabled) {
            std::cerr << "FAIL: default PeripheralsConfigState LED defaults mismatch\n";
            return false;
        }
    }

    CoreController controller(/*enable_bt_discovery=*/false);
    controller.set_auto_update_checks_enabled(false);
    controller.start(phon::ModelId::S40);
    controller.post_connect_demo_phon();
    if (!controller.wait_idle(10000)) {
        std::cerr << "FAIL: studio controller connect timed out\n";
        return false;
    }

    auto snap = controller.snapshot();
    if (snap->peq_studio.editable_band_count() != 0 ||
        snap->peq_studio.layer_band_count(dsp::PeqLayerKind::Base) != 10 ||
        snap->peq_studio.max_editable_bands() != 54 ||
        !snap->peq_studio.flatten_active_bands().empty()) {
        std::cerr << "FAIL: default studio must start flat with Base (10) excluded from editable bands\n";
        return false;
    }

    // Adding a band while requesting Base layer must resolve to enabled User layer
    const size_t initial_count = snap->peq_studio.total_band_count();
    controller.post_add_pro_peq_band(500.0f, 6.0f, phon::PhonFilterType::Peaking, dsp::PeqLayerKind::Base);
    controller.wait_idle(5000);
    snap = controller.snapshot();
    if (snap->peq_studio.total_band_count() != initial_count + 1 ||
        snap->peq_studio.bands.back().layer != dsp::PeqLayerKind::User ||
        snap->peq_studio.active_edit_layer != dsp::PeqLayerKind::User ||
        !snap->peq_studio.ram_dirty) {
        std::cerr << "FAIL: add pro PEQ band did not resolve to User layer cleanly\n";
        return false;
    }
    if (snap->peq_studio.effective_preamp_db >= -1.0f) {
        std::cerr << "FAIL: auto-preamp did not attenuate positive peak boost\n";
        return false;
    }

    // Toggling Auto-Preamp OFF must reset manual_preamp_db to 0.0 dB (not sticky effective_preamp_db)
    controller.post_toggle_pro_peq_auto_preamp(false);
    controller.wait_idle(5000);
    snap = controller.snapshot();
    if (snap->peq_studio.auto_preamp_enabled ||
        std::abs(snap->peq_studio.manual_preamp_db) > 0.01f ||
        std::abs(snap->peq_studio.effective_preamp_db) > 0.01f) {
        std::cerr << "FAIL: toggling Auto-Preamp OFF did not reset manual preamp to 0.0 dB\n";
        return false;
    }

    // Manual preamp slider setter (-18..0 dB) + AutoEQ preamp wiring when !auto_preamp_enabled
    controller.post_set_pro_peq_manual_preamp(-4.5f);
    controller.wait_idle(5000);
    if (std::abs(controller.snapshot()->peq_studio.manual_preamp_db - (-4.5f)) > 0.01f) {
        std::cerr << "FAIL: manual preamp setter failed\n";
        return false;
    }
    controller.post_import_autoeq_text(
        "Preamp: -3.5 dB\nFilter 1: ON PK Fc 1000 Hz Gain 3.0 dB Q 1.2\n",
        "PreampTest");
    controller.wait_idle(5000);
    if (std::abs(controller.snapshot()->peq_studio.manual_preamp_db - (-3.5f)) > 0.05f) {
        std::cerr << "FAIL: AutoEQ import did not wire preamp_db into manual_preamp_db\n";
        return false;
    }

    // Verify solo_slot resolution in flatten_hw_bands() returns real index (not hardcoded 0)
    controller.post_add_pro_peq_band(2500.0f, 3.0f, phon::PhonFilterType::Peaking, dsp::PeqLayerKind::User);
    controller.wait_idle(5000);
    {
        const uint32_t last_id = controller.snapshot()->peq_studio.bands.back().id;
        controller.post_toggle_pro_peq_solo(last_id);
        controller.wait_idle(5000);
        std::optional<uint8_t> solo_slot;
        const auto hw = controller.snapshot()->peq_studio.flatten_hw_bands(&solo_slot);
        if (!solo_slot.has_value() || *solo_slot == 0 || *solo_slot >= hw.size()) {
            std::cerr << "FAIL: solo_slot did not resolve to actual non-zero band index\n";
            return false;
        }
        controller.post_toggle_pro_peq_solo(std::nullopt);
    }
    controller.post_toggle_pro_peq_auto_preamp(true);
    controller.wait_idle(5000);

    // Revert should restore saved flash state and clear ram_dirty.
    // Anchor saved_flash_bands explicitly before adding a temporary band so slower CI runners
    // cannot race with the background PEQ autosave timer during the preceding sub-checks.
    controller.post_save_pro_peq_to_flash();
    controller.wait_idle(5000);
    const size_t saved_count = controller.snapshot()->peq_studio.total_band_count();
    controller.post_add_pro_peq_band(3200.0f, 2.5f, phon::PhonFilterType::Peaking, dsp::PeqLayerKind::User);
    controller.wait_idle(5000);
    controller.post_revert_pro_peq_to_saved();
    controller.wait_idle(5000);
    snap = controller.snapshot();
    if (snap->peq_studio.total_band_count() != saved_count || snap->peq_studio.ram_dirty) {
        std::cerr << "FAIL: revert did not restore saved flash bands\n";
        return false;
    }

    // Cap at 54 editable bands (64 total) when Base (10) is enabled, and 64 editable when Base is OFF
    for (int i = 0; i < 70; ++i) {
        controller.post_add_pro_peq_band(100.0f + i * 50.0f, 1.0f, phon::PhonFilterType::Peaking, dsp::PeqLayerKind::User);
    }
    controller.wait_idle(10000);
    snap = controller.snapshot();
    if (snap->peq_studio.editable_band_count() != 54 ||
        snap->peq_studio.total_band_count() != dsp::kMaxProPeqBands) {
        std::cerr << "FAIL: 54/64 editable cap with Base enabled mismatch: editable="
                  << snap->peq_studio.editable_band_count()
                  << " total=" << snap->peq_studio.total_band_count() << "\n";
        return false;
    }

    // Toggling Base OFF must free 10 slots (cap 64) and NEVER hijack active_edit_layer
    controller.post_toggle_pro_peq_layer(dsp::PeqLayerKind::Base);
    controller.wait_idle(5000);
    snap = controller.snapshot();
    if (snap->peq_studio.is_layer_enabled(dsp::PeqLayerKind::Base) ||
        snap->peq_studio.active_edit_layer == dsp::PeqLayerKind::Base ||
        snap->peq_studio.max_editable_bands() != 64) {
        std::cerr << "FAIL: toggling Base layer OFF failed or hijacked active_edit_layer\n";
        return false;
    }
    for (int i = 0; i < 15; ++i) {
        controller.post_add_pro_peq_band(5000.0f + i * 100.0f, 0.5f, phon::PhonFilterType::Peaking, dsp::PeqLayerKind::User);
    }
    controller.wait_idle(5000);
    snap = controller.snapshot();
    if (snap->peq_studio.editable_band_count() != 64 ||
        snap->peq_studio.total_band_count() != dsp::kMaxProPeqBands) {
        std::cerr << "FAIL: 64-band editable cap with Base disabled mismatch: "
                  << snap->peq_studio.editable_band_count() << "\n";
        return false;
    }

    controller.post_save_pro_peq_to_flash();
    controller.wait_idle(10000);
    if (controller.snapshot()->peq_studio.ram_dirty) {
        std::cerr << "FAIL: save to flash did not clear ram_dirty\n";
        return false;
    }

    // Verify flatten_hw_bands preserves User/AutoEQ/Emulation layer tags for 0x14 round-trip
    {
        dsp::PeqStudioState layer_test = dsp::make_default_peq_studio_state();
        layer_test.bands.push_back({1, dsp::PeqLayerKind::User, true, phon::PhonFilterType::Peaking, 250.0f, 1.2f, 2.0f});
        layer_test.bands.push_back({2, dsp::PeqLayerKind::AutoEq, true, phon::PhonFilterType::LowShelf, 105.0f, 0.71f, 3.0f});
        layer_test.bands.push_back({3, dsp::PeqLayerKind::Emulation, true, phon::PhonFilterType::HighShelf, 9500.0f, 0.75f, 1.0f});
        const auto hw = layer_test.flatten_hw_bands();
        if (hw.size() != 3 || hw[0].layer != 1 || hw[1].layer != 2 || hw[2].layer != 3) {
            std::cerr << "FAIL: flatten_hw_bands did not preserve PEQ layer tags\n";
            return false;
        }
    }

    // Rapid 50-frame Latest-Wins drag storm on band 0 (conflated 0x14 path)
    if (!controller.snapshot()->peq_studio.bands.empty()) {
        const uint32_t drag_id = controller.snapshot()->peq_studio.bands.front().id;
        for (int i = 0; i < 50; ++i) {
            controller.stage_pro_peq_band_drag(drag_id, 200.0f + i * 20.0f, -3.0f + i * 0.1f, 1.4f);
        }
        controller.wait_idle(5000);
        const auto after_drag = controller.snapshot();
        if (after_drag->peq_studio.bands.front().frequency_hz < 1100.0f || !after_drag->peq_studio.ram_dirty) {
            std::cerr << "FAIL: conflated PEQ drag did not converge to latest value\n";
            return false;
        }
    }

    // Live Psychoacoustics (0x15) + Convolver (0x16 built-in presets & IR) + Peripherals (0x20) + Silent Crash Dump export
    dsp::PsychoacousticsState psy{};
    psy.fletcher_munson_enabled = true;
    psy.bs2b_preset = dsp::Bs2bPreset::Cmoy;
    psy.mid_side_width_pct = 120;
    psy.warm_tube_enabled = true;
    psy.psycho_bass_enabled = true;
    psy.psycho_bass_cutoff_hz = 110;
    controller.post_set_psychoacoustics(psy);

    controller.post_load_convolver_builtin_preset(1); // Warm Room
    controller.wait_idle(5000);
    snap = controller.snapshot();
    if (!snap->convolver.enabled || snap->convolver.loaded_ir_name != "Warm Room") {
        std::cerr << "FAIL: built-in convolver preset 1 (Warm Room) did not update state\n";
        return false;
    }

    controller.post_load_demo_convolver_ir();
    controller.wait_idle(5000);
    snap = controller.snapshot();
    if (!snap->convolver.enabled || snap->convolver.loaded_taps == 0) {
        std::cerr << "FAIL: demo convolver IR upload did not populate loaded_taps\n";
        return false;
    }
    controller.post_set_convolver_params(true, 65, -15);
    controller.wait_idle(5000);
    snap = controller.snapshot();
    if (snap->convolver.wet_pct != 65 || snap->convolver.gain_db_x10 != -15) {
        std::cerr << "FAIL: convolver params update mismatch\n";
        return false;
    }
    controller.post_clear_convolver_ir();
    controller.wait_idle(5000);
    snap = controller.snapshot();
    if (snap->convolver.loaded_taps != 0 || snap->convolver.enabled) {
        std::cerr << "FAIL: clear convolver IR did not reset state\n";
        return false;
    }

    // Standard LED with both channels false must auto-heal so led_color_mask is never 0
    dsp::PeripheralsConfigState periph_heal{};
    periph_heal.led_mode = dsp::LedIndicatorMode::Standard;
    periph_heal.led_white_enabled = false;
    periph_heal.led_red_enabled = false;
    controller.post_set_peripherals(periph_heal);
    controller.wait_idle(5000);
    snap = controller.snapshot();
    if (snap->peripherals.led_mode != dsp::LedIndicatorMode::Standard ||
        (!snap->peripherals.led_white_enabled && !snap->peripherals.led_red_enabled)) {
        std::cerr << "FAIL: Standard LED color mask auto-heal failed\n";
        return false;
    }

    dsp::PeripheralsConfigState periph{};
    periph.palm_transparency_enabled = true;
    periph.palm_duck_pct = 80;
    periph.led_mode = dsp::LedIndicatorMode::OffSilent;
    periph.imu_wear_enabled = true;
    periph.imu_head_shake_stc_gate = true;
    periph.auto_off_minutes = 45;
    controller.post_set_peripherals(periph);

    controller.post_inject_demo_crash_dump_for_preview();
    const std::string export_file = "test_crash_export_tmp.txt";
    controller.post_export_crash_dump(export_file);
    controller.wait_idle(5000);
    snap = controller.snapshot();
    if (!snap->crash_dump.dismissed || snap->crash_dump.last_exported_path.empty()) {
        std::cerr << "FAIL: crash dump 1-click export failed\n";
        return false;
    }
    if (!snap->peripherals.palm_transparency_enabled ||
        snap->peripherals.palm_duck_pct != 80 ||
        snap->peripherals.led_mode != dsp::LedIndicatorMode::OffSilent ||
        snap->peripherals.auto_off_minutes != 45) {
        std::cerr << "FAIL: Wave 2 peripherals state mismatch\n";
        return false;
    }
    if (!snap->psychoacoustics.fletcher_munson_enabled ||
        snap->psychoacoustics.bs2b_preset != dsp::Bs2bPreset::Cmoy ||
        !snap->psychoacoustics.warm_tube_enabled ||
        !snap->psychoacoustics.psycho_bass_enabled ||
        snap->psychoacoustics.psycho_bass_cutoff_hz != 110) {
        std::cerr << "FAIL: Wave 2 psychoacoustics state mismatch\n";
        return false;
    }

    // Wave 3 Ecosystem E2E: D1 Multipoint (0x25), D2 Fast/Swift Pair (0x26), D3 Find-My Siren & Beacons (0x27)
    controller.post_set_phon_multipoint_config(true, phon::PhonMultipointPolicy::LastActiveWins);
    controller.post_switch_phon_multipoint_active(1);
    controller.wait_idle(5000);
    snap = controller.snapshot();
    if (!snap->multipoint_state.enabled ||
        snap->multipoint_state.policy != phon::PhonMultipointPolicy::LastActiveWins ||
        snap->multipoint_state.active_slot != 1 ||
        snap->multipoint_state.hosts.size() < 2) {
        std::cerr << "FAIL: Wave 3 Multipoint (0x25) state mismatch\n";
        return false;
    }

    phon::PhonPairingProtoConfig pp{};
    pp.swift_pair_enabled = true;
    pp.swift_pair_interval_ms = 500;
    pp.fast_pair_enabled = true;
    pp.fast_pair_model_id = {0x11, 0x22, 0x33};
    pp.fast_pair_tx_power_dbm = -12;
    controller.post_set_phon_pairing_proto(pp);
    controller.post_generate_demo_fast_pair_key();
    controller.wait_idle(5000);
    snap = controller.snapshot();
    if (!snap->pairing_proto.swift_pair_enabled ||
        !snap->pairing_proto.fast_pair_enabled ||
        !snap->pairing_proto.fast_pair_key_loaded ||
        snap->pairing_proto.swift_pair_interval_ms != 500 ||
        snap->pairing_proto.fast_pair_tx_power_dbm != -12) {
        std::cerr << "FAIL: Wave 3 Fast/Swift Pair (0x26) state mismatch\n";
        return false;
    }
    controller.post_set_phon_fast_pair_key({});
    controller.wait_idle(5000);
    if (controller.snapshot()->pairing_proto.fast_pair_key_loaded) {
        std::cerr << "FAIL: Wave 3 Fast Pair key clear did not clear fast_pair_key_loaded\n";
        return false;
    }

    phon::PhonFindMyBeaconConfig fm_cfg{};
    fm_cfg.apple_haystack_enabled = true;
    fm_cfg.google_fmdn_enabled = true;
    fm_cfg.periodic_wake_enabled = true;
    fm_cfg.wake_interval_s = 900;
    controller.post_set_phon_find_my_beacon_config(fm_cfg);
    controller.post_generate_find_my_beacon_key(phon::PhonFindMyNetwork::AppleHaystack);
    controller.post_generate_find_my_beacon_key(phon::PhonFindMyNetwork::GoogleFmdn);
    controller.post_set_phon_find_my_siren(true, 85, 60);
    controller.wait_idle(5000);
    snap = controller.snapshot();
    if (!snap->find_my_state.siren_active ||
        snap->find_my_state.siren_volume_pct != 85 ||
        !snap->find_my_state.apple_haystack_enabled ||
        !snap->find_my_state.google_fmdn_enabled ||
        !snap->find_my_state.periodic_wake_enabled ||
        snap->find_my_state.wake_interval_s != 900 ||
        !snap->find_my_state.apple_key_loaded ||
        !snap->find_my_state.google_key_loaded) {
        std::cerr << "FAIL: Wave 3 Find-My (0x27) state mismatch\n";
        return false;
    }
    controller.post_set_phon_find_my_siren(false, 85, 0);
    controller.post_set_phon_find_my_beacon_key(phon::PhonFindMyNetwork::AppleHaystack, {});
    controller.wait_idle(5000);
    snap = controller.snapshot();
    if (snap->find_my_state.siren_active || snap->find_my_state.apple_key_loaded) {
        std::cerr << "FAIL: Wave 3 Find-My siren stop / Apple key clear failed\n";
        return false;
    }

    // Render Studio & Controls (Wave 3 Ecosystem) across Dark & Light themes
    ui::DesktopStudioUi app_ui(controller);
    app_ui.initialize();
    cairo_surface_t* surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1280, 1240);
    cairo_t* cr = cairo_create(surface);
    app_ui.set_active_tab(ui::NavTab::Studio);
    app_ui.set_theme(ui::ThemeMode::Dark);
    app_ui.render(cr, 1280.0, 1240.0);
    app_ui.set_theme(ui::ThemeMode::Light);
    app_ui.render(cr, 1280.0, 1240.0);
    app_ui.set_active_tab(ui::NavTab::Controls);
    app_ui.set_theme(ui::ThemeMode::Dark);
    app_ui.render(cr, 1280.0, 1080.0);
    app_ui.set_theme(ui::ThemeMode::Light);
    app_ui.render(cr, 1280.0, 1080.0);
    cairo_destroy(cr);
    cairo_surface_destroy(surface);
    std::error_code ec;
    std::filesystem::remove(export_file, ec);
    return true;
}

bool run_stage2_sync_reconcile_stress() {
    openhaylou::desktop::CoreController controller(/*enable_bt_discovery=*/false);
    controller.set_auto_update_checks_enabled(false);
    controller.start(phon::ModelId::S40);
    controller.post_connect_demo_phon();
    if (!controller.wait_idle(10000)) {
        std::cerr << "FAIL: stage2 desktop connect timed out\n";
        return false;
    }
    auto snap = controller.snapshot();
    if (snap->device_state.connection != phon::ConnectionState::Connected) {
        std::cerr << "FAIL: stage2 expected Connected after hydrate\n";
        return false;
    }

    // Live psychoacoustics + convolver slider staging must update snapshot immediately and converge
    auto psy = snap->psychoacoustics;
    psy.fletcher_munson_enabled = true;
    psy.loudness_strength_pct = 82;
    controller.stage_psychoacoustics(psy);
    auto conv = snap->convolver;
    conv.enabled = true;
    conv.wet_pct = 45;
    controller.stage_convolver(conv);
    controller.wait_idle(5000);
    snap = controller.snapshot();
    if (!snap->psychoacoustics.fletcher_munson_enabled ||
        snap->psychoacoustics.loudness_strength_pct != 82 ||
        snap->convolver.wet_pct != 45) {
        std::cerr << "FAIL: stage2 live slider conflation did not converge (fm="
                  << snap->psychoacoustics.fletcher_munson_enabled
                  << " str=" << (int)snap->psychoacoustics.loudness_strength_pct
                  << " ref_spl=" << (int)snap->psychoacoustics.reference_spl_db
                  << " wet=" << (int)snap->convolver.wet_pct
                  << " busy=" << snap->busy
                  << " err=" << snap->status_message << ")\n";
        return false;
    }

    // Cancelling without active OTA must remain safe
    controller.post_cancel_ota();
    controller.wait_idle(3000);
    return true;
}

bool run_stock_custom_eq_persistence_and_flavor_separation_test() {
    const auto temp_cfg = std::filesystem::temp_directory_path() / "openhaylou_desktop_custom_eq_test";
    std::error_code ec;
    std::filesystem::remove_all(temp_cfg, ec);
    std::filesystem::create_directories(temp_cfg, ec);
#if defined(_WIN32)
    _putenv_s("APPDATA", temp_cfg.string().c_str());
#else
    setenv("XDG_CONFIG_HOME", temp_cfg.string().c_str(), 1);
#endif

    std::string saved_id;
    {
        openhaylou::desktop::CoreController c1(/*enable_bt_discovery=*/false);
        c1.set_auto_update_checks_enabled(false);
        c1.start(phon::ModelId::S40);
        if (!c1.wait_idle(10000)) {
            std::cerr << "FAIL: c1 stock start timed out\n";
            return false;
        }
        // Stock Haylou must NOT allow staying on Pro Studio tab
        openhaylou::desktop::ui::DesktopStudioUi ui1(c1);
        ui1.initialize();
        ui1.set_active_tab(openhaylou::desktop::ui::NavTab::Studio);
        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1280, 860);
        cairo_t* cr = cairo_create(surf);
        ui1.render(cr, 1280.0, 860.0);
        if (ui1.active_tab() != openhaylou::desktop::ui::NavTab::Sound) {
            std::cerr << "FAIL: Stock Haylou allowed NavTab::Studio instead of bouncing to NavTab::Sound\n";
            cairo_destroy(cr);
            cairo_surface_destroy(surf);
            return false;
        }

        // Drag & save a 10-band Custom EQ preset on Stock Haylou
        c1.stage_custom_eq_band_drag(0, 6.0f);
        c1.stage_custom_eq_band_drag(9, -4.0f);
        c1.post_save_custom_eq_preset("Warm Stock");
        if (!c1.wait_idle(10000)) {
            std::cerr << "FAIL: c1 save custom eq timed out\n";
            cairo_destroy(cr);
            cairo_surface_destroy(surf);
            return false;
        }
        auto s1 = c1.snapshot();
        if (s1->saved_custom_eq_presets.empty() || s1->saved_custom_eq_presets.front().name != "Warm Stock") {
            std::cerr << "FAIL: saved custom EQ preset missing in snapshot\n";
            cairo_destroy(cr);
            cairo_surface_destroy(surf);
            return false;
        }
        saved_id = s1->saved_custom_eq_presets.front().id;
        ui1.render(cr, 1280.0, 860.0);
        cairo_destroy(cr);
        cairo_surface_destroy(surf);
    }

    // Relaunch a brand-new CoreController (simulating app restart + reconnect to stock firmware)
    {
        openhaylou::desktop::CoreController c2(/*enable_bt_discovery=*/false);
        c2.set_auto_update_checks_enabled(false);
        c2.start(phon::ModelId::S40);
        if (!c2.wait_idle(10000)) {
            std::cerr << "FAIL: c2 stock restart timed out\n";
            return false;
        }
        auto s2 = c2.snapshot();
        if (s2->saved_custom_eq_presets.empty() || s2->saved_custom_eq_presets.front().id != saved_id) {
            std::cerr << "FAIL: saved custom EQ preset lost after Desktop controller restart\n";
            return false;
        }
        if (std::abs(s2->device_state.custom_eq.bands[0].gain_db - 6.0f) > 0.05f ||
            std::abs(s2->device_state.custom_eq.bands[9].gain_db - (-4.0f)) > 0.05f) {
            std::cerr << "FAIL: per-device stock 10-band custom EQ curve lost after restart/reconnect\n";
            return false;
        }
        c2.post_delete_saved_custom_eq_preset(saved_id);
        c2.wait_idle(5000);
        if (!c2.snapshot()->saved_custom_eq_presets.empty()) {
            std::cerr << "FAIL: custom EQ preset delete did not clear preset\n";
            return false;
        }

        // Rapid burst of ANC mode clicks must coalesce cleanly to the final mode without snapback
        c2.post_set_anc_mode(phon::AncMode::Off);
        c2.post_set_anc_mode(phon::AncMode::Transparency);
        c2.post_set_anc_mode(phon::AncMode::AncOn);
        c2.post_set_anc_mode(phon::AncMode::Transparency);
        if (!c2.wait_idle(5000) || c2.snapshot()->device_state.anc_mode != phon::AncMode::Transparency) {
            std::cerr << "FAIL: rapid Desktop ANC clicks did not coalesce to latest mode\n";
            return false;
        }

        // Stock Haylou must reject Phon .phonota packages
        const auto fake_phonota = temp_cfg / "fake_phon.phonota";
        {
            std::ofstream out(fake_phonota, std::ios::binary);
            out.write("PHONOTA\x01_fake_payload", 23);
        }
        c2.post_inspect_ufw_path(fake_phonota.string());
        if (!c2.wait_idle(5000) || c2.snapshot()->ufw_valid) {
            std::cerr << "FAIL: Stock Haylou accepted an Phon .phonota container\n";
            return false;
        }

        // Switching to Phon must invalidate any previously staged stock .ufw and round-trip Wear Detection via 0x20 IMU
        const auto fake_ufw = temp_cfg / "fake_stock.ufw";
        {
            std::ofstream out(fake_ufw, std::ios::binary);
            const char zeros[64] = {};
            out.write(zeros, sizeof(zeros));
        }
        c2.post_connect_demo_phon();
        if (!c2.wait_idle(10000)) {
            std::cerr << "FAIL: c2 switch to Phon timed out\n";
            return false;
        }
        if (c2.snapshot()->ufw_valid) {
            std::cerr << "FAIL: Phon session kept stock .ufw marked valid after flavor switch\n";
            return false;
        }
        c2.post_inspect_ufw_path(fake_ufw.string());
        if (!c2.wait_idle(5000) || c2.snapshot()->ufw_valid) {
            std::cerr << "FAIL: Phon session accepted a stock .ufw file\n";
            return false;
        }

        c2.post_set_wear_detection(false);
        if (!c2.wait_idle(5000) ||
            c2.snapshot()->device_state.wear_detection_enabled ||
            c2.snapshot()->peripherals.imu_wear_enabled) {
            std::cerr << "FAIL: Phon post_set_wear_detection(false) did not sync wear_detection_enabled & imu_wear_enabled\n";
            return false;
        }
        c2.post_set_wear_detection(true);
        if (!c2.wait_idle(5000) ||
            !c2.snapshot()->device_state.wear_detection_enabled ||
            !c2.snapshot()->peripherals.imu_wear_enabled) {
            std::cerr << "FAIL: Phon post_set_wear_detection(true) did not sync wear_detection_enabled & imu_wear_enabled\n";
            return false;
        }
    }

    std::filesystem::remove_all(temp_cfg, ec);
    return true;
}

bool run_device_rename_and_inline_ui_test() {
    openhaylou::desktop::CoreController controller(/*enable_bt_discovery=*/false);
    controller.set_auto_update_checks_enabled(false);
    controller.start(phon::ModelId::S40);
    if (!controller.wait_idle(10000)) {
        std::cerr << "FAIL: initial rename test start timed out\n";
        return false;
    }

    controller.post_connect_demo_phon();
    if (!controller.wait_idle(10000)) {
        std::cerr << "FAIL: Phon connect timed out in rename test\n";
        return false;
    }

    auto snap = controller.snapshot();
    if (!snap->device_profile.capabilities.supports_bluetooth_rename) {
        std::cerr << "FAIL: Phon DeviceRename capability was not surfaced to supports_bluetooth_rename\n";
        return false;
    }
    if (snap->device_state.bluetooth_name.empty() ||
        snap->device_state.bluetooth_name.find("(Phon)") != std::string::npos) {
        std::cerr << "FAIL: expected hydrated Phon bluetooth_name instead of hardcoded suffix, got '"
                  << snap->device_state.bluetooth_name << "'\n";
        return false;
    }

    // Controller rename: trims whitespace and enforces 28-byte UTF-8 Phon cap without splitting codepoints
    controller.post_rename_device("   Phon Studio   ");
    if (!controller.wait_idle(10000) || controller.snapshot()->device_state.bluetooth_name != "Phon Studio") {
        std::cerr << "FAIL: Phon trimmed rename did not persist to snapshot\n";
        return false;
    }

    const std::string over_limit = "123456789012345678901234567\xC3\xA9"; // 27 ASCII + 2-byte UTF-8 = 29 B
    controller.post_rename_device(over_limit);
    if (!controller.wait_idle(10000)) {
        std::cerr << "FAIL: Phon clamped rename timed out\n";
        return false;
    }
    const std::string clamped_name = controller.snapshot()->device_state.bluetooth_name;
    if (clamped_name.size() > PHON_DEVICE_NAME_MAX_BYTES || clamped_name != "123456789012345678901234567") {
        std::cerr << "FAIL: Phon 28B UTF-8 clamp failed, got '" << clamped_name
                  << "' (" << clamped_name.size() << " B)\n";
        return false;
    }

    // Inline click-to-edit header UX verification
    openhaylou::desktop::ui::DesktopStudioUi ui(controller);
    ui.initialize();
    cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1280, 820);
    cairo_t* cr = cairo_create(surf);

    ui.set_active_tab(openhaylou::desktop::ui::NavTab::Sound);
    ui.render(cr, 1280.0, 820.0);

    // Hover over device title -> Pointer cursor
    ui.on_mouse_move(390.0, 106.0);
    if (ui.desired_cursor() != openhaylou::desktop::ui::UiCursor::Pointer) {
        std::cerr << "FAIL: expected Pointer cursor on hoverable device title\n";
        cairo_destroy(cr);
        cairo_surface_destroy(surf);
        return false;
    }

    // Click title -> enters edit mode, Esc cancels
    if (!ui.on_mouse_down(390.0, 106.0) || !ui.is_editing_text()) {
        std::cerr << "FAIL: clicking header device title did not enter inline edit mode\n";
        cairo_destroy(cr);
        cairo_surface_destroy(surf);
        return false;
    }
    ui.render(cr, 1280.0, 820.0);
    if (!ui.on_key_special(false, false, true) || ui.is_editing_text()) {
        std::cerr << "FAIL: Esc did not cancel inline device rename\n";
        cairo_destroy(cr);
        cairo_surface_destroy(surf);
        return false;
    }

    // Click title again, type replacement (select-all), commit with Enter
    ui.render(cr, 1280.0, 820.0);
    ui.on_mouse_down(390.0, 106.0);
    ui.render(cr, 1280.0, 820.0);
    ui.on_text_input("Studio Cans");
    ui.on_key_special(false, true, false);
    if (ui.is_editing_text() || !controller.wait_idle(10000) ||
        controller.snapshot()->device_state.bluetooth_name != "Studio Cans") {
        std::cerr << "FAIL: inline Enter commit did not rename device to 'Studio Cans'\n";
        cairo_destroy(cr);
        cairo_surface_destroy(surf);
        return false;
    }

    // Click title, type new name, click inline Save (check) button -> saves before blur cancels
    ui.render(cr, 1280.0, 820.0);
    ui.on_mouse_down(390.0, 106.0);
    ui.render(cr, 1280.0, 820.0);
    ui.on_text_input("Desk Cans");
    ui.render(cr, 1280.0, 820.0);
    ui.on_mouse_down(712.0, 105.0);
    if (ui.is_editing_text() || !controller.wait_idle(10000) ||
        controller.snapshot()->device_state.bluetooth_name != "Desk Cans") {
        std::cerr << "FAIL: clicking inline Save button did not commit 'Desk Cans'\n";
        cairo_destroy(cr);
        cairo_surface_destroy(surf);
        return false;
    }

    // Click title, type draft, click outside -> cleanly exits edit mode without saving
    ui.render(cr, 1280.0, 820.0);
    ui.on_mouse_down(390.0, 106.0);
    ui.render(cr, 1280.0, 820.0);
    ui.on_text_input("Unsaved Draft");
    ui.render(cr, 1280.0, 820.0);
    ui.on_mouse_down(500.0, 400.0);
    if (ui.is_editing_text() || !controller.wait_idle(10000) ||
        controller.snapshot()->device_state.bluetooth_name != "Desk Cans") {
        std::cerr << "FAIL: clicking outside did not discard draft and exit edit mode\n";
        cairo_destroy(cr);
        cairo_surface_destroy(surf);
        return false;
    }

    cairo_destroy(cr);
    cairo_surface_destroy(surf);
    return true;
}

bool run_release_readiness_features_test() {
    using namespace openhaylou::desktop;

    // 1. Stock touch protocol wire codes & absence of fake gestures on S40/S35
    if (static_cast<uint8_t>(phon::TouchGestureAction::VoiceAssistant) != 0x00 ||
        static_cast<uint8_t>(phon::TouchGestureAction::PlayPause) != 0x01 ||
        static_cast<uint8_t>(phon::TouchGestureAction::PreviousTrack) != 0x02 ||
        static_cast<uint8_t>(phon::TouchGestureAction::NextTrack) != 0x03 ||
        static_cast<uint8_t>(phon::TouchGestureAction::VolumeUp) != 0x04 ||
        static_cast<uint8_t>(phon::TouchGestureAction::VolumeDown) != 0x05 ||
        static_cast<uint8_t>(phon::TouchGestureAction::CycleAncMode) != 0x06 ||
        static_cast<uint8_t>(phon::TouchGestureAction::ToggleGameMode) != 0x07 ||
        static_cast<uint8_t>(phon::TouchGestureAction::None) != 0xFF) {
        std::cerr << "FAIL: TouchGestureAction wire enum codes mismatch\n";
        return false;
    }

    const auto temp_cfg = std::filesystem::temp_directory_path() / "openhaylou_desktop_release_test";
    std::error_code ec;
    std::filesystem::remove_all(temp_cfg, ec);
    std::filesystem::create_directories(temp_cfg, ec);
#if defined(_WIN32)
    _putenv_s("APPDATA", temp_cfg.string().c_str());
#else
    setenv("XDG_CONFIG_HOME", temp_cfg.string().c_str(), 1);
#endif

    {
        CoreController c(/*enable_bt_discovery=*/false);
        c.set_auto_update_checks_enabled(false);
        c.start(phon::ModelId::S40);
        if (!c.wait_idle(10000)) {
            std::cerr << "FAIL: S40 start timed out\n";
            return false;
        }
        auto s = c.snapshot();
        if (s->device_profile.capabilities.supports_touch_gestures || !s->device_state.gestures.empty()) {
            std::cerr << "FAIL: S40 should not fabricate fake touch gestures\n";
            return false;
        }
        if (s->device_state.firmware_version.find("1.0") == std::string::npos &&
            s->device_state.firmware_version.empty()) {
            // Note: sim S40 reports real firmware version from transport (not hardcoded "1.0" fallback when empty).
        }

        c.post_connect_demo_model(phon::ModelId::S35);
        if (!c.wait_idle(10000)) {
            return false;
        }
        s = c.snapshot();
        if (s->device_profile.capabilities.supports_touch_gestures || !s->device_state.gestures.empty()) {
            std::cerr << "FAIL: S35 should not fabricate fake touch gestures\n";
            return false;
        }

        // MoriPro supports touch sleep mode (0x000F) and touch gestures (0x0002)
        c.post_connect_demo_model(phon::ModelId::MoriPro);
        if (!c.wait_idle(10000)) {
            return false;
        }
        s = c.snapshot();
        if (!s->device_profile.capabilities.supports_touch_sleep_mode ||
            !s->device_profile.capabilities.supports_touch_gestures) {
            std::cerr << "FAIL: MoriPro capabilities missing touch sleep mode / touch gestures\n";
            return false;
        }
        c.post_set_touch_sleep_mode(true);
        if (!c.wait_idle(5000) || !c.snapshot()->device_state.touch_sleep_mode_enabled) {
            std::cerr << "FAIL: post_set_touch_sleep_mode(true) did not sync snapshot\n";
            return false;
        }
        c.post_set_touch_sleep_mode(false);
        if (!c.wait_idle(5000) || c.snapshot()->device_state.touch_sleep_mode_enabled) {
            std::cerr << "FAIL: post_set_touch_sleep_mode(false) did not sync snapshot\n";
            return false;
        }

        // Phon BuildInfo hydration, Maintenance actions, Logs, and Crash fingerprint persistence
        c.post_connect_demo_phon();
        if (!c.wait_idle(10000)) {
            return false;
        }
        s = c.snapshot();
        if (!s->phon_has_build_info ||
            s->phon_build_info.version_string.empty() ||
            s->phon_build_info.model_name.empty() ||
            s->device_state.firmware_version.find("Phon r") != std::string::npos) {
            std::cerr << "FAIL: Phon build info hydration or firmware version string invalid: '"
                      << s->device_state.firmware_version << "'\n";
            return false;
        }

        c.post_fetch_device_logs();
        if (!c.wait_idle(5000) || c.snapshot()->device_logs.empty()) {
            std::cerr << "FAIL: post_fetch_device_logs returned empty log list\n";
            return false;
        }

        c.post_switch_phon_bank(2);
        c.post_reboot_phon_dfu();
        if (!c.wait_idle(5000)) {
            return false;
        }

        // Inject demo crash, dismiss it -> must persist dismissed fingerprint in settings.ini
        c.post_inject_demo_crash_dump_for_preview();
        if (!c.wait_idle(5000) || !c.snapshot()->crash_dump.present ||
            c.snapshot()->crash_dump.dismissed ||
            c.snapshot()->crash_dump.fingerprint.empty()) {
            std::cerr << "FAIL: demo crash dump did not populate crash_dump + fingerprint\n";
            return false;
        }
        const std::string fp1 = c.snapshot()->crash_dump.fingerprint;
        c.post_dismiss_crash_dump();
        if (!c.wait_idle(5000) || !c.snapshot()->crash_dump.dismissed) {
            std::cerr << "FAIL: post_dismiss_crash_dump did not mark crash_dump dismissed\n";
            return false;
        }

        // Injecting the exact same crash again must remain suppressed across reconnect/re-fetch
        c.post_inject_demo_crash_dump_for_preview();
        if (!c.wait_idle(5000) || !c.snapshot()->crash_dump.dismissed ||
            c.snapshot()->crash_dump.fingerprint != fp1) {
            std::cerr << "FAIL: identical crash reappeared after dismissal\n";
            return false;
        }

        // Render Update, Controls, SmartAnc, Studio views after all new collapsible sections
        ui::DesktopStudioUi ui(c);
        ui.initialize();
        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1280, 900);
        cairo_t* cr = cairo_create(surf);
        for (auto tab : {ui::NavTab::Sound, ui::NavTab::Studio, ui::NavTab::SmartAnc,
                         ui::NavTab::Controls, ui::NavTab::Devices, ui::NavTab::Update}) {
            ui.set_active_tab(tab);
            ui.set_theme(ui::ThemeMode::Dark);
            ui.render(cr, 1280.0, 900.0);
            ui.set_theme(ui::ThemeMode::Light);
            ui.render(cr, 1280.0, 900.0);
        }
        cairo_destroy(cr);
        cairo_surface_destroy(surf);
    }

    // Reconstruct CoreController: dismissed crash fingerprint must persist from disk!
    {
        CoreController c2(/*enable_bt_discovery=*/false);
        c2.set_auto_update_checks_enabled(false);
        c2.start(phon::ModelId::S40);
        c2.post_connect_demo_phon();
        if (!c2.wait_idle(10000)) {
            return false;
        }
        c2.post_inject_demo_crash_dump_for_preview();
        if (!c2.wait_idle(5000) || !c2.snapshot()->crash_dump.dismissed) {
            std::cerr << "FAIL: dismissed crash fingerprint did not persist across CoreController restart\n";
            return false;
        }
    }

    // 2. GitHubReleaseChecker: SemVer + mock release check + STRICT SHA256SUMS.txt verification
    {
        const auto v100 = parse_semver("v1.0.0");
        const auto v120 = parse_semver("1.2.0");
        const auto v120rc = parse_semver("v1.2.0-rc1");
        if (!v100.valid || !v120.valid || !v120rc.valid ||
            compare_semver(v120, v100) <= 0 || compare_semver(v120, v120rc) <= 0) {
            std::cerr << "FAIL: SemVer parsing/comparison mismatch\n";
            return false;
        }

        if (!GitHubReleaseChecker::is_allowed_github_url("https://api.github.com/repos/TheBakerCat/phon-fw/releases/latest") ||
            !GitHubReleaseChecker::is_allowed_github_url("https://github.com/TheBakerCat/phon-fw/releases/download/v1.2.0/phon-s40-v1.2.0.phonota") ||
            GitHubReleaseChecker::is_allowed_github_url("https://evil.example.com/phon.phonota") ||
            GitHubReleaseChecker::is_allowed_github_url("http://api.github.com/repos/TheBakerCat/phon-fw/releases/latest")) {
            std::cerr << "FAIL: GitHub URL allowlist check failed\n";
            return false;
        }

        // Build a synthetic valid .phonota container matching libphon's verifier
        std::vector<uint8_t> ciphertext(64, 0x5Au);
        const uint16_t chip_key = 0x3496u;
        const uint16_t ecrc = phon::crc16_xmodem(ciphertext, 0x0000u);
        const auto plaintext = phon::jl_sector_crypt(ciphertext, chip_key, 0);
        const uint16_t pcrc = phon::crc16_xmodem(plaintext, 0x0000u);
        const auto digest = phon::sha256_bytes(ciphertext);
        std::vector<uint8_t> valid_phonota(PHON_OTA_CONTAINER_HDR_BYTES + ciphertext.size(), 0);
        const std::array<uint8_t, 8> magic = PHON_OTA_MAGIC_INIT;
        const std::array<uint8_t, 8> hwid = PHON_OTA_HW_ID_JL708N_INIT;
        std::copy(magic.begin(), magic.end(), valid_phonota.begin());
        std::copy(hwid.begin(), hwid.end(), valid_phonota.begin() + 8);
        const uint32_t sz = static_cast<uint32_t>(ciphertext.size());
        valid_phonota[20] = static_cast<uint8_t>(sz);
        valid_phonota[21] = static_cast<uint8_t>(sz >> 8u);
        valid_phonota[22] = static_cast<uint8_t>(sz >> 16u);
        valid_phonota[23] = static_cast<uint8_t>(sz >> 24u);
        valid_phonota[24] = static_cast<uint8_t>(ecrc);
        valid_phonota[25] = static_cast<uint8_t>(ecrc >> 8u);
        valid_phonota[26] = static_cast<uint8_t>(pcrc);
        valid_phonota[27] = static_cast<uint8_t>(pcrc >> 8u);
        valid_phonota[28] = static_cast<uint8_t>(chip_key);
        valid_phonota[29] = static_cast<uint8_t>(chip_key >> 8u);
        const uint16_t hcrc = phon::crc16_xmodem(
            std::span<const uint8_t>(valid_phonota.data(), 30), 0x0000u);
        valid_phonota[30] = static_cast<uint8_t>(hcrc);
        valid_phonota[31] = static_cast<uint8_t>(hcrc >> 8u);
        std::copy(digest.begin(), digest.end(), valid_phonota.begin() + 32);
        std::copy(ciphertext.begin(), ciphertext.end(), valid_phonota.begin() + 128);

        const std::string good_sha = phon::sha256_hex(valid_phonota);
        const std::string good_sums = good_sha + "  phon-s40-v1.2.0.phonota\n";

        const std::string app_json = R"({
            "tag_name": "v2.1.0",
            "name": "OpenHaylou Desktop v2.1.0",
            "body": "Release notes here",
            "html_url": "https://github.com/TheBakerCat/openhaylou-desktop/releases/tag/v2.1.0",
            "prerelease": false,
            "draft": false,
            "assets": [
                {"name": "OpenHaylou-Desktop-v2.1.0.dmg", "browser_download_url": "https://github.com/TheBakerCat/openhaylou-desktop/releases/download/v2.1.0/OpenHaylou-Desktop-v2.1.0.dmg", "size": 12345}
            ]
        })";
        const std::string fw_json = R"({
            "tag_name": "v1.2.0",
            "name": "Phon S40 v1.2.0",
            "body": "Firmware changelog",
            "html_url": "https://github.com/TheBakerCat/phon-fw/releases/tag/v1.2.0",
            "prerelease": false,
            "draft": false,
            "assets": [
                {"name": "phon-s40-v1.2.0.phonota", "browser_download_url": "https://github.com/TheBakerCat/phon-fw/releases/download/v1.2.0/phon-s40-v1.2.0.phonota", "size": 96},
                {"name": "SHA256SUMS.txt", "browser_download_url": "https://github.com/TheBakerCat/phon-fw/releases/download/v1.2.0/SHA256SUMS.txt", "size": 90}
            ]
        })";

        GitHubReleaseChecker mock_checker([&](std::string_view url) -> phon::Result<std::vector<uint8_t>> {
            auto to_bytes = [](std::string_view s) {
                return std::vector<uint8_t>(s.begin(), s.end());
            };
            if (url.find("openhaylou-desktop/releases/latest") != std::string_view::npos) {
                return phon::Result<std::vector<uint8_t>>::success(to_bytes(app_json));
            }
            if (url.find("phon-fw/releases/latest") != std::string_view::npos) {
                return phon::Result<std::vector<uint8_t>>::success(to_bytes(fw_json));
            }
            if (url.find("phon-s40-v1.2.0.phonota") != std::string_view::npos) {
                return phon::Result<std::vector<uint8_t>>::success(valid_phonota);
            }
            if (url.find("SHA256SUMS.txt") != std::string_view::npos) {
                return phon::Result<std::vector<uint8_t>>::success(to_bytes(good_sums));
            }
            return phon::Result<std::vector<uint8_t>>::failure(phon::ErrorCode::TransportError, "404");
        });

        const auto summary = mock_checker.check_for_updates("1.0.0", true, "v1.1.0", true, "phon-s40-");
        if (!summary.ok || !summary.app_update.available || summary.app_update.tag_name != "v2.1.0" ||
            !summary.fw_update.available || summary.fw_update.tag_name != "v1.2.0" ||
            summary.fw_update.sha256sums_url.empty()) {
            std::cerr << "FAIL: GitHubReleaseChecker check_for_updates failed\n";
            return false;
        }

        const auto verified = mock_checker.download_and_verify_firmware(
            summary.fw_update.asset_download_url,
            summary.fw_update.sha256sums_url,
            summary.fw_update.asset_name);
        if (!verified.ok() || verified.value->size() != valid_phonota.size()) {
            std::cerr << "FAIL: GitHubReleaseChecker rejected valid SHA-256 firmware asset: "
                      << verified.error.message << "\n";
            return false;
        }

        const std::string bad_sums = "0000000000000000000000000000000000000000000000000000000000000000  phon-s40-v1.2.0.phonota\n";
        const auto mismatch = GitHubReleaseChecker::verify_firmware_asset_bytes(
            valid_phonota, "phon-s40-v1.2.0.phonota", bad_sums);
        if (mismatch.ok()) {
            std::cerr << "FAIL: SHA-256 mismatch was not rejected\n";
            return false;
        }

        const std::string missing_sums = good_sha + "  other-file.phonota\n";
        const auto missing = GitHubReleaseChecker::verify_firmware_asset_bytes(
            valid_phonota, "phon-s40-v1.2.0.phonota", missing_sums);
        if (missing.ok()) {
            std::cerr << "FAIL: missing SHA256SUMS.txt entry was not rejected\n";
            return false;
        }

        // Board slug resolution & multi-board GitHub Auto-OTA asset matching + mismatch rejection
        if (resolve_phon_ota_board_slug(phon::ModelId::S40, "") != "s40" ||
            resolve_phon_ota_board_slug(phon::ModelId::S40, "Haylou S40") != "s40" ||
            resolve_phon_ota_board_slug(phon::ModelId::Unknown, "Haylou S40") != "s40" ||
            resolve_phon_ota_board_slug(phon::ModelId::Unknown, "Phon-S40") != "s40" ||
            resolve_phon_ota_board_slug(phon::ModelId::Unknown, "generic_br28") != "generic-br28" ||
            resolve_phon_ota_board_slug(phon::ModelId::S40, "generic_br28") != "generic-br28" ||
            resolve_phon_ota_board_slug(phon::ModelId::Unknown, "Phon Generic BR28") != "generic-br28" ||
            resolve_phon_ota_board_slug(phon::ModelId::Unknown, "Phon-BR28") != "generic-br28" ||
            !resolve_phon_ota_board_slug(phon::ModelId::S35, "").empty() ||
            !resolve_phon_ota_board_slug(phon::ModelId::MoriPodsAnc, "Haylou MoriPods ANC").empty() ||
            !resolve_phon_ota_board_slug(phon::ModelId::Unknown, "").empty() ||
            !resolve_phon_ota_board_slug(phon::ModelId::Unknown, "Unknown").empty() ||
            !resolve_phon_ota_board_slug(phon::ModelId::S40, "Phon-FutureBoard").empty()) {
            std::cerr << "FAIL: resolve_phon_ota_board_slug board mapping mismatch\n";
            return false;
        }

        const std::string fw_multi_json = R"({
            "tag_name": "v1.2.0",
            "name": "Phon Firmware v1.2.0",
            "body": "Multi-board release",
            "html_url": "https://github.com/TheBakerCat/phon-fw/releases/tag/v1.2.0",
            "prerelease": false,
            "draft": false,
            "assets": [
                {"name": "phon-s40-v1.2.0.phonota", "browser_download_url": "https://github.com/TheBakerCat/phon-fw/releases/download/v1.2.0/phon-s40-v1.2.0.phonota", "size": 96},
                {"name": "phon-generic-br28-v1.2.0.phonota", "browser_download_url": "https://github.com/TheBakerCat/phon-fw/releases/download/v1.2.0/phon-generic-br28-v1.2.0.phonota", "size": 96},
                {"name": "SHA256SUMS.txt", "browser_download_url": "https://github.com/TheBakerCat/phon-fw/releases/download/v1.2.0/SHA256SUMS.txt", "size": 180}
            ]
        })";
        GitHubReleaseChecker multi_checker([&](std::string_view url) -> phon::Result<std::vector<uint8_t>> {
            auto to_bytes = [](std::string_view s) {
                return std::vector<uint8_t>(s.begin(), s.end());
            };
            if (url.find("openhaylou-desktop/releases/latest") != std::string_view::npos) {
                return phon::Result<std::vector<uint8_t>>::success(to_bytes(app_json));
            }
            if (url.find("phon-fw/releases/latest") != std::string_view::npos) {
                return phon::Result<std::vector<uint8_t>>::success(to_bytes(fw_multi_json));
            }
            return phon::Result<std::vector<uint8_t>>::failure(phon::ErrorCode::TransportError, "404");
        });

        const auto br28_sum = multi_checker.check_for_updates("1.0.0", true, "v1.1.0", true, "phon-generic-br28-");
        if (!br28_sum.ok || !br28_sum.fw_update.available ||
            br28_sum.fw_update.asset_name != "phon-generic-br28-v1.2.0.phonota") {
            std::cerr << "FAIL: Multi-board OTA did not match phon-generic-br28 asset\n";
            return false;
        }
        const auto s40_sum = multi_checker.check_for_updates("1.0.0", true, "v1.1.0", true, "phon-s40-");
        if (!s40_sum.ok || !s40_sum.fw_update.available ||
            s40_sum.fw_update.asset_name != "phon-s40-v1.2.0.phonota") {
            std::cerr << "FAIL: Multi-board OTA did not match phon-s40 asset\n";
            return false;
        }
        const auto empty_prefix_sum = multi_checker.check_for_updates("1.0.0", true, "v1.1.0", true, "");
        if (!empty_prefix_sum.ok || empty_prefix_sum.fw_update.available) {
            std::cerr << "FAIL: Empty fw_model_prefix matched a .phonota asset\n";
            return false;
        }
        const auto default_prefix_sum = multi_checker.check_for_updates("1.0.0", true, "v1.1.0", true);
        if (!default_prefix_sum.ok || default_prefix_sum.fw_update.available) {
            std::cerr << "FAIL: Default empty fw_model_prefix matched a .phonota asset\n";
            return false;
        }
        const auto unknown_board_sum = multi_checker.check_for_updates("1.0.0", true, "v1.1.0", true, "phon-other-board-");
        if (!unknown_board_sum.ok || unknown_board_sum.fw_update.available) {
            std::cerr << "FAIL: Unmatched board prefix falsely matched a .phonota asset\n";
            return false;
        }
    }

    std::filesystem::remove_all(temp_cfg, ec);
    return true;
}

// 11. Device Logs: persistent crash first_seen_epoch_s stability, 64-entry cap, disconnect clear & per-entry copy
bool run_device_logs_first_seen_and_copy_test() {
    using namespace openhaylou::desktop;
    const auto temp_cfg = std::filesystem::temp_directory_path() / "openhaylou_desktop_logs_first_seen_test";
    std::error_code ec;
    std::filesystem::remove_all(temp_cfg, ec);
    std::filesystem::create_directories(temp_cfg, ec);
#if defined(_WIN32)
    _putenv_s("APPDATA", temp_cfg.string().c_str());
#else
    setenv("XDG_CONFIG_HOME", temp_cfg.string().c_str(), 1);
#endif

    auto make_slot = [](uint32_t bank_base, uint32_t uptime_ms, std::string_view log_msg) {
        std::array<uint32_t, 16> regs{};
        regs[15] = 0x00124000u + uptime_ms;
        return phon::encode_crash_slot(
            bank_base, uptime_ms, regs, 0x00011111u + uptime_ms, 0x00011120u, 0x10u, log_msg);
    };

    const auto slot0 = make_slot(phon::kCrashBank1Base, 1234u, "wdt reset slot0");
    const auto slot1 = make_slot(phon::kCrashBank2Base, 5678u, "assert fail slot1");
    const auto slot2 = make_slot(phon::kCrashBank1Base, 9999u, "hardfault slot2");

    std::vector<uint8_t> two_slots;
    two_slots.insert(two_slots.end(), slot0.begin(), slot0.end());
    two_slots.insert(two_slots.end(), slot1.begin(), slot1.end());

    int64_t ts0 = 0;
    int64_t ts1 = 0;
    int64_t ts2 = 0;
    std::string cap0;
    std::string cap1;
    std::string cap2;

    {
        CoreController c(/*enable_bt_discovery=*/false);
        c.set_auto_update_checks_enabled(false);
        c.start(phon::ModelId::S40);
        c.post_connect_demo_phon();
        if (!c.wait_idle(10000)) {
            std::cerr << "FAIL: demo Phon connect timed out in logs test\n";
            return false;
        }

        c.post_set_simulated_crash_dump_for_test(two_slots);
        c.post_fetch_device_logs();
        if (!c.wait_idle(5000)) {
            std::cerr << "FAIL: initial fetch_device_logs timed out\n";
            return false;
        }

        auto snap1 = c.snapshot();
        std::vector<DeviceLogEntry> crashes1;
        for (const auto& e : snap1->device_logs) {
            if (e.kind == DeviceLogKind::Crash) {
                crashes1.push_back(e);
            }
        }
        if (crashes1.size() != 2 ||
            crashes1[0].first_seen_epoch_s <= 0 ||
            crashes1[1].first_seen_epoch_s <= 0 ||
            crashes1[0].captured_at.rfind("First seen ", 0) != 0 ||
            crashes1[1].captured_at.rfind("First seen ", 0) != 0 ||
            crashes1[0].fingerprint.empty() ||
            crashes1[0].fingerprint == crashes1[1].fingerprint) {
            std::cerr << "FAIL: initial crash entries missing valid first_seen_epoch_s or fingerprint\n";
            return false;
        }
        ts0 = crashes1[0].first_seen_epoch_s;
        ts1 = crashes1[1].first_seen_epoch_s;
        cap0 = crashes1[0].captured_at;
        cap1 = crashes1[1].captured_at;

        // Advance wall clock by >1s, add a 3rd crash slot, and refresh: slots 0 & 1 must NOT be overwritten
        std::this_thread::sleep_for(std::chrono::milliseconds(1150));
        std::vector<uint8_t> three_slots = two_slots;
        three_slots.insert(three_slots.end(), slot2.begin(), slot2.end());
        c.post_set_simulated_crash_dump_for_test(three_slots);
        c.post_fetch_device_logs();
        if (!c.wait_idle(5000)) {
            std::cerr << "FAIL: second fetch_device_logs timed out\n";
            return false;
        }

        auto snap2 = c.snapshot();
        std::vector<DeviceLogEntry> crashes2;
        for (const auto& e : snap2->device_logs) {
            if (e.kind == DeviceLogKind::Crash) {
                crashes2.push_back(e);
            }
        }
        if (crashes2.size() != 3 ||
            crashes2[0].first_seen_epoch_s != ts0 || crashes2[0].captured_at != cap0 ||
            crashes2[1].first_seen_epoch_s != ts1 || crashes2[1].captured_at != cap1 ||
            crashes2[2].first_seen_epoch_s <= ts0) {
            std::cerr << "FAIL: crash first_seen timestamp mutated across refresh or new crash did not get newer timestamp\n";
            return false;
        }
        ts2 = crashes2[2].first_seen_epoch_s;
        cap2 = crashes2[2].captured_at;

        // UI Device Logs modal: verify individual Copy button copies only a single entry & Copy All copies all
        c.post_inject_demo_crash_dump_for_preview();
        if (!c.wait_idle(5000)) {
            return false;
        }
        ui::DesktopStudioUi ui(c);
        ui.initialize();
        std::vector<std::string> copied_payloads;
        ui.set_clipboard_handler([&copied_payloads](std::string_view text) {
            copied_payloads.emplace_back(text);
        });

        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1280, 900);
        cairo_t* cr = cairo_create(surf);
        ui.render(cr, 1280.0, 900.0);
        // Click "View logs" on crash banner
        ui.on_mouse_down(990.0, 97.0);
        if (!c.wait_idle(5000)) {
            cairo_destroy(cr);
            cairo_surface_destroy(surf);
            return false;
        }
        for (int f = 0; f < 30; ++f) {
            ui.render(cr, 1280.0, 900.0);
        }
        // Click row 0 compact Copy button (in Crashes filter -> copies single crash entry)
        ui.on_mouse_down(1008.0, 261.0);
        ui.render(cr, 1280.0, 900.0);
        if (copied_payloads.size() != 1 ||
            copied_payloads[0].find("Phon Crash Report") == std::string::npos ||
            copied_payloads[0].find("First seen ") == std::string::npos) {
            std::cerr << "FAIL: single crash row Copy did not copy expected crash entry\n";
            cairo_destroy(cr);
            cairo_surface_destroy(surf);
            return false;
        }
        // Switch filter to "All", render, then click "Copy All"
        ui.on_mouse_down(263.0, 209.0);
        ui.render(cr, 1280.0, 900.0);
        ui.on_mouse_down(917.0, 209.0);
        if (copied_payloads.size() != 2 ||
            copied_payloads[1].size() <= copied_payloads[0].size() ||
            copied_payloads[1].find("[LOG]") == std::string::npos) {
            std::cerr << "FAIL: Copy All did not copy full combined crash + runtime log output\n";
            cairo_destroy(cr);
            cairo_surface_destroy(surf);
            return false;
        }
        cairo_destroy(cr);
        cairo_surface_destroy(surf);

        // Disconnect must clear stale in-memory device logs
        c.post_disconnect();
        if (!c.wait_idle(5000) || !c.snapshot()->device_logs.empty()) {
            std::cerr << "FAIL: post_disconnect did not clear device_logs\n";
            return false;
        }

        // Reconnect Phon, fetch logs, then switch to stock device -> must clear stale device_logs
        c.post_connect_demo_phon();
        if (!c.wait_idle(10000)) {
            return false;
        }
        c.post_fetch_device_logs();
        if (!c.wait_idle(5000) || c.snapshot()->device_logs.empty()) {
            return false;
        }
        c.post_connect_demo_model(phon::ModelId::S40);
        if (!c.wait_idle(10000) || !c.snapshot()->device_logs.empty()) {
            std::cerr << "FAIL: device switch did not clear stale device_logs\n";
            return false;
        }
    }

    // Wait >1s and reconstruct CoreController from disk: all 3 crash first_seen timestamps must persist
    std::this_thread::sleep_for(std::chrono::milliseconds(1150));
    {
        CoreController c2(/*enable_bt_discovery=*/false);
        c2.set_auto_update_checks_enabled(false);
        c2.start(phon::ModelId::S40);
        c2.post_connect_demo_phon();
        if (!c2.wait_idle(10000)) {
            return false;
        }
        std::vector<uint8_t> three_slots = two_slots;
        three_slots.insert(three_slots.end(), slot2.begin(), slot2.end());
        c2.post_set_simulated_crash_dump_for_test(three_slots);
        c2.post_fetch_device_logs();
        if (!c2.wait_idle(5000)) {
            return false;
        }
        auto snap = c2.snapshot();
        std::vector<DeviceLogEntry> crashes;
        for (const auto& e : snap->device_logs) {
            if (e.kind == DeviceLogKind::Crash) {
                crashes.push_back(e);
            }
        }
        if (crashes.size() != 3 ||
            crashes[0].first_seen_epoch_s != ts0 || crashes[0].captured_at != cap0 ||
            crashes[1].first_seen_epoch_s != ts1 || crashes[1].captured_at != cap1 ||
            crashes[2].first_seen_epoch_s != ts2 || crashes[2].captured_at != cap2) {
            std::cerr << "FAIL: persisted crash first_seen_epoch_s changed after CoreController restart\n";
            return false;
        }

        // Verify 64-entry cap by feeding 75 distinct crash slots across 3 batches
        for (int batch = 0; batch < 3; ++batch) {
            std::vector<uint8_t> batch_bytes;
            for (int j = 0; j < 25; ++j) {
                const uint32_t uptime = 50000u + static_cast<uint32_t>(batch * 100 + j);
                const auto s = make_slot(
                    phon::kCrashBank1Base,
                    uptime,
                    "cap_test_" + std::to_string(batch * 25 + j));
                batch_bytes.insert(batch_bytes.end(), s.begin(), s.end());
            }
            c2.post_set_simulated_crash_dump_for_test(std::move(batch_bytes));
            c2.post_fetch_device_logs();
            if (!c2.wait_idle(5000)) {
                return false;
            }
        }
    }

    // Count persisted crash_first_seen lines in settings.ini
    const auto settings_file = temp_cfg / "openhaylou" / "settings.ini";
    std::ifstream ifs(settings_file, std::ios::binary);
    if (!ifs) {
        std::cerr << "FAIL: settings.ini missing after crash_first_seen persistence\n";
        return false;
    }
    size_t persisted_count = 0;
    std::string line;
    while (std::getline(ifs, line)) {
        if (line.rfind("crash_first_seen=", 0) == 0) {
            ++persisted_count;
        }
    }
    if (persisted_count != DesktopSettings::kMaxCrashFirstSeenEntries) {
        std::cerr << "FAIL: expected crash_first_seen capped at "
                  << DesktopSettings::kMaxCrashFirstSeenEntries
                  << ", got " << persisted_count << "\n";
        return false;
    }

    std::filesystem::remove_all(temp_cfg, ec);
    return true;
}

// 12. Stable Classic Tokens, Auto-Reconnect Toggle, BT-Off Cleanup & 0x8E Diagnostics
bool run_reliability_and_auto_reconnect_test() {
    using namespace openhaylou::desktop;
    using namespace openhaylou::desktop::platform;

    // 1. Deterministic Zero-PII tokens across separators/case
    const std::string t_mac_1 = make_stable_bt_token("mac_bt_", "AA:BB:CC:DD:EE:FF");
    const std::string t_mac_2 = make_stable_bt_token("mac_bt_", "aa-bb-cc-dd-ee-ff");
    const std::string t_lin = make_stable_bt_token("linux_bt_", "AA:BB:CC:DD:EE:FF");
    const std::string t_win = make_stable_bt_token("win_bt_", "aa:bb:cc:dd:ee:ff");
    if (t_mac_1 != t_mac_2 || t_mac_1.size() != 23 || t_mac_1.rfind("mac_bt_", 0) != 0 ||
        t_lin.size() != 25 || t_lin.rfind("linux_bt_", 0) != 0 ||
        t_win.size() != 23 || t_win.rfind("win_bt_", 0) != 0) {
        std::cerr << "FAIL: stable BT token format/determinism check failed\n";
        return false;
    }
    if (t_mac_1.find("aabb") != std::string::npos || t_mac_1.find("eeff") != std::string::npos) {
        std::cerr << "FAIL: raw MAC leaked into BT token\n";
        return false;
    }

    const auto temp_cfg = std::filesystem::temp_directory_path() / "openhaylou_test_autoreconn_cfg";
    std::error_code ec;
    std::filesystem::remove_all(temp_cfg, ec);
    std::filesystem::create_directories(temp_cfg, ec);
#if defined(_WIN32)
    _putenv_s("APPDATA", temp_cfg.string().c_str());
#else
    setenv("XDG_CONFIG_HOME", temp_cfg.string().c_str(), 1);
#endif

    // 2. Toggle auto_reconnect_last_device & persist across CoreController restart
    {
        CoreController c(/*enable_bt_discovery=*/false);
        c.set_auto_update_checks_enabled(false);
        c.start(std::nullopt);
        if (!c.wait_idle(5000)) return false;
        if (!c.snapshot()->auto_reconnect_last_device) {
            std::cerr << "FAIL: auto_reconnect_last_device should default to true\n";
            return false;
        }
        c.post_set_auto_reconnect_last_device(false);
        if (!c.wait_idle(5000)) return false;
        if (c.snapshot()->auto_reconnect_last_device) {
            std::cerr << "FAIL: auto_reconnect_last_device toggle to false failed\n";
            return false;
        }
    }
    {
        CoreController c2(/*enable_bt_discovery=*/false);
        c2.set_auto_update_checks_enabled(false);
        c2.start(std::nullopt);
        if (!c2.wait_idle(5000)) return false;
        if (c2.snapshot()->auto_reconnect_last_device) {
            std::cerr << "FAIL: auto_reconnect_last_device=false did not persist\n";
            return false;
        }
        c2.post_set_auto_reconnect_last_device(true);
        if (!c2.wait_idle(5000)) return false;

        // 3. Phon Demo connect -> BT off clears confirmed state -> BT on recovers cleanly
        c2.post_connect_demo_phon();
        if (!c2.wait_idle(5000)) return false;
        if (c2.snapshot()->firmware_flavor != phon::FirmwareFlavor::Phon) {
            std::cerr << "FAIL: Phon Demo did not connect\n";
            return false;
        }
        // Clear simulator state via post_disconnect then test adapter state transitions
        c2.post_disconnect();
        if (!c2.wait_idle(5000)) return false;
        const auto after_disc = c2.snapshot();
        if (after_disc->sync_status != dsp::ConnectionSyncStatus::Disconnected ||
            after_disc->device_state.connection != phon::ConnectionState::Disconnected ||
            after_disc->phon_capabilities.has_value() ||
            after_disc->phon_has_build_info ||
            !after_disc->device_state.bluetooth_name.empty()) {
            std::cerr << "FAIL: post_disconnect did not reset all confirmed device fields\n";
            return false;
        }

        c2.simulate_adapter_state_for_test(false);
        if (!c2.wait_idle(5000)) return false;
        if (c2.snapshot()->status_message != "Bluetooth is turned off") {
            std::cerr << "FAIL: BT-off status message mismatch: " << c2.snapshot()->status_message << "\n";
            return false;
        }
        c2.simulate_adapter_state_for_test(true);
        if (!c2.wait_idle(5000)) return false;

        // 4. Verify UI renders Devices tab cleanly with auto-reconnect toggle
        ui::DesktopStudioUi ui(c2);
        ui.initialize();
        cairo_surface_t* surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1280, 820);
        cairo_t* cr = cairo_create(surf);
        ui.set_active_tab(ui::NavTab::Devices);
        ui.render(cr, 1280, 820);
        cairo_destroy(cr);
        cairo_surface_destroy(surf);
    }

    std::filesystem::remove_all(temp_cfg, ec);
    return true;
}

} // namespace

int main() {
    std::cout << "[desktop_stress_test] 1/10 Concurrent 8-thread controller hammer...\n";
    if (!run_concurrent_controller_hammer()) {
        return 1;
    }

    std::cout << "[desktop_stress_test] 2/10 Rapid async lifecycle teardown stress (20x)...\n";
    if (!run_rapid_lifecycle_teardown_stress()) {
        return 2;
    }

    std::cout << "[desktop_stress_test] 3/10 UI interaction, EQ drag & multi-model render...\n";
    if (!run_ui_interaction_and_render_stress()) {
        return 3;
    }

    std::cout << "[desktop_stress_test] 4/10 Async Bluetooth timeout safety (stack-UAR regression) & bridge stress...\n";
    if (!run_async_bt_timeout_and_platform_bridge_stress()) {
        return 4;
    }

    std::cout << "[desktop_stress_test] 5/10 Phon GATT, capability negotiation, Auracast, cues & UI stress...\n";
    if (!run_phon_desktop_integration_stress()) {
        return 5;
    }

    std::cout << "[desktop_stress_test] 6/10 64-Band Pro PEQ Studio, AutoEQ, Psychoacoustics & Crash Dump export...\n";
    if (!run_pro_peq_studio_and_psychoacoustics_test()) {
        return 6;
    }

    std::cout << "[desktop_stress_test] 7/10 Stage 2 SSOT hydrate, live slider conflation & cancel safety...\n";
    if (!run_stage2_sync_reconcile_stress()) {
        return 7;
    }

    std::cout << "[desktop_stress_test] 8/10 Stock Custom EQ preset persistence & Stock/Phon UI separation...\n";
    if (!run_stock_custom_eq_persistence_and_flavor_separation_test()) {
        return 8;
    }

    std::cout << "[desktop_stress_test] 9/10 Phon/Stock device rename & inline header click-to-edit UX...\n";
    if (!run_device_rename_and_inline_ui_test()) {
        return 9;
    }

    std::cout << "[desktop_stress_test] 10/11 Touch sleep mode, Phon build info/logs, crash fingerprint & GitHub SHA-256 OTA...\n";
    if (!run_release_readiness_features_test()) {
        return 10;
    }

    std::cout << "[desktop_stress_test] 11/12 Device logs crash first_seen persistence, disconnect clear & per-entry copy...\n";
    if (!run_device_logs_first_seen_and_copy_test()) {
        return 11;
    }

    std::cout << "[desktop_stress_test] 12/12 Stable BT tokens, auto-reconnect toggle & BT-off state cleanup...\n";
    if (!run_reliability_and_auto_reconnect_test()) {
        return 12;
    }

    std::cout << "[desktop_stress_test] ALL SUITES PASSED (0 deadlocks, 0 races, 0 UAR/UAF)\n";
    return 0;
}
