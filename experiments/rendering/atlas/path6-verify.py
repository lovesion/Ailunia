"""Read-only validation of path6 logs, measurements and six composed frames per case."""
import csv
import re
import statistics
import sys
from pathlib import Path
from PIL import Image, ImageChops


root = Path(sys.argv[1])
names = ("anchor", "first", "middle", "last", "restored", "replay")


def require(value, *detail):
    if not value:
        raise RuntimeError(detail)


def check_log(tag, mode):
    n = 72 if mode == "large" else 96
    count = 1 if mode == "large" else 8
    log = (root / f"{tag}-live.log").read_text(errors="replace")
    frames = re.findall(r"^FRAME (-?\d+) count=(\d+) drawn=1 more=0 callback=1 attempts=(\d+) elapsed_us=(\d+)$",
                        log, re.M)
    sequence = [(0, 1)] + [(i, count) for i in range(1, n + 1)] + [(-1, 1), (0, 1), (1, count)]
    require([(int(i), int(c)) for i, c, _, _ in frames] == sequence, tag, "incomplete frame sequence")
    require(f"PATH6 COMPLETE mode={mode} frames={n}" in log, tag, "missing completion")
    require("incomplete frame=" not in log and "check failed:" not in log, tag, "submission failure")
    with (root / f"{tag}-path6.csv").open(newline="") as src:
        records = list(csv.DictReader(src))
    phases = ["connected", "anchor"] + ["active"] * n + ["closed", "idle", "restored", "replay", "reclosed", "released"]
    require([r["phase"] for r in records] == phases, tag, "missing sample")
    rows = [{k: int(v) for k, v in row.items() if k != "phase"} for row in records]
    require(all(r["rss_KiB"] >= r["pss_KiB"] > 0 and r["anon_KiB"] > 0 for r in rows), tag, "invalid rollup")
    active = rows[2:2+n]
    require([r["frame"] for r in active] == list(range(1, n + 1)), tag, "wrong sample order")
    anchor, closed, idle, restored, replay = rows[1], *rows[-6:-2]
    require(anchor["chunks"] > 0 and anchor["paths_bytes"] > 0, tag, "missing A path")
    require(all(r["chunks"] and r["paths_bytes"] for r in active + [closed, idle, restored, replay]),
            tag, "path occupancy absent")
    require(all(r["swapchain_bytes"] > anchor["swapchain_bytes"] for r in active),
            tag, "second swapchain missing")
    require(closed["swapchain_bytes"] == anchor["swapchain_bytes"], tag, "B teardown incomplete")
    print(tag, "frames", n, "extra_attempts", sum(int(r[2])-1 for r in frames),
          "max_swap_KiB", max(r["swap_KiB"] for r in rows))
    keys = ["chunks", "paths_bytes", "rss_KiB", "pss_KiB", "anon_KiB", "file_KiB", "shmem_KiB"]
    print("phase", *keys)
    for phase, row in (("anchor", anchor), ("active_first", active[0]),
                       ("active_max_each", {k: max(r[k] for r in active) for k in keys}),
                       ("active_last12_median", {k: statistics.median(r[k] for r in active[-12:]) for k in keys}),
                       ("closed", closed), ("idle", idle), ("restored", restored), ("replay", replay)):
        print(phase, *(row[k] for k in keys))
    return max(r["chunks"] for r in active), idle["chunks"], anchor["chunks"]


def load(tag, name):
    with Image.open(root / f"{tag}-{name}.png") as frame:
        require(frame.size == (1280, 720), tag, name, "output geometry", frame.size)
        return frame.convert("RGB")


def same(a, b, *detail):
    diff = ImageChops.difference(a, b)
    require(diff.getbbox() is None, *detail, "changed pixels in", diff.getbbox())


def mask(image, green):
    r, g, b = image.split()
    channel = ImageChops.subtract(g, r) if green else ImageChops.darker(
        ImageChops.subtract(r, g), ImageChops.subtract(b, g))
    return channel.point([0] * 120 + [255] * 136)


def check_images(tag, mode):
    anchor = load(tag, "anchor")
    same(anchor, load(tag, "restored"), tag, "A after closing B and repainting")
    same(load(tag, "first"), load(tag, "replay"), tag, "reopening B with its initial input")
    green = mask(anchor, True)
    require(green.histogram()[255] > 1800, tag, "A not visibly drawn")
    require(mask(anchor, False).getbbox() is None, tag, "unexpected B before creation")
    previous = None
    for name in ("first", "middle", "last"):
        frame = load(tag, name)
        same(green, mask(frame, True), tag, name, "A changed while B was drawing")
        ink = mask(frame, False)
        cols = ink.getprojection()[0]
        runs = sum(bool(c) and (i == 0 or not cols[i-1]) for i, c in enumerate(cols))
        require(runs == (1 if mode == "large" else 8), tag, name, "missing indicator", runs)
        require(ink.histogram()[255] > (10000 if mode == "large" else 950), tag, name, "incomplete B")
        if previous is not None:
            require(ImageChops.difference(ink, previous).getbbox() is not None, tag, name, "frozen B")
        previous = ink


for mode in ("large", "small"):
    stats = {}
    for variant in ("base", "fixed"):
        tag = variant + "-" + mode
        stats[variant] = check_log(tag, mode)
        check_images(tag, mode)
    for name in names:
        same(load("base-" + mode, name), load("fixed-" + mode, name), mode, name, "cross-build mismatch")
    print(mode, "observed (peak_chunks, idle_chunks, anchor_chunks)", stats)
print("PATH6 VERIFIED frame counts, path visibility, teardown and pixel equality. Memory changes are observations.")
