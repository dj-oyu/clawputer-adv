# clawputer-adv

M5Stack Cardputer ADV（ESP32-S3FN8、PSRAM なし、240×135 LCD）向けの次世代ファームウェアプロジェクト。

## コンセプト（検討中）

- **UI / 描画基盤**: 自作 retained-mode UI エンジン `mu` に一本化（Cardputer ADV の GDMA 直接ストリップ転送＋キーボードナビゲーション対応）
- **アバター中心設計**: 共通の `AvatarState` を持つ 2D / 3D デュアルレンダラ
  - 常駐は軽量な **ベクター＋バネ物理の 2D アバター**
  - ステージ／鑑賞／ダンス時は **3D（`ayatsuri` コア）** に切替
- **PSP 的メディア・背景体験**: 常駐 MP3/Opus 音声サービス＋時間帯・音楽連動の背景シーン（どの画面からもショートカット 1 発でミニ HUD 操作可能）
- **`zclaw` × QuickJS サンドボックス**: upstream 素の QuickJS を AI エージェントのハードウェアハック用ツール（GPIO/I2C/UART/ADC 等のワンショット実行＆定期プローブ、内部バス保護ガード付き）として統合
- **実用アプリ**: BGM 付きで読める EPUB リーダー（＋設定・Wi-Fi・SKK 入力）
- **メモリ調停（334 KiB）**: 両立を目指しつつ、逼迫時は `zclaw` 優先で重い背景や MP3 を優雅に退避（Yield）→ 復帰

## インタラクティブモック

仕様を固める前に体験を検証するための HTML モック（240×135 ベース、Three.js 3D ステージ、Web Audio シンセ、DRAM 予算シミュレータ付き）：

- `mock/clawputer_mock.html` をブラウザで開いて操作できます。
