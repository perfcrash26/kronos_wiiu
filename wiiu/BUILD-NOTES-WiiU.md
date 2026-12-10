# Kronos Wii U: build notes

Latest first. Speeds: [BENCHES-WiiU.md](BENCHES-WiiU.md). Issues: [KNOWN-ISSUES-WiiU.md](KNOWN-ISSUES-WiiU.md).

## Exp1

First build, on Kronos 2.7.0 (`e21fe2f98`).

- Native Aroma app: emulation on core 1, sound on core 2, rendering on core 0.
- Big-endian and threading fixes in sound, SH-2 reset and state load.
- SH-2 to PowerPC recompiler, bit-exact with Kronos's interpreter.
- SCU DSP idle skip and SCU DMA fast path.
- CPU turns of up to 512 cycles; the Timing setting picks Fast, Accurate or Exact.
- GX2 renderer for VDP1 and VDP2, TV and GamePad.
- Player: game list, per-game settings, pause menu, save states, backup-RAM saves, two players, scene recorder.
