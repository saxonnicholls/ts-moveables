#!/usr/bin/env bash
#
#  run_test.sh - build and run a test by name, or all of them
#
#      scripts/run_test.sh fs            # make test-fs
#      scripts/run_test.sh --all
#      scripts/run_test.sh --list
#      scripts/run_test.sh --help
#
exec "$(dirname "$0")/run_targets.sh" test "$@"
