/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include "dsp/peq_studio_model.hpp"
#include "github_updater.hpp"
#include "phon/phon.hpp"
#include "phon/phon_gatt.hpp"
#include "platform/platform_bridge.hpp"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace openhaylou::desktop {

struct SavedCustomEqPreset {
    std::string id;
    std::string name;
    std::array<int8_t, 10> gains_db{};
};

enum class DeviceLogKind : uint8_t {
    Crash = 0,
    Runtime = 1,
};

struct DeviceLogEntry {
    uint64_t id = 0;
    DeviceLogKind kind = DeviceLogKind::Runtime;
    int64_t captured_epoch_ms = 0;
    int64_t first_seen_epoch_s = 0;
    std::string captured_at;
    std::string fingerprint;
    uint32_t uptime_ms = 0;
    uint32_t sort_order = 0;
    uint8_t bank = 0;
    bool crc_valid = false;
    std::string summary;
    std::string full_text;
};

struct CrashFirstSeenEntry {
    std::string fingerprint;
    int64_t first_seen_epoch_s = 0;
};

enum class LastDeviceTransport : uint8_t {
    Unknown = 0,
    ClassicRfcomm = 1,
    BleGatt = 2,
};

struct LastDeviceRecord {
    std::string last_device_token;
    std::string last_device_name;
    phon::FirmwareFlavor last_device_flavor = phon::FirmwareFlavor::OpenHaylou;
    LastDeviceTransport last_device_transport = LastDeviceTransport::Unknown;
};

struct DesktopSettings {
    static constexpr size_t kMaxCrashFirstSeenEntries = 64;

    bool auto_reconnect_last_device = true;
    LastDeviceRecord last_device{};
    std::string dismissed_crash_fingerprint;
    UpdateCheckInterval update_check_interval = UpdateCheckInterval::Daily;
    int64_t last_update_check_epoch_s = 0;
    std::string skipped_app_tag;
    std::string skipped_fw_tag;
    std::vector<CrashFirstSeenEntry> crash_first_seen;
};

// Immutable UI state snapshot published atomically to the UI render thread.
// UI rendering reads `std::shared_ptr<const UiSnapshot>` without blocking on any I/O or worker lock.
struct UiSnapshot {
    phon::DeviceState device_state{};
    phon::DeviceProfile device_profile{};
    std::vector<phon::DeviceProfile> catalog_profiles;

    platform::HostAudioTelemetry host_audio{};
    std::vector<platform::PairedBtDevice> paired_devices;

    bool using_simulator = true;
    std::optional<size_t> active_paired_index;

    phon::FirmwareFlavor firmware_flavor = phon::FirmwareFlavor::OpenHaylou;
    std::optional<phon::PhonCapabilities> phon_capabilities;
    bool phon_caps_synthesized_fallback = false;
    uint8_t phon_audio_mode = 0;
    phon::PhonCueConfig phon_cue_config{};
    bool phon_factory_comp_enabled = true;
    uint8_t phon_active_bank = 1;
    uint16_t phon_battery_mv = 0;
    uint8_t phon_codec = 0;
    uint32_t phon_sample_rate_hz = 0;
    bool phon_has_build_info = false;
    phon::PhonBuildInfo phon_build_info{};
    bool phon_vbus_present = false;
    bool phon_full_latched = false;
    uint8_t phon_auracast_state = 0;
    uint32_t phon_broadcast_id = 0;
    std::vector<phon::PhonAuracastSource> auracast_sources;
    bool auracast_scanning = false;

    phon::PhonSmartAncConfig phon_smart_anc_config{};
    phon::PhonSmartAncTelemetry phon_smart_anc_telemetry{};
    phon::PhonFitCalibResult phon_fit_calib_result{};
    bool phon_fit_comp_enabled = true;
    uint8_t phon_fit_max_boost_db_x10 = 40;

    // 64-Band Pro PEQ Studio (B4), Psychoacoustics (C1-C3), Convolver (C4), Peripherals (E1-E3/F2),
    // Silent Crash Dump (F3) & Live Sync (F5)
    dsp::PeqStudioState peq_studio = dsp::make_default_peq_studio_state();
    dsp::PsychoacousticsState psychoacoustics{};
    dsp::ConvolverState convolver{};
    dsp::PeripheralsConfigState peripherals{};
    phon::PhonMultipointState multipoint_state{};
    phon::PhonPairingProtoConfig pairing_proto{};
    phon::PhonFindMyState find_my_state{};
    dsp::CrashDumpNotice crash_dump{};
    std::vector<DeviceLogEntry> device_logs;
    bool device_logs_loading = false;
    std::string device_logs_error;
    std::string last_logs_exported_path;

