# X01 Tesla Scripts (Project Aegis)

Native F4SE plugins (CommonLibF4, Fallout 4 v1.11.240) replacing the legacy Papyrus scripts for `X01Remastered.esp`.

## Plugins

- **`AegisShield/`** (`AegisShield.dll` + `AegisShield.ini`):
  - Full-set X-01 Tesla energy shield, recharge cycle, 1st-person Halo-style full-recharge visor sweep & edge vignette, hit flashes, and sound loops.
  - `[DANGER]`-gated AoE Tesla lightning cloak (pauldron-anchored procedural bolts, enemy chains, edge-of-AoE ground bounces, camera-facing strobing impacts, 3D starburst sparks, persistent paralysis shock shader).
  - Melee retaliation, impact landing wave, disintegration/ragdoll, piece glow VFX with instant unequip detach, and parked Power Armor frame piece VFX.
- **`PowerArmorFrameModding/`** (`PowerArmorFrameModding.dll`):
  - Native Power Armor frame paint injection (faction, location, and world-frame rules), F4SE co-save persistence, workbench playability gating, and live parked-frame material swap sync.
- **`ModelSwap/`** (`ModelSwap.dll` + `Data/F4SE/Plugins/ModelSwap/*.json`):
  - General, data-driven Fallout 76-style native model swapper for Fallout 4 driven by per-mod drop-in JSON rules.
  - Supports OMOD attachments (`OMOD`), armor & Power Armor (`ARMO`), weapons (`WEAP`), consumables (`ALCH`), ammo (`AMMO`), misc/keys (`MISC`/`KEYM`), books/notes (`BOOK`/`NOTE`), statics/activators/furniture/containers (`STAT`/`ACTI`/`FURN`/`CONT`).
  - Evaluates item keyword presence (`missingKeyword` / `hasKeyword`) across worn 3rd-person and 1st-person attachments, parked Power Armor frames, live Workbench previews, dropped/placed world objects, and Pip-Boy / inventory 3D previews.
  - Ships `ModelSwap/X01Remastered.json` pairing the remastered X-01 models with their `X01Legacy_*` equivalents when a piece lacks `Keyword_PowerArmor_X01_Remastered` (keeping third-party and vanilla X-01 paint mods compatible).

## Building

Set `COMMONLIBF4_DIR` to your local CommonLibF4 checkout (or place it at `lib/commonlibf4`) and build with xmake:

```powershell
$env:COMMONLIBF4_DIR = "path/to/commonlibf4"
xmake f -m releasedbg
xmake build AegisShield
xmake build PowerArmorFrameModding
xmake build ModelSwap
```
