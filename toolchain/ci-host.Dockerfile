# Pre-baked Ubuntu 24.04 host build and audit image for GitHub Actions CI.
# Eliminates per-job apt-get overhead across build, clang-compile-gate, bench,
# sdk, rt-audit, clang-tidy, relsan, lint, and diff-coverage (llvm-cov).
FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update && apt-get install -y --no-install-recommends \
    binutils \
    ca-certificates \
    ccache \
    clang \
    clang-tidy \
    cmake \
    curl \
    file \
    g++ \
    gcc \
    git \
    libasound2-dev \
    libclang-rt-18-dev \
    libegl-dev \
    libgles-dev \
    libx11-dev \
    libxext-dev \
    libxi-dev \
    llvm \
    make \
    ninja-build \
    pkg-config \
    python3 \
    python3-pip \
    xz-utils \
    zstd \
 && rm -rf /var/lib/apt/lists/* \
 && git config --system --add safe.directory '*'

WORKDIR /work
