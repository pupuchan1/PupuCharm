# PupuCharm

**M5Stack StopWatch**（ESP32-S3 / 466×466 円形 OLED）と **AtomS3R-CAM**（Grove UART 接続カメラ）を組み合わせて、**BLE（Bluetooth）だけで音声会話・カメラ撮影＆写真送信・リアルタイム字幕表示**ができるカスタム **Muse Gadget SDK** ファームウェアです。

![PupuCharm（Muse Charmもどき）](images/pupucharm.jpg)

ケース（StopWatch＋AtomS3R-CAM 用、3D プリント）のデータは MakerWorld で公開しています：
https://makerworld.com/ja/models/3807624-m5stack-stopwatch-atoms3r-camkesu-3patsu

---

## できること

- **BLE 優先の安定動作（`ble-only` / `video-ble`）**
  - ESP32-S3 で Wi-Fi と BLE オーディオを同時稼働させると内部 RAM が枯渇するため、BLE 専用構成で PSRAM 2MB 以上・内部 RAM を安定確保しています。
- **リアルタイム字幕ストリーミング（ラグ解消）**
  - 黄色ボタンで話しかけたときや写真送信後に、`mg.session`（BLE デバイスセッション）経由で `POST /chat/subscribe`（NDJSON）をオンデマンド購読し、AI の返事テキストをリアルタイムで順次表示します。
  - 待機時は購読を閉じるためバッテリー消費を抑えます。字幕は 12 秒間表示を維持し、読みやすく高速スクロールします。
- **Grove カメラ撮影 & BLE 写真送信**
  - 使うときだけ StopWatch 側の M5PM1 5V 昇圧（`PMIC_PWR_5V_OUT`）で AtomS3R-CAM に給電してライブプレビューを表示します。
  - **ベストショット撮影**では、GC0308 の自動露出を保ち、シャッター前後の画像の鮮明さと内蔵ジャイロの動きから、手ブレの少ない 1 枚を選びます。操作はこれまでと同じです。
  - 撮影した写真は BLE 経由で `POST /chat/stream` に直接送信し、通話に入らずホームへ戻ります（ステータス表示：`Sending photo...` → `Photo sent` / `Photo failed`）。
- **ドット絵アバター対応（デフォルト同梱・カスタマイズ自由）**
  - 初期状態ではデフォルトのアバターが表示されます。
  - `sdk/esp32/components/muse/avatar/muse_pixel.c` を配置することで、自分好みのドット絵アニメーションアバターに差し替えできます。

---

## 必要なハードウェアと配線

### 用意するもの
1. **M5Stack StopWatch**（ESP32-S3, 466×466 円形 OLED）
2. **AtomS3R-CAM**（カメラモジュール）※後述の UART カメラファームウェアを書き込み済みのもの
3. **Grove HY2.0-4P ケーブル**（標準の 1:1 ストレートケーブル）
4. **USB-C ケーブル**（PC との接続・書き込み用）

### 配線（Grove HY2.0-4P ケーブル 1 本で接続）
| Grove 線色 | StopWatch 側 | 方向 | AtomS3R-CAM 側 | 役割 |
|---|---|---|---|---|
| 黒 | GND | ↔ | GND | グラウンド |
| 赤 | 5V（M5PM1 昇圧） | → | 5V | カメラ電源（カメラ起動時のみ ON） |
| 白 | G10（RX） | ← | G2（TX） | カメラ → StopWatch（JPEG 受信） |
| 黄 | G11（TX） | → | G1（RX） | StopWatch → カメラ（制御コマンド） |

> **カメラ側（AtomS3R-CAM）のファームウェアについて**
> このリポジトリの `camera-fw/atoms3r-cam-uart/` に、AtomS3R-CAM 側のソースコードとビルド済みバイナリ（`camera-fw/prebuilt/atoms3r-cam-uart.bin`）を同梱しています。
> StopWatch 側のドライバ（`sdk/esp32/components/muse/boards/stopwatch_camera.c`）と **UART1 / 921600 bps** で通信します：
> - パケットヘッダ: `0xAA 0x55` + CRC16-CCITT
> - コマンド（StopWatch → カメラ）: `0x01 PING` / `0x02 PREVIEW_ON` / `0x03 PREVIEW_OFF` / `0x04 CAPTURE`
> - レスポンス（カメラ → StopWatch）: `0x01 PREVIEW_JPEG` / `0x02 STILL_JPEG` / `0x81 READY` / `0x82 ERROR`
>
> ※カメラを使わない場合でも、StopWatch 単体で音声会話・リアルタイム字幕・アバター機能はそのまま動作します。

---

## ボタン操作

カメラ関連は **青ボタン**、ボイス関連は **黄ボタン** に統一しています。

### 通常画面
| 操作 | 動作 |
|---|---|
| **青 1 回押し** | ミュート（スピーカー ON / OFF） |
| **青 長押し（0.5 秒）** | カメラ起動 |
| **黄 ボタン** | ボイス会話（Push-to-Talk） |

