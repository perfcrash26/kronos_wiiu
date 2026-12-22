# Sourced by the build scripts (from the repo root): gxcore for GX2=1 builds (wiiu/gxcore.pin).
# Default: the copy in wiiu/gxcore (GXCORE_HOST, GXC=/src/wiiu/gxcore in the build container, no mount). GXCORE_DIR=
# <gxlab checkout>: that checkout, mounted read-only at /gxcore (GXMOUNT); the build stops when it is not at the
# pinned commit (GXCORE_UNPINNED=1: build anyway, for gxcore work).
. wiiu/gxcore.pin
if [ -z "${GXCORE_DIR:-}" ]; then
	GXCORE_HOST=$PWD/wiiu/gxcore GXC=/src/wiiu/gxcore GXMOUNT=
	[ -f "$GXCORE_HOST/lib/include/gxcore/gxcore.h" ] || { echo "gxcore: wiiu/gxcore/lib missing"; exit 1; }
else
	GXCORE_HOST=$GXCORE_DIR GXC=/gxcore
	[ -f "$GXCORE_HOST/lib/include/gxcore/gxcore.h" ] || { echo "gxcore: no checkout at $GXCORE_HOST (GXCORE_DIR=<gxlab lib checkout>)"; exit 1; }
	GXCORE_HEAD=$(git -C "$GXCORE_HOST" rev-parse HEAD 2>/dev/null || echo unknown)
	if [ "$GXCORE_HEAD" != "$GXCORE_PIN" ]; then
		if [ "${GXCORE_UNPINNED:-0}" = 1 ]; then
			echo "gxcore: $GXCORE_HOST at $GXCORE_HEAD, not the pin $GXCORE_PIN (GXCORE_UNPINNED=1)"
		else
			echo "gxcore: $GXCORE_HOST at $GXCORE_HEAD, not the pin $GXCORE_PIN (wiiu/gxcore.pin; GXCORE_UNPINNED=1 to build anyway)"
			exit 1
		fi
	fi
	[ -n "$(git -C "$GXCORE_HOST" status --porcelain --untracked-files=no lib 2>/dev/null)" ] && echo "gxcore: $GXCORE_HOST lib/ has uncommitted changes"
	GXMOUNT="-v $GXCORE_HOST:/gxcore:ro"
fi
