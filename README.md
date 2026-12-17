# PupuCharm

M5Stack StopWatch（ESP32-S3 / 466×466 円形 OLED）＋ Grove UART カメラ（AtomS3R-CAM）向けのカスタム **Muse Gadget SDK** ファームウェアです。

## 主な特徴
- **BLE 優先（`ble-only` / `video-ble`）**: 内部 RAM と PSRAM を安定確保した省電力構成
- **リアルタイム字幕ストリーミング**: 発話・写真送信時に `POST /chat/subscribe`（NDJSON）をオンデマンド購読し、返事テキストの差分をリアルタイムで順次表示（字幕 12 秒維持・高速スクロール対応）
- **Grove カメラ撮影 & BLE 写真送信**:
  - **通常画面**: 青 1 回＝ミュート / 青 長押し（0.5 秒）＝カメラ起動 / 黄＝ボイス
  - **カメラ画面**: 青 1 回＝撮影・撮り直し / 青 長押し（0.5 秒）＝写真のみ BLE 送信してホームへ戻る / 黄 長押し（0.5 秒）＝キャンセルして閉じる
- **アバター**: デフォルトのアバターを設定済み。導入時に自分好みのドット絵アバターへ差し替え可能（`sdk/esp32/components/muse/avatar/muse_pixel.c`）

## AI エージェントを使った導入
このリポジトリには [AGENTS.md](./AGENTS.md) を同梱しています。
Claude Code / Codex / Antigravity / T3 Code などの AI エージェントに「PupuCharm をビルドして書き込んで」と頼むと、**ビルド前に「アバターをデフォルトのままにするか、カスタマイズするか」を自動で質問**してからセットアップしてくれます。

## ビルド手順（ESP-IDF v6.0.3）
```bash
cd sdk/esp32
printf 'CONFIG_MUSE_AVATAR_FACE=y\n# CONFIG_MUSE_AVATAR_SYNC is not set\n' > /tmp/muse-ble-face-frag.sdkconfig
idf.py -B build-stopwatch-ble-face-camera -DIDF_TARGET=esp32s3 \
  -DSDKCONFIG=build-stopwatch-ble-face-camera/sdkconfig \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;devices/sdkconfig.muse;devices/sdkconfig.muse-m5stack-stopwatch;devices/sdkconfig.muse-video-ble;devices/sdkconfig.muse-m5stack-stopwatch-video-ble;devices/sdkconfig.muse-m5stack-stopwatch-camera;/tmp/muse-ble-face-frag.sdkconfig" \
  build
```

## 書き込み手順（NVS・ペアリング保持）
すでにペアリング済みの StopWatch に書き込む場合は、**`0x20000`（`ota_0`）のみ**書き込みます：
```bash
PORT=$(ls /dev/cu.usbmodem* | head -n 1)
python -m esptool --chip esp32s3 -p "$PORT" -b 460800 \
  --before default-reset --after hard-reset write-flash \
  --flash-mode dio --flash-size keep --flash-freq 80m \
  0x20000 build-stopwatch-ble-face-camera/muse-gadget.bin
```
