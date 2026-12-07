#!/usr/bin/env python3
"""Slice the compute-bench corpus with one orca-slicer binary, and record what came out.

For every case in corpus.json this runs the CLI the way tests/cli does, with standalone
presets and ORCA_SOURCE_DATE_EPOCH set so that a slice repeats, and writes to --out:

    gcode/<case>.gcode    the G-code of the first run, ready for scripts/gcode_fingerprint.py
    logs/<case>.runN.log  the CLI's output at --debug 3
    summary.json          status, wall time, result.json and G-code digests per case
    summary.md            the same as tables, with the time between log lines per case

Two binaries are compared by fingerprinting both gcode/ folders:

    python3 scripts/gcode_fingerprint.py fingerprint base/gcode -o base.tsv
    python3 scripts/gcode_fingerprint.py fingerprint head/gcode -o head.tsv
    python3 scripts/gcode_fingerprint.py compare base.tsv head.tsv

Exits 1 when a case fails to slice or does not repeat, after writing the summary.
"""

import argparse
import datetime
import hashlib
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(REPO, "scripts"))
import gcode_fingerprint  # noqa: E402

# "[info]\t2026-12-07 12:00:00.123456 [Thread 0x...]: message", from src/libslic3r/utils.cpp.
LOG_LINE = re.compile(r"^\[(\w+)\]\s+(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d\.\d+) \[Thread [^\]]*\]: (.*)$")
SOURCE_DATE_EPOCH = "1000000000"
CASE_TIMEOUT_S = 45 * 60


def write_stl(path, triangles, count):
    """Binary STL. Normals are left zero, as the slicer recomputes them."""
    with open(path, "wb") as f:
        f.write(b"compute-bench".ljust(80, b" "))
        f.write(struct.pack("<I", count))
        pack = struct.Struct("<12fH").pack
        for a, b, c in triangles:
            f.write(pack(0.0, 0.0, 0.0, *a, *b, *c, 0))


def box_triangles(sx, sy, sz):
    v = [(x, y, z) for z in (0.0, sz) for y in (0.0, sy) for x in (0.0, sx)]
    # Counter-clockwise seen from outside: -z, +z, -y, +y, -x, +x.
    for a, b, c, d in ((0, 2, 3, 1), (4, 5, 7, 6), (0, 1, 5, 4), (2, 6, 7, 3), (0, 4, 6, 2), (1, 3, 7, 5)):
        yield v[a], v[b], v[c]
        yield v[a], v[c], v[d]


def blob_rings(segments, rings, radius=45.0):
    """Vertex rings of a bumpy sphere with a flat base, from the top pole down.

    The bumps fade out at the poles, and everything below the base plane is moved up to
    it, which leaves a closed surface standing on a flat disc.
    """
    base = -0.55 * radius
    out = []
    for i in range(rings + 1):
        theta = math.pi * i / rings
        st, ct = math.sin(theta), math.cos(theta)
        ring = []
        for j in range(segments):
            phi = 2.0 * math.pi * j / segments
            bump = 0.16 * math.sin(4 * phi) * math.sin(3 * theta) + 0.05 * math.sin(11 * phi + 1.0) * math.sin(9 * theta)
            r = radius * (1.0 + st * st * bump)
            ring.append((r * st * math.cos(phi), r * st * math.sin(phi), max(r * ct, base) - base))
        out.append(ring)
    return out


def blob_triangles(segments, rings):
    grid = blob_rings(segments, rings)
    north, south = grid[0][0], grid[rings][0]
    for j in range(segments):
        k = (j + 1) % segments
        yield north, grid[1][j], grid[1][k]
        yield grid[rings - 1][j], south, grid[rings - 1][k]
    for i in range(1, rings - 1):
        upper, lower = grid[i], grid[i + 1]
        for j in range(segments):
            k = (j + 1) % segments
            yield upper[j], lower[j], upper[k]
            yield lower[j], lower[k], upper[k]


