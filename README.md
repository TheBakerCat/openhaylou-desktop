# OpenHaylou Desktop

[![build](https://img.shields.io/github/actions/workflow/status/thebakercat/openhaylou-desktop/ci.yml?style=flat-square&label=build)](https://github.com/TheBakerCat/openhaylou-desktop/actions/workflows/ci.yml)
[![release](https://img.shields.io/github/v/release/thebakercat/openhaylou-desktop?style=flat-square&color=555)](https://github.com/TheBakerCat/openhaylou-desktop/releases)
[![license](https://img.shields.io/badge/license-BSD--3--Clause-555?style=flat-square)](LICENSE)
[![Telegram](https://telegram-badge.vercel.app/api/telegram-badge?channelId=@thebakerc_at&style=flat-square)](https://t.me/thebakerc_at)

> [!NOTE]
> Most of this codebase was written with AI. If you find this unacceptable and are experiencing butthurt, feel free to leave this repository and write your own absolutely true implementation.

Cross-platform desktop app (macOS, Linux, Windows) for stock Haylou devices and headphones running [phon-fw](https://github.com/TheBakerCat/phon-fw), built on top of [libphon](https://github.com/TheBakerCat/libphon) and Cairo.

## Features

- Stock Haylou devices: ANC/transparency modes, EQ presets and custom EQ, touch remapping (on supported TWS models), and `.ufw` firmware updates.
- Phon firmware: parametric EQ & AutoEQ import, convolver and psychoacoustics, Smart ANC, LE Audio / Auracast / multipoint settings, device logs and crash reports, bank switching, and signed `.phonota` OTA updates.

## Download

Prebuilt packages for macOS, Linux, and Windows are available on the [Releases](https://github.com/TheBakerCat/openhaylou-desktop/releases) page.

## Build & test

Prerequisites: CMake >= 3.20, Ninja, C++20 compiler, SDL3, Cairo, FreeType, HarfBuzz.
On macOS: `brew install sdl3 cairo freetype harfbuzz pkg-config ninja`.

```bash
git clone --recursive https://github.com/TheBakerCat/openhaylou-desktop.git
cd openhaylou-desktop
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

Presets and cross-build helper:

```bash
python3 scripts/cross_build.py --doctor
cmake --preset macos-arm64
cmake --build --preset macos-arm64
```

## Related projects

- Firmware: [phon-fw](https://github.com/TheBakerCat/phon-fw) · Library: [libphon](https://github.com/TheBakerCat/libphon)
- Other platforms: [Android](https://github.com/TheBakerCat/openhaylou-android) · [iOS](https://github.com/TheBakerCat/openhaylou-ios)

## License

BSD-3-Clause. See [`LICENSE`](LICENSE).