    UpdateCheckInterval update_check_interval = UpdateCheckInterval::Daily;
    bool auto_reconnect_last_device = true;
    bool update_check_in_progress = false;
    bool update_banner_dismissed = false;
    bool update_downloading_fw = false;
    int64_t last_update_check_epoch_s = 0;
    std::string skipped_app_tag;
    std::string skipped_fw_tag;
    UpdateCheckSummary update_summary{};

    dsp::ConnectionSyncStatus sync_status = dsp::ConnectionSyncStatus::Demo;
    std::vector<SavedCustomEqPreset> saved_custom_eq_presets;

    bool ufw_loaded = false;
    bool ufw_valid = false;
    std::string ufw_filename;
    phon::OtaProgress ota_progress{};

    bool busy = false;
    std::string status_message = "Ready";
    bool status_is_error = false;
};

class CoreController {
public:
    explicit CoreController(bool enable_bt_discovery = true);
    ~CoreController();

    CoreController(const CoreController&) = delete;
    CoreController& operator=(const CoreController&) = delete;

    // Registers an optional lightweight wakeup callback (e.g. SDL_PushEvent) invoked outside all locks
    // whenever a new `UiSnapshot` is published.
    void set_on_snapshot_updated(std::function<void()> cb);

    // Non-blocking (<100 ns) snapshot read safe to call from any thread at 120 Hz.
    [[nodiscard]] std::shared_ptr<const UiSnapshot> snapshot() const;

    // Font candidate query (immutable OS constant paths, safe on UI thread at startup).
    [[nodiscard]] platform::FontPaths font_candidates() const;

    // Starts initial device & system audio discovery asynchronously on the worker queue.
    static constexpr std::optional<phon::ModelId> default_initial_demo_model() noexcept {
#if OPENHAYLOU_ENABLE_DEMO_MODELS
        return phon::ModelId::S40;
#else
        return std::nullopt;
#endif
    }
    void start(std::optional<phon::ModelId> initial_demo_model = default_initial_demo_model());

    // Waits until all queued async tasks and coalesced EQ updates have completed (for headless smoke & tests).
    bool wait_idle(uint32_t timeout_ms = 15000);

    // Non-blocking async UI actions (never block the UI thread):
    void post_refresh_system();
    void post_connect_demo_model(phon::ModelId model_id);
    void post_connect_demo_phon();
    void post_connect_paired_bluetooth(size_t index);
    void post_disconnect();
    void post_set_auto_reconnect_last_device(bool enabled);

    // Listening & Noise Control
    void post_set_anc_mode(phon::AncMode mode);
    void post_set_anc_visible_depth(uint8_t level_1_to_3);
    void post_set_wind_noise_reduction(bool enabled);

    // Equalizer & Sound Presets (drag updates optimistic snapshot immediately and coalesces device writes)
    void stage_custom_eq_band_drag(size_t band_index, float gain_db);
    void post_commit_staged_custom_eq();
    void post_select_eq_preset(phon::EqPreset preset);
    void post_select_sound_market_preset(phon::SoundMarketPreset market);
    void post_reset_custom_eq_flat();
    void post_save_custom_eq_preset(std::string name);
    void post_apply_saved_custom_eq_preset(std::string preset_id);
    void post_delete_saved_custom_eq_preset(std::string preset_id);

    // Audio, Connection & Smart Controls
    void post_set_ldac_enabled(bool enabled);
    void post_set_game_mode(bool enabled);
    void post_set_spatial_audio(phon::SpatialAudioMode mode, phon::SpatialAudioScene scene);
    void post_set_multipoint_enabled(bool enabled);
    void post_select_host_codec(std::string codec_id);

    // Phon Extended Controls
    void post_set_phon_audio_mode(uint8_t mode);
    void stage_phon_cue_config(phon::PhonCueConfig config);
    void post_set_phon_cue_config(phon::PhonCueConfig config);
    void post_set_phon_factory_comp(bool enabled);
    void post_scan_auracast();
    void post_join_auracast(uint32_t broadcast_id, std::vector<uint8_t> code = {});
    void post_stop_auracast();

    // Smart ANC Lab (Phon v2)
    void stage_smart_anc_config(const phon::PhonSmartAncConfig& config);
    void post_set_smart_anc_config(const phon::PhonSmartAncConfig& config);
    void post_refresh_smart_anc_telemetry();
    void stage_fit_comp_settings(bool comp_enabled, uint8_t max_boost_db_x10);
    void post_run_fit_calibration(phon::PhonFitCalibAction action, bool comp_enabled, uint8_t max_boost_db_x10);

