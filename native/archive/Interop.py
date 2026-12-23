"""Exercise the two directions with an independent ZIP implementation."""

from pathlib import Path
import subprocess
import sys
import tempfile
from zipfile import ZIP_DEFLATED, ZipFile


def check(folder):
    expected = {
        "capture.json": b'{"schema":1}',
        "trial-1/timeline.csv": "name\r\n試行\r\n".encode(),
    }
    with ZipFile(folder / "legacy.zip", "w", ZIP_DEFLATED) as archive:
        for name, data in expected.items():
            archive.writestr(name, data)
    with ZipFile(folder / "duplicate.zip", "w") as archive:
        archive.writestr("capture.json", b"{}")
        archive.writestr("capture.json", b"[]")
    with ZipFile(folder / "oversize.zip", "w", ZIP_DEFLATED) as archive:
        archive.writestr("capture.json", b"x" * (2 * 1024 * 1024 + 1))
    with ZipFile(folder / "traversal.zip", "w") as archive:
        archive.writestr("../capture.json", b"{}")
    with ZipFile(folder / "too-many.zip", "w") as archive:
        for i in range(1, 1026):
            archive.writestr(f"trial-{i}/timeline.csv", b"")
    corrupt = folder / "corrupt.zip"
    with ZipFile(corrupt, "w") as archive:
        archive.writestr("capture.json", b"valid")
    corrupt.write_bytes(corrupt.read_bytes().replace(b"valid", b"wrong"))

    subprocess.run([sys.argv[1], "--interop"], cwd=folder, check=True)
    with ZipFile(folder / "native.zip") as archive:
        if archive.namelist() != list(expected) or any(
            archive.read(name) != data for name, data in expected.items()
        ):
            raise RuntimeError("Unexpected native bundle contents")


with tempfile.TemporaryDirectory() as temp:
    check(Path(temp))
