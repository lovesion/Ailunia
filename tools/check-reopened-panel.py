#!/usr/bin/env python3
"""Check static parts of the floating system panel at 1280x720, scale 1."""

import sys

from PIL import Image, ImageChops


def check(first, closed, reopened):
    if any(image.size != (1280, 720) for image in (first, closed, reopened)):
        raise SystemExit("control-center-reopen needs 1280x720 at scale 1")
    # Exclude all live values and graphs. Require visible text/icons in
    # the reference and a real close between captures, not two blank frames.
    for name, box in (
        ("title", (346, 102, 929, 155)),
        ("navigation", (348, 155, 420, 630)),
        ("card labels", (425, 158, 921, 201)),
    ):
        ref = first.crop(box)
        if ref.convert("L").getextrema()[1] < 160:
            raise SystemExit(f"{name}: no bright foreground on first open")
        if ImageChops.difference(ref, closed.crop(box)).convert("L").getextrema()[1] < 64:
            raise SystemExit(f"{name}: panel did not close")
        error = max(high for _, high in ImageChops.difference(ref, reopened.crop(box)).getextrema())
        print(f"{name}: maximum channel difference {error}")
        if error > 8:
            raise SystemExit(f"{name}: changed after recreating the last surface")


if __name__ == "__main__":
    check(*(Image.open(path).convert("RGB") for path in sys.argv[1:]))
