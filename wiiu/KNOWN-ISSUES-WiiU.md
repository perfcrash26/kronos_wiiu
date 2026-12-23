# Kronos Wii U: known issues

Latest first.

## Exp3

- **Speed:** 60 to 94 %, so sound still stutters.
- The Exp1 items below still apply, except the shader compile at a game's first start (gone since Exp2) and the
  NiGHTS lines (fixed: they were not interlace but a bitmap with line scroll).

## Exp2

- **Speed:** 56 to 91 %, so sound still stutters.
- The Exp1 items below still apply, except the shader compile at a game's first start (gone).

## Exp1

- **Speed:** about half speed, so sound stutters.
- **Marvel Super Heroes vs. Street Fighter** uses 128-cycle turns: it hangs at boot with 256 or more (also with
  Kronos's interpreter). Its computer opponent plays differently under each Timing setting.
- **Only four games tested:** NiGHTS into Dreams, Contra: Legacy of War, Sonic R, Marvel Super Heroes vs. Street
  Fighter. For other games, try Timing "Exact" first.
- **NiGHTS into Dreams:** interlaced high-resolution scenes (intro, some cutscenes) show horizontal lines.
- **Save states** load only in the build that wrote them.
- **First start of a game** takes a few seconds to compile shaders.
- **HOME** opens the app's pause menu, not the Wii U HOME menu.
- **Cemu** needs shader-decompiler fixes (KILLGE/KILLNE) to show correct pictures.
- **Not yet tested on a console:** save states, scene recorder, Timing changes, backup-RAM saves, Sonic R / MSHvSF /
  Contra started from the player, "Back to the game list", the minus + plus exit, GamePad picture, Pro and Classic
  controllers, two players. All work in Cemu.
