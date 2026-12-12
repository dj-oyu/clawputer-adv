"""Add the glyphs needed by an SKK dictionary to the firmware font."""

import argparse
from io import BytesIO
from pathlib import Path

from fontTools.pens.recordingPen import DecomposingRecordingPen
from fontTools.pens.ttGlyphPen import TTGlyphPen
from fontTools.ttLib import TTFont
from fontTools.varLib.instancer import instantiateVariableFont


JP_FONT_PARTITION_SIZE = 0x140000


def dictionary_codepoints(path: Path) -> set[int]:
    codepoints = set()
    for line in path.read_text(encoding="euc_jp").splitlines():
        if not line or line.startswith(";"):
            continue
        _, separator, body = line.partition(" ")
        if not separator or not body.startswith("/"):
            continue
        in_group = False
        for token in body.split("/"):
            if in_group:
                in_group = not token.startswith("]")
            elif token.startswith("["):
                in_group = True
            elif not token.startswith("("):
                candidate, _, _ = token.partition(";")
                codepoints.update(ord(character) for character in candidate)
    return codepoints


def extend_font(base: TTFont, donor: TTFont, required: set[int]) -> list[int]:
    base_cmap = base.getBestCmap()
    donor_cmap = donor.getBestCmap()
    missing = sorted(required - base_cmap.keys())
    unavailable = set(missing) - donor_cmap.keys()
    if unavailable:
        raise ValueError("Donor is missing " + ", ".join(f"U+{point:04X}" for point in sorted(unavailable)))
    if not missing:
        return missing
    if base["head"].unitsPerEm != donor["head"].unitsPerEm:
        raise ValueError("Base and donor must use the same units per em")
    unicode_tables = [table for table in base["cmap"].tables if table.isUnicode()]
    if max(missing) > 0xFFFF and not any(table.format in (12, 13) for table in unicode_tables):
        raise ValueError("Base needs a Unicode cmap for supplementary characters")

    donor_glyphs = donor.getGlyphSet()
    order = list(base.getGlyphOrder())
    for point in missing:
        name = f"skk{point:06X}"
        donor_name = donor_cmap[point]
        recording = DecomposingRecordingPen(donor_glyphs)
        donor_glyphs[donor_name].draw(recording)
        pen = TTGlyphPen(None)
        recording.replay(pen)
        base["glyf"][name] = pen.glyph()
        base["hmtx"][name] = donor["hmtx"][donor_name]
        order.append(name)
        for table in unicode_tables:
            if table.format in (12, 13) or (table.format == 4 and point <= 0xFFFF):
                table.cmap[point] = name
    base.setGlyphOrder(order)

    family = "Clawputer Sans JP"
    names = {1: family, 3: family + " Regular", 4: family, 6: "ClawputerSansJP-Regular", 16: family}
    for record in base["name"].names:
        if record.nameID in names:
            record.string = names[record.nameID]
    return missing


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    for operand in ("base", "donor", "dictionary", "output"):
        parser.add_argument(operand, type=Path)
    args = parser.parse_args()
    with TTFont(args.base, recalcTimestamp=False) as base, TTFont(args.donor) as variable:
        donor = instantiateVariableFont(variable, {"wght": base["OS/2"].usWeightClass})
        added = extend_font(base, donor, dictionary_codepoints(args.dictionary))
        buffer = BytesIO()
        base.save(buffer)
        if buffer.tell() > JP_FONT_PARTITION_SIZE:
            parser.exit(1, f"Extended font exceeds the {JP_FONT_PARTITION_SIZE:,}-byte jp_font partition\n")
        with args.output.open("xb") as output:
            output.write(buffer.getbuffer())
    print(f"Added {len(added)} glyphs: " + "".join(chr(point) for point in added))


if __name__ == "__main__":
    main()