### カメラ画面
| 操作 | 動作 |
|---|---|
| **青 1 回押し** | 撮影（静止画プレビュー固定）／撮影後にもう 1 回で撮り直し |
| **青 長押し（0.5 秒）** | 撮影した写真を BLE で送信してホームに戻る |
| **黄 長押し（0.5 秒）** | 送信せずにカメラを閉じる（キャンセル） |

---

## 導入時の注意点（Wi-Fi・SDK トークン・NVS）

- **Wi-Fi は不要です（BLE のみで完結）**
  - 音声会話・カメラ撮影・写真送信・リアルタイム字幕のすべてが **スマホの Muse アプリとの Bluetooth（BLE）接続だけ** で動作します。StopWatch 側で Wi-Fi に繋ぐ必要はありません。
  - ※ESP32-S3 で Wi-Fi と BLE オーディオを同時稼働させると内部 RAM が枯渇して起動不可になるため、あえて BLE 専用構成（`ble-only`）にしています。
- **SDK トークン（`CONFIG_GADGET_SDK_TOKEN`）について**
  - **すでに公式ファーム等でペアリング済みの StopWatch** に `0x20000` のみ上書きする場合は、NVS 内のペアリング情報とトークンがそのまま残るため**再設定は不要**です。
  - **新品・初期化済みの StopWatch** に初めて書き込む場合は、`gadgets.muse.ai` で取得した SDK トークンを `idf.py menuconfig` → `ESP32 Device SDK` で設定してからビルドしてください。
- **NVS（`0x11000`）を消さないこと**
  - 2 回目以降の更新時は必ず `0x20000`（`ota_0`）のみ書き込みます。`erase-flash` や全体書き込みをするとペアリングが消えて再設定が必要になります。

---

## 仕組み（内部でどういう処理をしているか）

### 1. 音声会話とリアルタイム字幕の流れ
1. **黄色ボタン押下**: `glue_press()` がスマホとの BLE 音声通話（`mg_ble_press()`）を開始すると同時に、PSRAM 上の軽量タスクを起動して BLE デバイスセッション（`mg.session`）経由で `POST /chat/subscribe`（NDJSON）を購読します。
2. **リアルタイム順次表示**: AI が返答を生成し始めると、`delta.text_append` イベントが 1 チャンクずつ届き、即座に画面の字幕帯へ追記・スクロール表示します（スマホ側で全文生成を待たないためラグが大幅に減ります）。
3. **自動クローズ＆省電力**: 返答完了イベント（`delta.message_done` / `message.assistant`）またはタイムアウトで購読ストリームを自動終了するため、待機中の通信・バッテリー消費は増えません。
4. **重複表示の自動スキップ**: 後からスマホアプリ経由で同じ文面の字幕が BLE で届いた場合は、先頭 48 バイト一致で自動スキップします（別の新しい返答は 0 秒遅延で即表示されます）。

### 2. カメラ撮影と BLE 写真送信の流れ
1. **青ボタン長押し（0.5 秒）で起動**: StopWatch の M5PM1 5V 昇圧（`PMIC_PWR_5V_OUT`）を ON にして AtomS3R-CAM に給電し、UART1（921600 bps）でプレビュー JPEG を受信・デコードして円形画面に表示します。
2. **青ボタン 1 回押しで撮影**: カメラが撮影指示を受けた時点の約 185 ms 前から 145 ms 後までを候補に、画面中央の鮮明さ、露光中の角速度、撮影指示との時間差で 1 枚を選びます。後続フレームを待つため約 0.2 秒かかります。選んだ静止画を表示し、もう 1 回押すと撮り直せます。
3. **青ボタン長押し（0.5 秒）で送信**: カメラを閉じて 5V 給電を即座に OFF（省電力）にし、通話には入らず PSRAM タスクで JPEG を Base64 化して `mg.session` 経由で `POST /chat/stream` へ送信します（`Sending photo...` → `Photo sent` / `Photo failed`）。送信成功後に `POST /chat/subscribe` を開き、AI からの写真への返事をリアルタイム字幕で表示します。
4. **黄ボタン長押し（0.5 秒）でキャンセル**: 写真を送らずにカメラを閉じ、5V 給電を OFF にしてホームへ戻ります。

---

## かんたん導入（AI エージェントを使う場合・おすすめ）

このリポジトリには AI エージェント向けの導入ガイド（[AGENTS.md](./AGENTS.md) / [CLAUDE.md](./CLAUDE.md)）を同梱しています。

Claude Code / Codex / Antigravity / T3 Code などの AI ツールでこのリポジトリを開き、次のように伝えるだけでセットアップできます：

> 「このリポジトリの PupuCharm をビルドして、USB 接続した M5Stack StopWatch に書き込んでください」

ビルド前に AI から **「アバターをデフォルトのままにしますか？それともカスタマイズしますか？」** と自動で質問されるので、好みに合わせて選んでください。

---

## 手動でのビルド・書き込み手順

### 1. 前提環境
- **ESP-IDF v6.0.3**（ターゲット: `esp32s3`）
- `cmake`, `ninja`, `esptool`

