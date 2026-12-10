#!/usr/bin/env bash
#
#  run_targets.sh - what run_demo.sh and run_test.sh share
#
#  Not run by hand: run_demo.sh and run_test.sh call it with the kind of target they run. A name is the Makefile
#  target without its prefix ("eventual" is demo-eventual, "fs" is test-fs, "main" is the target with no suffix),
#  so the list is always the Makefile's own and a new demo or test appears here without this file changing.
#
#  Every target runs under a time limit. A demo that hangs is a failure that says so, not a terminal that sits
#  there: that is how a hang is caught here before it is caught in CI.
#
#  Exit status: 0 when everything asked for passed, 1 when something failed or ran out of time, 2 when the
#  request itself was wrong (an unknown name, a bad option).
#

set -uo pipefail

kind="$1"; shift                                    # demo | test
me="run_${kind}.sh"
root="$(cd "$(dirname "$0")/.." && pwd)"
limit="${TIMEOUT:-900}"
prefix="$kind"
all=0; list=0; keep_going=0
names=(); make_args=()

usage() {
    cat <<USAGE
usage: scripts/$me [options] <name>...
       scripts/$me --all
       scripts/$me --list

Builds and runs one or more ${kind}s through the Makefile. A name is the make target without its
"${kind}-" prefix: "$( [ "$kind" = demo ] && echo eventual || echo fs )" runs make ${kind}-$( [ "$kind" = demo ] && echo eventual || echo fs ), and "main" runs make ${kind}.

options:
  -a, --all            run every ${kind}, and print a summary
  -l, --list           list the names, and run nothing
  -k, --keep-going     with several names, carry on after a failure (--all always does)
  -t, --timeout <s>    seconds allowed per ${kind} (default ${limit}, or \$TIMEOUT); 0 for no limit
USAGE
    if [ "$kind" = test ]; then
        cat <<USAGE
      --asan           the AddressSanitizer and UBSan build of each name (make asan, make asan-<name>)
      --tsan           the ThreadSanitizer build of each name (make tsan, make tsan-<name>)
      --debug          the unoptimised build of the main suite (make test-debug)
      --stress         the main suite repeated under ThreadSanitizer (make stress)
USAGE
    fi
    cat <<USAGE
  -h, --help           this text
  --                   everything after it goes to make: -- CXX=clang++ STD=c++20 EXTRA_FLAGS=-Werror

CXX, STD and EXTRA_FLAGS in the environment are passed to make as well.

exit status: 0 all passed; 1 a ${kind} failed or ran out of time; 2 the request was wrong.
USAGE
}

# The names the Makefile has for this prefix: "prefix" itself is "main", "prefix-x" is "x"
names_for() {
    sed -n -E "s/^($1(-[a-z0-9_-]+)?):.*/\1/p" "$root/Makefile" | sort -u |
        sed -E "s/^$1\$/main/; s/^$1-//" | grep -v -x -E "$2" || true
}
# test-debug is the main suite built another way, reached with --debug, not a suite of its own
skip='^$'; [ "$kind" = test ] && skip='debug'

while [ $# -gt 0 ]; do
    case "$1" in
        -a|--all) all=1 ;;
        -l|--list) list=1 ;;
        -k|--keep-going) keep_going=1 ;;
        -t|--timeout) [ $# -ge 2 ] || { echo "$me: $1 needs a number of seconds" >&2; exit 2; }; limit="$2"; shift ;;
        --timeout=*) limit="${1#*=}" ;;
        -h|--help) usage; exit 0 ;;
        --asan|--tsan)
            [ "$kind" = test ] || { echo "$me: unknown option $1 (see --help)" >&2; exit 2; }
            prefix="${1#--}" ;;
        --debug|--stress)
            [ "$kind" = test ] || { echo "$me: unknown option $1 (see --help)" >&2; exit 2; }
            direct="${1#--}"; [ "$direct" = debug ] && direct=test-debug ;;
        --) shift; make_args+=("$@"); break ;;
        -*) echo "$me: unknown option $1 (see --help)" >&2; exit 2 ;;
        *) names+=("${1#"$kind"-}") ;;
    esac
    shift
done
case "$limit" in ''|*[!0-9]*) echo "$me: the timeout must be a whole number of seconds, not '$limit'" >&2; exit 2 ;; esac

available=()
while IFS= read -r n; do [ -n "$n" ] && available+=("$n"); done < <(names_for "$prefix" "$skip")

if [ "$list" = 1 ]; then
    printf '%s\n' "${available[@]}"
    exit 0
fi

targets=()
if [ -n "${direct:-}" ]; then
    targets+=("$direct")
elif [ "$all" = 1 ]; then
    keep_going=1
    for n in "${available[@]}"; do names+=("$n"); done
fi
if [ -z "${direct:-}" ]; then
    [ ${#names[@]} -gt 0 ] || { usage >&2; exit 2; }
    for n in "${names[@]}"; do
        found=0
        for a in "${available[@]}"; do [ "$a" = "$n" ] && found=1; done
        if [ "$found" = 0 ]; then
            echo "$me: no ${prefix} called '$n'. There are: ${available[*]}" >&2
            exit 2
        fi
        [ "$n" = main ] && targets+=("$prefix") || targets+=("$prefix-$n")
    done
fi

for v in CXX STD EXTRA_FLAGS; do
    [ -n "${!v:-}" ] && make_args+=("$v=${!v}")
done

# timeout(1) where there is one (GNU coreutils; gtimeout on a Mac with Homebrew), else Perl's alarm
limited() {
    if [ "$limit" = 0 ]; then "$@"
    elif command -v timeout >/dev/null 2>&1; then timeout "$limit" "$@"
    elif command -v gtimeout >/dev/null 2>&1; then gtimeout "$limit" "$@"
    else perl -e 'alarm shift; exec @ARGV or die "exec: $!\n"' "$limit" "$@"
    fi
}

passed=(); failed=()
for t in "${targets[@]}"; do
    echo "==> make $t${make_args[*]:+ ${make_args[*]}}"
    start=$SECONDS
    limited make -C "$root" "$t" ${make_args[@]+"${make_args[@]}"}
    status=$?
    took=$((SECONDS - start))
    if [ $status -eq 0 ]; then
        passed+=("$t (${took}s)")
    else
        why="exit $status"
        { [ $status -eq 124 ] || [ $status -eq 142 ]; } && why="no answer in ${limit}s"
        failed+=("$t ($why)")
        echo "$me: $t failed: $why" >&2
        [ "$keep_going" = 1 ] || break
    fi
done

if [ ${#targets[@]} -gt 1 ]; then
    echo
    echo "${#passed[@]} passed, ${#failed[@]} failed, of ${#targets[@]}"
    for p in ${passed[@]+"${passed[@]}"}; do echo "  ok    $p"; done
    for f in ${failed[@]+"${failed[@]}"}; do echo "  FAIL  $f"; done
fi
[ ${#failed[@]} -eq 0 ]
