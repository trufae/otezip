#!/bin/sh
set -eu

otezip=${1:-"$(cd "$(dirname "$0")/.." && pwd)/otezip"}
test -x "$otezip"
if ! "$otezip" 2>&1 | grep -q 'Use Brotli compression'; then
	exit 0
fi
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"

python3 - <<'PY'
from pathlib import Path
Path("payload.txt").write_bytes(b"OTEZIP Brotli checks across encoder fragments.\n" * 14000)
Path("tiny.txt").write_bytes(b"x")
PY
"$otezip" -c brotli.zip payload.txt tiny.txt -z brotli
"$otezip" -l brotli.zip > listing
grep -q payload.txt listing
mkdir extracted
(cd extracted && "$otezip" -x ../brotli.zip)
cmp payload.txt extracted/payload.txt
cmp tiny.txt extracted/tiny.txt

# Check the actual ZIP method and extract the RFC 7932 payload for a
# reference decoder when the external test tool is installed.
python3 - <<'PY'
from pathlib import Path
import struct
import zipfile

with zipfile.ZipFile("brotli.zip") as archive:
    member, tiny = archive.infolist()
    assert member.compress_type == 0x5242, member.compress_type
    assert member.compress_size < member.file_size
    assert tiny.compress_type == zipfile.ZIP_STORED
    with open("brotli.zip", "rb") as file:
        file.seek(member.header_offset + 26)
        name, extra = struct.unpack("<HH", file.read(4))
        file.seek(name + extra, 1)
        Path("payload.br").write_bytes(file.read(member.compress_size))
PY

if command -v brotli >/dev/null 2>&1; then
	brotli -d -o reference.txt payload.br
	cmp payload.txt reference.txt
fi
