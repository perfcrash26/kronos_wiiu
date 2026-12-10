# Kronos Wii U: benches

Measured on a Wii U with `wiiu/bench` (the player's emulation, default settings), from a save state over 1,200
frames. 100% = full speed. Runs repeat within half a point.

## Exp1

| Game | Speed | Scene | Notes |
|---|---|---|---|
| NiGHTS into Dreams | 61% | flying through Spring Valley | 512-cycle turns |
| Sonic R | 58% | Resort Island race (the attract-mode demo) | 512-cycle turns |
| Marvel Super Heroes vs. Street Fighter | 48.5% | fight, computer against computer | 128-cycle turns (hangs at boot with 256+); 52.7-53.8% at 512 |
| Contra: Legacy of War | not measured | gameplay | no valid gameplay scene yet |

## Over the port's history

Earlier benches used idle scenes for NiGHTS, Contra and Sonic R, which run faster than gameplay. Compare rows
within a column, not with the Exp1 table.

| Step | NiGHTS (idle) | Contra (idle) | Sonic R (idle) | MSHvSF fight |
|---|---|---|---|---|
| Recompiler, 32-cycle lockstep | 45.8% | 63.7% | 39.8% | 34.1% |
| Recompiler and SCU fixes; 64-cycle turns | 52.1% | 80.6% | 53.4% | 42.8% |
| 128-cycle turns | 57.4% | 93.3% | 57.4% | 48.5% |
| 256-cycle turns | 61.0% | 100.9% | 61.2% | 51.6% |
| 512-cycle turns | 63.5% | 105.5% | 63.1% | 53.8% |

The 32-cycle row was measured over 600 frames.
