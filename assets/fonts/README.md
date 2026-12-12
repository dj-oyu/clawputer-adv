# Japanese display font

`jp_sans.ttf` is Clawputer Sans JP, a project subset of Noto Sans JP Regular. Its embedded metadata preserves the Adobe copyright (2014–2021), the reserved font name `Source`, and SIL Open Font License 1.1. See [OFL-NotoSansJP.txt](OFL-NotoSansJP.txt).

The firmware font covers 4,186 encoded characters, including every character in the displayed candidates of the bundled SKK-JISYO.M. The original 4,149 glyphs retain their outlines and horizontal metrics. The added 37 glyphs use weight 400 from [NotoSansJP-VF.ttf at revision 523d033](https://github.com/notofonts/noto-cjk/blob/523d033d6cb47f4a80c58a35753646f5c3608a78/Sans/Variable/TTF/Subset/NotoSansJP-VF.ttf). The upstream file's SHA-256 is `f4b373b226668ee33a6e54b02823dcd2d1209f17159f777421ae8c2275160369`.

CMake embeds the 1,162,104-byte subset in the app's read-only flash segment. The firmware loads the font directly from mapped flash. The Broker's firmware-only manifest carries the font in the app image. The subset's SHA-256 is `b334549fd38ed6903047ec5263dd2019c46c16f2d8a875edde70a4f7f1d13575`.

If the bundled dictionary changes, use the [font extension tool](../../tools/skk/extend_font.py) to add any missing candidate glyphs. Pass the current subset, the upstream variable font, the EUC-JP dictionary, and a new output path in that order. Build the firmware to check that the new font and dictionary fit with the app in the factory partition.

```sh
uv run --with fonttools==4.63.0 python tools/skk/extend_font.py assets/fonts/jp_sans.ttf NotoSansJP-VF.ttf assets/dict/SKK-JISYO.M jp_sans.updated.ttf
```
