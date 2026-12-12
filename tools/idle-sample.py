#!/usr/bin/env python3
"""Read one running Ailunia process. No screenshots or configuration changes."""

import argparse
import csv
import os
from pathlib import Path
import statistics
import sys
import time


MEMORY = ("Pss", "Rss", "Pss_Anon", "Pss_File", "Pss_Shmem", "SwapPss", "AnonHugePages")


def drm_kib(reports):
    # https://docs.kernel.org/gpu/drm-usage-stats.html
    # A dup of the same DRM client doesn't represent another allocation.
    # Shared buffers across different clients can still be counted twice.
    clients = {}
    for report in reports:
        fields = {}
        for line in report.splitlines():
            key, _, value = line.partition(":")
            if key.startswith("drm-"):
                fields[key] = value.strip()
        if not fields.get("drm-client-id"):
            continue
        client = (fields.get("drm-driver"), fields.get("drm-pdev"), fields["drm-client-id"])
        if client in clients:
            continue
        sizes = []
        for key, value in fields.items():
            if not key.startswith("drm-resident-"):
                continue
            data = value.split()
            if not data or not data[0].isdigit() or len(data) > 2:
                continue
            multiplier = {"": 1, "KiB": 1024, "MiB": 1024**2}.get(data[1] if len(data) == 2 else "")
            if multiplier is not None:
                sizes.append(int(data[0]) * multiplier)
        if sizes:
            clients[client] = sum(sizes)
    return round(sum(clients.values()) / 1024, 3) if clients else None


def descriptors(proc):
    try:
        for path in (proc / "fdinfo").iterdir():
            try:
                yield path.read_text(errors="replace")
            except FileNotFoundError:
                continue  # a descriptor closed between readdir and read
    except OSError:
        return


def sample(proc, start_ticks):
    memory = {}
    for line in (proc / "smaps_rollup").read_text().splitlines():
        key, _, value = line.partition(":")
        if key in MEMORY:
            memory[key] = int(value.split()[0])
    threads = len(list((proc / "task").iterdir()))
    resident = drm_kib(descriptors(proc))
    if (proc / "stat").read_text().rsplit(")", 1)[1].split()[19] != start_ticks:
        raise SystemExit("Ailunia restarted during sampling")
    return [threads, *(memory.get(k) for k in MEMORY), resident]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("pid", type=int, help="PID of the running desktop shell")
    parser.add_argument("--count", type=int, default=75)
    parser.add_argument("--interval-ms", type=int, default=1000)
    args = parser.parse_args()
    if min(args.pid, args.count, args.interval_ms) < 1:
        parser.error("PID, count and interval must be positive")
    proc = Path("/proc") / str(args.pid)
    if proc.stat().st_uid != os.getuid() or (proc / "comm").read_text().strip() not in ("ailunia", "noctalia"):
        parser.error("select your own running Ailunia process")
    start_ticks = (proc / "stat").read_text().rsplit(")", 1)[1].split()[19]
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(["elapsed_ms", "threads", *(k + "_KiB" for k in MEMORY), "DRM_resident_clients_KiB"])
    started = time.monotonic()
    values = []
    for index in range(args.count):
        time.sleep(max(0, started + index * args.interval_ms / 1000 - time.monotonic()))
        elapsed = round((time.monotonic() - started) * 1000)
        row = sample(proc, start_ticks)
        writer.writerow([elapsed, *row])
        sys.stdout.flush()
        values.append(row[:3])
    threads, pss, rss = map(statistics.median, zip(*values))
    print(f"{args.count} samples, median {threads:g} threads, PSS {pss / 1024:.2f} MiB, RSS {rss / 1024:.2f} MiB",
          file=sys.stderr)


if __name__ == "__main__":
    try:
        main()
    except OSError as exc:
        raise SystemExit(f"Cannot sample Ailunia ({exc.strerror})") from exc
