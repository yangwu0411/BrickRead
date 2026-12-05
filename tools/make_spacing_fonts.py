#!/usr/bin/env python3
"""Generate the spacing options from a user-supplied Unifont 15.0.01 TTF.

Requires fonttools. No font files or books are downloaded by this script.
"""
import argparse
from pathlib import Path
from fontTools.ttLib import TTFont

VARIANTS = {
    "relaxed": (192, "Pixel Relaxed"),
    "airy": (320, "Pixel Airy"),
    "spacious": (448, "Pixel Spacious"),
    "wide": (576, "Pixel Wide"),
}

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("source", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=True)
    for suffix, (extra, family) in VARIANTS.items():
        font = TTFont(args.source)
        # Preserve the input timestamp so identical inputs generate identical files.
        font.recalcTimestamp = False
        font["hhea"].descent -= extra
        font["OS/2"].sTypoDescender -= extra
        font["OS/2"].usWinDescent += extra
        names = {1: family, 4: family + " Regular", 6: family.replace(" ", "") + "-Regular", 16: family}
        for record in font["name"].names:
            if record.nameID in names:
                record.string = names[record.nameID].encode("utf-16-be" if record.isUnicode() else "mac_roman")
        output = args.output / f"pix-{suffix}.ttf"
        font.save(output)
        print(output)

if __name__ == "__main__":
    main()
