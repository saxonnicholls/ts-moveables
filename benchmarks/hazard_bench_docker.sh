#!/usr/bin/env bash
#
#  hazard_bench_docker.sh
#  TSMoveables
#
#  Copyright 2010-2026 Saxon Herschel Nicholls
#
#  Builds and runs benchmarks/hazard_bench.cpp on Linux with Folly and libcds beside this library, in the image
#  docker/hazard-bench/Dockerfile derives from tooling's Ubuntu 24.04 image. The image is built on first use (Folly
#  takes several minutes) and reused after. `make bench-hazard-docker` runs this.
#
#  Benchmark only: the library depends on neither Folly nor libcds.
#
set -euo pipefail
cd "$(dirname "${BASH_SOURCE[0]}")/.."

image="$(third_party/tooling/scripts/build_image.sh ubuntu-24.04 docker/hazard-bench/Dockerfile)"

docker run --rm -v "$PWD:/src:ro" "$image" bash -c '
    set -euo pipefail
    cd /src
    g++ -std=c++17 -O3 -DNDEBUG -DTS_BENCH_FOLLY -DTS_BENCH_CDS \
        -ITSMoveables -Ithird_party/core/include -Ibenchmarks/third_party \
        -pthread benchmarks/hazard_bench.cpp -o /tmp/hazard_bench \
        -lfolly -lfmt -lglog -lgflags -ldouble-conversion -levent -lboost_context -lunwind -liberty \
        -lz -llz4 -lzstd -lsnappy -lbz2 -llzma -lsodium -lssl -lcrypto -ldl \
        -lcds
    /tmp/hazard_bench
'
