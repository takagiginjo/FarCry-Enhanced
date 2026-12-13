# Kyrat Probe v0.1.0 — Project Gughech / Far Cry 4
Read-only DX11 render-pass discovery, adapted from the Disrupt Probe and its credited MIT upstream; included licenses retained. No game shader replacements, no NGX, no bundled ReShade DLL. Use tested full-addon-support ReShade 6.8 API20 only. First establish that the existing FC4 DLSS mod works alone. If it uses a different injection framework, don't overwrite its proxy DLL: capture vanilla first, then decide compatibility from its archive. Use offline single-player.

## Capture
Install bin contents next to FarCry4.exe. Native 1080p, native AA, motion blur ON if available, no other shader mods for first capture. Ctrl+F6 in gameplay captures three frames of draw/compute metadata and cached DXBC. Ctrl+Shift+F6 includes bounded constant-buffer snapshots; may hitch. Capture stationary scene, camera pan, moving vehicle/NPC and nighttime. Close game, run Disassemble-Kyrat.cmd; send KyratShaderDumps.zip and ReShade.log. Rename folder before subsequent separate DLAA or DLSS Quality session. Preserve filenames and input/output resolution information. No game archive sharing needed. Remove probe after testing.

## Initial implementation target
Find native motion/depth, final temporal and pre-HUD passes; locate native bloom and sharpening; preserve tested RTSS path; reuse FC5 32-sample shutter logic only after validating FC4 conventions. AO later. Existing DLSS mod's actual architecture not yet inspected; no claim it exposes usable inputs. GPU timing is a separate diagnostic tool. No runtime tests yet.