    // 64-Band Pro PEQ Studio (F5 + B4) — instant optimistic UI + coalesced live RAM writes
    void stage_pro_peq_band_drag(uint32_t band_id, float freq_hz, float gain_db, std::optional<float> q = std::nullopt);
    void post_commit_pro_peq_ram();
    void post_add_pro_peq_band(float freq_hz, float gain_db, phon::PhonFilterType type, dsp::PeqLayerKind layer);
    void post_update_pro_peq_band_type(uint32_t band_id, phon::PhonFilterType type);
    void post_toggle_pro_peq_band_enabled(uint32_t band_id);
    void post_delete_pro_peq_band(uint32_t band_id);
    void post_select_pro_peq_band(std::optional<uint32_t> band_id);
    void post_toggle_pro_peq_solo(std::optional<uint32_t> band_id);
    void post_toggle_pro_peq_layer(dsp::PeqLayerKind layer);
    void post_set_pro_peq_active_layer(dsp::PeqLayerKind layer);
    void post_toggle_pro_peq_auto_preamp(bool enabled);
    void stage_pro_peq_manual_preamp(float preamp_db);
    void post_set_pro_peq_manual_preamp(float preamp_db);
    void post_toggle_pro_peq_bypass(bool bypass);
    void post_import_autoeq_text(std::string raw_text, std::string preset_name = {});
    void post_apply_target_emulation(std::string preset_id);
    void post_clear_pro_peq_layer(dsp::PeqLayerKind layer);
    void post_save_pro_peq_to_flash();
    void post_revert_pro_peq_to_saved();

    // Psychoacoustics Engine (C1-C3, GATT 0x15)
    void stage_psychoacoustics(const dsp::PsychoacousticsState& config);
    void post_set_psychoacoustics(const dsp::PsychoacousticsState& config);

    // Short 48 kHz Stereo Convolver (C4, GATT 0x16)
    void stage_convolver(const dsp::ConvolverState& config);
    void post_set_convolver_params(bool enabled, uint8_t wet_pct, int8_t gain_db_x10);
    void post_upload_convolver_wav_bytes(std::vector<uint8_t> wav_bytes, std::string display_name);
    void post_upload_convolver_wav_file(std::string file_path);
    void post_load_convolver_builtin_preset(uint8_t preset_id);
    void post_load_demo_convolver_ir();
    void post_clear_convolver_ir();

    // Hardware Peripherals: PB00 Touch, PC02/PC03 LED, ICM-42607-P IMU, Auto-Sleep (GATT 0x20)
    void stage_peripherals(const dsp::PeripheralsConfigState& config);
    void post_set_peripherals(const dsp::PeripheralsConfigState& config);

    // Wave 3 Ecosystem: Multipoint (0x25), Fast/Swift Pair (0x26), Find-My Siren & Beacons (0x27)
    void post_set_phon_multipoint_config(bool enabled, phon::PhonMultipointPolicy policy);
    void post_switch_phon_multipoint_active(uint8_t slot_index);
    void post_disconnect_phon_multipoint_host(uint8_t slot_index);
    void stage_phon_pairing_proto(const phon::PhonPairingProtoConfig& config);
    void post_set_phon_pairing_proto(const phon::PhonPairingProtoConfig& config);
    void post_set_phon_fast_pair_key(std::vector<uint8_t> key_32_or_empty_to_clear);
    void post_generate_demo_fast_pair_key();
    void stage_phon_find_my_siren_volume(uint8_t volume_pct);
    void post_set_phon_find_my_siren(bool active, uint8_t volume_pct, uint8_t timeout_s = 60);
    void post_set_phon_find_my_beacon_config(const phon::PhonFindMyBeaconConfig& config);
    void post_set_phon_find_my_beacon_key(phon::PhonFindMyNetwork network, std::vector<uint8_t> key_or_empty_to_clear);
    void post_generate_find_my_beacon_key(phon::PhonFindMyNetwork network);

    // Silent Crash Dump Recovery (F3) & Phon Maintenance / Diagnostics
    void post_export_crash_dump(std::string output_path = {});
    void post_dismiss_crash_dump();
    void post_inject_demo_crash_dump_for_preview();
    void post_switch_phon_bank(uint8_t target_bank);
    void post_reboot_phon_dfu();
    void post_fetch_device_logs();
    void post_export_device_logs(std::string output_path = {});

