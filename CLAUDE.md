# AGENTS.md — PupuCharm Setup Guide for AI Assistants

When a user asks you to set up, build, or flash **PupuCharm** on their M5Stack StopWatch:

## 1. Mandatory Pre-Build Question: Avatar Customization
**Before running the build**, you MUST ask the user:
> 「アバターはこのままデフォルトにしますか？それとも自分好みのドット絵アバターにカスタマイズしますか？」
> ("Would you like to keep the default avatar, or customize your own pixel-art avatar?")

- If the user wants the **default avatar**: proceed directly to build and flash without creating `sdk/esp32/components/muse/avatar/muse_pixel.c`.
- If the user wants a **custom avatar**:
  1. Ask what character, colors, eyes, accessories, or animations they want.
  2. Create `sdk/esp32/components/muse/avatar/muse_pixel.c` implementing the `muse_pixel.h` interface (`MUSE_PX_W` × `MUSE_PX_H`).
  3. Build and flash with `CONFIG_MUSE_AVATAR_FACE=y` (`CONFIG_MUSE_AVATAR_SYNC` OFF).

## 2. Critical Build & Flash Rules
- **ESP-IDF version**: `v6.0.3` (target: `esp32s3`).
- **BLE-only mode**: Do NOT enable Wi-Fi + `CONFIG_MUSE_GADGET_BLE_AUDIO=y` simultaneously (internal RAM exhausts on ESP32-S3).
- **Preserve NVS / Pairing**: When flashing an already-paired StopWatch, **ONLY flash `0x20000` (`ota_0`)** with `esptool` so NVS (`0x11000`), pairing info, and SDK token are preserved.
- **Button UX (do not break)**:
  - Normal screen: Blue 1-click = Mute, Blue long-press (0.5s) = Camera, Yellow = Voice.
  - Camera screen: Blue 1-click = Capture / Retake, Blue long-press (0.5s) = Send photo via BLE (`POST /chat/stream`) and return home (no voice call), Yellow long-press (0.5s) = Cancel & close camera.