def make_model(spec, work):
    """Path of the case's model. "gen:" models are built once and reused."""
    if not spec.startswith("gen:"):
        return os.path.join(REPO, spec)
    path = os.path.join(work, "models", spec.replace(":", "_") + ".stl")
    if os.path.exists(path):
        return path
    os.makedirs(os.path.dirname(path), exist_ok=True)
    _, kind, arg = spec.split(":")
    if kind == "box":
        write_stl(path, box_triangles(*(float(n) for n in arg.split("x"))), 12)
    elif kind == "blob":
        n = max(8, math.ceil(math.sqrt(int(arg) / 2.0)))
        write_stl(path, blob_triangles(n, n + 1), 2 * n * n)
    else:
        raise ValueError(f"unknown generated model: {spec}")
    return path


def stage_gaps(log_path):
    """Time between consecutive log lines, summed per message, and the whole span in seconds."""
    stamps = []
    with open(log_path, errors="replace") as f:
        for line in f:
            m = LOG_LINE.match(line.rstrip("\n"))
            if m:
                when = datetime.datetime.strptime(m.group(2), "%Y-%m-%d %H:%M:%S.%f")
                # Ids and sizes differ per run; the message kind is what repeats.
                stamps.append((when, re.sub(r"\d+", "#", m.group(3))[:70]))
    gaps = {}
    for (start, message), (end, _) in zip(stamps, stamps[1:]):
        gaps[message] = gaps.get(message, 0.0) + (end - start).total_seconds()
    span = (stamps[-1][0] - stamps[0][0]).total_seconds() if len(stamps) > 1 else 0.0
    return sorted(gaps.items(), key=lambda item: -item[1]), span


def run_case(binary, corpus, case, work, out, repeat):
    case_dir = os.path.join(work, case["id"])
    os.makedirs(case_dir, exist_ok=True)
    presets = []
    for kind in ("machine", "process"):
        preset = dict(corpus[kind], **case.get(kind, {}))
        presets.append(os.path.join(case_dir, kind + ".json"))
        with open(presets[-1], "w") as f:
            json.dump(preset, f, indent=4)
    model = make_model(case["model"], work)

    row = {"id": case["id"], "model": case["model"], "runs": [], "status": "ok"}
    for n in range(repeat):
        run_dir = os.path.join(case_dir, f"run{n}")
        shutil.rmtree(run_dir, ignore_errors=True)
        os.makedirs(run_dir)
        log_path = os.path.join(out, "logs", f"{case['id']}.run{n}.log")
        cmd = [binary, "--datadir", os.path.join(case_dir, "datadir"), "--load-settings", ";".join(presets),
               *case.get("args", []), "--debug", "3", "--slice", "0", "--outputdir", run_dir, model]
        started = time.perf_counter()
        with open(log_path, "wb") as log:
            try:
                code = subprocess.run(cmd, stdout=log, stderr=subprocess.STDOUT, timeout=CASE_TIMEOUT_S,
                                      env=dict(os.environ, ORCA_SOURCE_DATE_EPOCH=SOURCE_DATE_EPOCH)).returncode
            except subprocess.TimeoutExpired:
                code = "timeout"
        run = {"exit": code, "wall_s": round(time.perf_counter() - started, 2), "gcode": {}}
        result_path = os.path.join(run_dir, "result.json")
        if os.path.exists(result_path):
            with open(result_path) as f:
                run["result"] = json.load(f)
        for name in sorted(name for name in os.listdir(run_dir) if name.endswith(".gcode")):
            with open(os.path.join(run_dir, name), "rb") as f:
                data = f.read()
            run["gcode"][name] = {"bytes": len(data), "sha256": hashlib.sha256(data).hexdigest(),
                                  "digest": gcode_fingerprint.digest(data),
                                  "unstable": gcode_fingerprint.unstable_reason(data)}
            if n == 0:
                kept = case["id"] if name == "plate_1.gcode" else f"{case['id']}.{name[:-len('.gcode')]}"
                shutil.copyfile(os.path.join(run_dir, name), os.path.join(out, "gcode", kept + ".gcode"))
        run["stages"], run["log_span_s"] = stage_gaps(log_path)
        row["runs"].append(run)
        if code != 0 or not run["gcode"]:
            row["status"] = f"failed (exit {code}, {len(run['gcode'])} G-code files)"
            break
        shutil.rmtree(run_dir)

    digests = {tuple(sorted((name, g["digest"]) for name, g in run["gcode"].items())) for run in row["runs"]}
    row["repeatable"] = len(digests) == 1 if len(row["runs"]) > 1 and row["status"] == "ok" else None
    if row["repeatable"] is False:
        row["status"] = "does not repeat"
    return row


