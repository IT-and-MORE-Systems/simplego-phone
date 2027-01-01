#!/bin/sh
# Apps 19: the tests of what an App gets from the core, under the sanitizers
# (Linux, GCC or CC=clang).   sh test_threads.sh [outdir]
#
# Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
# SPDX-License-Identifier: AGPL-3.0
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
C="$HERE/../../components/simplego_core"
OUT="${1:-${TMPDIR:-/tmp}/sg_http1}"
CC="${CC:-cc}"
mkdir -p "$OUT"
W="-g -O1 -Wall -Wextra -D_GNU_SOURCE -I $C/include -I $C/private_include"
ASAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
HTTP="$C/net/sg_app_http.c $C/util/sg_http1.c $C/util/sg_onion.c $HERE/test_app_http.c -I $HERE/stub_threads -I $HERE/stub -pthread"
FILES="$C/state/sg_app_files.c $C/util/sg_meta.c $C/util/sg_meta_mp4.c $C/util/sg_meta_zip.c $C/util/sg_inflate.c $C/util/sg_ftype.c $C/util/sg_name.c $HERE/test_app_files.c -I $HERE/stub_threads -idirafter $HERE/stub -pthread"
run() { n="$1"; shift; "$CC" $W "$@" -o "$OUT/$n" && "$OUT/$n" > "$OUT/$n.txt" 2>&1 && echo "PASS $n" || { echo "FAIL $n"; grep -v '^ok' "$OUT/$n.txt" | head -40; touch "$OUT/failed"; }; }
rm -f "$OUT/failed"
run http1_address $ASAN "$C/util/sg_http1.c" "$HERE/test_http1.c" &
run app_http_address $ASAN $HTTP &
run app_http_thread -fsanitize=thread $HTTP &
run app_files_address $ASAN $FILES &
run app_files_thread -fsanitize=thread $FILES &
wait
[ ! -f "$OUT/failed" ]
