#!/usr/bin/env python3
"""Read the Yandex speed-limit badge from a saved CarPlay Dashboard frame.

Requires Pillow and Tesseract. Prints a speed in km/h or exits 1 if the badge
is missing or unclear. Calibrated for the Q5 layout with the dock on the left.
"""

import argparse
import csv
import io
import re
import subprocess

from PIL import Image, ImageOps


def badge_crop(image):
    frame = image.convert("RGB")
    if frame.size != (1280, 96):
        frame = frame.resize((1280, 480), Image.Resampling.BILINEAR)
    rim = [frame.getpixel(point) for point in ((262, 18), (262, 85), (220, 52), (303, 52))]
    blue_rim = all(b >= 150 and b - max(r, g) >= 50 for r, g, b in rim)
    red_rim = all(r >= 150 and r - max(g, b) >= 50 for r, g, b in rim)
    interior = [frame.getpixel(point) for point in ((262, 29), (262, 74))]
    crop = frame.crop((232, 31, 293, 73)).resize((244, 168), Image.Resampling.BICUBIC)
    if (blue_rim or red_rim) and all(min(pixel) >= 190 for pixel in interior):
        return crop
    if red_rim and all(r >= 150 and r - max(g, b) >= 50 for r, g, b in interior):
        return ImageOps.autocontrast(ImageOps.invert(crop.convert("L")))
    return None


def read_limit(image):
    crop = badge_crop(image)
    if crop is None:
        return None

    png = io.BytesIO()
    crop.save(png, format="PNG")
    result = subprocess.run(
        ["tesseract", "stdin", "stdout", "--psm", "7", "-c", "tessedit_char_whitelist=0123456789", "tsv"],
        input=png.getvalue(),
        capture_output=True,
        check=True,
        timeout=5,
    )
    rows = csv.DictReader(result.stdout.decode().splitlines(), delimiter="\t")
    words = [row for row in rows if row["text"].strip()]
    if len(words) != 1:
        return None

    word = words[0]
    text = word["text"].strip()
    if not re.fullmatch(r"[1-9][0-9]{0,2}", text) or float(word["conf"]) < 75:
        return None

    return int(text) if int(text) < 200 else None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("frame", help="Saved screenshot of the CarPlay main display")
    args = parser.parse_args()
    try:
        with Image.open(args.frame) as frame:
            limit = read_limit(frame)
    except (OSError, subprocess.SubprocessError) as exc:
        parser.exit(2, f"{parser.prog}: {exc}\n")
    if limit is None:
        return 1
    print(limit)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
