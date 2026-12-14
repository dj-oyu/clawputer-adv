# JSバックグラウンド監視

Cardputer ADVの操作を続けながら、外部GPIOを観測したり、一定時間経過後に通知したりするための機能です。現行実装はUARTから開始する最大60秒の監視です。QuickJSの実行枠をノートブックと共有し、監視は1件ずつ実行します。

## 使いどころ

| やりたいこと | 現行実装での扱い |
| --- | --- |
| 外部のスイッチやセンサーのデジタル出力を見て、状態変化を通知する | `gpio.get(pin)` や `gpio.waitEdge()` で観測できます。実機用GPIOのHALはESP-IDFドライバを使います。今回の監視機能はesp-emuで検証しました。 |
| 一定時間経過や、ある状態が一定時間続いたことを通知する | `sleep(ms)` と `esp.uptimeUs()` で時間を計れます。たとえば連続サンプル数を数えると、短い接点の跳ねを除外できます。 |
| I²Cセンサー、ADC値、バッテリー残量のしきい値を監視する | 将来の用途です。現行の既定HALは実機ビルドでもI²CとADCが模擬値、バッテリーが固定値です。 |
| 外部ホストで通知を受け取る | UARTの `WATCH_NOTIFY` を購読できます。esp-emuではWebSocketブリッジが転送し、モックのログに表示します。HTTP、メール、OS通知、履歴や再送は現行APIにありません。 |

## UART API

コマンドは1行ずつ送信します。応答とイベントは `CPJSON:` で始まるJSON行です。

| コマンド・イベント | 内容 |
| --- | --- |
| `WATCH_START_B64 <base64>` | UTF-8のJSソースをBase64で渡します。デコード後の上限は4095バイトです。`WATCH_START_B64` 応答の `applied` が開始可否を示します。実行枠が使用中、プローブが無効、メモリ不足などの場合は開始できません。 |
| `STATE` | 監視中も応答します。状態の `qjs: 3` はQuickJS実行枠をプローブが使用していることを示します。 |
| `WATCH_STOP` | 実行中の監視を停止します。停止できた場合はキャンセルを示す `WATCH_DONE` が停止応答より先に届きます。`RESET` と最後のプローブの無効化でも監視を停止します。 |
| `WATCH_NOTIFY` | `message` に通知文が入ります。ソースの先頭で呼び出した場合、開始応答より先に届くことがあります。 |
| `WATCH_DONE` | `ok`、`timed_out`、`elapsed_ms`、`output` を返します。`output` は結果またはエラーメッセージです。60秒の実行期限と、JSの処理が協調実行の時間枠を使い切った場合では、`timed_out` の扱いが異なります。 |

監視IDやバックグラウンドのキューはありません。受信側では、応答の到着順に依存せず `tag` を判定してください。停止や完了でVMは破棄され、再開時はJSの変数も初期化されます。

`WATCH_DONE`、`EVAL_B64`、`NOTE_EVAL` の結果には、QuickJS内部の `qjs_mem` と、VMの下位アロケータで計測したバイト数が入ります。`qjs_backing_peak` は生存している確保領域の合計の最大値で、QuickJSが確保するアリーナ全体も含みます。`qjs_backing_retained` はワンショットと監視では VM 解放後、`NOTE_EVAL` ではセルの実行終了時に、同じアロケータに残っているバイト数です。ノートの VM は `Ctrl + R` またはノートを閉じる操作で解放されます。ファームウェア全体のヒープ消費や断片化は、起動前後の空きヒープと最大連続空きブロックで別に計測します。

下の例を `watch.js` に保存した場合、PowerShellで送信用の1行を作れます。

```powershell
$source = Get-Content -LiteralPath ./watch.js -Raw -Encoding utf8
'WATCH_START_B64 ' + [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes($source))
```

## JS API

- `sleep(ms)` はPromiseを返します。順に読み取りと通知を行うには `async` 関数内で `await` します。
- `setTimeout(fn, ms, ...args)` と `setInterval(fn, ms, ...args)` はタイマーIDを返します。`clearTimeout(id)` と `clearInterval(id)` で解除します。タイマー、間隔タイマー、`sleep()` は合計16枠を共有します。コールバックに渡せる追加引数は4個までです。
- `esp.notify(message)` は1〜96 UTF-8バイトの、NULを含まない文字列を受け取ります。送出できた場合に `true`、250ミリ秒の送出間隔に達していない場合や通知先がない場合に `false` を返します。型や長さの違反は例外です。UARTの相手が受信したことまでは確認しません。
- `print()` と `console.log()` はVM内の出力バッファに書き込みます。`WATCH_DONE` はそのバッファを返さないため、監視中にUARTへ知らせるには `esp.notify()` を使います。
- `gpio.get(pin)` は入力レベルを読みます。`gpio.waitEdge(pin, edge, timeoutMs)` は内部で約5ミリ秒ごとに入力を読み、対象の変化を検出できれば `true` を返します。短いパルスはサンプルの間に通過することがあります。ピンと操作は現在のガード設定に従います。
- `esp.uptimeUs()` は起動後の経過時間をマイクロ秒で返します。JSはファームウェアのメインタスク上で協調実行されます。JSを長く占有するコールバックは約20ミリ秒で中断されます。ハードウェアの割り込み時刻や通知の実時間保証は提供しません。
- `Date` と `fetch` は提供されていません。監視時間の計測には `esp.uptimeUs()` を使います。

