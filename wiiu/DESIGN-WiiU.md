# Kronos Wii U: design

The Wii U has three PowerPC 750 cores at 1.24 GHz and a GX2 GPU. The Saturn's two SH-2 CPUs share memory
constantly; Kronos runs them in 32-cycle lockstep. This port compiles them to PowerPC, lets them take longer turns
where safe, and moves sound and drawing to the other cores.

## Layout

| Core | Work |
|---|---|
| 1 | emulation: both SH-2s, SCU and its DSP, VDP timing, CD block, SMPC |
| 2 | sound: SCSP and its 68000, a frame at a time |
| 0 | rendering: draws the recorded VDP commands with GX2 to the TV and GamePad |

## Optimizations

| Area | What |
|---|---|
| SH-2 recompiler | SH-2 to PowerPC blocks, chained, bit-exact with Kronos's interpreter |
| Write filter | stores call out only when a page holds code or is watched |
| Polling loops | a spin-wait ends the CPU's turn |
| CPU turns | up to 512 cycles instead of 32, cut short where the other CPU must see a write; per-game table |
| SCU | DSP idle loop skipped; contiguous DMA copied in one go |
| Sound | the CPU waits for the sound frame at its first sound access only |
| Renderer | VDP command stream drawn by GX2 on core 0; matches Kronos's OpenGL renderer |
| Shaders | compiled offline to .gsh (`video/shaders/build-gsh.sh`); diag builds can compile the GLSL on the console |
| GPU layer | gxcore (gxlab `lib`, copied into `gxcore/` at the commit in `gxcore.pin`); `video/gxr_gpu.c` adapts it, `video/gxr_present.c` paces frames |

## Where the time goes

Per frame in gameplay, 512-cycle turns (full speed = 16.7 ms):

| | NiGHTS | Sonic R | MSHvSF |
|---|---|---|---|
| Frame | 27.3 ms | 28.7 ms | 31.6 ms |
| Core 1: SH-2s and SCU | ~20.6 ms | ~16.4 ms | ~20.2 ms |
| Core 1: VDP, CD, SMPC | ~3.4 ms | ~3.3 ms | ~3.1 ms |
| Core 1: console audio thread | 2.3 ms | 2.4 ms | 2.65 ms |
| Core 1: waiting for sound | 0.6 ms | 4.3 ms | 3.4 ms |
| Core 0 / core 2 | ~10 / ~10.6 ms | ~10 / ~10.6 ms | ~10 / ~10.6 ms |

Core 1 is the only limit; cores 0 and 2 and the GPU are mostly idle.

## Next

- Sound off core 1: start the console's audio from another core, and stop waiting for the sound frame.
- Fix Marvel Super Heroes vs. Street Fighter's boot hang at 256+ cycle turns.
- A second, optimising recompiler tier.
