# Renderer: x86 render tests

The GX2 renderer's own files (`wiiu/video/gxr_vdp2.c`, `gxr_vdp1.c`, `gxr_gpu.c`, `gxr_shaders.c`) on gxcore's GL twin
under Mesa, without the core or a game: a test sets VDP2 RAM and registers itself, composes and reads the picture back.

| Test | What |
|---|---|
| `gxr_bmpls_test.c` | NBG0 bitmap with line scroll (the NiGHTS intro movie's set-up, made up): picture lines packed back to back in a 512 x 256 RGB24 bitmap, so most run past the end of a row. Real picture and Kronos-GL model picture must read on linearly (every dot); with `old` the switch is off (`bmpls=0` / `gx_bmpls=0`) and the old wrap inside the row must show. Against a renderer before the fix the first run fails (24640 of 78848 dots). |

## Run

```
wiiu/tests/gxr/gxr-test.sh     # Docker (image kronos-wiiu; CTX=<context>, GXR_TEST_CPUS, GXR_TEST_MEM)
```

Last line `GXR-TEST summary pass=<n> fail=<n> result=pass|fail` (exit status 0 on pass). Log and build output:
`wiiu/build/gxr-test` (`GXR_TEST_OUT`).