### 例: 外部入力の状態変化を待つ

以下はGPIO 3に接続した入力が50ミリ秒間隔で3回同じ値を示したら、状態が確定したものとして通知する例です。使用するピンやプル抵抗は配線に合わせて設定します。

```js
(async () => {
  const pin = 3;
  if (!gpio.config({ pin, mode: "in", pullUp: true })) {
    throw new Error("GPIO setup failed");
  }

  let stable = gpio.get(pin);
  let candidate = stable;
  let reported = stable;
  let consecutive = 0;
  const until = esp.uptimeUs() + 55_000_000;
  while (esp.uptimeUs() < until) {
    await sleep(50);
    const level = gpio.get(pin);
    consecutive = level === candidate ? consecutive + 1 : 1;
    candidate = level;
    if (consecutive === 3) {
      stable = candidate;
    }
    if (stable !== reported && esp.notify(`GPIO ${pin} changed to ${stable}`)) {
      reported = stable;
    }
  }
  return "monitor complete";
})()
```

`setInterval(async () => ...)` では、先の呼び出しが `await` 中でも次の呼び出しが進みます。センサーの読み取りや通知を順に行うときは、上のように1つの `async` ループで待機まで `await` します。

この例は通知間隔の制限に当たった場合、次のサンプルで最新の確定値の通知を試みます。短時間に複数回変化したときは最新の確定値だけを通知する設計です。

## 再現した境界条件

次の結果はesp-emu上で現行コードを実行した観測です。実機への書き込みは行っていません。

| 条件 | 観測結果 |
| --- | --- |
| 返すPromiseが先に完了する。例: `(async()=>{setTimeout(()=>esp.notify("later"),30);return "done"})()` | `WATCH_DONE` が出て、未実行のタイマーは破棄されます。 |
| `new Promise(()=>{})` を返す | タイマーも保留ジョブもなく処理を進められないため、60秒を待たず `Watch Promise has no pending timers` で終了しました。 |
| `setTimeout(async()=>{await sleep(20);throw Error("failed")},0)` | `WATCH_DONE.ok` は `true` でした。タイマーコールバックの同期例外では `ok:false` になります。失敗を監視全体に伝えるには、トップレベルで返すPromiseに処理をつなげます。 |
| 15ミリ秒の `setInterval` に45ミリ秒待機する `async` コールバックを渡す | 未完了の呼び出しが3件まで重なりました。 |
| `setTimeout(()=>{while(true){}},1)` | 20ミリ秒の協調実行枠で中断しました。結果は `ok:false`、`timed_out:false` で、理由は `output` に入ります。 |
| トップレベルのPromiseで `await sleep(65000)` | 60秒で `ok:false`、`timed_out:true` が返り、待機後の通知は出ませんでした。 |
| 開始直後に `esp.notify("first")` を呼ぶ | `WATCH_NOTIFY` が `WATCH_START_B64` の応答より先に届きました。 |
| `WATCH_START_B64 !MSsx==ignored` | 不正文字とパディング後の文字が無視され、`1+1` が実行されました。現行デコーダーは厳密なBase64検証を行いません。 |
| `gpio.waitEdge(3, "rising", 4)` の待機中、6ミリ秒後のタイマーで模擬入力を変える | 変化は実測で開始から約11.5ミリ秒後でしたが、`true` が返りました。待機から戻った直後に期限を再確認していません。 |
| 1回のタイマーコールバック内で模擬入力を上げてすぐ下げる | `gpio.waitEdge()` の次回サンプルには変化が残らず、`false` を返しました。 |
| `Promise.all(Array.from({length:17},()=>sleep(5000)))` | 待機を17件登録すると、`RangeError: too many active timers` で終了しました。 |
| `const p = sleep(30); clearTimeout(p); await p` | `sleep()` の返り値はPromiseです。タイマーIDが渡らないため解除されず、待機は完了しました。 |
| 模擬GPIOを1にして `WATCH_STOP` を送る | 別のJS評価からもGPIOの1を読み取りました。監視終了時にGPIOやPWMなどの変更を元に戻す処理はありません。 |
| `try { await sleep(5000) } finally { esp.notify("cleanup") }` の待機中に `WATCH_STOP` を送る | VMが破棄され、`finally` の通知は出ませんでした。 |

## pi-sandboxでの独立レビュー

pi-sandboxには監視の作業中のソースを読み取り専用で渡しました。監視の追加前のチェックアウト上でQuickJSのホストテストをビルドし、タイマー枠の枯渇、切り離されたPromiseの拒否、短いGPIOパルスの取りこぼしなどを調べています。pi-sandbox内のファームウェアビルドはQuickJSサブモジュールが空で止まったため、上の表は別途、作業中のコードを使ったesp-emuで再現した結果です。

レビューで見つかった旧コードのタイムアウト結果の差も照合しました。現行の監視では全体の60秒間に達すると `timed_out:true`、JSコールバックが20ミリ秒の枠を使い切ると `timed_out:false` です。また、20ミリ秒はQuickJSの割り込み判定に基づくので、処理中の同期C関数まで強制的に打ち切る時間制限にはなりません。