def write_summary(rows, out, binary):
    lines = ["# compute-bench", "",
             f"- binary: `{binary}`",
             f"- commit: `{os.environ.get('GITHUB_SHA', 'unknown')}`",
             f"- cores: {os.cpu_count()}",
             f"- `ORCA_SOURCE_DATE_EPOCH={SOURCE_DATE_EPOCH}`", "",
             "| case | status | wall s (best) | wall s (all) | G-code MB | digest | repeats |",
             "|---|---|---|---|---|---|---|"]
    for row in rows:
        walls = [run["wall_s"] for run in row["runs"]]
        gcode = row["runs"][0]["gcode"] if row["runs"] else {}
        size = sum(g["bytes"] for g in gcode.values()) / 1e6
        digest = ", ".join(g["digest"][:12] + (f" ({g['unstable']})" if g["unstable"] else "") for g in gcode.values())
        repeats = {True: "yes", False: "NO", None: "not checked"}[row["repeatable"]]
        lines.append(f"| {row['id']} | {row['status']} | {min(walls, default=0):.1f} | "
                     f"{', '.join(f'{w:.1f}' for w in walls)} | {size:.1f} | {digest or '-'} | {repeats} |")
    lines += ["", "## Time between log lines", "",
              "Each row is a log message and the time until the next log line, summed over the run. "
              "It is a coarse view: a stage that logs nothing is counted under the line before it.", ""]
    for row in rows:
        if not row["runs"]:
            continue
        run = min(row["runs"], key=lambda r: r["wall_s"])
        lines += [f"### {row['id']} ({run['log_span_s']:.1f} s of log)", "", "| seconds | share | after the message |", "|---|---|---|"]
        for message, seconds in run["stages"][:14]:
            share = 100.0 * seconds / run["log_span_s"] if run["log_span_s"] else 0.0
            if share >= 1.0:
                lines.append(f"| {seconds:.2f} | {share:.0f}% | `{message}` |")
        lines.append("")
    with open(os.path.join(out, "summary.md"), "w") as f:
        f.write("\n".join(lines) + "\n")
    with open(os.path.join(out, "summary.json"), "w") as f:
        json.dump(rows, f, indent=1)


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--bin", required=True, help="orca-slicer binary, or the AppRun of an extracted AppImage")
    parser.add_argument("--out", required=True, help="folder for the results")
    parser.add_argument("--work", help="scratch folder (default: <out>/work, removed at the end)")
    parser.add_argument("--corpus", default=os.path.join(HERE, "corpus.json"))
    parser.add_argument("--repeat", type=int, default=2, help="runs per case; more than one also checks that the G-code repeats")
    parser.add_argument("--case", action="append", help="run only this case id (may be given more than once)")
    args = parser.parse_args()

    with open(args.corpus) as f:
        corpus = json.load(f)
    out = os.path.abspath(args.out)
    work = os.path.abspath(args.work or os.path.join(out, "work"))
    for folder in ("gcode", "logs"):
        os.makedirs(os.path.join(out, folder), exist_ok=True)

    rows = []
    for case in corpus["cases"]:
        if args.case and case["id"] not in args.case:
            continue
        print(f"== {case['id']}", flush=True)
        row = run_case(os.path.abspath(args.bin), corpus, case, work, out, args.repeat)
        print(f"   {row['status']}: {[run['wall_s'] for run in row['runs']]} s", flush=True)
        rows.append(row)
        write_summary(rows, out, args.bin)
    if not args.work:
        shutil.rmtree(work, ignore_errors=True)
    return 0 if rows and all(row["status"] == "ok" for row in rows) else 1


if __name__ == "__main__":
    sys.exit(main())
