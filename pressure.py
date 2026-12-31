"""Linux/C++17. Run from a full checkout or an exported offline bundle."""
import argparse
import csv
import hashlib
import os
from pathlib import Path
import platform
import shutil
import statistics
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent
VERSIONS = {
    "0.2": ("689b0b2", "8dafa7306b06e63a9ad9bea1036d2caa33b5f4d0affa6111b3fa390739ed0c58"),
    "0.3": ("fc38d92", "d36d93faabcb754224428376037a5012478a669e7ca964ab41b16add049c6433"),
    "0.3.1": ("ed9ffcf", "2f430ffacaf2288ddd36f4804253f3139cb9e7080312c5a4699a86313690b777"),
}
FIELDS = "version,caps,round,pct,scenario,workers,bytes,attempts,failed,pairs_s,p99_ns,peak".split(",")


def headers(dest):
    for ver, (rev, digest) in VERSIONS.items():
        src = ROOT / ver / "memory.hpp"
        data = src.read_bytes() if src.exists() else subprocess.check_output(
            ["git", "show", rev + ":memory.hpp"], cwd=ROOT)
        if hashlib.sha256(data).hexdigest() != digest:
            raise ValueError("baseline mismatch " + ver)
        folder = dest / ver
        folder.mkdir()
        (folder / "memory.hpp").write_bytes(data)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--export", type=Path, help="create standalone source directory")
    parser.add_argument("--out", type=Path, default=Path("pressure-results"))
    parser.add_argument("--rounds", type=int, default=5)
    parser.add_argument("--iterations", type=int, default=20000)
    args = parser.parse_args()
    if args.export:
        args.export.mkdir()
        headers(args.export)
        for name in ("pressure.py", "pressure.cpp"):
            shutil.copy(ROOT / name, args.export)
        return
    if args.rounds < 1 or not 1000 <= args.iterations <= 1000000:
        parser.error("rounds >= 1, iterations 1000..1000000")
    out = args.out
    out.mkdir(parents=True)
    cxx = os.getenv("CXX", "g++")
    compiler = subprocess.check_output([cxx, "--version"]).decode().splitlines()[0]
    (out / "environment.txt").write_text(
        f"{platform.machine()} {platform.release()}\n{compiler}\n"
        f"CPU set {sorted(os.sched_getaffinity(0))}\n{args.rounds} rounds x {args.iterations}\n")
    groups = {}
    with tempfile.TemporaryDirectory() as tmp, (out / "raw.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow(FIELDS)
        dest = Path(tmp)
        headers(dest)
        jobs = []
        for ver in VERSIONS:
            source = dest / ver / "pressure.cpp"
            shutil.copy(ROOT / "pressure.cpp", source)
            for caps in (["off"] if ver == "0.2" else ["off", "on"]):
                exe = dest / (ver + caps)
                flags = ["-DCAPS"] if caps == "on" else []
                subprocess.run([cxx, "-std=c++17", "-pthread", "-O3", "-DNDEBUG",
                                "-Wall", "-Wextra", "-Werror", *flags, str(source), "-o", str(exe)], check=True)
                jobs.append((ver, caps, exe))
        for r in range(args.rounds):
            k = r % len(jobs)
            for ver, caps, exe in jobs[k:] + jobs[:k]:
                res = subprocess.run([str(exe), str(args.iterations)], stdout=subprocess.PIPE, timeout=300)
                lines = res.stdout.decode().splitlines()
                for line in lines:
                    row = line.split(",")
                    writer.writerow([ver, caps, r+1, *row])
                    f.flush()
                    groups.setdefault((*row[:3], ver, caps), []).append(tuple(map(int, row[5:8])))
                res.check_returncode()
                if len(lines) != 9:
                    raise ValueError("missing cases")
            print(f"round {r+1}/{args.rounds} passed", flush=True)
    with (out / "summary.csv").open("w", newline="") as f:
        writer = csv.writer(f, lineterminator="\n")
        writer.writerow("pct,scenario,workers,version,caps,failed,median_pairs_s,median_p99_ns".split(","))
        for key, values in sorted(groups.items()):
            failed, rate, latency = zip(*values)
            if len(values) != args.rounds or sum(failed):
                raise ValueError(key)
            writer.writerow([*key, sum(failed), statistics.median(rate), statistics.median(latency)])


if __name__ == "__main__":
    main()
