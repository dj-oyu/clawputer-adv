# SKK 辞書の作成

標準ビルドは同梱の SKK-JISYO.M を使う。独自辞書は `assets/dict/skk_dict.bin` に置くと優先される。[同梱辞書の出典とライセンス](../../assets/dict/README.md)

UTF-8 の SKK-JISYO を、Cardputer ADV のアプリに組み込める辞書イメージに変換する。辞書には `;; okuri-ari entries.` と `;; okuri-nasi entries.` の見出しが必要。EUC-JP で配布されている辞書は先に UTF-8 に変換する。

リポジトリのルートでホスト用 C コンパイラで作成する。

```sh
cc -std=c11 -O2 -Icomponents/skk_core/include tools/skk/prepare.c components/skk_core/skk_dict.c components/skk_core/skk_kana.c -o skk-prepare
mkdir -p assets/dict
./skk-prepare SKK-JISYO.S.utf8 assets/dict/skk_dict.bin
idf.py reconfigure
```

Windows では `cc` の代わりに `gcc` を使い、出力する実行ファイル名に `.exe` を付ける。変換時に両方の索引と CRC を検証する。辞書と索引の合計が 1.5 MiB を超える場合は、小さい辞書を使う。

同梱イメージの再生成には、リポジトリ同梱の原本を UTF-8 に変換して使う。

```sh
python -c 'from pathlib import Path; Path("build-skk-jisyo.utf8").write_bytes(Path("assets/dict/SKK-JISYO.M").read_bytes().decode("euc_jp").encode("utf-8"))'
./skk-prepare build-skk-jisyo.utf8 build-skk-jisyo.bin
```

生成ファイルの SHA-256 を [同梱イメージの値](../../assets/dict/README.md)と照合できる。コンバーターは新しい出力ファイルを作成する。

`idf.py build` と `tools/emu/run_qemu.ps1 -BuildOnly` は、再構成時に見つかった辞書をアプリの読み取り専用領域に組み込む。フォントと辞書を含むアプリ全体が factory パーティションに収まる必要がある。
