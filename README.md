# clawputer-adv

M5Stack Cardputer ADV（ESP32-S3FN8、PSRAM なし、240×135 LCD ＋ 外部 MSP2807 320×240 対応）向けの次世代ファームウェアプロジェクト。

## ドキュメントとモック

* **仕様書**: [docs/spec.md](docs/spec.md)
* **Quint 形式仕様**: [spec/clawputer.qnt](spec/clawputer.qnt) / [spec/clawputer_test.qnt](spec/clawputer_test.qnt)
* **インタラクティブ HTML モック**: [mock/clawputer_mock.html](mock/clawputer_mock.html)（実寸比デュアルスクリーン・Three.js 3D Signage・Web Audio・セル型 QuickJS ノートブック・DRAM シミュレータ）

## 開発・検証コマンド（TDD ハーネス）

```powershell
# フォーマット適用 (clang-format)
pwsh -File tools/harness/fmt.ps1

# Lint + Format + Quint-C パリティ + Quint 検証 + C11 ホストテスト (zig cc + UBSan)
pwsh -File tools/harness/test.ps1

# Quint をスキップして C テストだけ高速に回す
pwsh -File tools/harness/test.ps1 -SkipQuint
```
