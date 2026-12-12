"""Give the firmware decoder a reusable workspace while preserving minimp3's API."""

from pathlib import Path
import sys


def replace_once(text: str, old: str, new: str) -> str:
    if text.count(old) != 1:
        raise ValueError(f"Unexpected minimp3 source around {old[:68]!r}")
    return text.replace(old, new, 1)


def overlay(text: str) -> str:
    signature = (
        "int mp3dec_decode_frame(mp3dec_t *dec, const uint8_t *mp3, int mp3_bytes, "
        "mp3d_sample_t *pcm, mp3dec_frame_info_t *info)"
    )
    workspace_signature = (
        "int mp3dec_decode_frame_workspace(mp3dec_t *dec, const uint8_t *mp3, int mp3_bytes,\n"
        "                                  mp3d_sample_t *pcm, mp3dec_frame_info_t *info, void *workspace)"
    )
    text = replace_once(text, "#include <stdint.h>\n", "#include <stdint.h>\n#include <stddef.h>\n")
    text = replace_once(
        text, signature + ";",
        signature + ";\n/* Caller-owned, malloc-aligned scratch buffer retained between frames. */\n"
        "size_t mp3dec_workspace_size(void);\n" + workspace_signature + ";",
    )
    prefix, match, implementation = text.partition(signature + "\n{")
    if not match:
        raise ValueError("Could not locate the minimp3 decoder implementation")
    frame, match, rest = implementation.partition("\n#ifdef MINIMP3_FLOAT_OUTPUT\n")
    if (not match or frame.count("scratch.") != 16 or frame.count("&scratch,") != 2
            or frame.count("&scratch);") != 1):
        raise ValueError("Unexpected minimp3 decoder scratch layout")
    frame = replace_once(
        frame, "    mp3dec_scratch_t scratch;", "    mp3dec_scratch_t *scratch = workspace;"
    ).replace("scratch.", "scratch->").replace("&scratch,", "scratch,").replace("&scratch);", "scratch);")
    wrapper = (
        "\nsize_t mp3dec_workspace_size(void)\n{\n    return sizeof(mp3dec_scratch_t);\n}\n\n"
        + signature + "\n{\n    mp3dec_scratch_t scratch;\n"
        "    return mp3dec_decode_frame_workspace(dec, mp3, mp3_bytes, pcm, info, &scratch);\n}\n"
    )
    return prefix + workspace_signature + "\n{" + frame + wrapper + match + rest


if __name__ == "__main__":
    source, output = map(Path, sys.argv[1:])
    generated = overlay(source.read_text(encoding="utf-8")).encode("utf-8")
    if not output.exists() or output.read_bytes() != generated:
        output.write_bytes(generated)
