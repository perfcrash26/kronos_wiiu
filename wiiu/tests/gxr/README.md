# Renderer: x86 tests

The GX2 renderer's own files (`wiiu/video/gxr_vdp2.c`, `gxr_vdp1.c`, `gxr_gpu.c`, `gxr_shaders.c`) on gxcore's GL twin
under Mesa, without the core or a game: a render test sets VDP2 RAM and registers itself, composes and reads the picture
back. The present test (`gxr_present.c`, gxcore's fit) is pure C.

| Test | What |
|---|---|
| `gxr_bmpls_test.c` | NBG0 bitmap with line scroll (the NiGHTS intro movie's set-up, made up): picture lines packed back to back in a 512 x 256 RGB24 bitmap, so most run past the end of a row. Real picture and Kronos-GL model picture must read on linearly (every dot); with `old` the switch is off (`bmpls=0` / `gx_bmpls=0`) and the old wrap inside the row must show. Against a renderer before the fix the first run fails (24640 of 78848 dots). |
| `gxr_aspect_test.c` | The game picture's shape on the TV (1280 x 720) and the GamePad (854 x 480): `gxr_display_size` (`gxr_present.c`, hi-res widths and double-density heights count half) through gxcore's `gxc_present_fit` (the GX2 present's rectangle), scaled and integer, for 320 / 352 / 640 / 704 x 224 and 352 x 448, 704 x 480, against hand-computed rectangles: 704 x 224 (the NiGHTS title) must show as 352 x 224. Pure C, no GPU. With `old` the fit takes the dot counts (the present before the fix): the hi-res / double-density checks must fail (13 of 37). `shot <in.ppm> <out.ppm> <w> <h> [old] [int]` writes a CPU copy of the present's screen. |

## Run

```
wiiu/tests/gxr/gxr-test.sh     # Docker (image kronos-wiiu; CTX=<context>, GXR_TEST_CPUS, GXR_TEST_MEM)
```

Last line `GXR-TEST summary pass=<n> fail=<n> result=pass|fail` (exit status 0 on pass). Log and build output:
`wiiu/build/gxr-test` (`GXR_TEST_OUT`).
