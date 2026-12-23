# Kronos Wii U: build notes

Latest first. Speeds: [BENCHES-WiiU.md](BENCHES-WiiU.md). Issues: [KNOWN-ISSUES-WiiU.md](KNOWN-ISSUES-WiiU.md).

## Exp3

- SCU DSP: its idle loop runs in one step (MSHvSF and Sonic R faster).
- Fixed: horizontal stripes in the NiGHTS intro and Sonic Team logo (a bitmap layer with line scroll read past its
  row end); the NiGHTS title, the one high-resolution screen, showed at half height.
- Sound: the sound chip can run beside the CPUs (bench key `scsppos=1`); off.
- Player: tiles "Kronos Exp3" and "Kronos Exp3 diag", so both builds fit on one card.
- Tests: SCU DSP and sound-chip unit tests, planted faults, renderer tests in `wiiu/tests/gxr`.

## Exp2

- SH-2 recompiler: jumps through registers find their target in generated code (jump cache); poll loops on Work
  RAM or the FRT skip their idle turns in one step; a discarded block found unchanged is taken back without a
  compile.
- Fixed: mac.l / mac.w could run on after their block was discarded (Exp1); a state loaded inside an interrupt
  handler kept interrupts blocked.
- Renderer on gxcore, the port's GX2 library (copied in `wiiu/gxcore`); shaders compiled offline, so a game's first
  start no longer waits for them; frame pacing.
- Sound: AX set up on its own thread; fewer waits for the sound frame.
- Player: a splash (the Wii U Menu's loading picture; `splash=1` in `settings.txt` adds the app's own) and a
  loading screen with the start's stages and, when a game cannot start, the reason.
- Tests: recompiler unit tests, planted faults and gates in `wiiu/tests/krppc` (see its README).

## Exp1

First build, on Kronos 2.7.0 (`e21fe2f98`).

- Native Aroma app: emulation on core 1, sound on core 2, rendering on core 0.
- Big-endian and threading fixes in sound, SH-2 reset and state load.
- SH-2 to PowerPC recompiler, bit-exact with Kronos's interpreter.
- SCU DSP idle skip and SCU DMA fast path.
- CPU turns of up to 512 cycles; the Timing setting picks Fast, Accurate or Exact.
- GX2 renderer for VDP1 and VDP2, TV and GamePad.
- Player: game list, per-game settings, pause menu, save states, backup-RAM saves, two players, scene recorder.
