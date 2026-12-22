# Player screens: x86 test

The player's own screens drawn by the real `wiiu/player/ui/ui.c` on x86, without a Wii U:

- the splash (`splash.c`), release and diag version lines;
- each loading stage and every failure page (`load_screen.c`), and a game name too long for a line;
- the disc check of the loading screen (`load_disc_check`: the file opens, a `.cue`'s track files are found where the
  core looks for them) on files the test writes.

## Run

```
wiiu/tests/player/player-ui-test.sh          # Docker (image kronos-wiiu; CTX=<context> for another host)
wiiu/tests/player/player-ui-test.sh update   # after a wanted change of a screen: the screens become ref/*.png
```

Last line `PLAYER-UI summary ok=<n> fail=<n> ... result=pass|fail` (exit status 0 on pass); also the `player` harness
of `wiiu/tools/krppc-all.sh`. Screens, diffs and the log: `wiiu/build/player-ui` (`PLAYERUI_OUT`).

Checks: every screen compared pixel for pixel with `ref/<screen>.png` (`compare.py`; a difference writes
`<screen>.diff.png`); no text past the canvas edge and none cut with "..." (`ui_text_off`, `ui_text_cut` in `ui.h`),
but where the name is long on purpose; the version line's form; the disc check's answers.
Look at the new screens before `update`: the references are what the console shows.

`wiiu/player/ui/kronos_logo.h` (the splash's logo) is written by `wiiu/art/make_art.py --logo-h`: run it in the image
after a change of `kronos-logo.png` (Pillow 11.0.0 there; another version may round the scaled pixels differently).
