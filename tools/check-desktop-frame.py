"""Independent content checks for the fixed 1280x720 desktop fixtures."""
from pathlib import Path
import sys

from PIL import Image, ImageChops, ImageStat


BACKGROUND = (32, 196, 148)


def frame(path):
    with Image.open(path) as image:
        if image.size != (1280, 720):
            sys.exit(f"desktop fixture requires 1280x720, got {image.size}")
        return image.convert("RGB")


def editor(before, active, after):
    area = (120, 64, 1160, 136)
    start = before.crop(area)
    edit = active.crop(area)
    # An empty edit command returns ok. A dimmer or a grid alone also
    # changes the image. Look for new bright controls across the toolbar.
    columns = []
    for y in range(start.height):
        for x in range(start.width):
            value = min(edit.getpixel((x, y)))
            if value > 135 and value - min(start.getpixel((x, y))) > 70:
                columns.append(x)
    left = sum(x < start.width // 2 for x in columns)
    right = len(columns) - left
    if min(left, right) < 30 or max(columns) - min(columns) < 360:
        sys.exit("desktop editor did not show its toolbar")
    if max(ImageStat.Stat(ImageChops.difference(start, after.crop(area))).mean) > 1:
        sys.exit("desktop editor toolbar did not close")
    print(f"desktop editor: {left} + {right} toolbar pixels, closed")


def mask(image):
    # Inspect the wallpaper outside the card, the hole, and two intact
    # parts of the card. The compositor can shade the wallpaper below a
    # widget. Channel differences distinguish the green background from
    # the dark blue card, independently of an overall brightness offset.
    outside = image.crop((950, 275, 1030, 445))
    for bounds, expected in zip(outside.getextrema(), BACKGROUND):
        if any(abs(channel - expected) > 8 for channel in bounds):
            sys.exit("wallpaper mask: missing fixture wallpaper")
    hole = image.crop((462, 277, 818, 443))
    r, g, b = hole.split()
    for channel, expected in ((g, BACKGROUND[1]), (b, BACKGROUND[2])):
        diff = ImageChops.subtract(channel, r).getextrema()
        if any(abs(value - (expected - BACKGROUND[0])) > 8 for value in diff):
            sys.exit("wallpaper mask: center did not reveal the wallpaper")
    for box in ((410, 194, 870, 226), (410, 493, 870, 525)):
        card = image.crop(box)
        if card.getchannel("G").getextrema()[1] >= BACKGROUND[1] // 2:
            sys.exit("wallpaper mask: card missing outside the hole")
    print("wallpaper mask: wallpaper visible through center, card intact")


if __name__ == "__main__":
    operation, *files = sys.argv[1:]
    if operation == "wallpaper":
        source, output = map(Path, files)
        with Image.open(source) as fixture:
            Image.new("RGB", fixture.size, BACKGROUND).save(output)
    elif operation == "editor":
        editor(*map(frame, files))
    elif operation == "mask":
        mask(frame(files[0]))
    else:
        sys.exit("expected wallpaper, editor or mask")
