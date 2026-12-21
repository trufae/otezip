"""Optional multi-GiB round trip. Run with make test-zip64-large."""

from pathlib import Path
import subprocess
import sys
import tempfile
import zipfile


SIZE = (1 << 32) + 123456
CHUNK = 1 << 20


def verify(stream):
    assert stream.read(5) == b"hello"
    zeros = bytes(CHUNK)
    left = SIZE - 8
    while left:
        n = min(left, CHUNK)
        assert stream.read(n) == zeros[:n]
        left -= n
    assert stream.read(4) == b"end"


def round_trip(cli, root, method, code):
    archive = root / "large.zip"
    subprocess.run([cli, "-c", archive, "payload", "-z", method], cwd=root, check=True)
    with zipfile.ZipFile(archive) as z:
        info = z.getinfo("payload")
        assert info.file_size == SIZE and info.compress_type == code
        with z.open(info) as entry:
            verify(entry)
    dest = root / method
    dest.mkdir()
    subprocess.run([cli, "-x", archive], cwd=dest, check=True)
    with (dest / "payload").open("rb") as extracted:
        verify(extracted)
    (dest / "payload").unlink()
    archive.unlink()


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    cli = Path(sys.argv[1]).resolve()
    with (root / "payload").open("wb") as source:
        source.write(b"hello")
        source.seek(SIZE - 3)
        source.write(b"end")
    round_trip(cli, root, "deflate", zipfile.ZIP_DEFLATED)
    round_trip(cli, root, "store", zipfile.ZIP_STORED)
