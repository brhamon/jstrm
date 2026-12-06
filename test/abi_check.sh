#!/bin/sh
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 Brian Hamon
#
# ABI check: compare the shared libraries built from this tree with the
# recorded baseline in abi/ (libabigail's abidw and abidiff, Linux only).
#
#   test/abi_check.sh            check (exit status 0: compatible)
#   test/abi_check.sh --update   record the current ABI as the new baseline
#
# The libraries are built shared, with debug information, and installed to a
# scratch prefix; only the types in the installed (public) headers count.
# The build directory is $ABI_WORK (default out/abi). CC is honored.
#
# Passes: no change, or only additions (new functions, new enumerators).
# Fails: anything else, such as a removed function, a changed signature, or a
# changed public struct. Before 1.0 an intended break is recorded by running
# --update in the same commit; from 1.0 on, that needs a new major version
# (see the stability policy).
set -eu

update=0
case "${1-}" in
    --update) update=1 ;;
    "") ;;
    *) echo "usage: $0 [--update]" >&2; exit 2 ;;
esac

top=$(cd "$(dirname "$0")/.." && pwd)
work=${ABI_WORK:-$top/out/abi}
baseline=$top/abi
libs="jstrm jdom"

for tool in cmake abidw abidiff; do
    if ! command -v $tool >/dev/null 2>&1; then
        echo "$0: $tool not found (abidw and abidiff are in libabigail:" \
             "apt-get install abigail-tools)" >&2
        exit 2
    fi
done

# libabigail reads only its own major ABIXML version (abi/ holds 3.0, from
# libabigail 3.0); CI uses a Debian image that has it
if [ $update = 0 ] && [ -f "$baseline/libjstrm.abi" ]; then
    have=$(abidw --abixml-version | sed 's/.*: *//')
    want=$(sed -n "1s/.*<abi-corpus version='\([0-9.]*\)'.*/\1/p" "$baseline/libjstrm.abi")
    if [ "${have%%.*}" != "${want%%.*}" ]; then
        echo "$0: abi/ is ABIXML $want, but this libabigail writes $have;" \
             "use a libabigail that writes ABIXML ${want%%.*}.x" >&2
        exit 2
    fi
fi

rm -rf "$work/build" "$work/install" "$work/current"
cmake -S "$top" -B "$work/build" -DBUILD_SHARED_LIBS=ON \
      -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_INSTALL_LIBDIR=lib \
      -DJSTRM_BUILD_TESTS=OFF -DJSTRM_BUILD_TOOLS=OFF >/dev/null
cmake --build "$work/build" >/dev/null
cmake --install "$work/build" --prefix "$work/install" >/dev/null

# Without paths or source locations, the recorded files depend only on the
# ABI, and don't change when a header gains a comment line.
mkdir -p "$work/current"
for lib in $libs; do
    abidw --headers-dir "$work/install/include/jstrm" --drop-private-types \
          --no-corpus-path --no-comp-dir-path --no-show-locs \
          --out-file "$work/current/lib$lib.abi" "$work/install/lib/lib$lib.so"
done

if [ $update = 1 ]; then
    mkdir -p "$baseline"
    for lib in $libs; do
        cp "$work/current/lib$lib.abi" "$baseline/lib$lib.abi"
    done
    echo "recorded the ABI of $(cd "$work/install/lib" && echo lib*.so.*.*.*) in abi/"
    exit 0
fi

status=0
for lib in $libs; do
    if [ ! -f "$baseline/lib$lib.abi" ]; then
        echo "$0: no baseline abi/lib$lib.abi (record one with --update)" >&2
        exit 2
    fi
    echo "== lib$lib: abi/lib$lib.abi -> this tree"
    # abidiff's exit status is a bit mask: 1 error, 2 usage, 4 ABI change,
    # 8 incompatible change. Additions are reported, but don't count:
    # --no-added-syms leaves them out of the comparison.
    rc=0
    report=$(abidiff --no-added-syms "$baseline/lib$lib.abi" "$work/current/lib$lib.abi") || rc=$?
    if [ $((rc & 3)) -ne 0 ]; then
        printf '%s\n' "$report"
        echo "$0: abidiff failed (status $rc)" >&2
        exit 2
    elif [ $rc -ne 0 ]; then
        printf '%s\n' "$report"
        echo "::error::lib$lib: the ABI changed incompatibly (abidiff status $rc)"
        status=1
    else
        # the full report lists any additions, for information
        abidiff "$baseline/lib$lib.abi" "$work/current/lib$lib.abi" || true
        echo "lib$lib: compatible"
    fi
done
exit $status
