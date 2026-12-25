# Far Cry Enhanced

PC graphics mods for Far Cry. **Choose a game below** to open its source branch. These are separate builds, not a single installer. Experimental branches may differ from published packages.

## Supported games and development builds

| Game | Graphics enhancements |
| --- | --- |
| [Far Cry 4](https://github.com/takagiginjo/FarCry-Enhanced/tree/experiment/fc4-adaptive-vmb2) | DLSS and DLAA plus adaptive vector motion blur. Foreground rejection helps keep the weapon distinct from the moving landscape. |
| [Far Cry 5](https://github.com/takagiginjo/FarCry-Enhanced/tree/experiment/fc5-adaptive-vmb2) | DLSS and DLAA with independent vector blur, near-geometry rejection and lens controls. The main branch also documents experimental bloom and ambient occlusion work. |

## Choosing a build

Check the selected branch for requirements, then open [Actions](https://github.com/takagiginjo/FarCry-Enhanced/actions) and match the workflow and branch to your game. A successful run may have a downloadable artifact. Do not mix files from different titles.

**Vector motion blur** uses motion vectors to blur moving objects independently of camera movement. Rejection limits how much neighboring surfaces bleed into each other. Where available, start with **Performance (8 samples)** and compare **Quality (16 samples)** on the same scene.

Compare the weapon silhouette against foliage while panning to judge foreground rejection.

---

## Historical build notes

### FarCry Enhanced v0.2.0 — split rendering architecture

Based on [HenDGS/fc5-dlss v1.1.1](https://github.com/HenDGS/fc5-dlss/tree/88605f305892c0941e36dc990556b62d9151274f) and Filippo Tarpini / Luma Framework. Noncommercial; original license applies.

#### Two components
- Luma-FarCry5.addon64: original DLSS/DLAA output resolve is always executed (RCAS strength zero); provides validated current-frame decoded motion and depth to a versioned optional bridge.
- FarCry-VectorMB.dll: independent D3D11 companion, owns its shader bytecode, scratch color copy, constant buffer and GPU state. Reads already-resolved scene color, not NGX output directly. Does not call NGX or register as a ReShade addon. Called synchronously after original resolve, before remaining effects/HUD, under Luma's existing state guard. Removing the DLL with the game closed leaves DLSS working in principle; blur skips if missing or ABI mismatch. Luma keeps controls and diagnostics in the overlay.

The separate pass still requires a successful DLSS/DLAA handoff for its inputs in this prototype. Native TAA/no-DLSS capture, unmodified upstream Luma compatibility, FC4 and a fully autonomous ReShade addon are future targets. The previous smearing root cause is not established; v0.1.3 short-travel rejection is retained, not claimed fixed. 32 candidate taps, 50% default shutter, 0–100% live control, session-only enable, velocity visualization. No second HDR color conversion.

#### Install / test
Back up the working addon and shader folder. Remove old bin/Luma/Far Cry 5 shader folder, install full v0.2.0 ZIP into game root. Keep ReShade full addon support. Do not mix old addon with new files. Companion-only artifact is for updating the ABI-v1 bridge, not original Luma. Start with SDR/TAA, 100% resolution scale, dynamic resolution off, native motion blur off if available. Enable Vector Motion Blur after reaching gameplay. Luma UI shows separate drawn/skipped counters; logs first successful pass. Check 0/25/50/100%, stationary camera with moving NPC/weapon, then DLSS at 70%. Compare screenshots with identical camera motion. If disabled or companion missing, original Luma resolve remains. No runtime or compilation validation yet at commit time.
