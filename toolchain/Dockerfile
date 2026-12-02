# Cross toolchain for the unit (plan D2): ARMv7-A Cortex-A9, armel (soft-float ABI, NEON, loader /lib/ld-linux.so.3),
# glibc 2.13. No JUCE (D1): the sysroot holds only what v2 links or includes — libc, ALSA, X11/Xext, the Khronos EGL
# header (the driver itself is dlopen'ed, platform/shared/linux/display/EglSurface).
#
# Stage 1 builds the sysroot from Debian wheezy (eglibc 2.13, armel). Stage 2 builds binutils + GCC against it, so
# libstdc++/libgcc never reference symbols newer than 2.13. Programs link glibc dynamically (the firmware's) and carry
# their own C++ runtime (-static-libstdc++ -static-libgcc: the firmware's libstdc++ is GCC 4.6's).
#
#   docker build -t sp16-toolchain:v2-gcc13 toolchain/                       GCC 13 (the device compiler)
#   docker build -t sp16-toolchain:v2-gcc11 --build-arg GCC=11.4.0 toolchain/   the fallback kept for one release
#
# GCC is built from the GNU sources here rather than by crosstool-NG: same configuration, one Dockerfile.
ARG DEBIAN=debian:bookworm-slim

FROM ${DEBIAN} AS sysroot
RUN apt-get update && apt-get install -y --no-install-recommends debootstrap ca-certificates && rm -rf /var/lib/apt/lists/*
# Wheezy is archived; its Release signatures have expired, hence --no-check-gpg. --foreign only unpacks, never runs ARM code.
RUN debootstrap --arch=armel --foreign --variant=minbase --no-check-gpg \
      --include=libc6-dev,linux-libc-dev,libasound2-dev,libx11-dev,libxext-dev,zlib1g-dev \
      wheezy /sysroot http://archive.debian.org/debian \
 && for deb in /sysroot/var/cache/apt/archives/*.deb; do dpkg-deb -x "$deb" /sysroot; done \
 && rm -rf /sysroot/var/cache/apt/archives/*.deb /sysroot/debootstrap
# Absolute symlinks (e.g. libm.so -> /lib/arm-linux-gnueabi/libm.so.6) must point inside the sysroot.
RUN cd /sysroot && find . -type l | while read -r link; do \
      target=$(readlink "$link"); case "$target" in /*) \
        ln -sfn "$(realpath -m --relative-to="/sysroot/$(dirname "$link")" "/sysroot$target")" "$link";; esac; done

FROM ${DEBIAN} AS gcc
ARG BINUTILS=2.42
ARG GCC=13.3.0
RUN apt-get update && apt-get install -y --no-install-recommends build-essential wget ca-certificates xz-utils bison flex \
      texinfo libgmp-dev libmpfr-dev libmpc-dev file && rm -rf /var/lib/apt/lists/*
COPY --from=sysroot /sysroot /opt/sp16/sysroot
WORKDIR /src
RUN wget -q https://ftp.gnu.org/gnu/binutils/binutils-${BINUTILS}.tar.xz https://ftp.gnu.org/gnu/gcc/gcc-${GCC}/gcc-${GCC}.tar.xz \
 && tar xf binutils-${BINUTILS}.tar.xz && tar xf gcc-${GCC}.tar.xz && rm *.tar.xz
ENV TARGET=arm-linux-gnueabi PREFIX=/opt/sp16/toolchain SYSROOT=/opt/sp16/sysroot
RUN mkdir build-binutils && cd build-binutils \
 && ../binutils-${BINUTILS}/configure --target=$TARGET --prefix=$PREFIX --with-sysroot=$SYSROOT --disable-nls \
      --disable-werror --disable-multilib --enable-multiarch --disable-gprofng \
 && make -j"$(nproc)" && make install && cd .. && rm -rf build-binutils
ENV PATH=/opt/sp16/toolchain/bin:$PATH
RUN mkdir build-gcc && cd build-gcc \
 && ../gcc-${GCC}/configure --target=$TARGET --prefix=$PREFIX --with-sysroot=$SYSROOT \
      --enable-languages=c,c++ --disable-multilib --enable-multiarch \
      --with-arch=armv7-a --with-tune=cortex-a9 --with-fpu=neon --with-float=softfp --with-mode=thumb \
      --with-glibc-version=2.13 --enable-threads=posix --enable-__cxa_atexit --enable-shared \
      --disable-libsanitizer --disable-libgomp --disable-libquadmath --disable-libssp --disable-libitm \
      --disable-libatomic --disable-libvtv --disable-nls --disable-bootstrap \
 && make -j"$(nproc)" && make install-strip && cd .. && rm -rf build-gcc

FROM ${DEBIAN}
# qemu-user runs the ARM unit tests against the sysroot's glibc (scripts/armel-check.sh).
RUN apt-get update && apt-get install -y --no-install-recommends make cmake ninja-build pkg-config file python3 git \
      ca-certificates libgmp10 libmpfr6 libmpc3 qemu-user xvfb libegl-dev ccache zstd && rm -rf /var/lib/apt/lists/*
COPY --from=gcc /opt/sp16 /opt/sp16
# Khronos EGL headers (arch-independent). Headers only: the program never links libEGL.
RUN cp -r /usr/include/EGL /usr/include/KHR /opt/sp16/sysroot/usr/include/
COPY cross.cmake /opt/sp16/cross.cmake
COPY check-glibc.sh /usr/local/bin/sp16-check-glibc
COPY sp16-pkg-config /usr/local/bin/sp16-pkg-config
RUN chmod +x /usr/local/bin/sp16-check-glibc /usr/local/bin/sp16-pkg-config
ENV PATH=/opt/sp16/toolchain/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin
WORKDIR /work
