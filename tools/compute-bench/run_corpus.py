#!/usr/bin/env python3
"""Slice the compute-bench corpus with one orca-slicer binary, and record what came out.

For every case in corpus.json this runs the CLI the way tests/cli does, with standalone
presets and ORCA_SOURCE_DATE_EPOCH set so that a slice repeats, and writes to --out:

    gcode/<case>.gcode    the G-code of the first run, ready for scripts/gcode_fingerprint.py
    logs/<case>.runN.log  the CLI's log at --debug 3, and .runN.out with what it printed
    perf/<case>.txt       with --perf: CPU time per function, from one more run under perf
    summary.json          status, wall time, stages, result.json and G-code digests per case
    summary.md            the same as tables

The time per stage comes from the status lines the CLI writes to --pipe, stamped as they
arrive. The log itself carries no times. The CLI writes them on Linux only, so on other
systems the summary has the wall time of each run and no stages.

Two binaries are compared by fingerprinting both gcode/ folders:

    python3 scripts/gcode_fingerprint.py fingerprint base/gcode -o base.tsv
    python3 scripts/gcode_fingerprint.py fingerprint head/gcode -o head.tsv
    python3 scripts/gcode_fingerprint.py compare base.tsv head.tsv

Exits 1 when a case fails to slice or does not repeat, after writing the summary.
"""

import argparse
import hashlib
import json
import math
import os
import re
import select
import shutil
import struct
import subprocess
import sys
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(REPO, "scripts"))
import gcode_fingerprint  # noqa: E402

SOURCE_DATE_EPOCH = "1000000000"
CASE_TIMEOUT_S = 45 * 60
# The CLI writes its status to --pipe on Linux only, and the pipe is a FIFO, which Windows does not have.
STATUS_PIPE = sys.platform.startswith("linux")
BEFORE_FIRST_STATUS = "(loading and arranging)"
# "12.34%<tab>orca-slicer<tab>[.] Slic3r::slice_facet(...)", from perf report.
PERF_ROW = re.compile(r"^\s*([\d.]+)%\s+(\S+)\s+\[.\]\s+(.*)$")
PERF_EVENT_COUNT = re.compile(r"^# Event count \(approx\.\): (\d+)", re.MULTILINE)
# What the CPU time went to: the first pattern found in "library symbol" names the group.
# It is self time, so a helper that was not inlined (an allocation, a sort) counts under its
# own group and not under the code that called it.
PERF_GROUPS = [
    ("Mesh slicing: triangle-plane intersection", r"slice_make_lines|slice_facet"),
    ("Mesh slicing: chaining and topology", r"chain_lines|chain_open_polylines|make_loops|make_expolygons|EdgeToFace|face_edge_ids|create_face_neighbors|IntersectionLine"),
    ("Path simplification (Douglas-Peucker)", r"douglas_peucker"),
    ("Ray casts on the mesh (seam visibility)", r"AABBTreeIndirect::(detail::)?intersect_(ray|triangle)|AABBTreeIndirect::detail::ray_box"),
    ("Seam placement, other", r"SeamPlacer|SeamContour|visit_nearby_points"),
    ("Gyroid field and marching squares", r"marchsq|Gyroid|TPMS"),
    ("Tree and normal support", r"TreeSupport|TreeModelVolumes|Support"),
    # Clipper2 keeps its scanlines in a std::priority_queue<int64_t>.
    ("Clipper2 (polygon clipping, offsetting)", r"Clipper2Lib(_Z)?::|ClipperLib::|std::priority_queue<long,"),
    ("Voronoi diagram and Arachne walls", r"boost::polygon::|Arachne::|CGAL::|ParabolicTangent"),
    ("G-code export and post-processing", r"Slic3r::GCode|CoolingBuffer|fast_float|atof_decimal_point|Slic3r::Extruder|ExclusionVolumePathChecker|std::to_chars|__printf|vsnprintf"),
    ("Infill, other", r"Slic3r::Fill|mark_boundary_segments|Slic3r::Layer::make_fills|infill"),
    ("Mesh load, repair and simplification", r"Slic3r::its_|\bstl_|HashTableEdges|\bqh_|TriangleMesh|TriangleSelector|coplanar_edges|draco::"),
    ("2D line-tree queries (distance, containment)", r"AABBTreeLines|squared_distance_to_indexed_primitives|Slic3r::contains\("),
    ("libm (sin, cos and other math calls)", r"^libm\.|^\S+ (sin|cos|sincos|tan|atan2?|sqrt|hypot|exp|log|pow|fma|frexp|scalbn|ldexp|l?lround|nearbyint|floor|ceil)[fl]?@plt"),
    ("Allocation and memory copies", r"malloc|cfree|\bfree\b|rml::|scalable_|operator new|operator delete|calloc|realloc|__mem(cpy|move|set)|mem(cpy|move|set)"),
    ("TBB scheduler", r"tbb::detail::r1::"),
    ("Kernel", r"^\[kernel"),
]
PERF_OTHER = "Other"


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


