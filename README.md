# Far Cry Enhanced

## Introduction

Optional D3D11 graphics enhancements for Far Cry 4 and 5, adapting existing DLSS/DLAA work and adding motion blur and scene effects.

| Supported game | Graphics enhancements |
| --- | --- |
| [Far Cry 4](https://github.com/takagiginjo/FarCry-Enhanced/tree/experiment/fc4-adaptive-vmb2) | DLSS/DLAA, adaptive 8/16 vector blur, weapon/foreground rejection, independent CA and defocus. |
| [Far Cry 5](https://github.com/takagiginjo/FarCry-Enhanced/tree/experiment/fc5-adaptive-vmb2) | DLSS/DLAA, adaptive vector blur, lens controls, and experimental bloom/AO on related branches. |

Features vary by branch and build; successful compilation does not imply in-game validation. Experimental effects may need adjustment or fallback to native rendering.

## How to install

1. Back up your existing mod files and configuration. Close the game.
2. Download the package for your exact game and branch from [Releases](../../releases) or a successful [Actions build](../../actions). Extract the archive; do not install probe/debug artifacts.
3. Install [ReShade 6.8 with full add-on support](https://github.com/crosire/reshade/releases/tag/v6.8.0), where the selected package requires it. Only use add-ons where permitted (offline/single-player recommended).
4. Follow the game's package instructions for the exact directory. Remove previous versions of the same addon; preserve any required companion folders and DLLs. Only install the game-specific binary.
5. Launch and open the ReShade overlay (Home by default). Verify that the mod's panel appears before enabling effects.

An RTX GPU and a compatible separately obtained NVIDIA runtime are required for DLSS/DLAA, where offered; they are not requirements for standalone effects unless the selected build specifically says so.

Use each complete matching Luma/add-on package; do not mix the separate vector DLL with an unmodified or mismatched Luma bridge. Preserve the relative shader folders from the ZIP. Start with dynamic resolution off.

## Menus and sliders

Open the Luma/Vector Motion Blur overlay. Shutter adjusts length, samples change quality, rejection controls edge bleeding, and CA/defocus alter lens softness/fringing independently where available. Start with neutral lens settings and the lower sample preset where offered.

## Acknowledgements

Based on [HenDGS/fc5-dlss](https://github.com/HenDGS/fc5-dlss/tree/88605f305892c0941e36dc990556b62d9151274f) and Filippo Tarpini's Luma Framework. Noncommercial; the original license applies.

Thanks to [crosire and the ReShade contributors](https://github.com/crosire/reshade) and the maintainers of the underlying SDKs. Custom rendering and testing by the Enhanced project, with AI-assisted development. All upstream credits and license notices remain applicable. Unofficial community mods.

---

## Previous build notes

## Historical build notes

### FarCry Enhanced v0.2.0 — split rendering architecture

Based on [HenDGS/fc5-dlss v1.1.1](https://github.com/HenDGS/fc5-dlss/tree/88605f305892c0941e36dc990556b62d9151274f) and Filippo Tarpini / Luma Framework. Noncommercial; original license applies.

#### Two components
- Luma-FarCry5.addon64: original DLSS/DLAA output resolve is always executed (RCAS strength zero); provides validated current-frame decoded motion and depth to a versioned optional bridge.
- FarCry-VectorMB.dll: independent D3D11 companion, owns its shader bytecode, scratch color copy, constant buffer and GPU state. Reads already-resolved scene color, not NGX output directly. Does not call NGX or register as a ReShade addon. Called synchronously after original resolve, before remaining effects/HUD, under Luma's existing state guard. Removing the DLL with the game closed leaves DLSS working in principle; blur skips if missing or ABI mismatch. Luma keeps controls and diagnostics in the overlay.

The separate pass still requires a successful DLSS/DLAA handoff for its inputs in this prototype. Native TAA/no-DLSS capture, unmodified upstream Luma compatibility, FC4 and a fully autonomous ReShade addon are future targets. The previous smearing root cause is not established; v0.1.3 short-travel rejection is retained, not claimed fixed. 32 candidate taps, 50% default shutter, 0–100% live control, session-only enable, velocity visualization. No second HDR color conversion.

#### Install / test
Back up the working addon and shader folder. Remove old bin/Luma/Far Cry 5 shader folder, install full v0.2.0 ZIP into game root. Keep ReShade full addon support. Do not mix old addon with new files. Companion-only artifact is for updating the ABI-v1 bridge, not original Luma. Start with SDR/TAA, 100% resolution scale, dynamic resolution off, native motion blur off if available. Enable Vector Motion Blur after reaching gameplay. Luma UI shows separate drawn/skipped counters; logs first successful pass. Check 0/25/50/100%, stationary camera with moving NPC/weapon, then DLSS at 70%. Compare screenshots with identical camera motion. If disabled or companion missing, original Luma resolve remains. No runtime or compilation validation yet at commit time.
