# FarCry Enhanced v0.1.3 (experimental)

Far Cry 5 first; Far Cry 4 is a future target. Based on [HenDGS/fc5-dlss v1.1.1](https://github.com/HenDGS/fc5-dlss/tree/88605f305892c0941e36dc990556b62d9151274f) and Filippo Tarpini / Luma Framework. Original license applies. Noncommercial project.

## Changes
32-tap post-DLSS/DLAA vector motion blur, live 0–100% shutter (default 50%), session-only enable (off at every launch) and persistent shutter, depth/velocity rejection, 24 output-pixel full-motion cap at 1080p, applied before shutter scaling in v0.1.3, velocity visualization, RCAS removed from successful DLSS/DLAA resolve. Native fallback and HDR color conversion remain intact. Weapon animation coverage and native sharpening outside the resolve are unverified.

## Build and install
Actions builds a pinned upstream checkout with the two overlay files and packages it using upstream scripts. Download the FarCry-Enhanced-FC5 artifact from a successful run and extract the inner ZIP into the game root (contains bin/). Back up original addon and Luma shaders first; keep the existing compatible ReShade addon loader. Do not mix new shaders and old addon. Clear stale Luma shader cache if required by upstream docs.

## Test
Start with SDR, TAA, 100% resolution (DLAA), dynamic resolution off, native motion blur off if possible. In Luma, toggle Vector Motion Blur, compare 0/50/100% shutter, visualize vectors while reloading with a stationary camera, test ADS and NPCs, then DLSS at lower scale. Debug visualization is session-only. No game testing yet. Native HDR10/PQ retains upstream native TAA fallback.

## Startup regression A/B test (v0.1.1)
Two independent packages: baseline is an unchanged build of the pinned HenDGS source; enhanced uses the original RCAS resolve with strength 0 when blur is off and a separate shader/constant buffer only on explicit opt-in. Original camera-jitter safeguards unchanged. Test baseline against known-working original release, then enhanced with blur off until gameplay, then enable blur. Back up and replace the complete matching addon/shader set between variants; do not install both together. If baseline also hangs, suspect rebuild/runtime/install differences, not the blur. If both launch but opt-in crashes, investigate the new resolve. No runtime verification yet.

## v0.1.2 rejection update
Shader-only algorithm change; same bindings and controls as v0.1.1 Enhanced. More conservative depth and velocity checks, local silhouette confidence, contiguous bidirectional 32-candidate sampling, point color taps and a 48-output-pixel cap. Early exit at disocclusions. Existing v0.1.1 Enhanced users can replace only Luma_DuniaResolve.hlsl in bin/Luma/Far Cry 5 with the game closed, keeping a backup. Full package also available from successful CI. Compare blur off/on with native motion blur off if possible; log confirms DLSS routing, not that custom blur executed. Visual/runtime validation pending; conservative rejection can reduce blur on thin geometry.

## v0.1.3: diagnostic-guided short blur
User's green-marker passthrough test removed the long streaks; this is a targeted experimental mitigation, not a confirmed vector decoding fix. The cap now scales with shutter: at 1080p, 50% is at most 12 px total centered travel (6 px each direction). Contrast rejection and stronger center weighting protect high-contrast boundaries. Existing 32 candidate taps, controls, bindings, HDR conversion, and original DLSS path remain. Visualize motion vectors: black stationary, red/green signed direction, blue magnitude; full blue indicates >=32 px/frame at 1080p. Compare 0/25/50/100%, same movement, and record stationary camera with moving NPC/weapon. Shader-only replacement compatible with v0.1.1/0.1.2 Enhanced. No runtime validation yet.