class StatusPipe:
    """The FIFO the CLI writes its slicing status to, with a time on every line read."""

    def __init__(self, path):
        self.path = path
        self.events = []  # (perf_counter, status dict)
        os.mkfifo(path)
        self._read_fd = os.open(path, os.O_RDONLY | os.O_NONBLOCK)
        # Our own writing end, so that the pipe never reads as closed before the CLI opens it.
        self._write_fd = os.open(path, os.O_WRONLY)
        self._stop = threading.Event()
        self._thread = threading.Thread(target=self._read, daemon=True)
        self._thread.start()

    def _read(self):
        pending = b""
        while True:
            stopping = self._stop.is_set()
            ready, _, _ = select.select([self._read_fd], [], [], 0.0 if stopping else 0.05)
            if not ready:
                if stopping:
                    return
                continue
            now = time.perf_counter()
            pending += os.read(self._read_fd, 65536)
            *lines, pending = pending.split(b"\n")
            for line in lines:
                try:
                    self.events.append((now, json.loads(line)))
                except ValueError:
                    pass

    def close(self):
        self._stop.set()
        self._thread.join()
        os.close(self._write_fd)
        os.close(self._read_fd)
        os.remove(self.path)


def stage_times(events, started, ended):
    """Seconds from each status message to the next, summed per message, in the order first seen.

    The CLI only passes on a status whose percentage is above the last one, so a stage that runs
    again for a second object is counted under the stage that was running before it.
    """
    marks = [(started, BEFORE_FIRST_STATUS)]
    for when, status in events:
        if "message" in status:
            # The layer number in "Generating G-code: layer 12" is not part of the stage.
            marks.append((when, re.sub(r"\d+", "#", status["message"])))
    stages = {}
    for (begin, message), (end, _) in zip(marks, marks[1:] + [(ended, None)]):
        stages[message] = stages.get(message, 0.0) + max(0.0, end - begin)
    return [[message, round(seconds, 3)] for message, seconds in stages.items()]


def write_presets(corpus, case, case_dir):
    """The case's preset files: [machine, process] and one per filament."""

    def write(name, preset):
        path = os.path.join(case_dir, name + ".json")
        with open(path, "w") as f:
            json.dump(preset, f, indent=4)
        return path

    settings = [write(kind, dict(corpus[kind], **case.get(kind, {}))) for kind in ("machine", "process")]
    filaments = [write(f"filament_{n + 1}", dict(corpus["filament"], name=f"{corpus['filament']['name']} {n + 1}", **filament))
                 for n, filament in enumerate(case.get("filaments", []))]
    return settings, filaments


