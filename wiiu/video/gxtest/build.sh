#!/bin/sh
# gxtest (the GX2 renderer's first test: one fixed scene through the gx layer): build, and on x86 run, in Docker.
#   wiiu/video/gxtest/build.sh gl     -> wiiu/build/gxtest/gxtest_gl, run: wiiu/build/gxtest/x86.ppm + .png + hash
#   wiiu/video/gxtest/build.sh wiiu   -> wiiu/build/gxtest/gxtest.{rpx,wuhb}
# CAFEGLSL_DIR=<dir> as for build-core.sh; KRONOS_IMAGE / KRONOS_IMAGE_X86, CTX as there.
set -e
cd "$(dirname "$0")/../../.."
REPO=$PWD
CGMOUNT=; [ -n "${CAFEGLSL_DIR:-}" ] && CGMOUNT="-v $CAFEGLSL_DIR:/opt/cafeglsl:ro"   # a local CafeGLSL over the image's
CTX_ARG=${CTX:+--context $CTX}
T=${1:-gl}
case "$T" in
gl)
	mkdir -p wiiu/build/gxtest
	docker $CTX_ARG run --rm -v "$REPO":/src -v "$REPO/wiiu/build/gxtest":/out -w /src/wiiu/video/gxtest \
		--entrypoint sh "${KRONOS_IMAGE_X86:-${KRONOS_IMAGE:-kronos-wiiu}}" -c '
		set -e
		make gl OUT=/src/wiiu/build/gxtest > /src/wiiu/build/gxtest-gl.log 2>&1 || { cat /src/wiiu/build/gxtest-gl.log; exit 1; }
		/src/wiiu/build/gxtest/gxtest_gl /out/x86.ppm | tee /out/x86.log
		python3 -c "from PIL import Image; Image.open(\"/out/x86.ppm\").save(\"/out/x86.png\")"'
	;;
wiiu)
	mkdir -p wiiu/build
	docker $CTX_ARG run --rm -v "$REPO":/src $CGMOUNT \
		-w /src/wiiu/video/gxtest --entrypoint sh "${KRONOS_IMAGE:-kronos-wiiu}" -c '
		set -e
		make wiiu OUT=/src/wiiu/build/gxtest > /src/wiiu/build/gxtest-wiiu.log 2>&1 || { grep -E "error|Error|undefined|warning" /src/wiiu/build/gxtest-wiiu.log | head -40; exit 1; }
		grep -E "warning" /src/wiiu/build/gxtest-wiiu.log | head -20 || true
		ls -la /src/wiiu/build/gxtest | grep -v obj'
	;;
*) echo "targets: gl | wiiu"; exit 1 ;;
esac
