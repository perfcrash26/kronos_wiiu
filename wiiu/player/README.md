# Kronos player: developer notes

Users: see [README-WiiU.md](../../README-WiiU.md). Building: see [BUILDING-WiiU.md](../BUILDING-WiiU.md).

## Builds

`KR_RELEASE=1` on `build-core.sh` and `build-player.sh` makes the release ("Exp3"): no logging, no measurement, no
test hooks. Without it you get "Exp3 diag", with logging and the test hooks below. `BUILD_ID=<tag>` adds a tag to
the tile.

## Screens

The splash (`splash.c`, only with `splash=1`, not for autostart nor after a restart to the game list) and the
loading screen (`load_screen.c`) are drawn with `ui/ui.c`; `wiiu/tests/player` renders them on x86 and compares them
with reference pictures.

## Test hooks (diag only)

`sd:/wiiu/kronos/config.txt`, key=value; the keys are listed in `player.c`'s header (autostart, exit_frames,
test_input, hashevery, netwait for UDP logging, ...).

## Scene recorder

Pause menu "Record scene", or hold − and press ZL. Writes to `sd:/wiiu/kronos/scenes/`:

    <game>_<n>.state   state at the start (plus .state.cart for RAM-cartridge games)
    <game>_<n>.inp     "<frame> <port> <mask hex>" lines, then "end <frames>"
    <game>_<n>.txt     build, product number, frames, replay keys

Replay in `kronos_bench` with `loadstate=<game>_<n>.state replay=<game>_<n>.inp frames=<frames>`. Exact for the same
build and settings.

States are byte-order specific: Wii U states don't load in the x86 build.
