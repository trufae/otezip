#!/bin/sh
# Every function and variable the public headers declare must appear in
# client.c, which links each one from C and C++. Static inline helpers and
# typedefs need no linkage and are skipped.
dir=$(dirname "$0")
inc=$dir/../../src/include/otezip
names=$(cat "$inc/zip.h" "$inc/zlib.h" | grep -v '^\(static\|typedef\|#\)' |
	sed -n -e 's/^[A-Za-z_][A-Za-z0-9_ ]*[ *]\{1,\}\([A-Za-z_][A-Za-z0-9_]*\) *(.*/\1/p' \
		-e 's/^extern [A-Za-z0-9_]* \([A-Za-z_][A-Za-z0-9_]*\);.*/\1/p')
[ -n "$names" ] || { echo "no declarations found"; exit 1; }
missing=0
for name in $names; do
	if ! grep -q "\(any_fn)$name\|&$name\)[,;]\? *\(}\|,\|$\)" "$dir/client.c"; then
		echo "client.c does not reference $name"
		missing=1
	fi
done
[ $missing = 0 ] && echo "PASS: client.c references all $(echo $names | wc -w | tr -d ' ') public declarations"
exit $missing