def command(binary, case, case_dir, settings, filaments, model, run_dir, log_path, pipe_path):
    cmd = [binary, "--datadir", os.path.join(case_dir, "datadir"), "--load-settings", ";".join(settings)]
    if filaments:
        cmd += ["--load-filaments", ";".join(filaments)]
    # Without --logfile the CLI logs to a file of its own naming in the working folder, and nothing to the console.
    cmd += [*case.get("args", []), "--debug", "3", "--logfile", log_path]
    if STATUS_PIPE:
        cmd += ["--pipe", pipe_path]
    return cmd + ["--slice", str(case.get("slice", 0)), "--outputdir", run_dir, model]


def slice_once(cmd, run_dir, out_path, pipe_path, wrapper=()):
    """Run one slice. Returns (exit code or "timeout", wall seconds, stages); no stages without the status pipe."""
    shutil.rmtree(run_dir, ignore_errors=True)
    os.makedirs(run_dir)
    pipe = StatusPipe(pipe_path) if STATUS_PIPE else None
    started = time.perf_counter()
    with open(out_path, "wb") as printed:
        try:
            code = subprocess.run([*wrapper, *cmd], stdout=printed, stderr=subprocess.STDOUT, timeout=CASE_TIMEOUT_S,
                                  env=dict(os.environ, ORCA_SOURCE_DATE_EPOCH=SOURCE_DATE_EPOCH)).returncode
        except subprocess.TimeoutExpired:
            code = "timeout"
    ended = time.perf_counter()
    if pipe is None:
        return code, ended - started, []
    pipe.close()
    return code, ended - started, stage_times(pipe.events, started, ended)


def perf_profile(perf, cmd, run_dir, case_dir, out, case_id):
    """Slice once more under perf and return the functions the CPU time went to, largest first."""
    data = os.path.join(case_dir, "perf.data")
    record = [perf, "record", "-e", "cpu-clock", "-F", "999", "-o", data, "--"]
    code, _, _ = slice_once(cmd, run_dir, os.path.join(out, "logs", f"{case_id}.perf.out"),
                            os.path.join(case_dir, "status.fifo"), wrapper=record)
    shutil.rmtree(run_dir, ignore_errors=True)
    if code != 0 or not os.path.exists(data):
        if os.path.exists(data):
            os.remove(data)
        return {"error": f"perf record ended with {code}; see logs/{case_id}.perf.out"}
    report = subprocess.run([perf, "report", "-i", data, "--stdio", "--no-children", "--sort", "dso,symbol",
                             "--fields", "overhead,dso,symbol", "--field-separator", "\t"],
                            stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=20 * 60)
    os.remove(data)
    text = report.stdout.decode(errors="replace")
    # perf pads every row to the longest symbol and adds two columns after it, so the rows are kept and not its text.
    rows = sorted(([float(m.group(1)), m.group(2), re.sub(r"\s+-\s+-$", "", m.group(3).strip())]
                   for m in map(PERF_ROW.match, text.split("\n")) if m), key=lambda row: -row[0])
    with open(os.path.join(out, "perf", case_id + ".txt"), "w") as f:
        if rows:
            f.write("percent of samples\tlibrary\tfunction\n" + "".join(f"{share:.2f}\t{dso}\t{symbol}\n" for share, dso, symbol in rows))
        else:
            f.write(text + report.stderr.decode(errors="replace"))
    if not rows:
        return {"error": f"perf report gave no rows (exit {report.returncode}); see perf/{case_id}.txt"}
    groups = dict.fromkeys([name for name, _ in PERF_GROUPS] + [PERF_OTHER], 0.0)
    for share, dso, symbol in rows:
        groups[next((name for name, pattern in PERF_GROUPS if re.search(pattern, f"{dso} {symbol}")), PERF_OTHER)] += share
    count = PERF_EVENT_COUNT.search(text)
    # cpu-clock counts nanoseconds. The saved file has every function; the summary needs only the head.
    return {"cpu_s": round(int(count.group(1)) / 1e9, 2) if count else None,
            "groups": {name: round(share, 2) for name, share in groups.items()},
            "functions": [row for row in rows if row[0] >= 0.5]}


