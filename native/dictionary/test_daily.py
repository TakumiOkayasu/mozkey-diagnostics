"""Exercise the pinned generators with tiny, synthetic inputs and no network."""

import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from daily import profile


class DailyTest(unittest.TestCase):
  def setUp(self):
    tmp = tempfile.TemporaryDirectory(prefix="mozkey dictionary ")
    self.addCleanup(tmp.cleanup)
    self.folder = Path(tmp.name)
    self.inputs = self.folder / "inputs"
    self.inputs.mkdir()
    self.write("id.def", """1 名詞,一般,*,*,*,*,*
2 名詞,固有名詞,一般,*,*,*,*
3 名詞,固有名詞,人名,一般,*,*,*
4 名詞,固有名詞,人名,名,*,*,*
5 名詞,固有名詞,人名,姓,*,*,*
""")
    self.write("dictionary00.txt", "きほん\t1\t1\t4000\t基本\n")
    self.write("mozcdic-ut-safe.txt", "こうえん\t1\t1\t6000\t公園\n")
    self.write("positive_daily.tsv", "こうえん\t公園\n")
    self.write("watch_daily.tsv", "こうえん\t監視\n")
    self.write("dic-nico-intersection-pixiv-google.txt",
               "# name: dic-nico-intersection-pixiv\nこうえん\t公園\t名詞\n"
               "きほん\t基本\t名詞\nはなぞの\t花園\t名詞\n")
    self.write("mozcdic-ut-personal-names.txt", "たなかたろう\t3\t3\t8000\t田中太郎\n")

  def write(self, name, data):
    (self.inputs / name).write_bytes(data.encode("utf-8"))

  def test_daily_files_match_the_pinned_generators(self):
    # Reference output from v1.4.0's five direct Python commands on these inputs.
    files = profile(source, self.inputs)
    self.assertEqual(len(files), 4)
    self.assertEqual(files["mozcdic-ut-daily.txt"], "こうえん\t1\t1\t8600\t公園\n")
    # The existing base and daily entries must both be excluded from the delta.
    self.assertEqual(files["dic-nico-pixiv-delta.txt"], "はなぞの\t1\t1\t12000\t花園\n")
    self.assertEqual(files["mozcdic-ut-personal-names-daily.txt"], "たなかたろう\t5\t4\t11500\t田中太郎\n")
    syntax = files["koyasi-syntax-guard.txt"]
    self.assertEqual(len(syntax.splitlines()), 486)
    self.assertEqual(hashlib.sha256(syntax.encode()).hexdigest(),
                     "b14ff808cf6e69772ca9c91c00025e7ee4314f8a834812fd352d52331ffa0af7")

  def test_missing_evaluation_cannot_silently_skip_positive_cases(self):
    (self.inputs / "positive_daily.tsv").unlink()
    with self.assertRaises(FileNotFoundError):
      profile(source, self.inputs)

  def test_failed_positive_case_blocks_publication(self):
    self.write("positive_daily.tsv", "みとうろく\t未登録\n")
    with self.assertRaises(subprocess.CalledProcessError) as failure:
      profile(source, self.inputs)
    self.assertIn("check_merge_ut_profile.py", " ".join(map(str, failure.exception.cmd)))

  def test_mismatched_lock_is_rejected_before_running_generators(self):
    changed = self.folder / "unexpected"
    lock = changed / "tools/dictionary/locks/daily_sources.json"
    lock.parent.mkdir(parents=True)
    lock.write_bytes(b"{}")
    with self.assertRaisesRegex(ValueError, "daily_sources.json"):
      profile(changed, self.inputs)


if __name__ == "__main__":
  source = Path(sys.argv.pop(1)).resolve()
  unittest.main()
