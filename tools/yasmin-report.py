#!/usr/bin/env python3
"""tools/yasmin-report.py <YasminS5-diagnostics-*.zip> [other.zip]

Reads the report the launcher shares after a debug session and prints what to look at: the setup,
speed over time, where a frame's time goes, the costliest GPU regions and the GPU work that was
running at a device loss. With two reports it also prints their difference.
"""
import collections
import csv
import io
import re
import statistics
import sys
import zipfile

REGION = re.compile(r"\[([^\]]+)\]=([\d.]+)\((\d+)\)")
FLAGS_WITH_VALUE = ("--render-scale", "--screen-width", "--screen-height", "--console-language", "--gpu-driver", "--game-patch")


def number(text):
    try:
        return float(text)
    except (TypeError, ValueError):
        return None


def median(values):
    values = [v for v in values if v is not None]
    return statistics.median(values) if values else None


def show(value, digits=1):
    return "?" if value is None else f"{value:.{digits}f}"


class Report:
    def __init__(self, path):
        self.path = path
        with zipfile.ZipFile(path) as archive:
            self.names = archive.namelist()
            self.text = {n: archive.read(n).decode("utf-8", "replace") for n in self.names
                         if n.endswith((".txt", ".log", ".csv", ".log.1"))}
        self.launch = self.text.get("logs/last-launch.txt", "")
        self.perf = self.text.get("debug/_perf_log.txt", "").splitlines()
        # The rotated logcat copy is older than the current one; session.log stops after 16 MB.
        self.log = "\n".join(self.text.get(n, "") for n in
                             ("logs/session.log", "debug/live.log.1", "debug/live.log")).splitlines()
        self.timeline = list(csv.DictReader(io.StringIO(self.text.get("debug/timeline.csv", ""))))

    def setup(self):
        lines = self.launch.splitlines()
        at = lines.index("Arguments:") + 1 if "Arguments:" in lines else len(lines)
        args = lines[at:]
        flags = {f: args[args.index(f) + 1] for f in FLAGS_WITH_VALUE if f in args[:-1]}
        patches = [args[i + 1] for i, a in enumerate(args[:-1]) if a == "--game-patch"]
        session = dict(l.split("=", 1) for l in self.text.get("debug/session.txt", "").splitlines() if "=" in l)
        head = {l.split(": ", 1)[0]: l.split(": ", 1)[1] for l in lines if ": " in l}
        return head, flags, patches, session

    def column(self, name):
        return [number(row.get(name)) for row in self.timeline if not row.get("note")]

    def frame(self):
        """Medians per frame, from the seconds in which the game presented something."""
        out = collections.defaultdict(list)
        for line in self.perf:
            if "[perf] flips/s=" in line:
                for key, pattern in (("fps", r"flips/s=([\d.]+)"), ("p50", r"frame_ms p50=([\d.]+)"),
                                     ("p95", r"p95=([\d.]+)"), ("cpu", r" cpu=(\d+)%"),
                                     ("compiles", r" pipelines=(\d+)")):
                    if match := re.search(pattern, line):
                        out[key].append(float(match[1]))
            elif "[perf-wait] per frame" in line:
                if match := re.search(r"gpu_busy=([\d.]+)ms \((\d+)% of wall", line):
                    out["gpu_ms"].append(float(match[1]))
                    out["gpu_wall"].append(float(match[2]))
                for key in ("draws", "dispatches", "passes"):
                    if match := re.search(rf" {key}=(\d+)", line):
                        out[key].append(float(match[1]))
            elif match := re.search(r"\[perf-probe\] t=\S+ gpu_ms=([\d.]+)", line):
                out["probe"].append(float(match[1]))
        medians = {k: median(v) for k, v in out.items()}
        if out["probe"]:
            medians["probe_end"] = median(out["probe"][len(out["probe"]) * 3 // 4:])
        return medians

    def threads(self):
        total, seconds = collections.Counter(), 0
        for line in self.perf:
            if "| busiest:" in line:
                seconds += 1
                for name, share in re.findall(r"\d+/(\S+?)=(\d+)%", line.split("| busiest:", 1)[1]):
                    total[name] += int(share)
        return [(n, v / seconds) for n, v in total.most_common(6)] if seconds else []

    def windows(self):
        """GPU regions of each reporting window with the FPS at that time; every GPU queue has its own line."""
        out, fps = [], None
        for line in self.perf:
            if match := re.search(r"\[perf\] flips/s=([\d.]+)", line):
                fps = float(match[1])
            elif match := re.search(r"\[perf-gpu(\d+)\] busy=", line):
                if not out or match[1] in out[-1][1]:
                    out.append((fps, set(), collections.Counter()))
                out[-1][1].add(match[1])
                for name, ms, _ in REGION.findall(line):
                    out[-1][2][name] += float(ms)
        return [(f, regions) for f, _, regions in out if f]

    def failure(self):
        keep = re.compile(r"GPU fatal:|\[gpu-fault\]|\[gpu-hang\]|Title workarounds:|Present fx:|\[gsr2\]|\[upscale-probe\]|\[img-refresh|\[img-recreate-sum\]|\[attach-end\]|Out of GPU memory")
        seen, lines = set(), []
        for line in self.log:
            if match := keep.search(line):
                text = line[match.start():].rstrip()
                if text not in seen:  # session.log and live.log hold the same lines
                    seen.add(text)
                    lines.append(text)
        return lines


def verdict(frame):
    wall = frame.get("gpu_wall")
    if wall is None:
        return "No timings: record with the performance level."
    if wall >= 85:
        return f"GPU-bound: the GPU works {wall:.0f}% of the time. Lower the GPU cost (regions below)."
    if wall <= 60:
        return f"CPU-bound: the GPU is idle {100 - wall:.0f}% of the time. Look at the busiest threads and waits."
    return f"Mixed: the GPU works {wall:.0f}% of the time."


def describe(report):
    head, flags, patches, session = report.setup()
    print(f"== {report.path}")
    print("Device:", head.get("Device", "?"), "| app", head.get("Version", "?"), "|", head.get("Game", "?"))
    print("Debug level:", session.get("level", "?"), "| test settings:", session.get("test_settings") or "none")
    for flag, value in flags.items():
        if flag != "--game-patch":
            print(f"  {flag} {value}")
    print("  game patches:", ", ".join(p.rsplit("/", 1)[-1] for p in patches) or "none")
    asked = [l for l in report.log if "the game asked for the console language" in l]
    print("  console language read by the game:", asked[0].rsplit(":", 1)[-1].strip() if asked else "not seen")

    fps = [v for v in report.column("fps") if v is not None]
    if fps:
        low = sorted(fps)[len(fps) // 20]
        print(f"\nTimeline: {len(report.timeline)} s, FPS average {statistics.mean(fps):.1f}, median {median(fps):.1f}, slowest 5% {low:.1f}")
        temps, free = ([v for v in report.column(c) if v is not None] for c in ("battery_c", "ram_free_mb"))
        status = [int(v) for v in report.column("thermal_status") if v is not None]
        if temps:
            print(f"  battery {temps[0]:.1f} -> {max(temps):.1f} C, highest thermal status {max(status, default=0)}")
        if free:
            print(f"  least free RAM {min(free):.0f} MB")
        half = len(fps) // 2
        if half >= 60 and statistics.mean(fps[half:]) < 0.8 * statistics.mean(fps[:half]):
            print("  the second half is over 20% slower: heat, or a heavier scene")
        for index, row in enumerate(report.timeline):
            if row.get("note", "").startswith("mark-"):
                near = [number(r["fps"]) for r in report.timeline[max(0, index - 10):index + 11]]
                print(f"  {row['note']}: second {index}, FPS around it {show(median(near))}")

    frame = report.frame()
    if frame:
        print(f"\nFrame: {show(frame.get('p50'))} ms median, {show(frame.get('p95'))} ms p95, GPU {show(frame.get('gpu_ms'))} ms, "
              f"process CPU {show(frame.get('cpu'), 0)}% (100 = one core)")
        print(f"  per frame: draws {show(frame.get('draws'), 0)}, dispatches {show(frame.get('dispatches'), 0)}, passes {show(frame.get('passes'), 0)}; "
              f"GPU clock probe {show(frame.get('probe'), 2)} ms, {show(frame.get('probe_end'), 2)} in the last quarter (higher: the GPU clock dropped)")
        print(" ", verdict(frame))
        for name, share in report.threads():
            print(f"  thread {name}: {share:.0f}% of a core")
    windows = sorted(report.windows(), key=lambda w: w[0])
    slow = windows[:max(1, len(windows) // 5)]
    for title, part in (("the whole run", windows), ("the slowest fifth", slow)):
        if part:
            total = sum((regions for _, regions in part), collections.Counter())
            frames = sum(f for f, _ in part)
            print(f"\nCostliest GPU regions, {title} ({frames / len(part):.1f} FPS), ms per frame:")
            for name, ms in total.most_common(12):
                print(f"  {ms / frames:7.2f}  {name}")

    failure = report.failure()
    if failure:
        print("\nImage options, workarounds and GPU failures:")
        stopped = [l for l in failure if ">>#" in l]
        for line in failure[:80]:
            print(" ", line)
        if stopped:
            print("  -> first unfinished GPU region:", stopped[0].split("]", 1)[1].strip())
        elif any("GPU fatal" in l for l in failure):
            print("  -> no region recorded: repeat with the GPU crash level")
    return frame


def main(paths):
    if not 1 <= len(paths) <= 2 or paths[0].startswith("-"):
        print(__doc__.strip(), file=sys.stderr)
        return 2
    frames = []
    for path in paths:
        frames.append(describe(Report(path)))
        print()
    if len(frames) == 2:
        print("== Change from the first to the second (medians)")
        for key in ("fps", "p50", "p95", "gpu_ms", "cpu", "draws", "dispatches", "probe"):
            a, b = (f.get(key) for f in frames)
            if a and b is not None:
                print(f"  {key:10} {a:9.2f} -> {b:9.2f}  ({100 * (b - a) / a:+.0f}%)")
        if all(f.get("probe") for f in frames) and abs(frames[1]["probe"] / frames[0]["probe"] - 1) > 0.05:
            print("  The GPU clock differed between the runs: let the phone cool down and repeat before comparing.")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