```bash
# ESP-IDF v6.0.3 の環境を有効化
. ~/esp/esp-idf/export.sh
```

### 2. ビルド
```bash
cd sdk/esp32
printf 'CONFIG_MUSE_AVATAR_FACE=y\n# CONFIG_MUSE_AVATAR_SYNC is not set\n' > /tmp/muse-ble-face-frag.sdkconfig

idf.py -B build-stopwatch-ble-face-camera -DIDF_TARGET=esp32s3 \
  -DSDKCONFIG=build-stopwatch-ble-face-camera/sdkconfig \
  -DSDKCONFIG_DEFAULTS="sdkconfig.defaults;devices/sdkconfig.muse;devices/sdkconfig.muse-m5stack-stopwatch;devices/sdkconfig.muse-video-ble;devices/sdkconfig.muse-m5stack-stopwatch-video-ble;devices/sdkconfig.muse-m5stack-stopwatch-camera;/tmp/muse-ble-face-frag.sdkconfig" \
  build
```

ビルドが成功すると `build-stopwatch-ble-face-camera/muse-gadget.bin` が生成されます。

### 3. 書き込み（NVS・ペアリング保持）
すでに Muse アプリとペアリング済みの StopWatch に書き込む場合は、NVS（`0x11000`）やペアリング情報・SDK トークンを消さないよう、**`0x20000`（`ota_0`）のみ**書き込みます：

```bash
# macOS の例（Linux の場合は /dev/ttyACM0 等に置き換え）
PORT=$(ls /dev/cu.usbmodem* | head -n 1)
python -m esptool --chip esp32s3 -p "$PORT" -b 460800 \
  --before default-reset --after hard-reset write-flash \
  --flash-mode dio --flash-size keep --flash-freq 80m \
  0x20000 build-stopwatch-ble-face-camera/muse-gadget.bin
```

> **初めて StopWatch に書き込む場合**（ブートローダーやパーティションテーブルが未書き込みの個体）は、初回のみ `idf.py -B build-stopwatch-ble-face-camera -p "$PORT" flash` で全体を書き込んでください。2 回目以降は上記の `0x20000` のみ書き込みで設定を維持したまま更新できます。

### 4. カメラ側（AtomS3R-CAM）のビルド・書き込み手順
ベストショット機能はカメラ側だけの更新で使えます。プレビュー中は最大 10 枚の候補を PSRAM に保持し、プレビュー終了時に破棄します。ジャイロのデータが足りない場合は鮮明さと時間差で選びます。GC0308 以外のセンサーや候補用メモリを確保できない場合は通常の単写に戻ります。BMI270 の設定データとライセンスは [bmi270_config.h](camera-fw/atoms3r-cam-uart/main/bmi270_config.h) に収録しています。

AtomS3R-CAM を USB-C で PC に接続し、ソースからビルド＆書き込みします：

```bash
cd camera-fw/atoms3r-cam-uart
idf.py set-target esp32s3
idf.py build
idf.py -p "$PORT" flash
```

すでにブートローダー等が書き込まれている AtomS3R-CAM のアプリ領域（`0x10000`）だけを更新したい場合は、同梱のビルド済みバイナリも使えます：
```bash
python -m esptool --chip esp32s3 -p "$PORT" -b 460800 \
  --before default-reset --after hard-reset write-flash \
  0x10000 camera-fw/prebuilt/atoms3r-cam-uart.bin
```

---

## アバターのカスタマイズ方法

1. `sdk/esp32/components/muse/avatar/muse_pixel.c` を作成し、`muse_pixel.h` のインターフェース（`MUSE_PX_W` × `MUSE_PX_H`）を実装します。
2. 上記のビルド手順で再ビルド・`0x20000` へ書き込みます。
3. StopWatch の `Settings → Watch face` からドット絵アバターと静止画（`face.jpg`）を切り替えられます。

---

## 主な変更ファイル（ベース SDK からの差分）

- `sdk/esp32/main/muse_glue.c`: BLE 経由の写真送信（`POST /chat/stream`）、オンデマンド字幕購読タスク（`POST /chat/subscribe`）
- `sdk/esp32/components/muse/muse_subs.c` / `muse_subs.h` / `muse_subs_core.h`: リアルタイム字幕の直接追記・同一文面重複スキップ・字幕維持時間 12 秒／高速スクロール設定
- `sdk/esp32/components/muse/muse_input.c`: カメラ時のボタン統一（青＝撮影・送信、黄長押し＝キャンセル）およびカメラ中の誤発火ガード
- `sdk/esp32/components/muse/boards/stopwatch_camera.c` / `stopwatch_camera.h`: Grove UART カメラドライバ・プレビュー・シャッター・ガイド消去処理
- `sdk/esp32/components/muse/muse_ui.c`: カメラ終了時のガイド確実消去と画面再描画

---

## ライセンス

ベースとなっている Muse Gadget SDK のライセンス（`sdk/LICENSE`）に従います。
