"""tools/kyty-adb.sh against a fake adb that records its arguments."""
import os
import subprocess
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[2] / "tools/kyty-adb.sh"
FAKE = r'''#!/usr/bin/env bash
printf '%s\n' "$*" >> "$FAKE_LOG"
case "$*" in
  *"--es cmd 'status'"*) printf 'Broadcasting\nBroadcast completed: result=0, data="level=perf\nfolder=/sdcard/KytyPS5Plus/debug"\n' ;;
  *"--es cmd 'export'"*) printf 'Broadcast completed: result=0, data="zip=/sdcard/KytyPS5Plus/debug/a.zip"\n' ;;
  *"--es cmd 'level'"*"loud"*) printf 'Broadcast completed: result=2, data="error: bad level"\n' ;;
  *"--es cmd"*) printf 'Broadcast completed: result=0, data="ok"\n' ;;
esac
'''


class KytyAdbTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.adb = Path(self.tmp.name, "adb")
        self.adb.write_text(FAKE)
        self.adb.chmod(0o755)
        self.log = Path(self.tmp.name, "log")

    def run_script(self, *args):
        env = dict(os.environ, ADB=str(self.adb), FAKE_LOG=str(self.log))
        return subprocess.run([str(SCRIPT), *args], env=env, capture_output=True, text=True)

    def test_prints_multi_line_status(self):
        self.assertEqual(self.run_script("status").stdout, "level=perf\nfolder=/sdcard/KytyPS5Plus/debug\n")

    def test_errors_set_the_exit_code(self):
        result = self.run_script("level", "loud")
        self.assertEqual((result.returncode, result.stdout), (1, "error: bad level\n"))
        self.assertEqual(self.run_script("nonsense").returncode, 2)

    def test_quotes_values_for_the_device_shell(self):
        self.run_script("live", "skip=1;x='$(reboot)'")
        self.assertIn(r"--es value 'skip=1;x='\''$(reboot)'\'''", self.log.read_text())

    def test_report_and_pull_use_the_reported_paths(self):
        self.run_script("report", "out")
        self.run_script("pull")
        text = self.log.read_text()
        self.assertIn("pull /sdcard/KytyPS5Plus/debug/a.zip out", text)
        self.assertIn("pull /sdcard/KytyPS5Plus/debug .", text)

    def test_run_stops_the_old_game_first(self):
        self.run_script("run", "PPSA21567")
        lines = self.log.read_text().splitlines()
        self.assertIn("force-stop", lines[0])
        self.assertIn("AdbLaunch --es game 'PPSA21567'", lines[1])


if __name__ == "__main__":
    unittest.main()
