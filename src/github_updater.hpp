/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include "phon/device_registry.hpp"
#include "phon/types.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace openhaylou::desktop {

enum class UpdateCheckInterval : uint8_t {
    OnLaunch = 0,
    Daily = 1,
    Weekly = 2,
    ManualOnly = 3,
    Off = 4,
};

[[nodiscard]] inline const char* update_interval_key(UpdateCheckInterval iv) noexcept {
    switch (iv) {
        case UpdateCheckInterval::OnLaunch:   return "on_launch";
        case UpdateCheckInterval::Daily:      return "daily";
        case UpdateCheckInterval::Weekly:     return "weekly";
        case UpdateCheckInterval::ManualOnly: return "manual";
        case UpdateCheckInterval::Off:        return "off";
    }
    return "daily";
}

[[nodiscard]] inline UpdateCheckInterval parse_update_interval_key(std::string_view s) noexcept {
    if (s == "on_launch") return UpdateCheckInterval::OnLaunch;
    if (s == "daily")     return UpdateCheckInterval::Daily;
    if (s == "weekly")    return UpdateCheckInterval::Weekly;
    if (s == "manual")    return UpdateCheckInterval::ManualOnly;
    if (s == "off")       return UpdateCheckInterval::Off;
    return UpdateCheckInterval::Daily;
}

[[nodiscard]] inline const char* update_interval_label(UpdateCheckInterval iv) noexcept {
    switch (iv) {
        case UpdateCheckInterval::OnLaunch:   return "On launch";
        case UpdateCheckInterval::Daily:      return "Daily";
        case UpdateCheckInterval::Weekly:     return "Weekly";
        case UpdateCheckInterval::ManualOnly: return "Manual only";
        case UpdateCheckInterval::Off:        return "Off";
    }
    return "Daily";
}

struct SemVer {
    uint32_t major = 0;
    uint32_t minor = 0;
    uint32_t patch = 0;
    bool is_prerelease = false;
    bool valid = false;
};

[[nodiscard]] SemVer parse_semver(std::string_view raw) noexcept;
[[nodiscard]] int compare_semver(const SemVer& a, const SemVer& b) noexcept;

[[nodiscard]] std::string resolve_phon_ota_board_slug(
    phon::ModelId model_id,
    const std::string& model_name);

struct GitHubReleaseAsset {
    std::string name;
    std::string browser_download_url;
    uint64_t size_bytes = 0;
};

struct GitHubReleaseInfo {
    std::string tag_name;
    std::string name;
    std::string body;
    std::string html_url;
    bool prerelease = false;
    bool draft = false;
    std::vector<GitHubReleaseAsset> assets;
};

struct AvailableReleaseUpdate {
    bool available = false;
    std::string tag_name;
    std::string title;
    std::string changelog;
    std::string html_url;
    std::string asset_name;
    std::string asset_download_url;
    std::string sha256sums_url;
};

struct UpdateCheckSummary {
    bool checked = false;
    bool ok = false;
    int64_t checked_epoch_s = 0;
    std::string error_message;
    AvailableReleaseUpdate app_update{};
    AvailableReleaseUpdate fw_update{};
};

struct Sha256SumEntry {
    std::string sha256_hex_lower;
    std::string filename;
};

class GitHubReleaseChecker {
public:
    using HttpGetFn = std::function<phon::Result<std::vector<uint8_t>>(std::string_view url)>;

    GitHubReleaseChecker();
    explicit GitHubReleaseChecker(HttpGetFn http_get);

    [[nodiscard]] static bool is_allowed_github_url(std::string_view url) noexcept;
    [[nodiscard]] static std::optional<GitHubReleaseInfo> parse_release_json(std::string_view json_text);
    [[nodiscard]] static std::vector<Sha256SumEntry> parse_sha256sums(std::string_view text);
    [[nodiscard]] static std::optional<std::string> find_expected_sha256(
        const std::vector<Sha256SumEntry>& sums,
        std::string_view asset_filename);

    [[nodiscard]] static phon::Result<std::vector<uint8_t>> verify_firmware_asset_bytes(
        std::span<const uint8_t> asset_bytes,
        std::string_view asset_filename,
        std::string_view sha256sums_text);

    [[nodiscard]] phon::Result<GitHubReleaseInfo> fetch_latest_release(
        std::string_view owner_repo) const;

    [[nodiscard]] UpdateCheckSummary check_for_updates(
        std::string_view current_app_version,
        bool phon_connected,
        std::string_view current_fw_version,
        bool fw_is_release,
        std::string_view fw_model_prefix = "") const;

    [[nodiscard]] phon::Result<std::vector<uint8_t>> download_and_verify_firmware(
        std::string_view asset_download_url,
        std::string_view sha256sums_url,
        std::string_view asset_filename) const;

    [[nodiscard]] phon::Result<std::vector<uint8_t>> download_asset(std::string_view url) const;

private:
    static phon::Result<std::vector<uint8_t>> default_http_get(std::string_view url);

    HttpGetFn http_get_;
};

} // namespace openhaylou::desktop
