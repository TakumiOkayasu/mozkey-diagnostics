"""Exercise the two directions with an independent ZIP implementation."""

from pathlib import Path
import subprocess
import sys
import tempfile
from zipfile import ZIP_DEFLATED, ZipFile


def check_encryption(path, expected):
    # This reader is optional. The C++ tests always verify AES and the password.
    try:
        from pyzipper import AESZipFile
    except ImportError:
        return
    with AESZipFile(path) as archive:
        archive.setpassword("診断用の仮のパスワードです".encode())
        if archive.namelist() != list(expected):
            raise RuntimeError("Unexpected encrypted members")
        for name, data in expected.items():
            if archive.getinfo(name).wz_aes_strength != 3 or archive.read(name) != data:
                raise RuntimeError("Invalid AES-256 member")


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
    saved = folder / "diagnostics.zip"
    check_encryption(saved, expected)
    check_encryption(folder / "diagnostics.encrypted.zip", {"diagnostics.zip": saved.read_bytes()})
    with ZipFile(folder / "native.zip") as archive:
        if archive.namelist() != list(expected) or any(
            archive.read(name) != data for name, data in expected.items()
        ):
            raise RuntimeError("Unexpected native bundle contents")


with tempfile.TemporaryDirectory() as temp:
    check(Path(temp))
