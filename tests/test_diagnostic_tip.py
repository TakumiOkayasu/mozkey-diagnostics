"""Use real Git checkouts and stop at the Windows build tools."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / ".github/scripts"))
import verify_diagnostic_tip as tip


def write_patch(path, before, after):
  path.write_bytes((
    "diff --git a/src/input.cc b/src/input.cc\n"
    "--- a/src/input.cc\n+++ b/src/input.cc\n"
    f"@@ -1 +1 @@\n-{before}\n+{after}\n"
  ).encode())


class DiagnosticTipTest(unittest.TestCase):
  def setUp(self):
    temp = tempfile.TemporaryDirectory(prefix="diagnostic tip ")
    self.addCleanup(temp.cleanup)
    root = Path(temp.name).resolve()
    self.checkout = root / "upstream"
    self.source = self.checkout / "src"
    self.source.mkdir(parents=True)
    self.input = self.source / "input.cc"
    self.input.write_bytes(b"original\n")
    self.git("init", "--quiet")
    self.git("config", "core.autocrlf", "false")
    self.git("add", "src")
    self.git("-c", "user.name=Test", "-c", "user.email=test@example.org",
             "commit", "--no-gpg-sign", "--quiet", "-m", "fixture")
    self.enterContext(patch.object(tip, "REVISION", self.git("rev-parse", "HEAD")))
    self.enterContext(patch.object(tip, "ROOT", root))
    write_patch(root / "Mozkey-v1.4.0-diagnostics.patch", "original", "diagnostic")
    self.overlay = root / "Mozkey-545-focus.patch"
    write_patch(self.overlay, "diagnostic", "recovery")
    self.events = root / "events.json"
    self.calls = []
    self.fail_at = None
    self.enterContext(patch.object(tip, "run", self.command))
    self.enterContext(patch("shutil.which", return_value="bazelisk"))

  def git(self, *args):
    return subprocess.check_output(["git", *args], cwd=self.checkout, text=True).strip()

  def command(self, args, **options):
    if args[0] == "git":
      return subprocess.run(args, stderr=subprocess.PIPE, **options)
    self.assertEqual(options["cwd"], self.source)
    self.assertTrue(options["check"])
    self.assertEqual(options["env"]["PYTHONUTF8"], "1")
    self.assertEqual(options["env"]["PYTHONIOENCODING"], "utf-8")
    self.assertNotIn("ANDROID_NDK_HOME", options["env"])
    self.calls.append((args, self.input.read_text()))
    if len(self.calls) == self.fail_at:
      raise subprocess.CalledProcessError(1, args)

  def check_build(self, variant, expected):
    with patch.dict(os.environ, ANDROID_NDK_HOME="old"):
      tip.verify(self.checkout, variant, self.events)
      self.assertEqual(os.environ["ANDROID_NDK_HOME"], "old")
    self.assertEqual([snapshot for args, snapshot in self.calls], [expected, expected])
    deps, bazel = [args for args, snapshot in self.calls]
    self.assertEqual(deps, [sys.executable, "build_tools/update_deps.py",
                            "--noqt", "--noninja", "--nowix", "--nondk"])
    self.assertEqual(bazel[:2], ["bazelisk", "test"])
    self.assertEqual([arg for arg in bazel if arg.startswith("//")],
                     ["//win32/tip:mozc_tip64", "//win32/tip:tip_input_mode_manager_test"])
    for option in ("--build", "--nobuild_tests_only", "--config=oss_windows",
                   "--config=release_build", "--platforms=//:windows-x86_64",
                   "--test_arg=--log_dir=.", f"--build_event_json_file={self.events}",
                   "--cxxopt=-Werror=nullability-completeness",
                   "--host_cxxopt=-Werror=nullability-completeness"):
      self.assertIn(option, bazel)

  def test_baseline_does_not_require_the_overlay(self):
    self.overlay.unlink()
    self.check_build("baseline", "diagnostic\n")

  def test_recovery_applies_the_overlay_on_top_of_diagnostics(self):
    self.check_build("recovery", "recovery\n")

  def test_probe_only_after_a_successful_recovery_build(self):
    probe = tip.ROOT / "native/recovery/producer/RecoveryProbe.patch"
    probe.parent.mkdir(parents=True)
    write_patch(probe, "recovery", "probe")
    tip.verify(self.checkout, "recovery", self.events, check_probe=True)
    self.assertEqual([snapshot for _, snapshot in self.calls],
                     ["recovery\n", "recovery\n", "probe\n"])
    self.assertEqual(self.calls[-1][0][:2], ["bazelisk", "test"])
    self.assertNotIn(f"--build_event_json_file={self.events}", self.calls[-1][0])

  def test_failed_recovery_build_skips_probe(self):
    self.fail_at = 2
    with self.assertRaises(subprocess.CalledProcessError):
      tip.verify(self.checkout, "recovery", check_probe=True)
    self.assertEqual(self.input.read_bytes(), b"recovery\n")
    self.assertEqual(len(self.calls), 2)

  def test_probe_never_modifies_the_baseline(self):
    with self.assertRaises(ValueError):
      tip.verify(self.checkout, "baseline", check_probe=True)
    self.assertEqual(self.input.read_bytes(), b"original\n")
    self.assertFalse(self.calls)

  def test_wrong_revision_does_not_touch_sources(self):
    with patch.object(tip, "REVISION", "0" * 40), self.assertRaises(ValueError):
      tip.verify(self.checkout, "baseline")
    self.assertEqual(self.input.read_bytes(), b"original\n")
    self.assertFalse(self.calls)

  def test_rejects_untracked_and_tracked_changes(self):
    extra = self.source / "untracked"
    extra.touch()
    with self.assertRaises(ValueError):
      tip.verify(self.checkout, "baseline")
    extra.unlink()
    self.input.write_bytes(b"edited\n")
    with self.assertRaises(ValueError):
      tip.verify(self.checkout, "recovery")
    self.assertEqual(self.input.read_bytes(), b"edited\n")
    self.assertFalse(self.calls)

  def test_missing_overlay_stops_before_first_patch(self):
    self.overlay.unlink()
    with self.assertRaises(FileNotFoundError):
      tip.verify(self.checkout, "recovery")
    self.assertEqual(self.input.read_bytes(), b"original\n")
    self.assertFalse(self.calls)

  def test_conflicting_overlay_cannot_fall_back_to_baseline(self):
    write_patch(self.overlay, "missing", "recovery")
    with self.assertRaises(subprocess.CalledProcessError):
      tip.verify(self.checkout, "recovery")
    self.assertFalse(self.calls)

  def test_stale_events_are_not_overwritten(self):
    self.events.write_bytes(b"old")
    with self.assertRaises(FileExistsError):
      tip.verify(self.checkout, "baseline", self.events)
    self.assertEqual(self.events.read_bytes(), b"old")
    self.assertEqual(self.input.read_bytes(), b"original\n")
    self.assertFalse(self.calls)

  def test_resolves_windows_command_before_launch(self):
    with patch("shutil.which", return_value=r"C:\tools\bazelisk.cmd"):
      tip.verify(self.checkout, "baseline")
    self.assertEqual(self.calls[-1][0][0], r"C:\tools\bazelisk.cmd")

  def test_dependency_failure_stops_before_bazel(self):
    self.fail_at = 1
    with self.assertRaises(subprocess.CalledProcessError):
      tip.verify(self.checkout, "recovery")
    self.assertEqual(len(self.calls), 1)

  def test_bazel_failure_is_propagated(self):
    self.fail_at = 2
    with self.assertRaises(subprocess.CalledProcessError):
      tip.verify(self.checkout, "baseline")


if __name__ == "__main__":
  unittest.main()
