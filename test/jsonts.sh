#!/bin/sh
#
# Run jstrm against JSONTestSuite (https://github.com/nst/JSONTestSuite), judging
# results the same way the suite's run_tests.py does:
#
#   - each file in test_parsing/ is passed to the parser, with a 5 s timeout
#   - exit status 0 = accepted, 1 = rejected, anything else = CRASH
#   - y_* must be accepted, n_* must be rejected, i_* may go either way
#
# Output lines use run_tests.py's format and are printed only for failures
# (TIMEOUT, CRASH, SHOULD_HAVE_PASSED, SHOULD_HAVE_FAILED) and for i_* files
# (IMPLEMENTATION_PASS / IMPLEMENTATION_FAIL), so they compare directly with
# notes/JSONTestSuite.results.txt.
#
# Usage: test/jsonts.sh JSONTestSuite_DIR [parser options...]
#   PARSER (default out/make/debug/jstrm_cli) is the parser client; options such as "-b 1" are
#   passed to it before the file name. The exit status is 1 if any y_ or n_
#   test failed or anything crashed or timed out.
#
set -u

if [ $# -lt 1 ] || [ ! -d "$1/test_parsing" ]; then
    echo "usage: $0 JSONTestSuite_DIR [parser options...]" >&2
    exit 2
fi
dir="$1/test_parsing"
shift
parser="${PARSER:-out/make/debug/jstrm_cli}"

# With a sanitizer build, make memory errors exit 99 so they count as CRASH
# rather than looking like an ordinary rejection (exit 1).
ASAN_OPTIONS="${ASAN_OPTIONS:-exitcode=99}"
UBSAN_OPTIONS="${UBSAN_OPTIONS:-halt_on_error=1:exitcode=99}"
export ASAN_OPTIONS UBSAN_OPTIONS

total=0 bad=0 ipass=0 ifail=0
for f in "$dir"/*.json; do
    name=$(basename "$f")
    timeout 5 "$parser" "$@" "$f" >/dev/null 2>&1
    status=$?
    total=$((total + 1))
    case $status in
        0) result=PASS ;;
        1) result=FAIL ;;
        124) result=TIMEOUT ;;
        *) result=CRASH ;;
    esac
    line=
    case "$result:$name" in
        TIMEOUT:*) line=TIMEOUT ;;
        CRASH:*) line=CRASH ;;
        FAIL:y_*) line=SHOULD_HAVE_PASSED ;;
        PASS:n_*) line=SHOULD_HAVE_FAILED ;;
        PASS:i_*) line=IMPLEMENTATION_PASS; ipass=$((ipass + 1)) ;;
        FAIL:i_*) line=IMPLEMENTATION_FAIL; ifail=$((ifail + 1)) ;;
    esac
    case $line in
        TIMEOUT|CRASH|SHOULD_HAVE_*) bad=$((bad + 1)) ;;
    esac
    if [ -n "$line" ]; then
        printf 'jstrm\t%s\t%s\n' "$line" "$name"
    fi
done

echo "JSONTestSuite: $total files, $bad failures (y_/n_/crash/timeout);" \
     "i_: $ipass accepted, $ifail rejected [options: ${*:-none}]" >&2
[ $bad -eq 0 ]
