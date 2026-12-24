"""Build and test the x64 diagnostic TIP in a disposable Mozkey checkout."""

import argparse
import os
import shutil
from pathlib import Path
from subprocess import CalledProcessError, PIPE, run
import sys

ROOT = Path(__file__).resolve().parents[2]
REVISION = "1e1e7e4d25a30110789b045b2261482610417873"  # v1.4.0


def verify(checkout, variant, events=None, *, check_probe=False):
  if check_probe and variant != "recovery":
    raise ValueError("The probe requires the recovery overlay.")
  checkout = checkout.resolve(strict=True)
  if events is not None:
    events = events.resolve()
    if events.exists():
      raise FileExistsError(f"Use a new build event file: {events}")

  def git(*args):
    return run(["git", *args], cwd=checkout, check=True, stdout=PIPE).stdout.strip()

  if git("rev-parse", "--show-prefix") or git("rev-parse", "HEAD") != REVISION.encode():
    raise ValueError("Expected the root of a pinned Mozkey v1.4.0 checkout.")
  if git("status", "--porcelain", "--untracked-files=all"):
    raise ValueError("Use a clean checkout of Mozkey.")

  patches = [ROOT / "Mozkey-v1.4.0-diagnostics.patch"]
  if variant == "recovery":
    patches.append(ROOT / "Mozkey-545-focus.patch")
  for path in patches:
    if not path.is_file():
      raise FileNotFoundError(path)
  for path in patches:
    git("apply", "--check", "--", str(path))
    git("apply", "--", str(path))

  source = checkout / "src"
  env = dict(os.environ, PYTHONUTF8="1", PYTHONIOENCODING="utf-8")
  env.pop("ANDROID_NDK_HOME", None)
  run([sys.executable, "build_tools/update_deps.py", "--noqt", "--noninja", "--nowix",
       "--nondk"], cwd=source, env=env, check=True)
  # Build both targets. Redirect InitMozc logs away from the installed IME's profile.
  launcher = shutil.which("bazelisk")
  if not launcher:
    raise FileNotFoundError("Bazelisk is not on PATH")
  bazel = [
    launcher, "test", "//win32/tip:mozc_tip64", "//win32/tip:tip_input_mode_manager_test",
    "--config=oss_windows", "--config=release_build", "--platforms=//:windows-x86_64",
    "--build", "--nobuild_tests_only", "--test_output=errors",
    "--cxxopt=-Werror=nullability-completeness", "--host_cxxopt=-Werror=nullability-completeness",
    "--test_arg=--log_dir=.",
  ]
  flags = [f"--build_event_json_file={events}"] if events is not None else []
  run([*bazel, *flags], cwd=source, env=env, check=True)
  if check_probe:
    probe = ROOT / "native/recovery/producer/RecoveryProbe.patch"
    git("apply", "--check", "--", str(probe))
    git("apply", "--", str(probe))
    run(bazel, cwd=source, env=env, check=True)


if __name__ == "__main__":
  parser = argparse.ArgumentParser(description=__doc__)
  parser.add_argument("checkout", type=Path)
  parser.add_argument("--variant", choices=("baseline", "recovery"), required=True)
  parser.add_argument("--build-events", type=Path)
  parser.add_argument("--check-probe", action="store_true")
  args = parser.parse_args()
  try:
    verify(args.checkout, args.variant, args.build_events, check_probe=args.check_probe)
  except (CalledProcessError, OSError, ValueError) as error:
    sys.exit(str(error))
