"""tools/yasmin-report.py on a small report with the line formats of the emulator and the launcher."""
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LAUNCH = """YasminS5 launch diagnostics
Version: 0.2.0
Game: /sdcard/PPSA21567
Arguments:
--game
/sdcard/PPSA21567
--render-scale
0.5
--console-language
19
--game-patch
/data/x/astro_r720.json
Device: maker model (API 35)
"""
HEADER = "wall_ms,fps,frame,gpu_pct,cpu_pct,app_cpu_pct,ram_free_mb,swap_used_mb,rss_mb,battery_c,thermal_status,note"
HANG = """12-25 10:00:00.0 E YasminS5: GPU fatal: GPU device lost: vkWaitSemaphores failed: ErrorDeviceLost (-4), exit 66
12-25 10:00:00.0 I YasminS5: [gpu-hang]     #4 cs 0x1111 12us
12-25 10:00:00.0 I YasminS5: [gpu-hang]   >>#5 mesh-cs 0x2b3be82bdeadbeef -1us
"""


def perf(fps, gpu_ms, wall):
    return (f"[perf] flips/s={fps} shown/s={fps} hle/s=1 gpu_faults/s=0 audio_underruns=0 cpu=150% | jit=9% | "
            f"frame_ms p50=100.0 p95=120.0 max=130.0 shaders=0 (0.0ms) pipelines=2 (1.0ms) | busiest: 12/GpuThread=90% 13/Main=40%\n"
            f"[perf-wait] per frame: gpu_busy={gpu_ms}ms ({wall}% of wall, 3 cmdbufs) submits=2 passes=30 draws=400 dispatches=50 mesh=1\n"
            f"[perf-probe] t=1.0 gpu_ms=4.550\n"
            f"[perf-gpu0] busy=900.0ms/s (stride=1) top regions (ms/s, count/s): [cs 0xaaaa]=300.0(10) [pass 1280x720 c1d 0xbbbb]=100.0(5)\n"
            f"[perf-gpu1] busy=1.0ms/s (stride=1) top regions (ms/s, count/s): [cs 0xcccc]=8.0(1)\n")


class YasminReportTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)

    def report(self, name, files):
        path = Path(self.tmp.name, name)
        with zipfile.ZipFile(path, "w") as archive:
            for entry, text in files.items():
                archive.writestr(entry, text)
        return str(path)

    def run_tool(self, *paths):
        return subprocess.run([sys.executable, str(ROOT / "tools/yasmin-report.py"), *paths], capture_output=True, text=True)

    def full(self, name, fps, gpu_ms, wall):
        rows = [f"{1000 * i},{fps},{i},90,,50,3000,10,6000,35.0,1,{'mark-1' if i == 15 else ''}" for i in range(30)]
        return self.report(name, {
            "logs/last-launch.txt": LAUNCH, "debug/session.txt": "level=perf\ntest_settings=skip=1\n",
            "debug/timeline.csv": "\n".join([HEADER, *rows]), "debug/_perf_log.txt": perf(fps, gpu_ms, wall) * 3,
            "debug/live.log": HANG + "x: [system] the game asked for the console language: 19\n", "logs/session.log": HANG})

    def test_finds_the_bottleneck_and_the_stopped_region(self):
        out = self.run_tool(self.full("a.zip", 8.0, 110.0, 95)).stdout
        for text in ("GPU-bound", "FPS average 8.0", "mark-1: second 15, FPS around it 8.0", "astro_r720.json",
                     "read by the game: 19", "37.50  cs 0xaaaa", "thread GpuThread: 90%", "test settings: skip=1",
                     "first unfinished GPU region: >>#5 mesh-cs 0x2b3be82bdeadbeef"):
            self.assertIn(text, out)
        self.assertEqual(out.count("GPU fatal:"), 1)

    def test_compares_two_reports(self):
        out = self.run_tool(self.full("a.zip", 8.0, 110.0, 95), self.full("b.zip", 16.0, 30.0, 50)).stdout
        self.assertIn("CPU-bound", out)
        self.assertRegex(out, r"fps +8\.00 -> +16\.00 +\(\+100%\)")

    def test_a_report_without_debugging_still_reads(self):
        result = self.run_tool(self.report("c.zip", {"logs/last-launch.txt": LAUNCH, "logs/session.log": HANG.splitlines()[0]}))
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("repeat with the GPU crash level", result.stdout)
        self.assertEqual(self.run_tool().returncode, 2)


if __name__ == "__main__":
    unittest.main()
