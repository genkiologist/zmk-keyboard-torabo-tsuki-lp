
[torabo-tsuki LP](https://github.com/sekigon-gonnoc/torabo-tsuki-lp)用のZMKファームウェア

* _centralがついているuf2をトラックボールがついている方に、_peripheralを反対側に書き込んでください
* キーマップはkeymap-editorおよびzmk-studioで編集できます
## ブランチ `claude/project-thread-8lgphc`（2026-12-06）— torabo-tsuki-lp-OM-Arranged 基板用

自作基板 **torabo-tsuki-lp-OM-Arranged**（4行×5列×左右＝40キー、BMP Boost＋単四1本、OT＝格子版／RS＝カラムスタッガード版。回路は同じ）用。
`torabo-tsuki-lp-master3`（6f0aed4）から分岐。キーマップ・レイヤー・コンボ・マクロ・トラックボール設定は master3 のまま、キーの位置だけ 66 → 40 に移した。

| 信号 | BMP ピン（Pro Micro 番号） | GPIO | 設定 |
|---|---|---|---|
| COL0〜COL4 | 9 / 16 / 10 / 15 / 11 | P0.22 / P1.14 / P0.23 / P1.15 / P1.00 | `kscan0` col-gpios（入力・プルダウン） |
| ROW0〜ROW3 | 20 / 19 / 18 / 17 | P0.05 / P0.00 / P0.30 / P0.03 | `kscan0` row-gpios（row2col） |
| SCLK / SDIO | 5 / 6 | P0.18 / P0.16 | `spi0_default`（master3 と同じ） |
| MOTION / CS / センサ電源 | 7 / 8 / 1 | P0.19 / P0.20 / P0.08 | snippet `input-trackball`（master3 と同じ） |
| LED | 2 | P0.11 | `&bmp 2`（master3 と同じ） |
| RE-A / RE-S / RE-B（J2） | 12 / 13 / 14 | P1.03 / P0.09 / P0.10 | 未設定（master3 にもエンコーダの定義は無い） |

* 根拠: KiCad の回路図 `torabo-tsuki-lp-OM-Arranged-main.kicad_sch` の BLEMicroPro シンボル（ピン名＝GPIO 番号）と、基板 `-main.kicad_pcb` の U1 パッドのネット。OT と RS で U1・スイッチ・ダイオードのネットは一致。
* 右手も同じ基板を同じ面を上にして使う（鏡像ではない）ので、左右とも COL0 が左端。右手は `col-offset = <5>`。
* master3 との差: P1.14 が ROW4 → COL1、P1.15 が COL1 → COL3、P0.10 / P0.09 / P1.03 は列から外れた。
* 書き込みは master3 と同じ: `_central` を右手（トラックボール側）、`_peripheral` を左手。キーの並びが変わるので最初に左右とも `settings_reset` を焼いてから書く。
