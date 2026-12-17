#!/bin/sh
# Usage: check_exports.sh libotezip.a [--subset]
# Fails when the library exports a symbol missing from public_symbols.txt,
# or (unless --subset, for builds with codecs disabled) lacks one listed.
lib=$1
list=$(dirname "$0")/public_symbols.txt
command -v nm >/dev/null 2>&1 || { echo "nm not found, skipping export check"; exit 0; }
tmp=$(mktemp -d "${TMPDIR:-/tmp}/otezip-exports-XXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT
# Defined globals; Mach-O prefixes C names with an underscore. Names that
# start with two underscores belong to the toolchain (e.g. sanitizers).
nm -g "$lib" 2>/dev/null | awk 'NF >= 3 && $(NF-1) ~ /^[TDBSC]$/ {print $NF}' |
	sed "s/^_\{1\}\([^_]\)/\1/" | grep -v '^__' | grep -v '^otezip_vendor_' | sort -u > "$tmp/have"
grep -v '^#' "$list" | sort -u > "$tmp/want"
[ -s "$tmp/have" ] || { echo "FAIL: no exports found in $lib"; exit 1; }
extra=$(comm -23 "$tmp/have" "$tmp/want")
missing=$(comm -13 "$tmp/have" "$tmp/want")
status=0
if [ -n "$extra" ]; then
	echo "FAIL: unlisted exports in $lib:"; echo "$extra" | sed 's/^/  /'
	status=1
fi
if [ -n "$missing" ] && [ "$2" != --subset ]; then
	echo "FAIL: listed symbols not exported by $lib:"; echo "$missing" | sed 's/^/  /'
	status=1
fi
[ $status = 0 ] && echo "PASS: exports of $(basename "$lib") match public_symbols.txt"
exit $status
