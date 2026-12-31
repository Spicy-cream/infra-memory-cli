"""Compare median throughput and sampled latency for matching worker/owner groups."""
import csv
import statistics
import sys
from collections import defaultdict


def load(path):
    groups = defaultdict(list)
    with open(path, newline="") as stream:
        for row in csv.DictReader(stream):
            key = int(row["workers"]), int(row["owners"])
            groups[key].append((int(row["pairs_per_sec"]), int(row["p99_sample_ns"])))
    if not groups or any(len(rows) not in (5, 15) for rows in groups.values()):
        raise ValueError("expected five or fifteen rounds per group")
    return {key: tuple(map(statistics.median, zip(*rows))) for key, rows in groups.items()}


if __name__ == "__main__":
    old, new = map(load, sys.argv[1:])
    if old.keys() != new.keys():
        raise ValueError("unmatched scenarios")
    print("threads owners old_pair/s new_pair/s ratio old_p99_ns new_p99_ns")
    for (threads, owners), (rate, latency) in old.items():
        nr, nl = new[threads, owners]
        print(threads, owners, rate, nr, f"{nr/rate:.2f}", latency, nl)
