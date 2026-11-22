"""Regenerate the bundled desktop glyph masks using Pillow and the OFL fonts."""

import argparse
from pathlib import Path
from PIL import Image, ImageDraw, ImageFont


ROOT = Path(__file__).resolve().parent.parent
# The console maps these Unicode characters to bytes 0x80 through 0xa9.
CONSOLE_EXTRA = "çÇáéíóúÁÉÍÓÚàèìòùÀÈÌÒÙãẽĩõũÃẼĨÕŨâêîôûÂÊÎÔÛ"


def rasterize(path, size, characters, variations=None, wide=False):
    font = ImageFont.truetype(path, size)
    if variations:
        font.set_variation_by_axes(variations)
    metrics = []
    mask = bytearray()
    for ch in characters:
        left, top, right, bottom = font.getbbox(ch, anchor="ls")
        left = min(left, 0)
        width, height = right - left, bottom - top
        offset = len(mask)
        if width and height:
            image = Image.new("L", (width, height))
            ImageDraw.Draw(image).text((-left, -top), ch, font=font, anchor="ls", fill=255)
            if wide:
                width = round(width * 1.18)
                image = image.resize((width, height), Image.Resampling.BICUBIC)
            pixels = [(value + 8) // 17 for value in image.tobytes()]
            if len(pixels) % 2:
                pixels.append(0)
            mask.extend((pixels[i] << 4) | pixels[i + 1] for i in range(0, len(pixels), 2))
        metrics.append((offset, width, height, round(font.getlength(ch)), left, top))
    return metrics, mask


def write(target, name, prefix, metrics, mask, glyph_type=None):
    assert len(mask) <= 65535
    lines = [f"/* {name}. Generated with tools/rasterize-ui-fonts.py. */",
             f"static const struct {glyph_type or prefix}_glyph {prefix}_glyphs[] = {{"]
    lines.extend("    {" + ", ".join(map(str, row)) + "}," for row in metrics)
    lines.extend(["};", "", f"static const unsigned char {prefix}_mask[] = {{"])
    for i in range(0, len(mask), 16):
        lines.append("    " + ", ".join(f"0x{byte:02x}" for byte in mask[i:i + 16]) + ",")
    target.write_text("\n".join([*lines, "};", ""]), encoding="ascii")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("inter")
    parser.add_argument("plex_mono")
    args = parser.parse_args()
    ascii_glyphs = "".join(map(chr, range(32, 127)))
    write(ROOT / "kernel/desktop/ui_font.inc", "Inter 16 px, optical size 16, weight 450",
          "ui", *rasterize(args.inter, 16, ascii_glyphs + CONSOLE_EXTRA, [16, 450]))
    write(ROOT / "kernel/desktop/heading.inc", "Inter 26 px, optical size 26, weight 570",
          "heading", *rasterize(args.inter, 26, ascii_glyphs, [26, 570]), glyph_type="ui")
    metrics, mask = rasterize(args.plex_mono, 18, ascii_glyphs + CONSOLE_EXTRA + "´", wide=True)
    assert all(0 <= 18 + top and 18 + top + height <= 22 and width + left + 2 <= 16
               for _, width, height, _, left, top in metrics)
    assert all(0 <= 16 + top and 16 + top + height <= 20
               for _, _, height, _, _, top in metrics[:len(ascii_glyphs)])
    write(ROOT / "kernel/drivers/console_font.inc", "IBM Plex Mono Regular 18 px",
          "console", [row[:3] + row[4:] for row in metrics], mask)


if __name__ == "__main__":
    main()
