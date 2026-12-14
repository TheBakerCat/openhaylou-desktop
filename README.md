# OpenHaylou Desktop Studio

Cross-platform desktop studio (**macOS / Linux / Windows**) for **Phon** custom headphone firmware and **OpenHaylou** stock Bluetooth audio devices, powered by [`libphon`](deps/libphon), **SDL3**, **Cairo**, **FreeType**, and **HarfBuzz**.

## Features

- **Phon BLE GATT Studio**:
  - **64-Band Pro PEQ Studio**: Real-time RBJ biquad curve editor, AutoEQ `.txt` / Squiglink JSON import, target emulations, auto-preamp headroom guard, solo/bypass, and flash Save/Revert.
  - **Smart ANC Lab**: Quiet Room modes, Wind & Hood mitigation, Anti-Shock DRC, Hum Notch Tracker, Speak-to-Chat, Transparency Profiles, and Fit-Seal Calibration.
  - **Psychoacoustics & Convolver**: Fletcher-Munson ISO 226 compensation, BS2B crossfeed + M/S stereo width, Tube Warmth / Psycho-Bass, and 48 kHz `.wav`/`.irs` stereo convolver upload.
  - **Wave 3 Ecosystem & Recovery**: Dual-mode Multipoint, Google Fast Pair & Microsoft Swift Pair, Find-My Siren & offline beacons, `.phonota` dual-bank OTA updates, and silent crash dump export.
- **OpenHaylou Stock Device Support**:
  - 37 Haylou headphone/earbud models via RFCOMM/SPP control, ANC & 10-band Custom EQ, touch gesture remapping, and JieLi `.ufw` RCSP OTA.
  - Built-in hardware simulator (`SimulatedS40Transport`) for offline testing and UI previewing.

## Building & Testing

### Prerequisites

- **CMake** >= 3.20, **Ninja**, **C++20** compiler (AppleClang / GCC / MinGW / MSVC)
- **SDL3**, **Cairo**, **FreeType**, **HarfBuzz** (`brew install sdl3 cairo freetype harfbuzz pkg-config ninja` on macOS)

### Out-of-Source CMake + CTest

```sh
git clone --recursive <repo-url>
cd openhaylou-desktop
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

On macOS this produces `build/openhaylou_desktop` and stages `build/OpenHaylou.app`.

### CMake Presets & Cross-Build Helper

```sh
python3 scripts/cross_build.py --doctor
cmake --preset macos-arm64
cmake --build --preset macos-arm64
```

## License

Licensed under the **3-Clause BSD License** (`BSD-3-Clause`). See [`LICENSE`](LICENSE).
