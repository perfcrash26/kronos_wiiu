# Build environment for Kronos Wii U.
#
# devkitPro's devkitPPC image ships the Wii U toolchain (devkitPPC, wut, wut-tools with elf2rpl and wuhbtool);
# make, Python 3 and Pillow (the Wii U Menu tile art, wiiu/art/make_art.py) are added, and for the x86 reference
# build (wiiu/build-core.sh x86, build-bench.sh linux, the GX2 renderer's GL mirror) gcc, rsync, zlib and Mesa's
# EGL / OpenGL, rendering in software; and CafeGLSL's pinned Wii U release (below). The build scripts run it under the name kronos-wiiu (KRONOS_IMAGE= picks
# another). From the repo root:
#   docker build -t kronos-wiiu wiiu
# devkitPPC image of 2026-10-16 (GCC 16.2, wut 1.9.1), the toolchain Exp1 was built with
FROM devkitpro/devkitppc@sha256:d50f8a886f2ce1d3c22685a774afb0845379876b47d9b41a9b729f4f63a54813

RUN apt-get update \
 && apt-get install -y --no-install-recommends make python3 python3-pip \
      build-essential pkg-config rsync zlib1g-dev \
      libegl-dev libgl-dev libgles-dev libegl1 libegl-mesa0 libgl1-mesa-dri libglx-mesa0 \
 && rm -rf /var/lib/apt/lists/* \
 && python3 -m pip install --no-cache-dir --break-system-packages pillow==11.0.0

# CafeGLSL (the GX2 renderer's run-time shader compiler), its Wii U release, pinned: /opt/cafeglsl/{include,lib}.
# To move to another release, change both ARGs (the sha256 of its cafeglsl-<version>-wiiu-ppc.tar.xz asset); the
# build fails when the download does not match. CAFEGLSL_DIR=<dir> on the build scripts mounts a local build over it.
ARG CAFEGLSL_VERSION=1.0.0-rc1
ARG CAFEGLSL_SHA256=4c18928e9f0c56d041352d6b676c8bdd5b9f89a9c0f61b25fa56207a45aec0fc
RUN apt-get update \
 && apt-get install -y --no-install-recommends ca-certificates curl xz-utils \
 && rm -rf /var/lib/apt/lists/* \
 && curl -fsSL -o /tmp/cafeglsl.tar.xz \
      https://github.com/Exzap/CafeGLSL/releases/download/v${CAFEGLSL_VERSION}/cafeglsl-${CAFEGLSL_VERSION}-wiiu-ppc.tar.xz \
 && echo "${CAFEGLSL_SHA256}  /tmp/cafeglsl.tar.xz" | sha256sum -c - \
 && mkdir -p /opt/cafeglsl \
 && tar -xJf /tmp/cafeglsl.tar.xz -C /opt/cafeglsl --strip-components=1 \
 && rm /tmp/cafeglsl.tar.xz \
 && test -f /opt/cafeglsl/lib/libcafeglsl.a

ENV DEVKITPRO=/opt/devkitpro \
    DEVKITPPC=/opt/devkitpro/devkitPPC
ENV PATH=${DEVKITPRO}/tools/bin:${DEVKITPPC}/bin:${PATH}
ENV LIBGL_ALWAYS_SOFTWARE=1 GALLIUM_DRIVER=llvmpipe

WORKDIR /src
