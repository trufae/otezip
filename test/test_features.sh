#!/bin/sh
# Builds each OTEZIP_ENABLE_* switch off, a STORE-only build, the default
# build and one without the zlib alias macros with -Werror, then checks that
# help, -z selection, the method IDs written and the library's codec
# symbols follow the switches, and that every build exports only listed
# symbols (all of them when every codec is in).
# Run from the repository root: make test-features

ROOT=$(pwd)
TMP=$(mktemp -d "${TMPDIR:-/tmp}/otezip-features-XXXXXX") || exit 1
trap 'rm -rf "$TMP"' EXIT
CFLAGS_FEATURES="${CFLAGS:--O2 -Wall -Wextra -std=c99} -Werror"
ALL="DEFLATE BROTLI LZFSE ZSTD LZMA"

fail() {
	echo "FAIL [$CONFIG] $*"
	exit 1
}

# Method ID of the first local header, read byte by byte
method_of() {
	set -- $(od -An -tu1 -j8 -N2 "$1")
	echo $(($1 + 256 * $2))
}

enabled() {
	case " $OFF " in *" $1 "*) return 1 ;; esac
	return 0
}

check_config() {
	CONFIG=$1
	OFF=$2
	defs=$3
	for f in $OFF; do
		defs="$defs -DOTEZIP_ENABLE_$f=0"
	done
	out="$ROOT/out/feature-$CONFIG"
	make -s O="$out" CPPFLAGS="$defs" CFLAGS="$CFLAGS_FEATURES" cli >"$TMP/build.log" 2>&1 ||
		{ cat "$TMP/build.log"; fail "build failed"; }
	MZ=$out/otezip
	work="$TMP/$CONFIG"
	mkdir -p "$work" && cd "$work" || exit 1
	seq 1 20000 > text.txt

	# Help lists exactly the selectable methods, and -z accepts only those
	$MZ -h > help.txt
	for m in store deflate brotli lzfse zstd lzma; do
		case $m in
		store) want=1 ;;
		*) want=0; enabled "$(echo $m | tr a-z A-Z)" && want=1 ;;
		esac
		listed=0
		grep -q "^      $m " help.txt && listed=1
		grep -q "^  --legacy-codecs.*[: ]$m\( \|$\)" help.txt && listed=1
		[ $listed = $want ] || fail "help lists '$m': $listed, expected $want"
		rm -f sel.zip
		if $MZ -c sel.zip text.txt -z $m --legacy-codecs >/dev/null 2>&1; then
			[ $want = 1 ] || fail "-z $m was accepted"
		else
			[ $want = 0 ] || fail "-z $m was rejected"
			[ -e sel.zip ] && fail "rejected -z $m left an archive"
		fi
	done

	# The default and the selectable standard methods write their IDs
	$MZ -c default.zip text.txt >/dev/null || fail "default create failed"
	want=0
	enabled DEFLATE && want=8
	[ "$(method_of default.zip)" = $want ] || fail "default method $(method_of default.zip), expected $want"
	$MZ -c store.zip text.txt -z store >/dev/null || fail "store create failed"
	[ "$(method_of store.zip)" = 0 ] || fail "-z store wrote method $(method_of store.zip)"
	if enabled BROTLI; then
		$MZ -c brotli.zip text.txt -z brotli >/dev/null || fail "brotli create failed"
		[ "$(method_of brotli.zip)" = 21058 ] || fail "-z brotli wrote method $(method_of brotli.zip)"
	fi
	for z in default.zip store.zip; do
		rm -rf x && mkdir x && (cd x && $MZ -x ../$z >/dev/null) || fail "extracting $z failed"
		cmp -s x/text.txt text.txt || fail "$z did not round-trip"
	done

	# The zlib API and gzip modes stay without DEFLATE as a ZIP method
	gzip -c text.txt > text.gz && $MZ -d text.gz out.txt >/dev/null &&
		cmp -s out.txt text.txt || fail "gunzip failed"

	# Disabled codecs are left out of the library (codecs are local symbols)
	if command -v nm >/dev/null 2>&1; then
		nm "$out/libotezip.a" 2>/dev/null > syms.txt
		grep -q "otezip_inflate$" syms.txt || fail "zlib API missing"
		for pair in ZSTD:zstdCompress LZMA:lzmaCompress LZFSE:lzfseCompress \
			BROTLI:otezip_vendor_BrotliDecoderCreateInstance; do
			sym=${pair#*:}
			have=0
			grep -q " [Tt] _*$sym$" syms.txt && have=1
			want=0
			enabled ${pair%%:*} && want=1
			[ $have = $want ] || fail "symbol $sym present: $have, expected $want"
		done
	fi
	cd "$ROOT" || exit 1
	subset=--subset
	[ -z "$OFF" ] && subset=
	sh test/check_exports.sh "$out/libotezip.a" $subset >"$TMP/exports.log" ||
		{ cat "$TMP/exports.log"; fail "export check failed"; }
	echo "ok   $CONFIG"
}

check_config default ""
check_config no-zlib-aliases "" "-DOTEZIP_ZLIB_NO_LEGACY_NAMES"
for f in $ALL; do
	check_config "no-$(echo $f | tr A-Z a-z)" "$f"
done
check_config store-only "$ALL"
echo "All feature configurations passed"
