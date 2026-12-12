# SKK-JISYO.M

The default kana-to-kanji dictionary in the Cardputer ADV firmware is SKK-JISYO.M from the SKK Development Team. The unmodified EUC-JP source file is included alongside the generated flash image. The upstream copyright notices and GPL-2.0-or-later terms are in the source file. See the [GPL version 2](COPYING) and the [pinned upstream source](https://github.com/skk-dev/dict/blob/0a164e6b990c5eb5b59eb7d8789f08865dc2f644/SKK-JISYO.M).

| File | Size | SHA-256 |
| --- | ---: | --- |
| `SKK-JISYO.M` | 144,468 B | `b7758c1d8f89ee3dd98a059542ac5c4db076a818c64cc0bec13ad92a71ba925f` |
| `SKK-JISYO.M.bin` | 295,097 B | `aa8b5457a6750a93c60f3a1a7824909aa6d94b8dd68ab1d7c841546457f50f44` |

The image has 1,412 okuri-ari and 6,934 okuri-nasi entries. The build embeds it as aligned read-only app data, which SKK indexes directly from mapped flash. To regenerate it or use another dictionary, follow the [dictionary preparation instructions](../../tools/skk/README.md).
