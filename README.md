# X01 Tesla Scripts (Project Aegis)

Native F4SE plugins (CommonLibF4, Fallout 4 v1.11.240) replacing the legacy Papyrus scripts for `X01Remastered.esp`.

## Plugins

- **`AegisShield/`** (`AegisShield.dll` + `AegisShield.ini`):
  - Full-set X-01 Tesla energy shield, recharge cycle, 1st-person Halo-style full-recharge visor sweep & edge vignette, hit flashes, and sound loops.
  - `[DANGER]`-gated AoE Tesla lightning cloak (pauldron-anchored procedural bolts, enemy chains, edge-of-AoE ground bounces, camera-facing strobing impacts, 3D starburst sparks, persistent paralysis shock shader).
  - Melee retaliation, impact landing wave, disintegration/ragdoll, piece glow VFX with instant unequip detach, and parked Power Armor frame piece VFX.
- **`PowerArmorFrameModding/`** (`PowerArmorFrameModding.dll`):
  - Native Power Armor frame paint injection (faction, location, and world-frame rules), F4SE co-save persistence, workbench playability gating, and live parked-frame material swap sync.
- **`ModelSwap/`** (`ModelSwap.dll` + `Data/Plugins/<Provider>/ModelSwaps/*.recx`):
  - General, `.recx`-driven (spec 1.12, `ModelSwaps` / `modelSwap` own-record type) Fallout 76-style native model swapper for Fallout 4.
  - Supports block-by-block provider load-order merging (`condition` and `swaps`), `base` part files, keyword triggers (`missingKeyword` / `hasKeyword`), fitted OMOD triggers (`fitted` / `notFitted`), and unconditional (`always`) swaps.
  - Binds OMOD attachments (`OMOD`), armor & Power Armor (`ARMO`), weapons (`WEAP`), consumables (`ALCH`), ammo (`AMMO`), misc/keys (`MISC`/`KEYM`), books/notes (`BOOK`/`NOTE`), statics/activators/furniture/containers (`STAT`/`ACTI`/`FURN`/`CONT`).
  - Covers worn 3rd-person and 1st-person attachments, parked Power Armor frames, live Workbench previews, dropped/placed world objects, and Pip-Boy / inventory 3D previews.
  - Ships `ModelSwap/X01_Legacy_Fallback.recx` (installed to `Data/Plugins/X01Remastered/ModelSwaps/X01_Legacy_Fallback.recx`) pairing the remastered X-01 models with their `X01Legacy_*` equivalents when a piece lacks `X01Remastered.esp|0x00002444` (`Keyword_PowerArmor_X01_Remastered`).

## Building

Set `COMMONLIBF4_DIR` to your local CommonLibF4 checkout (or place it at `lib/commonlibf4`) and build with xmake:

```powershell
$env:COMMONLIBF4_DIR = "path/to/commonlibf4"
xmake f -m releasedbg
xmake build AegisShield
xmake build PowerArmorFrameModding
xmake build ModelSwap
```
