/*
 * Copyright (c) 2026 Oleg Mishlanov
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "platform/platform_bridge.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <string>

namespace openhaylou::desktop::platform {

namespace {

std::string to_lower_ascii(std::string_view input) {
    std::string out(input);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

bool is_hex_char(char c) {
    return std::isxdigit(static_cast<unsigned char>(c)) != 0;
}

// Scrubs inline 6-octet hex MAC patterns (`XX:XX:XX:XX:XX:XX` or hyphenated) inside any text.
std::string scrub_inline_mac_patterns(std::string text) {
    if (text.size() < 17) {
        return text;
    }
    for (size_t i = 0; i + 17 <= text.size(); ++i) {
        const char sep = text[i + 2];
        if (sep != ':' && sep != '-') {
            continue;
        }
        bool match = true;
        for (size_t oct = 0; oct < 6; ++oct) {
            const size_t base = i + oct * 3;
            if (!is_hex_char(text[base]) || !is_hex_char(text[base + 1])) {
                match = false;
                break;
            }
            if (oct < 5 && text[base + 2] != sep) {
                match = false;
                break;
            }
        }
        if (match) {
            text.replace(i, 17, "XX:XX:XX:XX:XX:XX");
            i += 16;
        }
    }
    return text;
}

} // namespace

std::string redact_mac_address(std::string_view /*raw_mac_or_any*/) {
    return "XX:XX:XX:XX:XX:XX";
}

std::string make_stable_bt_token(std::string_view prefix, std::string_view raw_address) {
    std::string hex_only;
    hex_only.reserve(12);
    for (unsigned char c : raw_address) {
        if (std::isxdigit(c)) {
            hex_only.push_back(static_cast<char>(std::tolower(c)));
        }
    }
    std::string normalized;
    if (hex_only.size() == 12) {
        normalized.reserve(17);
        for (size_t i = 0; i < 6; ++i) {
            if (i > 0) {
                normalized.push_back(':');
            }
            normalized.push_back(hex_only[i * 2]);
            normalized.push_back(hex_only[i * 2 + 1]);
        }
    } else {
        normalized = to_lower_ascii(raw_address);
    }

    uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : normalized) {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    char hex_buf[17]{};
    std::snprintf(hex_buf, sizeof(hex_buf), "%016llx", static_cast<unsigned long long>(hash));
    return std::string(prefix) + hex_buf;
}

bool looks_like_haylou_device_name(std::string_view name) {
    const std::string lower = to_lower_ascii(name);
    static constexpr std::string_view kPatterns[] = {
        "haylou", "s40", "s35", "s30", "flowbuds", "flowloop",
        "mori", "purfree", "earhook", "airfree", "w1 anc", "x1"
    };
    for (std::string_view pat : kPatterns) {
        if (lower.find(pat) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::string sanitize_device_label(std::string_view raw_label, std::string_view fallback_label) {
    std::string cleaned;
    cleaned.reserve(raw_label.size());
    for (unsigned char ch : raw_label) {
        if (ch >= 0x20 && ch != 0x7F) {
            cleaned.push_back(static_cast<char>(ch));
        }
    }

    // Trim whitespace
    while (!cleaned.empty() && std::isspace(static_cast<unsigned char>(cleaned.front()))) {
        cleaned.erase(cleaned.begin());
    }
    while (!cleaned.empty() && std::isspace(static_cast<unsigned char>(cleaned.back()))) {
        cleaned.pop_back();
    }
    if (cleaned.empty()) {
        return std::string(fallback_label);
    }

    cleaned = scrub_inline_mac_patterns(std::move(cleaned));

    // Strip personal possessive prefixes ("Owner's AirPods" / "Owner’s Headphones") -> Zero PII
    const std::string apostrophe_ascii = "'s ";
    const std::string apostrophe_utf8  = "\xE2\x80\x99s ";
    if (const auto pos = cleaned.find(apostrophe_ascii); pos != std::string::npos) {
        cleaned = cleaned.substr(pos + apostrophe_ascii.size());
    } else if (const auto pos_u8 = cleaned.find(apostrophe_utf8); pos_u8 != std::string::npos) {
        cleaned = cleaned.substr(pos_u8 + apostrophe_utf8.size());
    }

    if (cleaned.empty()) {
        return std::string(fallback_label);
    }
    return cleaned;
}

} // namespace openhaylou::desktop::platform