    // GitHub Releases Auto-OTA & Update Settings
    void set_auto_update_checks_enabled(bool enabled);
    void post_check_for_updates(bool manual = true);
    void post_set_update_check_interval(UpdateCheckInterval interval);
    void post_skip_update_tags(std::string app_tag, std::string fw_tag);
    void post_dismiss_update_banner();
    void post_install_github_firmware_update(
        std::string asset_download_url,
        std::string sha256sums_url,
        std::string asset_name);
    void post_load_phonota_bytes(
        std::vector<uint8_t> bytes,
        std::string filename,
        bool auto_install = false);

    void post_cycle_touch_gesture(bool right_side, phon::TouchGestureTrigger trigger);
    void post_set_touch_sleep_mode(bool enabled);
    void post_set_find_device_ring(bool ring);
    void post_set_wear_detection(bool enabled);
    void post_set_auto_off_minutes(uint16_t minutes);
    void post_rename_device(std::string new_name);
    void post_factory_reset();

    // Firmware Update
    void post_inspect_ufw_path(std::string file_path);
    void post_execute_ota();
    void post_cancel_ota();

    // Test-only helper for multi-threaded TSan/ASan notification stress verification (never shown in UI)
    void post_simulate_earcup_event_for_test();
    void post_set_simulated_crash_dump_for_test(std::vector<uint8_t> raw_dump);
    void simulate_adapter_state_for_test(bool available);

    // Pure display helper computing composite 10-band curve gains from an immutable snapshot
    [[nodiscard]] static std::array<double, 10> display_eq_gains_for(const UiSnapshot& snap);

private:
    void enqueue_task(std::function<void()> fn);
    void worker_loop();
    void notify_snapshot_updated();
    void mutate_snapshot(const std::function<void(UiSnapshot&)>& mutator);

    // Worker-thread-exclusive helpers (never called from UI thread):
    void worker_sync_from_client(std::string status_msg = {}, bool is_err = false);
    void worker_sync_from_phon(std::string status_msg = {}, bool is_err = false);
    void worker_fetch_smart_anc_state();
    void worker_fetch_wave2_phon_state();
    void worker_fetch_wave3_phon_state();
    void worker_fetch_crash_dump_silently();
    void worker_push_pro_peq_ram(const dsp::PeqStudioState& studio, bool persist_flash,
                                 uint64_t expected_edit_epoch = 0);
    void schedule_pro_peq_autosave();
    void cancel_pro_peq_autosave();
    void worker_save_pro_peq_cache(const std::string& cache_key, const dsp::PeqStudioState& studio, bool update_last_device);
    bool worker_load_pro_peq_cache(const std::string& cache_key, dsp::PeqStudioState& out_studio);
    std::string current_custom_eq_device_key() const;
    void persist_custom_eq_presets_to_disk(const std::vector<SavedCustomEqPreset>& list) const;
    static std::vector<SavedCustomEqPreset> load_custom_eq_presets_from_disk();
    void persist_device_custom_eq_curve(const std::string& dev_key, const phon::CustomEqConfig& cfg) const;
    bool load_device_custom_eq_curve(const std::string& dev_key, phon::CustomEqConfig& io_cfg) const;
    void worker_drain_phon_events();
    void worker_connect_demo(phon::ModelId model_id);
    void worker_connect_demo_phon();
    void worker_connect_paired(size_t index);
    void worker_connect_phon_gatt(const platform::PairedBtDevice& target, std::optional<size_t> paired_idx);
    void worker_handle_ble_devices_updated(std::vector<platform::PairedBtDevice> ble_devices);
    void on_platform_adapter_state_changed(bool available);
    void worker_handle_adapter_state_changed(bool available);
    void worker_try_auto_reconnect(const std::vector<platform::PairedBtDevice>& devices);
    void worker_record_last_device(const platform::PairedBtDevice& dev, LastDeviceTransport transport);
    void worker_disconnect();
    void worker_inspect_ufw(std::string_view file_path, bool quiet_if_missing = false);
    void worker_inspect_firmware_bytes(std::vector<uint8_t> bytes, std::string filename, bool quiet_if_missing);
    void worker_run_github_update_check(bool manual);
    static DesktopSettings load_desktop_settings_from_disk();
    static void save_desktop_settings_to_disk(const DesktopSettings& settings);
    static void ensure_default_gestures(phon::DeviceState& st);

    struct ActiveRfcommBridge;
    struct ActiveGattBridge;

    // Leaf lock #1: protects ONLY `current_snapshot_` pointer swap (out-degree 0)
    mutable std::mutex snapshot_mutex_;
    std::shared_ptr<const UiSnapshot> current_snapshot_;

    // Leaf lock #2: protects ONLY `on_updated_cb_` copy/assign (out-degree 0)
    mutable std::mutex notify_cb_mutex_;
    std::function<void()> on_updated_cb_;

