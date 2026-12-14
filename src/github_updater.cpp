/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "github_updater.hpp"

#include "phon/phon_gatt.hpp"
#include "phon/ufw.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <sstream>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace openhaylou::desktop {

namespace {

std::string to_lower_ascii(std::string_view in) {
    std::string out(in);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

bool starts_with(std::string_view s, std::string_view prefix) noexcept {
    return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
}

bool is_hex_64(std::string_view s) noexcept {
    if (s.size() != 64) {
        return false;
    }
    for (unsigned char c : s) {
        if (!std::isxdigit(c)) {
            return false;
        }
    }
    return true;
}

// Minimal JSON string unescaper & object navigation tailored for GitHub Releases API JSON.
size_t skip_ws(std::string_view s, size_t i) noexcept {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) {
        ++i;
    }
    return i;
}

bool parse_json_string(std::string_view s, size_t& pos, std::string& out) {
    out.clear();
    if (pos >= s.size() || s[pos] != '"') {
        return false;
    }
    ++pos;
    while (pos < s.size()) {
        const char ch = s[pos++];
        if (ch == '"') {
            return true;
        }
        if (ch == '\\') {
            if (pos >= s.size()) {
                return false;
            }
            const char esc = s[pos++];
            switch (esc) {
                case '"':  out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/'); break;
                case 'b':  out.push_back('\b'); break;
                case 'f':  out.push_back('\f'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                case 'u': {
                    if (pos + 4 > s.size()) {
                        return false;
                    }
                    uint32_t cp = 0;
                    for (int k = 0; k < 4; ++k) {
                        const char h = s[pos++];
                        cp <<= 4;
                        if (h >= '0' && h <= '9') cp |= static_cast<uint32_t>(h - '0');
                        else if (h >= 'a' && h <= 'f') cp |= static_cast<uint32_t>(10 + h - 'a');
                        else if (h >= 'A' && h <= 'F') cp |= static_cast<uint32_t>(10 + h - 'A');
                        else return false;
                    }
                    if (cp < 0x80u) {
                        out.push_back(static_cast<char>(cp));
                    } else if (cp < 0x800u) {
                        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
                        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                    } else {
                        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
                        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
                        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
                    }
                    break;
                }
                default:
                    out.push_back(esc);
                    break;
            }
        } else {
            out.push_back(ch);
        }
    }
    return false;
}

size_t skip_json_value(std::string_view s, size_t pos) noexcept {
    pos = skip_ws(s, pos);
    if (pos >= s.size()) {
        return s.size();
    }
    const char c = s[pos];
    if (c == '"') {
        ++pos;
        while (pos < s.size()) {
            if (s[pos] == '\\') {
                pos += 2;
            } else if (s[pos] == '"') {
                return pos + 1;
            } else {
                ++pos;
            }
        }
        return s.size();
    }
    if (c == '{' || c == '[') {
        const char open = c;
        const char close = (c == '{') ? '}' : ']';
        int depth = 1;
        ++pos;
        while (pos < s.size() && depth > 0) {
            if (s[pos] == '"') {
                pos = skip_json_value(s, pos);
                continue;
            }
            if (s[pos] == open) {
                ++depth;
            } else if (s[pos] == close) {
                --depth;
            }
            ++pos;
        }
        return pos;
    }
    while (pos < s.size() && s[pos] != ',' && s[pos] != '}' && s[pos] != ']' &&
           s[pos] != ' ' && s[pos] != '\n' && s[pos] != '\r' && s[pos] != '\t') {
        ++pos;
    }
    return pos;
}

std::optional<GitHubReleaseAsset> parse_asset_object(std::string_view obj) {
    size_t pos = skip_ws(obj, 0);
    if (pos >= obj.size() || obj[pos] != '{') {
        return std::nullopt;
    }
    ++pos;
    GitHubReleaseAsset asset{};
    while (pos < obj.size()) {
        pos = skip_ws(obj, pos);
        if (pos >= obj.size() || obj[pos] == '}') {
            break;
        }
        if (obj[pos] == ',') {
            ++pos;
            continue;
        }
        std::string key;
        if (!parse_json_string(obj, pos, key)) {
            break;
        }
        pos = skip_ws(obj, pos);
        if (pos >= obj.size() || obj[pos] != ':') {
            break;
        }
        pos = skip_ws(obj, pos + 1);
        if (pos >= obj.size()) {
            break;
        }
        if (obj[pos] == '"') {
            std::string val;
            if (!parse_json_string(obj, pos, val)) {
                break;
            }
            if (key == "name") {
                asset.name = std::move(val);
            } else if (key == "browser_download_url") {
                asset.browser_download_url = std::move(val);
            }
        } else {
            const size_t end = skip_json_value(obj, pos);
            if (key == "size") {
                std::string num(obj.substr(pos, end - pos));
                asset.size_bytes = std::strtoull(num.c_str(), nullptr, 10);
            }
            pos = end;
        }
    }
    if (asset.name.empty() || asset.browser_download_url.empty()) {
        return std::nullopt;
    }
    return asset;
}

} // namespace

SemVer parse_semver(std::string_view raw) noexcept {
    while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.front()))) {
        raw.remove_prefix(1);
    }
    while (!raw.empty() && std::isspace(static_cast<unsigned char>(raw.back()))) {
        raw.remove_suffix(1);
    }
    if (!raw.empty() && (raw.front() == 'v' || raw.front() == 'V')) {
        raw.remove_prefix(1);
    }
    if (raw.empty() || !std::isdigit(static_cast<unsigned char>(raw.front()))) {
        return SemVer{};
    }

    auto read_uint = [&](uint32_t& out) -> bool {
        if (raw.empty() || !std::isdigit(static_cast<unsigned char>(raw.front()))) {
            return false;
        }
        uint64_t acc = 0;
        while (!raw.empty() && std::isdigit(static_cast<unsigned char>(raw.front()))) {
            acc = acc * 10u + static_cast<uint32_t>(raw.front() - '0');
            if (acc > 999999999ULL) {
                return false;
            }
            raw.remove_prefix(1);
        }
        out = static_cast<uint32_t>(acc);
        return true;
    };

    SemVer v{};
    if (!read_uint(v.major)) {
        return SemVer{};
    }
    if (!raw.empty() && raw.front() == '.') {
        raw.remove_prefix(1);
        if (!read_uint(v.minor)) {
            return SemVer{};
        }
    }
    if (!raw.empty() && raw.front() == '.') {
        raw.remove_prefix(1);
        if (!read_uint(v.patch)) {
            return SemVer{};
        }
    }
    if (!raw.empty() && raw.front() == '-') {
        v.is_prerelease = true;
    }
    v.valid = true;
    return v;
}