def run_case(binary, corpus, case, work, out, repeat, perf):
    case_dir = os.path.join(work, case["id"])
    os.makedirs(case_dir, exist_ok=True)
    settings, filaments = write_presets(corpus, case, case_dir)
    model = make_model(case["model"], work)
    run_dir = os.path.join(case_dir, "run")
    pipe_path = os.path.join(case_dir, "status.fifo")

    row = {"id": case["id"], "model": case["model"], "runs": [], "status": "ok"}
    for n in range(repeat):
        log_path = os.path.join(out, "logs", f"{case['id']}.run{n}.log")
        cmd = command(binary, case, case_dir, settings, filaments, model, run_dir, log_path, pipe_path)
        code, wall, stages = slice_once(cmd, run_dir, log_path[:-len(".log")] + ".out", pipe_path)
        run = {"exit": code, "wall_s": round(wall, 2), "stages": stages, "gcode": {}}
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
        row["runs"].append(run)
        if code != 0 or not run["gcode"]:
            row["status"] = f"failed (exit {code}, {len(run['gcode'])} G-code files)"
            break
        shutil.rmtree(run_dir)

    digests = {tuple(sorted((name, g["digest"]) for name, g in run["gcode"].items())) for run in row["runs"]}
    row["repeatable"] = len(digests) == 1 if len(row["runs"]) > 1 and row["status"] == "ok" else None
    if row["repeatable"] is False:
        row["status"] = "does not repeat"
    if perf and row["status"] == "ok":
        cmd = command(binary, case, case_dir, settings, filaments, model, run_dir,
                      os.path.join(out, "logs", f"{case['id']}.perf.log"), pipe_path)
        row["perf"] = perf_profile(perf, cmd, run_dir, case_dir, out, case["id"])
    return row


def cell(text, width=110):
    """Text for a Markdown table cell."""
    text = text if len(text) <= width else text[:width - 1] + "…"
    return text.replace("|", "\\|")


def write_summary(rows, out, binary):
    lines = ["# compute-bench", "",
             f"- binary: `{binary}`",
             f"- commit: `{os.environ.get('GITHUB_SHA', 'unknown')}`",
             f"- cores: {os.cpu_count()}",
             f"- `ORCA_SOURCE_DATE_EPOCH={SOURCE_DATE_EPOCH}`", "",
             "| case | status | wall s (best) | wall s (all) | triangles | G-code MB | digest | repeats |",
             "|---|---|---|---|---|---|---|---|"]
    for row in rows:
        walls = [run["wall_s"] for run in row["runs"]]
        first = row["runs"][0] if row["runs"] else {}
        gcode = first.get("gcode", {})
        size = sum(g["bytes"] for g in gcode.values()) / 1e6
        triangles = sum(plate.get("triangle_count", 0) for plate in first.get("result", {}).get("sliced_plates", []))
        digest = ", ".join(g["digest"][:12] + (f" ({g['unstable']})" if g["unstable"] else "") for g in gcode.values())
        repeats = {True: "yes", False: "NO", None: "not checked"}[row["repeatable"]]
        lines.append(f"| {row['id']} | {row['status']} | {min(walls, default=0):.1f} | "
                     f"{', '.join(f'{w:.1f}' for w in walls)} | {triangles or '-'} | {size:.1f} | {digest or '-'} | {repeats} |")

    if not STATUS_PIPE:
        lines += ["", "No stages: the CLI reports its status on Linux only."]
    else:
        lines += ["", "## Stages", "",
                  "Wall time from each slicing status to the next, in the fastest run. The CLI only passes on a status "
                  "whose percentage is above the last one, so on a plate with several objects a stage that runs again "
                  "is counted under the stage before it, and everything after the last status is counted under it.", ""]
    for row in rows:
        if not row["runs"] or not STATUS_PIPE:
            continue
        run = min(row["runs"], key=lambda r: r["wall_s"])
        lines += [f"### {row['id']} ({run['wall_s']:.1f} s)", "", "| stage | seconds | share |", "|---|---|---|"]
        for message, seconds in run["stages"]:
            lines.append(f"| {cell(message)} | {seconds:.2f} | {100.0 * seconds / max(run['wall_s'], 1e-9):.0f}% |")
        lines.append("")

    profiled = [row for row in rows if "groups" in row.get("perf", {})]
    for row in rows:
        if "error" in row.get("perf", {}):
            lines += [f"perf did not profile {row['id']}: {row['perf']['error']}", ""]
    if profiled:
        lines += ["## CPU time by subsystem", "",
                  "Self time from one more run under `perf record -e cpu-clock`, in percent of the samples of all "
                  "threads, so the shares are of CPU time and not of wall time. Functions are grouped by name. A "
                  "function the compiler inlined counts under its caller, and a helper it did not inline (an "
                  "allocation, a sort) counts under its own group. The full lists are in `perf/`.", "",
                  "| subsystem | " + " | ".join(row["id"] for row in profiled) + " |",
                  "|---|" + "---|" * len(profiled)]
        for name in [name for name, _ in PERF_GROUPS] + [PERF_OTHER]:
            lines.append(f"| {name} | " + " | ".join(f"{row['perf']['groups'][name]:.1f}" for row in profiled) + " |")
        lines.append("| CPU seconds | " + " | ".join(f"{row['perf']['cpu_s'] or 0:.1f}" for row in profiled) + " |")
        lines += ["", "## Functions with the most CPU time", ""]
        for row in profiled:
            lines += [f"### {row['id']}", "", "| share | library | function |", "|---|---|---|"]
            for share, dso, symbol in row["perf"]["functions"][:15]:
                lines.append(f"| {share:.1f}% | {cell(dso, 40)} | `{cell(symbol)}` |")
            lines.append("")

    with open(os.path.join(out, "summary.md"), "w") as f:
        f.write("\n".join(lines) + "\n")
    with open(os.path.join(out, "summary.json"), "w") as f:
        json.dump(rows, f, indent=1)


