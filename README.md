# X01 Tesla Scripts (Project Aegis)

Native F4SE plugins (CommonLibF4, Fallout 4 v1.11.240) replacing the legacy Papyrus scripts for `X01Remastered.esp`.

## Plugins

- **`AegisShield/`** (`AegisShield.dll` + `AegisShield.ini`):
  - Full-set X-01 Tesla energy shield, recharge cycle, 1st-person Halo-style full-recharge visor sweep & edge vignette, hit flashes, and sound loops.
  - `[DANGER]`-gated AoE Tesla lightning cloak (pauldron-anchored procedural bolts, enemy chains, edge-of-AoE ground bounces, camera-facing strobing impacts, 3D starburst sparks, persistent paralysis shock shader).
  - Melee retaliation, impact landing wave, disintegration/ragdoll, piece glow VFX with instant unequip detach, and parked Power Armor frame piece VFX.
- **`PowerArmorFrameModding/`** (`PowerArmorFrameModding.dll`):
  - Native Power Armor frame paint injection (faction, location, and world-frame rules), F4SE co-save persistence, workbench playability gating, and live parked-frame material swap sync.

## Building

Set `COMMONLIBF4_DIR` to your local CommonLibF4 checkout (or place it at `lib/commonlibf4`) and build with xmake:

```powershell
$env:COMMONLIBF4_DIR = "path/to/commonlibf4"
xmake f -m releasedbg
xmake build AegisShield
xmake build PowerArmorFrameModding
```
