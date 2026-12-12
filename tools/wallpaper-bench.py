"""Exercise the isolated 1x headless session from zui-app-check.sh and record raw KiB and ms."""
import csv
import io
import os
from pathlib import Path
from statistics import median
import subprocess
import sys
import tempfile
import time

from PIL import Image, ImageChops, ImageDraw, ImageStat


def application(binary, launcher):
    # $! is dbus-run-session. Account for the shell itself, not the bus or compositor.
    children = Path(f"/proc/{launcher}/task/{launcher}/children").read_text().split()
    apps = [Path("/proc") / pid for pid in children if (Path("/proc") / pid / "exe").resolve() == binary.resolve()]
    if len(apps) != 1:
        raise RuntimeError(f"expected one Ailunia child of {launcher}, found {len(apps)}")
    return apps[0]


def capture(region=None):
    args = ["grim", "-t", "ppm"]
    if region:
        args.extend(["-g", region])
    pixels = subprocess.check_output([*args, "-"], timeout=6)
    return Image.open(io.BytesIO(pixels)).convert("RGB")


def samples(proc, log, phase):
    fields = ("Pss", "Rss", "Pss_Anon", "Pss_File", "Pss_Shmem", "SwapPss")
    rows = []
    for i in range(5):
        lines = (proc / "smaps_rollup").read_text().splitlines()[1:]
        values = {line.split(":")[0]: int(line.split()[1]) for line in lines}
        rows.append([values[key] for key in fields])
        log.writerow([phase, i, *rows[-1], values.get("AnonHugePages"), len(list((proc / "task").iterdir()))])
        time.sleep(0.2)
    print(phase, "MiB", dict(zip(fields, (round(median(c) / 1024, 2) for c in zip(*rows)))), flush=True)


def wallpapers(directory):
    # Alternate light and dark. The probe at x=90 stays outside the stripes.
    paths = []
    for i in range(18):
        bg = (16 + i, 37 + i, 56 + i) if i % 2 == 0 else (238 - i, 236 - i, 247 - i)
        image = Image.new("RGB", (1600, 900), bg)
        draw = ImageDraw.Draw(image)
        for k in range(20):
            x = 300 + (k * 43 + i * 11) % 1150
            draw.rectangle((x, 0, x + 12, 899), fill=(i * 11 % 256, k * 11, 130))
        paths.append(directory / f"sample{i:02}.png")
        image.save(paths[-1], compress_level=2)
    return paths[1:] + paths[:1]


def check_edges(binary, original, run, out):
    # An odd-size solid field has an independent expected colour all the way to
    # the last pixel, even after mip reduction, cropping and fractional scaling.
    # Alternating the previous picture exposes sampling outside its replacement.
    def change(path):
        reply = subprocess.check_output([binary, "msg", "wallpaper-set", "HEADLESS-1", path], text=True, timeout=8)
        if reply.strip() != "ok":
            raise RuntimeError(reply)
        time.sleep(2)

    def grab():
        image = capture()
        if image.size != (2560, 1600):
            raise RuntimeError("use AILUNIA_OUTPUT_MODE=2560x1600@60 AILUNIA_SCALE=1.25")
        return image.crop((0, 70, *image.size))

    initial = grab()
    first = None
    for name, colour in (("light", (251, 213, 145)), ("dark", (33, 36, 45)), ("light", (251, 213, 145))):
        path = run / "wallpapers" / (name + ".png")
        Image.new("RGB", (1537, 997), colour).save(path)
        change(path)
        active = grab()
        active.save(out / ("repeat.png" if first is not None and name == "light" else path.name))
        extrema = ImageChops.difference(active, Image.new("RGB", active.size, colour)).getextrema()
        if max(hi for _, hi in extrema) > 1:
            raise RuntimeError(f"{name} wallpaper differs from solid colour: {extrema}")
        time.sleep(5)
        if ImageChops.difference(active, grab()).getbbox():
            raise RuntimeError(f"{name} changed on idle release")
        if name == "light":
            if first is not None and ImageChops.difference(first, active).getbbox():
                raise RuntimeError("wallpaper depends on the previous texture")
            first = active
    change(original)
    if ImageChops.difference(initial, grab()).getbbox():
        raise RuntimeError("wallpaper did not restore")
    print("odd-size edges, idle release and restore passed", flush=True)