def usable_perf(perf):
    """The perf to use, or None when it is not given or does not run here."""
    if not perf:
        return None
    try:
        subprocess.run([perf, "--version"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
    except (OSError, subprocess.CalledProcessError):
        print(f"{perf} does not run here; slicing without it", flush=True)
        return None
    return perf


def main():
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--bin", required=True, help="orca-slicer binary (orca-slicer.exe on Windows), or the AppRun of an extracted AppImage")
    parser.add_argument("--out", required=True, help="folder for the results")
    parser.add_argument("--work", help="scratch folder (default: <out>/work, removed at the end)")
    parser.add_argument("--corpus", default=os.path.join(HERE, "corpus.json"))
    parser.add_argument("--repeat", type=int, default=2, help="runs per case; more than one also checks that the G-code repeats")
    parser.add_argument("--case", action="append", help="run only this case id (may be given more than once)")
    parser.add_argument("--perf", help="perf binary; slices every case once more under it for the CPU time per function")
    args = parser.parse_args()

    with open(args.corpus) as f:
        corpus = json.load(f)
    out = os.path.abspath(args.out)
    work = os.path.abspath(args.work or os.path.join(out, "work"))
    perf = usable_perf(args.perf)
    for folder in ("gcode", "logs") + (("perf",) if perf else ()):
        os.makedirs(os.path.join(out, folder), exist_ok=True)

    rows = []
    for case in corpus["cases"]:
        if args.case and case["id"] not in args.case:
            continue
        print(f"== {case['id']}", flush=True)
        row = run_case(os.path.abspath(args.bin), corpus, case, work, out, args.repeat, perf)
        print(f"   {row['status']}: {[run['wall_s'] for run in row['runs']]} s", flush=True)
        rows.append(row)
        write_summary(rows, out, args.bin)
    if not args.work:
        shutil.rmtree(work, ignore_errors=True)
    return 0 if rows and all(row["status"] == "ok" for row in rows) else 1


if __name__ == "__main__":
    sys.exit(main())
