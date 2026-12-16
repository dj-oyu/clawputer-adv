# clawputer-adv

M5Stack Cardputer ADV（ESP32-S3FN8、PSRAM なし、240×135 LCD ＋ 外部 MSP2807 320×240 対応）向けの次世代ファームウェアプロジェクト。

## ドキュメントとモック

* **仕様書**: [docs/spec.md](docs/spec.md)
* **Quint 形式仕様**: [spec/clawputer.qnt](spec/clawputer.qnt) / [spec/clawputer_test.qnt](spec/clawputer_test.qnt)
* **UI の完成目標**: [インタラクティブ HTML モック](mock/clawputer_mock.html)の端末画面と操作を、Cardputer ADV 上で `mu` を使って再現する。[実機の受け入れ基準](docs/spec.md#0-ui-の完成条件)
* [Astraの芸術監督としての責務とUIレビュー](docs/interface-art-direction.md)

## 開発・検証コマンド（TDD ハーネス）

```powershell
# フォーマット適用 (clang-format)
pwsh -File tools/harness/fmt.ps1

# Lint + Format + Quint-C パリティ + Quint 検証 + C11 ホストテスト (zig cc + UBSan)
pwsh -File tools/harness/test.ps1

# Quint をスキップして C テストだけ高速に回す
pwsh -File tools/harness/test.ps1 -SkipQuint
```

## QEMUでの動作確認

```powershell
# ファームウェアをビルドしてブラウザ用ブリッジを起動
pwsh -File tools/emu/run_qemu.ps1

# 既存イメージで評価用HTTPサーバーを起動
pwsh -File tools/emu/run_qemu.ps1 -RunOnly -EvalServer

# ESP-IDFプロファイルとQEMU実行ファイルの場所を指定
pwsh -File tools/emu/run_qemu.ps1 -IdfProfile C:/Espressif/tools/Microsoft.v6.2.PowerShell_profile.ps1 -QemuPath C:/path/to/qemu-system-xtensa.exe

# 評価サーバーのUART通信テスト
node --test test/host/eval_uart.test.mjs
```

`-BuildOnly` は `build_qemu/qemu_flash.bin` を生成します。評価サーバーの既定ポートは
`18766` で、`POST /eval` にJSソースまたは `{"code":"1 + 2","run":"smoke"}` を送れます。
JSソースの上限はUTF-8で4,095バイトです。
結果とヒープ指標は `build_qemu/eval-logs` にJSONLで保存します。評価がタイムアウトした場合は、
UART上の状態応答を確認してから次の評価を送ります。

実機向けの `sdkconfig.defaults` では、Cardputer ADV本体のST7789V2とバックライトを初期化し、USB Serial/JTAGを主コンソールにします。既存の `sdkconfig` を使い続ける場合は `ESP-STDIO` の主コンソールもUSB Serial/JTAGに設定します。QEMUは引き続きUART0を使います。

実機をUSBでつないだWindows PCでは、ポート番号を指定して、ファームウェアのバージョン・ELFのSHA-256・本体LCDとキーボードの初期化結果を照会できます。

```powershell
pwsh -File tools/harness/query_display.ps1 -Port COM3
```

ホームXMBは本体の矢印印字キーで操作できます。左右でカテゴリ、上下で項目を選び、Enterで開きます。
2Dアバターはホームでゆっくり上下に動き、選択操作に視線で反応します。Quiet画面では右下に顔だけを表示します。
QEMUではHTMLモックの `Connect esp-emu` と `Live mu FB` を有効にすると、同じ操作をPCの矢印・Enter・Escで確認できます。
UARTの `FB_ON STILL` では背景とアバターのアニメーションを止めた状態でフレームを取得できます。`FB_ON` でライブ表示に戻ります。
ライブ表示中は `Ext LCD` で320×240の外部画面を追加できます。EPUBでは外部画面に本文を、本体画面にページと進捗を表示し、外部画面を無効にすると同じページの本文が本体に戻ります。
実機のMSP2807は電源を切った状態で配線し、起動後に `Opt + L` で有効・無効を切り替えます。ファームウェアはILI9341のIDが読めたときに外部画面を有効にします。[配線とSPI共用条件](docs/spec.md#51-msp2807-の接続)

`HARDWARE → HW MONITOR` は上下でプローブを選択し、Enterで有効・無効を切り替えます。
GPIO1は電圧、GPIO2は入力レベル、I2CはEXTのG8/G9上にある0x3Cと0x76の応答を表示します。
UARTの `HW_STATE` でも選択位置、各プローブの結果と所要時間を取得できます。
`I2C BUS SCAN` は単発のQuickJS診断で `0x3C` と `0x76` の応答を確認します。キーボードと共用するバスの設定は維持し、アドレスへの応答確認だけを行います。
`PIN GUARD TEST` はQuickJSのGPIO APIを通してLCDとSDの保護を確認します。テスト専用の書き込み先で、どのGPIOにも信号を出しません。

`SETTINGS → WI-FI` から無線のON/OFF、2.4 GHzのネットワーク検索、手入力での接続ができます。
外部LCDを接続すると、本体でネットワークを選びながら、外部画面で最大8件のSSID・電波強度・認証の有無を一覧できます。
パスワードは伏字で表示します。接続に成功したネットワークと確定した無線ON/OFFはNVSに保存されます。`FORGET NETWORK` で保存先を削除できます。
本体の文字入力中はFn＋バッククォートで取消、Backspaceで1文字削除します。

`SETTINGS → BRIGHTNESS` は本体LCDの輝度を4段階でプレビューします。Enterで確定し、Escで元の輝度に戻せます。
外部LCDでは同じプレビューを描画色に適用します。外部LCDの固定バックライトはそのままです。
`SETTINGS → TIME SYNC` のAUTOはWi-Fi接続中にSNTPで端末時計を同期します。MANUALへ切り替えると同期を止め、端末時計はそのまま進みます。内蔵LCDと外部LCDの時計はJSTで表示し、端末時刻が設定されるまでは `--:--` と表示します。

`SETTINGS → SCENE` の4種類は、本体と外部画面で同じ場面を共有します。空の色はUTCの時刻で変わります。Quietでは背景を暗くして動きを遅くし、FLOWERの花びらを減らします。FLOWERはQuickJS実行中やTLS中だけLEVEL WAVEに切り替わります。

文字入力とノート編集中を除き、`Tab` でSignageを開き、左右キーで3Dアバターを回転できます。再度 `Tab` を押すとホームに戻ります。設定のプレビューやフォルダの選択位置は維持され、読書中から切り替えた場合は読書位置を保存して本棚に戻ります。3Dアバターはayatsuriの姿勢計算と `mu` の帯描画を使い、外部LCDが有効な場合は上画面に移動します。QuickJS実行中やTLS中は作業領域を解放して2Dに切り替わり、負荷が終わると3Dに戻ります。

監視スクリプトの `esp.notify()`、設定やノートの保存、Wi-Fiの接続結果、GPIOガードによる遮断は、アバターの吹き出しに表示します。Quiet画面では通知時にアバターが少し浮上します。UARTの `NOTICE_STATE` は現在表示中の短縮済みテキストと通知レベルを返します。

`MEDIA → BOOKS` から、microSDの `/books` にあるEPUBとサブフォルダを開けます。
読書画面では左右の矢印でページをめくり、Escで本棚に戻ります。本文は文字を折り返して表示し、
ページ総数は本の末尾に達した時点で確定します。
次のページを読み込めなかった場合は直前のページとしおりを維持します。直前のページも読み出せない場合は本棚に戻ります。

`MEDIA → MUSIC` はmicroSDの `/music` 以下のMP3を再生します。
選んだ曲から同じフォルダのMP3を一覧順に連続再生し、最後の曲で停止します。曲一覧とMusic HUDでは `-` と `=`（または `+`）で音量を5％ずつ調整できます。
`Opt + M` でMusic HUDを開きます。選択中の曲が一時停止中なら、続きから再生します。左右で前後の曲に移動し、端では折り返します。上下で音量を10％ずつ調整し、EnterまたはSpaceで一時停止・再開できます。
`SETTINGS → AUDIO VOL` では音量をプレビューし、Enterで確定、Escで取消できます。
音声タスクを分け、ノートのJavaScript実行中も再生を続けます。実行に必要なメモリが足りない場合は、再生位置を保存してデコーダーと音声タスクを解放し、処理完了後に再開します。
デコーダーの解放中にMusic HUDで曲を送ると、処理完了後に選び直した曲を先頭から再生します。曲が1件だけのフォルダでは、曲送りで再生位置を巻き戻しません。

## PCからUSBでJSファイルを試す

WindowsでCardputer ADVをUSB接続し、Brokerやシリアルモニターがポートを使用していないときに実行します。初回だけPython環境に pyserial を用意してください（python -m pip install pyserial）。

```powershell
python tools\clawputer_run.py --port COM3 .\test.js
```

UTF-8で最大4,095バイト。ファームへの再書き込みは不要で、変更したファイルをコマンドでもう一度送れます。既存のUSBコンソールの `EVAL_B64` を使い、保存コマンドは送信しません。評価時に本体はNotes画面へ切り替わり、結果・`console.log()` はPCに返ります。JS自体が持つGPIO等の副作用までは止めないので、自分が確認したスクリプトを使ってください。応答が途切れた場合は自動再送しません。

ホストをテストするには `python -m unittest discover -s tools -p test_clawputer_run.py` を実行します。

## UARTからJS監視を試す

`WATCH_START_B64 <Base64のUTF-8ソース>` で監視を1件開始できます。監視中も
`STATE` や `WATCH_STOP` を受け付けます。監視は最長60秒で、QuickJSの実行枠を
ノートブックと共有します。長い待機には `await sleep(ms)` を使ってください。

```js
(async () => {
  await sleep(2500);
  esp.notify("2500 ms 経過");
  return "done";
})()
```

通知はUARTの `WATCH_NOTIFY`、終了結果は `WATCH_DONE` に届きます。
`esp.notify()` は通知を送れたときに `true` を返します。メッセージはUTF-8で
96バイトまで、通知間隔は最低250ミリ秒です。

利用例、コマンドの応答、実装上の制約と再現結果は [JSバックグラウンド監視](docs/background-watch.md) にまとめています。
