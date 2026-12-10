# syntax=docker/dockerfile:1.6
#
# ts-moveables - the image the hazard pointer benchmark runs in when it is compared with Folly and libcds.
#
# benchmarks/hazard_bench.cpp measures this library's hazard pointers and lock-free structures against the known
# ones. Boost and moodycamel are found on most machines; Folly and libcds are not, and Folly is slow to build. This
# image holds both, on tooling's standard Ubuntu 24.04 image, so the comparison is one command:
#
#     make bench-hazard-docker
#
# Benchmark only. The library depends on neither, and nothing here is pinned by it.

ARG TOOLING_IMAGE
FROM ${TOOLING_IMAGE}

ENV DEBIAN_FRONTEND=noninteractive

# libcds (Concurrent Data Structures) and Boost are Ubuntu's packages. The rest is what Folly builds against.
RUN --mount=type=cache,target=/var/cache/apt \
    --mount=type=cache,target=/var/lib/apt \
    apt-get update && \
    apt-get install -y --no-install-recommends \
      libcds-dev libboost-all-dev \
      libdouble-conversion-dev libevent-dev libfast-float-dev libfmt-dev libgflags-dev libgoogle-glog-dev \
      libssl-dev zlib1g-dev liblz4-dev libzstd-dev libsnappy-dev libbz2-dev liblzma-dev libsodium-dev \
      libunwind-dev libiberty-dev binutils-dev && \
    rm -rf /var/lib/apt/lists/*

# Folly has no releases beyond its weekly tags: one tag, pinned, with the commit it must be
ARG FOLLY_TAG=v2024.05.06.00
RUN git clone --depth 1 --branch ${FOLLY_TAG} https://github.com/facebook/folly.git /tmp/folly && \
    cmake -S /tmp/folly -B /tmp/folly/_build -G Ninja \
      -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_STANDARD=17 -DBUILD_TESTS=OFF -DBUILD_SHARED_LIBS=OFF \
      -DCMAKE_INSTALL_PREFIX=/usr/local && \
    cmake --build /tmp/folly/_build -j "$(nproc)" && \
    cmake --install /tmp/folly/_build && \
    rm -rf /tmp/folly