int compare_semver(const SemVer& a, const SemVer& b) noexcept {
    if (!a.valid && !b.valid) return 0;
    if (!a.valid) return -1;
    if (!b.valid) return 1;
    if (a.major != b.major) return (a.major < b.major) ? -1 : 1;
    if (a.minor != b.minor) return (a.minor < b.minor) ? -1 : 1;
    if (a.patch != b.patch) return (a.patch < b.patch) ? -1 : 1;
    if (a.is_prerelease != b.is_prerelease) {
        return a.is_prerelease ? -1 : 1;
    }
    return 0;
}

std::string resolve_phon_ota_board_slug(
    phon::ModelId model_id,
    const std::string& model_name) {
    std::string_view sv(model_name);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1);
    }
    const std::string lower = to_lower_ascii(sv);

    // Check explicit board / model names first so boards sharing fallback ModelIds
    // (e.g., generic_br28 reporting PHON_MODEL_ID_GENERIC=0 or legacy S40 caps) never
    // resolve to the wrong OTA package prefix.
    if (lower == "generic_br28" || lower == "generic-br28" ||
        lower == "phon_generic_br28" || lower == "phon generic br28" ||
        lower == "phon-br28" || lower == "phon-br28 le" || lower == "phon br28") {
        return "generic-br28";
    }
    if (lower == "haylou s40" || lower == "phon-s40" || lower == "phon-s40 le" ||
        lower == "phon s40" || lower == "phon_s40" || lower == "s40") {
        return "s40";
    }
    if (lower.empty() && model_id == phon::ModelId::S40) {
        return "s40";
    }
    return {};
}

GitHubReleaseChecker::GitHubReleaseChecker()
    : http_get_(default_http_get) {}

GitHubReleaseChecker::GitHubReleaseChecker(HttpGetFn http_get)
    : http_get_(http_get ? std::move(http_get) : HttpGetFn(default_http_get)) {}

