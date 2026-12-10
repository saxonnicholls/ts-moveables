#!/usr/bin/env bash
#
#  run_demo.sh - build and run a demo by name, or all of them
#
#      scripts/run_demo.sh eventual            # make demo-eventual
#      scripts/run_demo.sh --all
#      scripts/run_demo.sh --list
#      scripts/run_demo.sh --help
#
exec "$(dirname "$0")/run_targets.sh" demo "$@"
