"""Offline experiment for steps 3–7 of Mozkey v1.4.0 daily preparation.

The caller supplies synthetic, already-imported inputs. No importer, package
builder or license prompt runs. All writes go to a disposable directory.
"""

import hashlib
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile


# Normalized LF SHA-256 at 1e1e7e4d25a30110789b045b2261482610417873.
# The pinned BUILD files already select mozcdic_ut_daily_local.
TOOLS = Path("tools/dictionary")
OSS = Path("src/data/dictionary_oss")
KOYASI = Path("src/data/dictionary_koyasi")
LOCK = TOOLS / "locks/daily_sources.json"
PINNED = {
  LOCK: "7bf9526df41296613d4477b50b223996f4f630c25165abe8520dab6a6542e026",
  OSS / "BUILD.bazel": "dfbe4196c50c956c7abc33c902a80f0babaaad347d393c25c608a9f8cec3956a",
  KOYASI / "BUILD.bazel": "d7b3661c85e23f10d451a4844e25b8ebb85dae31138240c9292f79cf88001748",
  TOOLS / "pin_dictionary_inputs.py": "0c079485537ee7015ab2623dbe6c8d4b4c0c5483796b9ca04a8784bb1189179b",
  TOOLS / "profile_merge_ut.py": "1fb68d4542f4d38116380533efa64037c9ec7bfdb0aa46ac186e6d24125b5bcc",
  TOOLS / "convert_nico_pixiv.py": "61abf67ab4d808c1ca655b6d0fe9549a1e4a741e2de23e2043b59041cdc1c670",
  TOOLS / "profile_personal_names.py": "421ef03020cd64b26ee1d5aa019d5edbb947117ad435872a2c038cf16ec3c660",
  TOOLS / "check_merge_ut_profile.py": "eb60855359fad1f72b8b426da668e466213f3eee9c6eddd4b4421b6c2e3ea61d",
  TOOLS / "generate_syntax_guard_dictionary.py": "96f598054ad93158f9133c7b76465b6dca0e63d3b3729772b77e9273d0f075bc",
}
GENERATED = KOYASI / "generated"
OUTPUTS = ("mozcdic-ut-daily.txt", "dic-nico-pixiv-delta.txt",
           "mozcdic-ut-personal-names-daily.txt", "koyasi-syntax-guard.txt")


def profile(source, inputs):
  with tempfile.TemporaryDirectory() as temp:
    work = Path(temp)
    for path, expected in PINNED.items():
      contents = (source / path).read_bytes().replace(b"\r\n", b"\n")
      if hashlib.sha256(contents).hexdigest() != expected:
        raise ValueError(f"Expected pinned Mozkey v1.4.0 {path}")
      (work / path).parent.mkdir(parents=True, exist_ok=True)
      (work / path).write_bytes(contents)

    # check_merge_ut_profile.py silently accepts absent evaluation files.
    for path in (OSS / "id.def", OSS / "dictionary00.txt",
                 KOYASI / "evaluation/positive_daily.tsv", KOYASI / "evaluation/watch_daily.tsv",
                 GENERATED / "mozcdic-ut-safe.txt",
                 GENERATED / "nico_pixiv/dic-nico-intersection-pixiv-google.txt",
                 GENERATED / "personal_names/mozcdic-ut-personal-names.txt"):
      (work / path).parent.mkdir(parents=True, exist_ok=True)
      shutil.copyfile(inputs / path.name, work / path)

    def run(script, *args):
      subprocess.run([sys.executable, "-I", "-B", "-X", "utf8", TOOLS / script, *args],
                     cwd=work, check=True, stdout=subprocess.DEVNULL)

    run("pin_dictionary_inputs.py", "--lock", LOCK, "validate")
    run("profile_merge_ut.py", "--profile", "daily")
    run("convert_nico_pixiv.py")
    run("profile_personal_names.py")
    run("check_merge_ut_profile.py", "--profile", "daily")
    run("generate_syntax_guard_dictionary.py")
    output = work / GENERATED / "profiled"
    return {name: (output / name).read_text(encoding="utf-8") for name in OUTPUTS}