bool GitHubReleaseChecker::is_allowed_github_url(std::string_view url) noexcept {
    if (url.empty() || url.size() > 1024) {
        return false;
    }
    for (unsigned char c : url) {
        if (c < 0x21u || c > 0x7Eu) {
            return false;
        }
    }
    if (starts_with(url, "https://api.github.com/repos/TheBakerCat/")) {
        return true;
    }
    if (starts_with(url, "https://github.com/TheBakerCat/")) {
        return true;
    }
    return false;
}

phon::Result<std::vector<uint8_t>> GitHubReleaseChecker::default_http_get(std::string_view url) {
    if (!is_allowed_github_url(url)) {
        return phon::Result<std::vector<uint8_t>>::failure(
            phon::ErrorCode::InvalidArgument, "Blocked non-allowlisted update URL");
    }
    constexpr size_t kMaxResponseBytes = 32u * 1024u * 1024u;
    std::string url_str(url);

#if defined(_WIN32)
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE read_pipe = nullptr;
    HANDLE write_pipe = nullptr;
    if (!CreatePipe(&read_pipe, &write_pipe, &sa, 0)) {
        return phon::Result<std::vector<uint8_t>>::failure(
            phon::ErrorCode::TransportError, "Failed to create HTTP pipe");
    }
    SetHandleInformation(read_pipe, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOA si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = write_pipe;
    si.hStdError = write_pipe;
    PROCESS_INFORMATION pi{};

    std::string cmd = "curl.exe -fsSL --proto =https --max-time 20 -A \"OpenHaylou-Desktop/1.0\" \"" + url_str + "\"";
    std::vector<char> cmd_buf(cmd.begin(), cmd.end());
    cmd_buf.push_back('\0');
    const BOOL ok = CreateProcessA(
        nullptr, cmd_buf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(write_pipe);
    if (!ok) {
        CloseHandle(read_pipe);
        return phon::Result<std::vector<uint8_t>>::failure(
            phon::ErrorCode::TransportError, "Could not launch curl.exe");
    }

    std::vector<uint8_t> data;
    std::array<uint8_t, 8192> buf{};
    DWORD nread = 0;
    while (ReadFile(read_pipe, buf.data(), static_cast<DWORD>(buf.size()), &nread, nullptr) && nread > 0) {
        if (data.size() + nread > kMaxResponseBytes) {
            TerminateProcess(pi.hProcess, 1);
            CloseHandle(read_pipe);
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            return phon::Result<std::vector<uint8_t>>::failure(
                phon::ErrorCode::TransportError, "Update download exceeded size limit");
        }
        data.insert(data.end(), buf.data(), buf.data() + nread);
    }
    CloseHandle(read_pipe);
    WaitForSingleObject(pi.hProcess, 25000);
    DWORD exit_code = 1;
    GetExitCodeProcess(pi.hProcess, &exit_code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (exit_code != 0) {
        return phon::Result<std::vector<uint8_t>>::failure(
            phon::ErrorCode::TransportError, "Update check request failed");
    }
    return phon::Result<std::vector<uint8_t>>::success(std::move(data));
#else
    int pipefd[2]{-1, -1};
    if (pipe(pipefd) != 0) {
        return phon::Result<std::vector<uint8_t>>::failure(
            phon::ErrorCode::TransportError, "Failed to create HTTP pipe");
    }

    const pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return phon::Result<std::vector<uint8_t>>::failure(
            phon::ErrorCode::TransportError, "Failed to spawn HTTP client");
    }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        const int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        char arg0[] = "curl";
        char arg1[] = "-fsSL";
        char arg2[] = "--proto";
        char arg3[] = "=https";
        char arg4[] = "--max-time";
        char arg5[] = "20";
        char arg6[] = "-A";
        char arg7[] = "OpenHaylou-Desktop/1.0";
        char* argv[] = {arg0, arg1, arg2, arg3, arg4, arg5, arg6, arg7, url_str.data(), nullptr};
        execvp("curl", argv);
        _exit(127);
    }

    close(pipefd[1]);
    std::vector<uint8_t> data;
    std::array<uint8_t, 8192> buf{};
    for (;;) {
        const ssize_t n = read(pipefd[0], buf.data(), buf.size());
        if (n > 0) {
            if (data.size() + static_cast<size_t>(n) > kMaxResponseBytes) {
                close(pipefd[0]);
                int st = 0;
                (void)waitpid(pid, &st, 0);
                return phon::Result<std::vector<uint8_t>>::failure(
                    phon::ErrorCode::TransportError, "Update download exceeded size limit");
            }
            data.insert(data.end(), buf.data(), buf.data() + n);
        } else if (n == 0) {
            break;
        } else if (errno != EINTR) {
            break;
        }
    }
    close(pipefd[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        return phon::Result<std::vector<uint8_t>>::failure(
            phon::ErrorCode::TransportError, "Could not reach GitHub Releases");
    }
    return phon::Result<std::vector<uint8_t>>::success(std::move(data));
#endif
}

std::optional<GitHubReleaseInfo> GitHubReleaseChecker::parse_release_json(std::string_view json_text) {
    size_t pos = skip_ws(json_text, 0);
    if (pos >= json_text.size() || json_text[pos] != '{') {
        return std::nullopt;
    }
    ++pos;

    GitHubReleaseInfo info{};
    while (pos < json_text.size()) {
        pos = skip_ws(json_text, pos);
        if (pos >= json_text.size() || json_text[pos] == '}') {
            break;
        }
        if (json_text[pos] == ',') {
            ++pos;
            continue;
        }
        std::string key;
        if (!parse_json_string(json_text, pos, key)) {
            break;
        }
        pos = skip_ws(json_text, pos);
        if (pos >= json_text.size() || json_text[pos] != ':') {
            break;
        }
        pos = skip_ws(json_text, pos + 1);
        if (pos >= json_text.size()) {
            break;
        }

        if (json_text[pos] == '"') {
            std::string val;
            if (!parse_json_string(json_text, pos, val)) {
                break;
            }
            if (key == "tag_name") info.tag_name = std::move(val);
            else if (key == "name") info.name = std::move(val);
            else if (key == "body") info.body = std::move(val);
            else if (key == "html_url") info.html_url = std::move(val);
        } else if (key == "assets" && json_text[pos] == '[') {
            ++pos;
            while (pos < json_text.size()) {
                pos = skip_ws(json_text, pos);
                if (pos >= json_text.size() || json_text[pos] == ']') {
                    if (pos < json_text.size()) ++pos;
                    break;
                }
                if (json_text[pos] == ',') {
                    ++pos;
                    continue;
                }
                if (json_text[pos] == '{') {
                    const size_t obj_end = skip_json_value(json_text, pos);
                    if (auto asset = parse_asset_object(json_text.substr(pos, obj_end - pos))) {
                        info.assets.push_back(std::move(*asset));
                    }
                    pos = obj_end;
                } else {
                    pos = skip_json_value(json_text, pos);
                }
            }
        } else {
            const size_t end = skip_json_value(json_text, pos);
            const std::string_view lit = json_text.substr(pos, end - pos);
            if (key == "prerelease") {
                info.prerelease = (lit == "true");
            } else if (key == "draft") {
                info.draft = (lit == "true");
            }
            pos = end;
        }
    }

    if (info.tag_name.empty()) {
        return std::nullopt;
    }
    return info;
}

std::vector<Sha256SumEntry> GitHubReleaseChecker::parse_sha256sums(std::string_view text) {
    std::vector<Sha256SumEntry> out;
    std::istringstream iss{std::string(text)};
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        size_t p = 0;
        while (p < line.size() && std::isspace(static_cast<unsigned char>(line[p]))) {
            ++p;
        }
        if (p >= line.size() || line[p] == '#') {
            continue;
        }
        if (p + 64 > line.size()) {
            continue;
        }
        const std::string_view hex = std::string_view(line).substr(p, 64);
        if (!is_hex_64(hex)) {
            continue;
        }
        size_t q = p + 64;
        if (q >= line.size() || !std::isspace(static_cast<unsigned char>(line[q]))) {
            continue;
        }
        while (q < line.size() && std::isspace(static_cast<unsigned char>(line[q]))) {
            ++q;
        }
        if (q < line.size() && line[q] == '*') {
            ++q;
        }
        std::string fname = line.substr(q);
        while (!fname.empty() && std::isspace(static_cast<unsigned char>(fname.back()))) {
            fname.pop_back();
        }
        // Strip optional "./" prefix
        if (starts_with(fname, "./")) {
            fname.erase(0, 2);
        }
        if (!fname.empty()) {
            out.push_back(Sha256SumEntry{to_lower_ascii(hex), std::move(fname)});
        }
    }
    return out;
}

std::optional<std::string> GitHubReleaseChecker::find_expected_sha256(
    const std::vector<Sha256SumEntry>& sums,
    std::string_view asset_filename) {
    for (const auto& entry : sums) {
        if (entry.filename == asset_filename) {
            return entry.sha256_hex_lower;
        }
    }
    // Also tolerate basename match if SHA256SUMS.txt has a path prefix like "dist/foo.phonota"
    for (const auto& entry : sums) {
        const size_t slash = entry.filename.find_last_of("/\\");
        if (slash != std::string::npos &&
            std::string_view(entry.filename).substr(slash + 1) == asset_filename) {
            return entry.sha256_hex_lower;
        }
    }
    return std::nullopt;
}

phon::Result<std::vector<uint8_t>> GitHubReleaseChecker::verify_firmware_asset_bytes(
    std::span<const uint8_t> asset_bytes,
    std::string_view asset_filename,
    std::string_view sha256sums_text) {
    if (asset_bytes.empty()) {
        return phon::Result<std::vector<uint8_t>>::failure(
            phon::ErrorCode::OtaVerificationFailed, "Downloaded firmware asset is empty");
    }
    const auto sums = parse_sha256sums(sha256sums_text);
    const auto expected = find_expected_sha256(sums, asset_filename);
    if (!expected.has_value()) {
        return phon::Result<std::vector<uint8_t>>::failure(
            phon::ErrorCode::OtaVerificationFailed,
            "SHA256SUMS.txt is missing an entry for " + std::string(asset_filename));
    }
    const std::string actual = to_lower_ascii(phon::sha256_hex(asset_bytes));
    if (actual != *expected) {
        return phon::Result<std::vector<uint8_t>>::failure(
            phon::ErrorCode::OtaVerificationFailed,
            "Firmware SHA-256 verification failed (digest mismatch)");
    }
    const auto pkg = phon::verify_phonota_bytes(asset_bytes);
    if (!pkg.ok() || pkg.value->image_size == 0) {
        return phon::Result<std::vector<uint8_t>>::failure(
            phon::ErrorCode::OtaVerificationFailed,
            "Downloaded firmware package failed .phonota signature/header verification");
    }
    return phon::Result<std::vector<uint8_t>>::success(
        std::vector<uint8_t>(asset_bytes.begin(), asset_bytes.end()));
}

phon::Result<GitHubReleaseInfo> GitHubReleaseChecker::fetch_latest_release(std::string_view owner_repo) const {
    const std::string url = "https://api.github.com/repos/" + std::string(owner_repo) + "/releases/latest";
    if (!is_allowed_github_url(url)) {
        return phon::Result<GitHubReleaseInfo>::failure(
            phon::ErrorCode::InvalidArgument, "Repository not in allowlist");
    }
    auto bytes_res = http_get_(url);
    if (!bytes_res.ok()) {
        return phon::Result<GitHubReleaseInfo>::failure(bytes_res.error.code, bytes_res.error.message);
    }
    std::string_view text(reinterpret_cast<const char*>(bytes_res.value->data()), bytes_res.value->size());
    auto parsed = parse_release_json(text);
    if (!parsed.has_value()) {
        return phon::Result<GitHubReleaseInfo>::failure(
            phon::ErrorCode::ProtocolError, "Could not parse GitHub release metadata");
    }
    return phon::Result<GitHubReleaseInfo>::success(std::move(*parsed));
}

UpdateCheckSummary GitHubReleaseChecker::check_for_updates(
    std::string_view current_app_version,
    bool phon_connected,
    std::string_view current_fw_version,
    bool fw_is_release,
    std::string_view fw_model_prefix) const {
    UpdateCheckSummary summary{};
    summary.checked = true;
    summary.checked_epoch_s = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();

    bool any_ok = false;
    std::string first_err;

    // 1. Desktop App release check
    {
        auto rel = fetch_latest_release("TheBakerCat/openhaylou-desktop");
        if (rel.ok() && !rel.value->draft) {
            any_ok = true;
            const SemVer local_sv = parse_semver(current_app_version);
            const SemVer remote_sv = parse_semver(rel.value->tag_name);
            if (remote_sv.valid && (!local_sv.valid || compare_semver(remote_sv, local_sv) > 0)) {
                summary.app_update.available = true;
                summary.app_update.tag_name = rel.value->tag_name;
                summary.app_update.title = rel.value->name.empty() ? rel.value->tag_name : rel.value->name;
                summary.app_update.changelog = rel.value->body;
                summary.app_update.html_url = rel.value->html_url;
                if (!rel.value->assets.empty()) {
                    summary.app_update.asset_name = rel.value->assets.front().name;
                    summary.app_update.asset_download_url = rel.value->assets.front().browser_download_url;
                }
            }
        } else if (!rel.ok()) {
            first_err = rel.error.message;
        }
    }

    // 2. Phon Firmware release check (only when Phon connected with a resolved board prefix)
    const std::string lower_prefix = to_lower_ascii(fw_model_prefix);
    if (phon_connected && !lower_prefix.empty()) {
        auto rel = fetch_latest_release("TheBakerCat/phon-fw");
        if (rel.ok() && !rel.value->draft) {
            any_ok = true;
            const SemVer remote_sv = parse_semver(rel.value->tag_name);
            const SemVer local_sv = parse_semver(current_fw_version);
            const bool newer = fw_is_release
                ? (remote_sv.valid && (!local_sv.valid || compare_semver(remote_sv, local_sv) > 0))
                : (remote_sv.valid && (!local_sv.valid || compare_semver(remote_sv, local_sv) > 0));
            if (newer) {
                std::string sha_url;
                std::string fw_name;
                std::string fw_url;
                for (const auto& a : rel.value->assets) {
                    const std::string lower = to_lower_ascii(a.name);
                    if (lower == "sha256sums.txt") {
                        sha_url = a.browser_download_url;
                    } else if (lower.size() > 8 &&
                               lower.compare(lower.size() - 8, 8, ".phonota") == 0 &&
                               !lower_prefix.empty() &&
                               starts_with(lower, lower_prefix)) {
                        fw_name = a.name;
                        fw_url = a.browser_download_url;
                    }
                }
                if (!fw_url.empty() && !sha_url.empty()) {
                    summary.fw_update.available = true;
                    summary.fw_update.tag_name = rel.value->tag_name;
                    summary.fw_update.title = rel.value->name.empty() ? rel.value->tag_name : rel.value->name;
                    summary.fw_update.changelog = rel.value->body;
                    summary.fw_update.html_url = rel.value->html_url;
                    summary.fw_update.asset_name = std::move(fw_name);
                    summary.fw_update.asset_download_url = std::move(fw_url);
                    summary.fw_update.sha256sums_url = std::move(sha_url);
                }
            }
        } else if (!rel.ok() && first_err.empty()) {
            first_err = rel.error.message;
        }
    }

    summary.ok = any_ok;
    if (!any_ok && !first_err.empty()) {
        summary.error_message = std::move(first_err);
    }
    return summary;
}

phon::Result<std::vector<uint8_t>> GitHubReleaseChecker::download_asset(std::string_view url) const {
    if (!is_allowed_github_url(url)) {
        return phon::Result<std::vector<uint8_t>>::failure(
            phon::ErrorCode::InvalidArgument, "Blocked non-allowlisted download URL");
    }
    return http_get_(url);
}

phon::Result<std::vector<uint8_t>> GitHubReleaseChecker::download_and_verify_firmware(
    std::string_view asset_download_url,
    std::string_view sha256sums_url,
    std::string_view asset_filename) const {
    if (!is_allowed_github_url(sha256sums_url) || !is_allowed_github_url(asset_download_url)) {
        return phon::Result<std::vector<uint8_t>>::failure(
            phon::ErrorCode::InvalidArgument, "Blocked non-allowlisted firmware download URL");
    }
    auto sums_res = http_get_(sha256sums_url);
    if (!sums_res.ok()) {
        return phon::Result<std::vector<uint8_t>>::failure(
            phon::ErrorCode::OtaVerificationFailed,
            "Could not download SHA256SUMS.txt: " + sums_res.error.message);
    }
    const std::string sums_text(
        reinterpret_cast<const char*>(sums_res.value->data()),
        sums_res.value->size());
    // Fail fast before downloading large firmware binary if SHA256SUMS.txt lacks the asset entry
    if (!find_expected_sha256(parse_sha256sums(sums_text), asset_filename).has_value()) {
        return phon::Result<std::vector<uint8_t>>::failure(
            phon::ErrorCode::OtaVerificationFailed,
            "SHA256SUMS.txt does not list " + std::string(asset_filename));
    }

    auto fw_res = http_get_(asset_download_url);
    if (!fw_res.ok()) {
        return phon::Result<std::vector<uint8_t>>::failure(
            phon::ErrorCode::TransportError,
            "Could not download firmware image: " + fw_res.error.message);
    }
    return verify_firmware_asset_bytes(*fw_res.value, asset_filename, sums_text);
}

} // namespace openhaylou::desktop
