"""Check unscaled screenshots of dcomposition.cpp or winrt-composition.cpp."""

import argparse
from pathlib import Path

from PIL import Image


def dcomposition():
    # Interior points on both sides of every tile boundary and the white
    # partial update. Stay clear of JPEG artifacts at sharp edges.
    for x in (11, 56, 179, 232, 265, 294, 310, 331, 345, 376, 419, 523, 617):
        for y in (15, 61, 110, 133, 160, 171, 189, 203, 229, 261, 310, 344):
            if 280 <= x < 360 and 144 <= y < 216:
                color = (255, 255, 255)
            elif y < 180:
                color = (36, 174, 170) if x < 320 else (239, 120, 38)
            else:
                color = (52, 62, 141) if x < 320 else (195, 40, 86)
            yield x, y, color


def winrt():
    # Offset (90, 100), size (320, 148), insets (36, 20, 51, 24).
    for x in (28, 100, 114, 141, 211, 300, 345, 374, 395, 430, 541):
        for y in (23, 89, 108, 133, 163, 207, 236, 271):
            visible = 126 <= x < 359 and 120 <= y < 224
            yield x, y, (33, 172, 160) if visible else (0, 0, 0)


def check(path, origin, points):
    with Image.open(path) as image:
        rgb = image.convert("RGB")
    mismatches = []
    for dx, dy, expected in points:
        x, y = origin[0] + dx, origin[1] + dy
        if not (0 <= x < rgb.width and 0 <= y < rgb.height):
            print(f"{path}  sample ({x}, {y}) outside {rgb.size}")
            return False
        actual = rgb.getpixel((x, y))
        if any(abs(a - b) > 12 for a, b in zip(actual, expected)):
            mismatches.append((x, y, expected, actual))
    print(f"{path}  {len(points) - len(mismatches)}/{len(points)}")
    for x, y, expected, actual in mismatches[:3]:
        print(f"  ({x}, {y}) expected {expected}, got {actual}")
    return not mismatches


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("probe", choices=("dcomposition", "winrt"))
    parser.add_argument("screenshots", nargs="+", type=Path)
    parser.add_argument("--origin", type=int, nargs=2, metavar=("X", "Y"),
                        help="top left of the probe window in screenshot pixels")
    args = parser.parse_args()
    if args.probe == "winrt":
        points, origin = list(winrt()), (310, 330)
    else:
        points, origin = list(dcomposition()), (144, 192)
    passed = True
    for path in args.screenshots:
        passed &= check(path, args.origin or origin, points)
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