    // Leaf lock #3: protects ONLY async worker queue & coalesced EQ slot (out-degree 0)
    std::mutex cmd_mutex_;
    std::condition_variable cmd_cv_;
    std::condition_variable idle_cv_;
    std::deque<std::function<void()>> cmd_queue_;
    std::optional<phon::CustomEqConfig> coalesced_eq_;
    uint64_t coalesced_eq_seq_ = 0;
    std::optional<dsp::PeqStudioState> coalesced_pro_peq_;
    std::chrono::steady_clock::time_point last_pro_peq_tx_time_{};
    bool pro_peq_autosave_pending_ = false;
    std::chrono::steady_clock::time_point pro_peq_autosave_deadline_{};
    bool stop_worker_ = false;
    size_t active_tasks_ = 0;
    uint32_t phon_pending_mutations_ = 0;

    // Leaf lock #4: protects ONLY `active_ota_bridge_` / `active_phon_ota_client_` pointer copy/swap for instant OTA cancellation
    std::mutex ota_cancel_mutex_;
    std::shared_ptr<ActiveRfcommBridge> active_ota_bridge_;
    std::shared_ptr<phon::PhonGattClient> active_phon_ota_client_;
    std::atomic<bool> ota_cancel_requested_{false};
    std::atomic<uint64_t> peq_edit_epoch_{0};
    std::atomic<uint64_t> eq_edit_seq_{0};
    std::atomic<uint64_t> eq_ack_seq_{0};
    std::atomic<uint64_t> anc_edit_seq_{0};
    std::atomic<uint64_t> audio_mode_edit_seq_{0};

    // Leaf lock #5: protects ONLY `settings_` in-memory copy (out-degree 0)
    mutable std::mutex settings_mutex_;
    DesktopSettings settings_{};
    std::atomic<bool> auto_update_checks_enabled_{true};

    // Leaf lock #6: protects ONLY `active_hw_phon_client_` pointer copy for instant BT-off abort (out-degree 0)
    mutable std::mutex adapter_client_mutex_;
    std::shared_ptr<phon::PhonGattClient> active_hw_phon_client_;
    std::atomic<bool> adapter_available_{true};
    std::atomic<bool> active_hw_transport_{false};

    // Constant font paths cached at construction before worker starts
    platform::FontPaths cached_fonts_{};

    // Exclusively accessed on `worker_thread_` (shared_ptr ensures async transport hooks never dangle):
    std::shared_ptr<platform::IPlatformSystemBridge> bridge_;
    std::shared_ptr<ActiveRfcommBridge> rfcomm_bridge_;
    std::shared_ptr<ActiveGattBridge> gatt_bridge_;
    std::shared_ptr<phon::SimulatedS40Transport> sim_transport_;
    std::shared_ptr<phon::CallbackTransport> phon_cb_transport_;
    std::shared_ptr<phon::PhonGattClient> phon_client_;
    phon::OpenHaylouClient client_;
    std::vector<uint8_t> worker_ufw_bytes_;
    bool worker_ufw_valid_for_stock_ = false;
    bool worker_ufw_valid_for_phon_ = false;
    bool worker_using_sim_ = true;
    std::optional<size_t> worker_paired_idx_;
    phon::FirmwareFlavor worker_firmware_flavor_ = phon::FirmwareFlavor::OpenHaylou;
    std::unordered_map<std::string, phon::PhonCapabilities> phon_cap_cache_;
    std::optional<phon::PhonCapabilities> worker_phon_caps_;
    bool worker_phon_caps_fallback_ = false;
    phon::PhonDeviceState worker_phon_state_{};
    phon::PhonCueConfig worker_phon_cues_{};
    bool worker_phon_factory_comp_ = true;
    phon::PhonSmartAncConfig worker_phon_smart_anc_cfg_{};
    phon::PhonSmartAncTelemetry worker_phon_smart_anc_telem_{};
    phon::PhonFitCalibResult worker_phon_fit_calib_{};
    bool worker_phon_fit_comp_enabled_ = true;
    uint8_t worker_phon_fit_max_boost_db_x10_ = 40;
    std::vector<phon::PhonAuracastSource> worker_auracast_sources_;
    std::string worker_phon_cache_key_;
    std::string worker_phon_target_name_;
    bool user_explicit_disconnect_ = false;
    std::string auto_connecting_phon_token_;
    std::string auto_attempted_classic_token_;
    std::chrono::steady_clock::time_point last_auto_connect_attempt_tp_{};

    std::thread worker_thread_;
};

} // namespace openhaylou::desktop
