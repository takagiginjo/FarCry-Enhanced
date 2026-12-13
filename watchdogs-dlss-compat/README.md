# Watch Dogs DLSS 1.2.4.1 — unofficial Disrupt compatibility build

Based on Gabarsolon's MIT-licensed [Watch Dogs DLSS 1.2.4](https://github.com/Gabarsolon/dlss-addons/tree/d48a7918f9a3e85ec74d7c8c20d9b568a8fb7202/watchdogs).
Original copyright (c) 2026 Gabarsolon. Not an upstream release. No game shader binaries are distributed.

The Disrupt Probe names DXBC files by CRC32; upstream hashes the actual bytes with FNV-1a.
The clean nine-frame native-resolution capture provided these mappings:

| Role | Probe CRC32 | FNV-1a | Evidence |
|---|---|---|---|
| Temporal resolve | 05200DB2 | 40A20BA4 | All nine frames; depth/color/velocity/history t0–3, CB0/1 |
| History copy | 525EF528 | 8E72D369 | All nine; gamma decode, writes original scene |
| Spatial SMAA blend | 660D0194 | 8BAD31B6 | All nine; t0 weights, t1 original scene |
| Bloom extraction | 8CFEBCBC | 772C4173 | All nine; t0 full scene, t1 1x1 R32_FLOAT exposure |
| No-history RGB | 4222D6F9 | C29E34F2 | Cached only, same layout, no history RGB blend |
| No-history RGB | AEC53111 | 9B8583CF | Cached only, same layout, no history RGB blend |
| Alternate history | 44286B01 | 2A862DAB | Cached only, same layout, history RGB blend |
| Final output | 6A0989FC | D5CFBBC3 | Already recognized upstream |
| Filtered output | 98F628B2 | 681FCA95 | Already recognized upstream; cached |
| DOF downsample | BAD5964E | E7D05E07 | Already recognized upstream |
| DOF composite | 6DDFDD77 | 02AF6804 | Already recognized upstream |

Only the hash map, version resource and initial-resolve/startup diagnostic logging change. Preserve upstream motion/depth reconstruction, jitter, late resolve, HUD, exposure and NGX logic. Original mappings remain. Cached variants need reduced-scale/transition testing. No claim of verified GPU output.

## Install/test
Close game. Back up original bin/wddlss.addon64 outside bin. Replace it with the packaged wddlss.addon64. Keep your existing nvngx_dlss.dll (upstream tested 310.8.0) and configuration. Do not install a second WDDLSS addon. Keep working ReShade DLL. Disable Enhanced and probe for initial test. Set Temporal SMAA, Ultra, DLAA 100% first; then Quality 67% and compare GPU frame times and image. Check wddlss.log for version marker, NGX init/capability/create and evaluate. If no evaluation or wrong HUD, restore original addon and provide logs plus a fresh reduced-scale capture. For offline single-player. No change to game archives. If removing DLSS entirely, restore OutputScalingFactor=1 in profile. See upstream README for all requirements and options.

## 1.2.4.2 — experimental SR border repair
User isolated artifacts to WDDLSS. At reduced resolution only, use a configurable interior guard band (default two render pixels) for the resolve inputs, early color sanitization and late DLSS color conversion, with camera reprojection using the same source coordinate as depth/velocity. Preserve all shader mappings and leave native DLAA behavior unchanged. Zero restores upstream behavior; changing the slider resets DLSS history. This is a candidate fix for inconsistent border samples, not proof of the root cause. If artifacts persist, collect a new reduced-resolution trace and wddlss.log. HUD logic and Enhanced motion blur untouched.

## 1.2.4.3 — Post-DLSS CA
New PostDLSSChromaticAberration slider (0–100%, default 0). In the SR late-resolve finish compute shader, derive radial subpixel red/blue offsets from reconstructed output, clamped bilinear loads, tapered to zero across outer 12 display pixels at 1080p. Apply channel delta to normal finished color without writing to NGX input/history, before HUD redirection. DLAA and native paths unchanged. Set Watch Dogs Enhanced CA to 0 manually when using this slider; bloom and motion remain in Enhanced. Existing border repair unchanged. User reported edges recur with pre-NGX CA; this is an experimental isolation/fix, not yet runtime-validated. If edges remain at both CA sliders 0, investigate original SR issue separately. No change to RTSS.

## 1.2.4.4 — experimental RTSS compatibility
Port the FC5 state-restoration approach to WDDLSS's five state-swap scopes (resolve input, compose, HUD mask, depth correction, temporal blur). Default [WDDLSS] ManualStateRestore=1 in ReShade.ini; 0 uses original state swaps. Scoped explicit restore of touched CS bindings/CB ranges, OM targets, graphics state for UI depth, and implicitly unbound SRVs. Unusual OM UAV, tessellation, geometry or stream-output states fall back to original behavior and log once. Keep existing Enhanced addon, post-NGX CA and border controls. Restore its RTSSDiagnosticMode=0. This is not runtime-tested; verify UI, DLAA, SR and RTSS. Additional CPU-side state queries may have cost. No GPU frequency override or Reflex integration.

## 1.2.4.5 — lens sampling efficiency
Post-DLSS CA now uses two hardware bilinear samples instead of two manually interpolated sets of four Load instructions. Reuse existing clamp/linear sampler, same pixel center, radial shift and edge taper. No extra pass, no change to DLSS, RTSS state experiment, Enhanced shaders or settings. Native Enhanced CA was already two extra hardware samples outside motion blur; left unchanged. This is a small shader optimization, not a GPU power/clock override. Visual and performance validation pending.
