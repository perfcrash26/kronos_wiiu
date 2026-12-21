/* gxcore: the gxlab GX2 helper library (docs/api.md). Umbrella header: every portable module.
 * GX2-only helpers (raw GX2 structs) are in <gxcore/gx2.h>; the optional C++ wrapper is <gxcore/gxcore.hpp>.
 *
 * Back-ends (one per build, CMake GXCORE_BACKEND): gx2 (Wii U, shipped), gl (x86 desktop GL 4.3 under Mesa, tests),
 * none (x86, the pure-C modules only). Defines: GXC_BACKEND_GX2 / GXC_BACKEND_GL / GXC_BACKEND_NONE. */
#ifndef GXCORE_H
#define GXCORE_H

#define GXCORE_VERSION_MAJOR 0
#define GXCORE_VERSION_MINOR 1

#include "gxcore/log.h"
#include "gxcore/clock.h"
#include "gxcore/swap.h"
#include "gxcore/spsc.h"
#include "gxcore/owner.h"
#include "gxcore/pages.h"
#include "gxcore/census.h"
#include "gxcore/rtt.h"
#include "gxcore/stream.h"
#include "gxcore/prelude.h"
#if !defined(GXC_BACKEND_NONE)
#include "gxcore/device.h"
#include "gxcore/gx.h"
#include "gxcore/timer.h"
#endif

#endif
