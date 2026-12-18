#!/usr/bin/env python3
"""Summarize idle-sample CSVs for the 12-plugin A/B protocol.

Values are printed in MiB. AnonShm is the per-row Pss_Anon + Pss_Shmem
combination (median and minimum in the window).

Usage: summarize.py <file.csv> [<file2.csv> ...]
       summarize.py <label> <path> [<label2> <path2> ...]
"""

import argparse
import csv
import statistics

COLUMNS = ("Pss_KiB", "Rss_KiB", "Pss_Anon_KiB", "Pss_File_KiB", "Pss_Shmem_KiB", "SwapPss_KiB")


def load(path):
    with open(path, newline="") as handle:
        return list(csv.DictReader(handle))


def med(column, rows):
    values = [int(row[column]) for row in rows if row.get(column)]
    return statistics.median(values) if values else 0


def show(label, path):
    rows = load(path)
    anon_shmem = [
        int(row["Pss_Anon_KiB"]) + int(row["Pss_Shmem_KiB"])
        for row in rows
        if row.get("Pss_Anon_KiB") and row.get("Pss_Shmem_KiB")
    ]
    fields = [float(med(k, rows)) / 1024 for k in COLUMNS]
    pair = statistics.median(anon_shmem) / 1024 if anon_shmem else 0.0
    lo = min(anon_shmem) / 1024 if anon_shmem else 0.0
    print(
        f"{label:28} PSS {fields[0]:7.2f} RSS {fields[1]:7.2f} Anon {fields[2]:7.2f} "
        f"File {fields[3]:7.2f} Shmem {fields[4]:6.2f} AnonShm {pair:8.2f} (min {lo:7.2f})"
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("inputs", nargs="+", metavar="CSV")
    inputs = parser.parse_args().inputs
    if all(item.lower().endswith(".csv") for item in inputs):
        windows = ((path, path) for path in inputs)
    elif len(inputs) % 2 == 0:
        windows = zip(inputs[::2], inputs[1::2])
    else:
        parser.error("provide CSV paths or complete label/path pairs")
    print(f"{'window':28} PSS    RSS    Anon   File  Shmem  AnonShm     (min)")
    for label, path in windows:
        show(label, path)


if __name__ == "__main__":
    main()