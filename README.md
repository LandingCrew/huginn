# Huginn

> **Alpha** — Experimental. For testers and tinkerers, not stable playthroughs.

Huginn is an SKSE plugin that watches what you can see — health, enemies, environment — and surfaces the right spell, potion, weapon, or item before you need to dig through menus. It learns your preferences over time through lightweight reinforcement learning. It never acts on its own.

## Features

- **Context-aware recommendations** — analyzes health, magicka, stamina, distance, enemy type, combat state, and sneak to suggest relevant equipment
- **Learns as you play** — observes what you equip in each situation, bootstrapped with sensible defaults
- **Scaleform HUD widget** — minimal overlay with keybinds, auto-hides outside combat
- **Wheeler integration** — optional radial menu support via [wheelerAPI](https://github.com/LandingCrew/wheelerAPI)
- **Multi-page slots** — organize recommendations by role (up to 10 pages, 10 slots each)
- **Workstation awareness** — Fortify Smithing at forges, Fortify Enchanting at enchanters
- **INI-configurable** — need curves, slot layout, keybindings, display mode

## Requirements

- [Skyrim SE 1.5.39+ or Skyrim AE](https://store.steampowered.com/app/489830/The_Elder_Scrolls_V_Skyrim_Special_Edition/)
- [SKSE](https://skse.silverlock.org/)
- [Address Library for SKSE Plugins](https://www.nexusmods.com/skyrimspecialedition/mods/32444)

## Building

### Prerequisites

- Visual Studio 2022 with C++ desktop development workload
- [vcpkg](https://github.com/microsoft/vcpkg) package manager
- [CommonLibSSE-NG](https://github.com/CharmedBaryon/CommonLibSSE-NG) ~v3.7.0+

### Environment Variables

```powershell
$env:CommonLibSSEPath_NG = "C:\path\to\CommonLibSSE-NG"
$env:VCPKG_ROOT = "C:\path\to\vcpkg"
$env:CompiledPluginsPath = "C:\path\to\Skyrim\Data"
```

### Build

```powershell
cmake --preset vs2022-windows
```

Release builds: 

```powershell
cmake --build build --config Release
```

Debug builds enable extra logging and unit tests:

```powershell
cmake --build build --config Debug
```

### Dependencies (vcpkg)

spdlog, imgui (Win32 + DX11), simpleini, rapidcsv (CommonLibSSE-NG looks for it), doctest (host tests)

## Compatibility

- **ENB/ReShade** — independent D3D11 rendering, no conflicts
- **Wheeler** — native integration through the Wheeler API, which base
  [Wheeler](https://www.nexusmods.com/skyrimspecialedition/mods/97345) does not export.
  Install [wheelerAPI](https://github.com/LandingCrew/wheelerAPI) (v4) over it; it also
  folds in the CTD-Fix patches. [WHEELER - Refined](https://www.nexusmods.com/skyrimspecialedition/mods/167380)
  works as an alternative at v2 — entry subtexts still work, but wheel re-resolution by
  client name (`GetManagedWheelsForClient`) does not, so dragged wheel positions are not
  remembered. Huginn supports v1–v4 and degrades feature-by-feature; with no API present
  it stays disconnected.
- **Other UI mods** — compatible, independent overlay

## Credits

- [CommonLibSSE-NG](https://github.com/CharmedBaryon/CommonLibSSE-NG) by CharmedBaryon
- [Wheeler](https://github.com/D7ry/wheeler) / [dMenu](https://github.com/D7ry/dMenu) by D7ry
- SKSE team
- LamasTinyHUD, [Dear ImGui](https://github.com/ocornut/imgui), [iEquip](https://www.nexusmods.com/skyrimspecialedition/mods/27008)

## License

GNU General Public License v3.0