def exercise(binary, proc, original, run, out, log, timings):
    def msg(*args):
        reply = subprocess.check_output([binary, "msg", *args], text=True, timeout=8)
        if reply.startswith("error:"):
            raise RuntimeError(reply)
        return reply.strip()

    def change_wall(path):
        def red():
            return ImageStat.Stat(capture("90,380 38x36")).mean[0]

        previous = red()
        start = time.monotonic()
        msg("wallpaper-set", "HEADLESS-1", path)
        first = None
        while time.monotonic() - start < 6:
            delta = abs(previous - red())
            elapsed = round((time.monotonic() - start) * 1000)
            if delta > 7 and first is None:
                first = elapsed
            if delta > 125:
                timings.writerow([path.name, first, elapsed])
                time.sleep(0.65)
                return
            time.sleep(0.02)
        raise RuntimeError(f"wallpaper did not visibly change to {path}")

    print(msg("plugins", "stats"), flush=True)
    paths = wallpapers(run / "wallpapers")
    time.sleep(31)
    samples(proc, log, "idle")
    idle = capture()
    if idle.size != (1280, 720):
        raise RuntimeError("use the default 1280x720 headless output at 1x")
    idle.save(out / "idle.png")
    for i in range(4):
        for action in ("open", "close"):
            region = "510,170 180x230"
            previous = capture(region)
            start = time.monotonic()
            if action == "open":
                msg("panel-open", "control-center", "calendar")
            else:
                msg("panel-close", "control-center")
            while time.monotonic() - start < 5:
                if max(ImageStat.Stat(ImageChops.difference(previous, capture(region))).mean) > 8:
                    break
            else:
                raise RuntimeError(f"calendar did not {action}")
            timings.writerow([f"calendar-{action}-{i}", round((time.monotonic() - start) * 1000), ""])
            time.sleep(0.45)
            if i == 0 and action == "open":
                capture().save(out / "calendar.png")
    time.sleep(31)
    samples(proc, log, "panels-closed")
    for i, path in enumerate(paths, 1):
        change_wall(path)
        if i in (1, 8, 16, 18):
            samples(proc, log, f"wall-{i}")
    capture().save(out / "last.png")
    change_wall(paths[0])
    change_wall(original)
    time.sleep(31)
    samples(proc, log, "restored")
    restored = capture()
    restored.save(out / "restored.png")
    if ImageChops.difference(idle, restored).crop((0, 40, 1280, 720)).getbbox():
        raise RuntimeError("restored wallpaper differs below the bar")


if __name__ == "__main__":
    binary, launcher, original = sys.argv[1:]
    run = Path(os.environ["XDG_RUNTIME_DIR"])
    if not (run / ".ailunia-smoke-run").is_file() or not (run / os.environ["WAYLAND_DISPLAY"]).is_socket():
        raise SystemExit("run via AILUNIA_WALLPAPER_BENCH=1 tools/zui-app-check.sh")
    proc = application(Path(binary), launcher)
    out = Path(tempfile.mkdtemp(prefix="memory-", dir=run))
    print("measurements:", out, flush=True)
    if os.environ.get("AILUNIA_WALLPAPER_BENCH") == "edges":
        check_edges(binary, Path(original), run, out)
        sys.exit(0)
    with (out / "samples.csv").open("w", newline="") as data, (out / "timing.csv").open("w", newline="") as timing:
        log = csv.writer(data, lineterminator="\n")
        timings = csv.writer(timing, lineterminator="\n")
        log.writerow(["phase", "sample", "pss", "rss", "anon", "file", "shmem", "swap", "anon_huge", "threads"])
        timings.writerow(["event", "first_ms", "threshold_ms"])
        exercise(binary, proc, Path(original), run, out, log, timings)
