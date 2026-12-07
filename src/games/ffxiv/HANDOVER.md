# FFXIV mod: handover notes

Technical state of the `ffxiv-modernize` branch (fork `ELITExTB/renodx`) for whoever picks the work
up next, human or AI. Read this, `CHANGELOG.md` and the repo's `AGENTS.md` files first.

State: release 1.7.0 (tag `ffxiv-v1.7.0`, created by hand).

## Workflow

- **Build:** Windows with fxc (Shader Model 5.0). fxc is stricter than other compilers: declare
  before use (cbuffers before an include that reads them), no SM6 features. Build only the ffxiv
  addon target.
- **Shader check without Windows:** slang can catch most HLSL errors, but it isn't fxc. A shader
  that passes slang can still fail in fxc; the user's build log is the reference.
- **Testing:** in game with the RenoDX DevKit. Its **Trace** writes every draw/dispatch of a
  frame (shader hashes, bound resources, render targets) to `reshade.log`. Best tool for render
  order questions. Trace options: "Trace Descriptor Tables" on, the rest off is usually enough.
  The trace shows the game's calls only, not the mod's own compute passes or pushes.
- **Commits:** `[mod:ffxiv] Summary` titles; the CHANGELOG gets an entry under `## Unreleased`.
  (Add a `## Unreleased` heading above the last release first if there is none; the heading must
  be on its own line, the release workflow matches `^## <version>`.)
- **Releases:** rename `## Unreleased` to the version, push; the release (tag `ffxiv-vX.Y.Z`,
  target `ffxiv-modernize`) is created on GitHub by hand with that section as notes. Tag pushes
  from automation are blocked. The new tag starts `.github/workflows/release-ffxiv.yml`, which
  builds the addon and attaches `renodx-ffxiv.addon64` / `.pdb` to the release (and rewrites the
  notes from the CHANGELOG section plus a link to the README at that tag), no manual build needed. If the branch already has newer
  commits, the tag must point at the release commit: the release form's target list only shows
  the default branch, so push a helper branch at that commit and pick it (deleted afterwards by hand on GitHub:
  deleting remote branches from the agent session is blocked like tag pushes).
- **Licenses:** everything must stay MIT compatible. Ideas from other projects are reimplemented
  and credited (credits in `addon.cpp`). No code from GPL/AGPL (Skyrim Community Shaders,
  Gaolbreak) or non-commercial (ReBlur) projects; reading their docs for concepts is fine.
  Repos without a license file (e.g. BetterShadows) are all rights reserved: facts only.

## Debugging lessons

- **"Debug: Lights Off"** (Diffuse BRDF) zeroes the diffuse output of every light the mod
  replaces. Anything still lit is a light shader the mod doesn't cover. Trust that signal.
- FFXIV draws the same lamp with different shader variants depending on whether the camera is
  inside the light volume. Effects that only one variant has (contact shadows, BRDF) pop in or out
  when the camera crosses the volume.
- When matching trace hashes against the mod, search recursively: the light wrappers live in
  `point_lights/` (1573 files), not in the game folder itself.
- Captured resource views (G-buffers, motion blur inputs) must be captured every frame and dropped
  at present. FFXIV pools textures; a stale view shows whatever the game reuses it for.
- The character window preview draws a second, smaller scene (576x960) with some of the same
  shaders, earlier in the frame and without the AO chain.
- FFXIV caches its bound D3D11 state and skips binds it thinks are still active (the vignette mask
  after the scene copy sets no blend state). The `RenderPass` state revert was not enough for the
  scene passes behind the upscaler: haze, glow and ground looked different (darker) whenever they
  ran, even with film grain at 1. `D3D11StateBackup` in `addon.cpp` saves and restores the state
  directly on the device context around them. Symptom to recognize: the image changes in places
  the pass doesn't touch, in a blotchy pattern, not as a function of brightness. The other passes
  (AO, sky occlusion, bloom) still rely on the `RenderPass` revert and show nothing like it so far.

## Architecture

### Settings and injection
- `addon.cpp`: shader table, settings (Simple/Advanced via `SettingsMode`, global), presets,
  callbacks. `shared.h`: `ShaderInjectData` (48 floats) and the `CUSTOM_*` macros.

### Tone mapping and grading
- `Tonemap_0x85E777EF`: HDR tone mapping (Vanilla / None / PsychoV), color grading, film grain,
  motion blur (`motion_blur.hlsli`, velocity + depth captured at the AO temporal pass), Hue Shift
  (blends the HDR hue towards the clipped vanilla hue in OKLab, fades out on near white).
  Lower / Upper Gray (`ApplyGrayHandles` in `common.hlsli`): luminance offset in stops, two
  Gaussians at 0.045 and 0.54 of the vanilla signal, before PsychoV. They use the two floats that
  were padding at the end of `ShaderInjectData`. Per hue saturation (`ApplyHueSaturation`):
  OKLab chroma scale interpolated between 7 hue centers, before PsychoV. Auto Exposure (test): rescales
  the tone map's result by `cCommonTexParam.y^(2 * (strength - 1))` after the tint LUT (vanilla math
  untouched). First test (exponent applied before the LUT) went lighter or darker depending on the
  scene, and the image still adapted at 0%: so `.y` is not always above 1 and/or not the only
  adaptive input. `exposure_debug.hpp` reads the tone map's b0/b1 back (Advanced readout). Result
  (Dec 2026, two spots): only cCommonTexParam.y = cToneMapParam[1].z changes, with
  cCommonTexParam.x = cToneMapParam[0].z = 1 / .y, and .y^2 * E = 2.0 (E 1.06 -> .y 1.38, E 2.32 ->
  .y 0.94). So the adaptation is applied upstream and the tone map partly undoes it. Test 3: * E^(s - 1)
  after the tint LUT, E from the pupils readback (also runs for Auto Exposure).
  Dynamic Contrast (`scene_contrast.hpp`, `scene_contrast_measure.cs_5_0.hlsl`,
  `ApplyDynamicContrast`): compute pass in front of the tone map draw with the draw's inputs (PS
  t0/t1 at compute t20/t21, PS b0/b1 natively at compute b11/b12 with their D3D11.1 ranges, restored
  afterwards), 64x36 luminance grid, readback like pupils.hpp, percentiles and smoothing on the CPU.
  Not tested in game when written; the 3.0 stops default target is a guess (readout line F).
  Gamut Expansion (`ApplyGamutExpansion`): OKLab chroma * (1 + 0.35 * purity^3).
  Tone mappers 3 RenoDRT (`ApplyRenoDRT`, Daniele, AP1, no dechroma / flare) and 4 Neutral
  (`ApplyNeutral`: UserColorGrading, BT.2020 clamp, DICE with the shoulder at min(1, peak / 2)).
  `ApplyModGrading` (dynamic contrast, gamut, hue saturation, gray handles) runs in front of all
  non-vanilla types, None included.
  68 floats (17 float4), two of them padding at the end.
- `PostTonemapPreLUT_0xF8F57F0A` (saturate copy), `LUT_0x1F264D17` (LUT + filters, AO debug view),
  `Vignette_0xCDC56365`, `FullscreenGammaCorrection_0xF6E81A1B`, final/swap chain proxy shaders.

### Ambient occlusion (`ao_full.hpp` + `ao_*` compute shaders, `cortao/`)
- Replaces the game's half res XeGTAO (`AO_0xB88AE7DF`) with GT-VBAO or CORTAO, half or full res.
- Full res: depth + normals captured at `0x18A005E9`, but only the draw right after the AO
  temporal pass `0x595895C7` (`capture_armed`; the character preview draws `0x18A005E9` too).
  The game's AO SRVs are redirected to the mod's result.
- CORTAO is Daniel Isheden's (MIT, `cortao/LICENSE`).

### Sky occlusion (`sky_occlusion.hpp`, `sky_occlusion*.hlsl`)
- Sun shadows (trace, outdoors, max settings): one depth atlas 2048x10240, 5 cascades of 2048x2048
  stacked vertically (viewport y 0, 2048, ... 8192), 97/211/245/396/533 draws. Casters project with
  `g_CameraParameter.m_MainViewToProjectionMatrix` (944 byte CB, b0 or b1 depending on the VS); a new
  camera CB per cascade is all that changes. Every camera CB holds the main camera's view matrices
  (`m_InverseViewMatrix` = main view -> world, the wind casters use it). World is y up. Right after
  the cascades: cloud shadow map (3x 256x256, `0xFDA965B0`).
- Detection: depth target taller than wide (vertical strip) + square viewport of its width; the
  cascade index is viewport y / width. At the first draw of each cascade its camera CB is copied
  (944 bytes) into the mod's buffer, nothing else happens during the shadow pass.
- Behind the AO main pass (main camera at b0, AO constants at b1), when the cascades are complete:
  `sky_occlusion_build` (main view and each cascade's clip -> camera relative sky space; cascade
  inverse: its affine `m_MainViewToProjectionMatrix`; placement of two 2048x2048 r32_uint height
  maps, near +-128 m, far = range + 8 m, texel snapped; height +-max(100 m, far extent)),
  `sky_occlusion_scatter` (every atlas texel is the first surface the sun hits, reprojected with
  InterlockedMax into both maps; skips cleared depth and the near plane where pancaked casters
  sit; the fine near cascades are read in blocks about one near map texel wide, one write per
  block), `sky_occlusion_downsample` (6 max mips per map), `sky_occlusion` (half res, per pixel
  horizon search, 8 directions x 6 steps from 1 m to the range, cos weighted 1 - sin^2; a step
  reads the near map while inside it, else the far map, at the mip whose texel is about an eighth
  of its distance). Multiplied into the AO in the full res temporal pass (t23, half res, skipped
  when unbound).
- Button "Log Shadow Cascades" (Advanced): the sky data is copied to a staging buffer at the next
  sky pass and read 3 frames later: the log lists each cascade's width and the distance of its near plane center from the camera, which
  shows the game's shadow distance (the useful limit of the range).
- History: the first version replayed every cascade draw into the height map (natively, own
  targets and states). It worked, but cost 30-40 fps on a 7900 XTX (1500 extra DX11 draws plus
  state save/restore); the cascades contain different objects each (only ~40 % of cascade 1's
  draws are also in cascade 5), so replaying one cascade wasn't an option. The scatter version
  with one full res map cost 6-12 fps; then came the block scatter, half res and the two maps.
- Camera CB slot: read from each VS's DXBC reflection (RDEF, binding `g_CameraParameter`) at
  `init_pipeline`, keyed by the native `ID3D11VertexShader*`. Matching the buffer by its 944 byte
  struct size failed in game (the D3D11 buffer is larger). The first match is logged with slot and
  real size.
- Verified in game with the replay version (open world, dungeons, all times of day): camera CB at
  b0, 1024 bytes; the result looked right, so y up and the view signs hold. The scatter version
  (copy from the game's dynamic CB, cascade inverse) looks the same in game. No effect where the game draws no casters into the
  cascades (caves, dense forests without open sky; the atlas is still bound, only the cloud shadow
  draw happens). Current version (block scatter, half res, two maps) verified in game: looks
  right, costs about 10 fps at 1024 m range (128 -> 118 fps, 3440x1440, 7900 XTX).
- Cascade log (max shadow settings), width / near plane center distance per cascade: one zone
  41/11, 86/30, 160/59, 307/114, 578/222 m (shadows reach about 500 m), another zone
  96/29, 289/98, 910/309, 2152/761, 4563/1658 m (several km). The shadow distance is set per
  zone; the range max stays at 1024 m (beyond that a hill sits a few degrees above the horizon
  and barely occludes, and the far map texel would grow past 1 m). The cascades are fitted to
  the view frustum, so they cover little behind the camera.
- Works with the Dalamud plugin BetterShadows at a higher shadow resolution than the game menu
  allows (tested in game). Nothing assumes 2048: detection, scatter and blocks follow the atlas
  size. Doubled shadow resolution made no visible fps difference (the horizon search
  dominates, not the scatter). Changed cascade splits are untested,
  but everything is read from the cascade cameras.
- AO Debug View: drawn in the tone map pass (t10) and again in the grading pass when that runs;
  the game skips grading in some zones, the debug view used to be missing there.

### Bloom
- Game chain (3440x1440): adaptation `0x7F65DAF2` -> bright pass `0xD31DE90F` (half res in,
  quarter res out, sqrt encoded) -> blur `0xBF06786C` / `0xB0CE42B9` / `0x5E42F039` x2 ->
  merge `0x1E38C801` -> `0x5A8C9B6B` -> composite `0x749A1AA3` -> tone map.
- Bright pass: threshold lift + soft knee (0 / 0 = vanilla). A knee can make single bright
  points drop out of the bloom; that is expected.
- **Pyramid** (`bloom.hpp`, `bloom_*.hlsl`): compute passes behind the bright pass (`on_drawn`),
  6 levels, 13 tap down, tent up, blended by scatter 0.4-0.7 (Bloom Radius 0-200 %). Works in the
  game's sqrt encoded space on purpose. The merge samples it at PS t20 with a 9.18x gain: the
  game's `0x5E42F039` weights sum to 3.03 and it runs twice. The result is unbound after the merge.

### Lighting (`Lighting (Experimental)`)
- `diffuse_brdf.hlsli`: Lambert / EON / Proxima (Callisto) / Hammon / Debug. Hammon's rough term
  is capped at 2x (`1 + 0.5 / max(N.H, 0.5)`); back facing normals fade to vanilla.
- `screen_space_shadows.hlsli`: contact shadows (own implementation). Sun: squared like the game's
  shadow. Point lights: optional, with a Debug mask mode (white = lit).
- **Sun shaders**, hand ported (all bind G-buffer 1/2 at t4/t5): `SunLightMain_0x9DC59665` (3 fake
  specular lights), `0xEEB01C17` (2), `SunLightFakeSpecular_0xEFF706B6` (1), `SunLight_0xABA675C4`
  (semi transparent), underwater `0x5FA9D33C`, `0x0E4B9506`, `0x71EEC21F`, `0x6A2EEAD2`.
  The fake specular lights share `sun_fake_specular.hlsli` (`SUN_FAKE_SPECULAR_COUNT`).
- **Generated wrappers** (`point_lights/`, `point_lights.hpp`, `scripts/generate_point_lights.py`):
  - `Light_*.hlsl`: 1573 light pre-pass lights (point/spot/plane). The original becomes
    `LightMain()`, `main()` scales by `PointLightBrdfScale` and the contact shadows. Replaced only
    while a BRDF other than Lambert or point light contact shadows are on (`OnPointLightReplace`).
    Material G-buffers are captured at the sun draw and pushed to t20/t21.
  - `Sun_*.hlsl`: 7 sun variants without the directional shadow map (fake specular or underwater),
    always replaced.
  - 6 more "sun" variants only draw the fake specular lights (no `m_DiffuseColor`); not replaced,
    they only capture the G-buffers (`kSuns` entries with empty code).
- Coverage check (Nov 2026 dump, 1710 pixel shaders with `g_LightParam`): every light shader is
  replaced. The 116 others aren't lights: 104 local light shadow masks (`g_OmniShadowParam`, write
  o0.x only), 8 sun shadow masks (`g_DirectionalShadowParameter`, `g_SamplerShadow`, o0.x only), 4
  occlusion volume masks (box/plane clip, `g_SamplerOcclusion` or constant 1). Forward lit shaders
  (`g_PS_ModelLightParameters`: ambient + 1 directional + 4 point lights in a CB, 264 shaders) light
  in the material pass without G-buffers; not covered, a different approach.
- **asm translation** (`scripts/asm_to_hlsl.py`): 3Dmigoto fails on about half of the light
  shaders. This script turns the DevKit's fxc disassembly into HLSL with 3Dmigoto style names
  (raw float4 registers, asint/asuint for integer ops, cbuffer structs from the reflection header).
  Literals carry 6 decimals (disassembly text). Validated in game: Lambert + contact strength 0
  must look identical with point light contact shadows on and off.

- **AO masks** (`ao_masks/`, Dec 2026): 59 light pre-pass masks read the AO too (57 lamp shadow masks
  with `g_OmniShadowParam`, 2 occlusion volume masks; one output o0.x): mask = min(lerp(1, AO.x, k),
  shadow). With the sky occlusion, x holds the sky term, so lamps with shadows got darker under
  cover, and near the distance where the game switches a lamp from the unshadowed light to the
  shadowed one (mask + 0xAB9227D4 etc.) the brightness jumped back and forth: flicker on the ground
  (Tom, Ul'dah at night, Dec 2026). Replaced while the sky occlusion is on, reading y like the
  generated lights. 0x42CB8C43 (writes 0 with no color writes) is the stencil marker before the
  lamps' masks and lights; skipping it in the DevKit turns those lights off.

### Reactive pupils (`pupils.hpp`, `irises/`, Dec 2026)
- The iris shaders remap the iris texture radially: distance from the iris center normalized to 1
  at the edge (`m_IrisParam[eye].xy` and `g_MaterialParameter[12].w`, the iris radius), then raised
  to `m_IrisParam[eye].z` (eye index from COLOR.y). The edge stays, a larger exponent widens the
  pupil (tested 0.6 to 1.6: fine for every race, iris size and slit pupils). Vanilla never changes
  it (emotes, light). `.xy` scales the whole iris instead.
- 56 variants (Dec 2026 dump): every pixel shader reading `m_IrisParam` with a dynamic index and no
  `g_SamplerLightDiffuse` (24 G-buffer with 5 outputs, 32 forward with 1). The 8 composite variants
  after the lighting use the remapped coordinates only for masks, no visible change, not replaced.
  Generated from the disassembly (`generate_from_asm.py` + `asm_to_hlsl.py`), replaced only while
  the feature is on.
- Brightness source: the game's eye adaptation. Luminance chain 0xD3925C06 (64x64, harmonic mean of
  1 / (L + 0.1)) -> 0xC89A4238 (16, 4) -> 0xCC67540A (1x1) -> 0xB5910EBC (1x1, cAdaptLumParam:
  exposure = key / adapted luminance, clamped; ping-pong between two targets; VFX read it as
  g_ToneMapSampler). The tone map itself uses a CPU constant (cCommonTexParam.y, from a readback),
  and the post-process constant buffers are a shared pool remapped per pass, so the mod reads the
  1x1 target back itself (staging ring, 3 frames late, no stall).
- Mapping: scale = clamp((exposure / 2)^strength, 0.6, 1.6) (strength 0..1, default 0.5). Measured
  exposure (Advanced shows it live): bright daylight 1.0 (Limsa day, Garlemald at any time), Gate of
  Nald 1.39 day / 2.69 night, Tuliyollal 1.86 / 3.3, Ultima Thule 2.0, taverns and houses 3.0 (the
  character editor too), Tuliyollal tavern 5.0 at night, Ul'dah streets 3.0 at noon / 3.9 at night.
  The game clamps the exposure per zone, so the range is narrow (about 1 to 5) and some zones never
  change; within a zone day and night work.

### After a game patch
0. `python compare_hashes.py <dump folder> [trace.log ...]`: which hooked shaders still exist in the
   dump and how often each is bound in the traces (named shaders one per line, the generated light
   wrappers as a count). `python parse_trace.py <reshade.log> <folder>` writes each traced frame as
   one line per draw/dispatch (shaders, render targets, SRVs, UAVs, viewport) to grep a pass's
   inputs and outputs. Both were used for the Dawntrail benchmark port (`../ffxivbenchmark`).
1. DevKit: dump all shaders. Disassemble every `.cso` to `.asm` (fxc `/dumpbin`), then decompile the
   ones that work with 3Dmigoto (`cmd_Decompiler.exe -D *.cso`). The full `.asm` set is the
   reference: check every hand ported game shader against it instruction by instruction (3Dmigoto
   can be silently wrong, see the VFX note in the open list).
2. `python asm_to_hlsl.py <asm folder> <out folder> g_LightParam`
3. `python generate_point_lights.py <decompiled folder> <translated folder>`
   `python generate_from_asm.py <asm folder>` (iris shaders and AO masks, straight from the disassembly)
4. Check the hand ported shaders' hashes (sun, tone map, bloom, AO) against the new dump.

### Sky occlusion: normals and AO radius (after 1.4.0)
Idea from the review plus Tom's point that it shouldn't be layered over the AO. The horizon search
runs in slices (4, Performance 2; opposite directions paired), each integrated around the G-buffer
normal (t21, world xyz + 0.5; sky space x = x, y = -z, up = y) with the GTAO slice integral
(`SliceArc`, zenith as the slice axis) and divided by the same slice without occluders: an up
normal gives exactly the old 1 - sin^2 average; a wall facing open ground stays 1. Samples whose
3D distance (horizontal distance, height difference) is inside the AO's effect radius are skipped:
`AoEffectRadius` in ao_full_common.hlsli (shared with GT-VBAO and CORTAO), for CORTAO also its on
screen limit. Verified in game (looks right). Quality 4 vs 8 directions: no fps difference and no
visible difference on a 7900 XTX at 3440x1440 (the search is cheap there; cost sits elsewhere). This stays the GT-VBAO path; CORTAO got the
merged version below.

### Sky occlusion in CORTAO's ray bitmask ("Variante B", Dec 2026)
Design reviewed by Gemini (one round), all points checked against the code before building:
- Order: `sky_occlusion::OnAoMainPassDrawn` now runs before `ao_full::OnMainPassDrawn` (both modes;
  sized from the G-buffer normals). GT-VBAO: `sky_occlusion` (r8 visibility, multiplied in by the
  temporal pass, as before). CORTAO: `sky_occlusion_horizons` writes half res r32g32_uint, per texel
  8 azimuths x 8 bit sine of the highest occluder (`SkyHorizon`); azimuths rotated by
  `SkyAzimuthOffset` per texel and frame (no compass rose around pillars). Shared search in
  `sky_occlusion_search.hlsli` (AO radius skip kept: the height map is 2.5D, bridges/branches/awnings
  would become walls; the screen space sees under them).
- `ao_cortao_main.hlsli` `SkyOcclusion` in `cortao_writeResult`, horizons at t28, sky data at t29:
  for every ray not set in `rayBits`: tangent -> view `mul(ray, tangentSpaceTransform)` (CORTAO's
  `cortao_mul(a, b)` is `mul(b, a)`, the basis is in the rows), view -> world
  `mul(view, (float3x3)m_ViewMatrix)` (CORTAO view space = m_ViewMatrix space, see CortaoViewNormal),
  sky azimuth `atan2(-world.z, world.x)`, elevation sine `world.y`; set the bit if below the
  interpolated horizon. Only rays with world.y > 0 (below is ground bounce in the game's ambient).
- CORTAO's rays have fixed elevations (r = sqrt((i + 0.5) / 16); on flat ground the flattest is 10.2
  degrees): the tested ray is moved within its own ring, r^2 from i/16 to (i + 1)/16 with one random
  value per pixel and frame, which makes the occluded share on flat ground exactly sin^2 of the
  horizon on average and removes the static rings.
- Half res texel: of the two texels per axis towards the pixel the one with the closest linear
  depth (packed mip 0), no halos at silhouettes. Strength and the far map edge fade blend the
  scalar result (`lerp(occlusion, combined, strength * fade)`), the bits stay binary.
- Bent normal: not output by the mod; if ever needed, resolve it from `rayBits | skyBits`.
- Verified in game (Dec 2026, 7900 XTX, 3440x1440, range 1024 m): builds with fxc, looks right
  (gullies and the mountain flanks get the sky occlusion, flat sand stays open, no halos at the
  characters), clean log. Cost about the same as the multiplied version, maybe 2-5 fps less.
- Slope Compensation default 3.0 -> 1.0 (Tom's screenshots, sky occlusion ruled out): the enlarged
  discs of surfaces seen at a grazing angle (alpha tested foliage with scattered normals, ledge tops
  and ground in front of a wall) closed all 16 rays: distant bushes black, a wall below a coping
  ledge black. 1.0 is close to GT-VBAO.

### Sky occlusion vs. lights, and downward normals (Dec 2026, B01scout's feedback)
- Trace: the game's AO output (temporal pass u7, layout `(ao, ao, history weight, 0)` per
  0x595895C7's `store_uav_typed u7.xyzw, r2.xxyz`) is read at t1 (`g_SamplerOcclusion`, `.x`) by
  932 of the light pre-pass shaders (they lerp the light by it) and by the material shaders
  (`g_AmbientParam`, ambient). With the sky occlusion multiplied in, lamps got darkened too.
- Now: ao_a/ao_b are r16g16 (x with CORTAO's sky bits, y screen space only), the denoiser and the
  temporal pass carry both, the result is `(AO with sky, AO without sky, weight, 0)`. The generated
  light shaders read `.y` (generate_point_lights.py FixDecompile); without the mod's AO `.y` is the
  game's `.x`. Lights are replaced while the sky occlusion is on (OnPointLightReplace).
- Downward normals: rays below the horizontal get the flat ground's sky occlusion here
  (mean sin^2 of the 8 horizons): CORTAO adds it as an expected value per open downward ray
  (not stochastic bits: a `frac(jitter + ray * 0.618)` stratification was phase locked to
  CORTAO_GOLDEN_ANGLE, 0.382 = 1 - 0.618, and moved all of a wall's downward rays as one block,
  ~17x the variance), GT-VBAO lerps sky/ground visibility by the cosine weighted upper share
  (1 + n.z) / 2.
- Verified in game (Dec 2026): builds, ceilings under cover slightly darker (no longer glowing),
  lamps in caves keep their light.

### Implementation review by Gemini (Dec 2026, after 1.5.4)
All findings checked against the code and fixed: the golden angle phase lock above; the half res
texel choice (`base = pixel >> 1`: the own texel first, it wins depth ties; `(pixel - 1) >> 1` made
even pixels take the texel 2 px up-left on flat surfaces); `ApplyAoModeSettings` via
`on_change_value` and the preset callback of `settings::Use` (on_change runs before the setting's
Write and not on a slider reset); lights replaced only for the sky occlusion return right after
LightMain, PointLightBrdfScale returns 1 for Lambert (t20/t21 aren't pushed then). Checked clean by
the review: transforms and axes, ring jitter, GT-VBAO ground share, the .y rewrite, resource order.
The six shadowless fake specular suns don't read the AO (dumps).

### AO settings per mode (Dec 2026)
Mode specific AO sliders are hidden (not greyed) for the other modes, except Resolution: it stays
(greyed, tooltip says why) with CORTAO so the sliders below don't jump when switching. Quality, Strength, Radius,
Sky Occlusion (+ Range, Quality) exist once per mode (`AoModeSetting` in addon.cpp, values in
`ao_gtvbao_values` / `ao_cortao_values`); `ApplyAoModeSettings` copies the active mode's values into
shader_injection after load, on preset changes, on every change/reset and once per frame. CORTAO keeps the old keys,
GT-VBAO's end in "GTVBAO" (default Quality Medium). Sky occlusion is a switch (`AOSkyOcclusionOn`)
plus a strength (`AOSkyOcclusionStrength`, default 30), new keys (the old `AOSkyOcclusion` is
dropped). Debug options are separate switches; `ApplyDerivedSettings` combines them into the shader
encoding (Diffuse BRDF 4 = lights off, point light contact shadows 2 = mask). Toggle dependent sliders (motion blur, contact
shadows) stay greyed out, so their options remain discoverable.

### Film grain after the upscaler (Dec 2026, B01scout)
Trace: tone map 0x85E777EF -> 0xF8F57F0A -> LUT 0x1F264D17 -> copies of image/depth/velocity -> DLSS
(compute 0xCFE32FFF) -> scene copy 0x6CFFD968 into the back buffer. The grain was in the tone map, so
DLSS accumulated it (ghosting, "1:1 fps" look), FSR1 scaled it up. Now `ApplyGrainIntermediate`
(common.hlsli: InvertIntermediatePass -> ApplyGrain -> RenderIntermediatePass, same scale as before)
runs behind the scene copy: `film_grain.ps_5_0.hlsl` on a copy of the image, or in ReShade Before
UI's encode pass (after the effects). `ScenePasses` / `OnSceneToBackBufferDrawn` in addon.cpp hold
both; the ReShade passes are set up on first use.
Sharpening (Dec 2026): AMD FidelityFX RCAS (MIT, ffx_fsr1.h FsrRcasF, license in rcas.hlsli),
`SharpenIntermediate` in the decode pass (ReShade Before UI) or `scene_finish.ps_5_0.hlsl` (with the
grain). The limiters work relative to the peak in the image's 2.2 encoding (HDR goes above 1); the
lobe is applied to the unchanged values. Order after the upscaler: RCAS -> (motion blur, planned to
move here from the tone map) -> ReShade effects -> film grain -> UI. Not Lilium's RCAS (needs her
permission; Tom decided against it).

### Render resolution drops after switching the upscaler (Dec 2026, open, not fixed)
Only with the mod, only after switching the game's upscaler DLSS -> FSR1 -> DLSS and a loading
screen; the game's dynamic resolution option was off. OptiScaler's log showed the input resolution
stepping down ~0.6% every 0.5 s (3440x1440 -> 3246x1359, then settling at 3289x1377), the ReShade
trace confirms smaller viewports (3332x1395, 2902x1215). Likely the game uses the DLSS min/max
render size range (GetOptimalSettings) for its own load control after re-querying it on the switch,
and the mod's GPU time pushes it over the budget (60 fps with forced VSync). Not proven. Workaround:
OptiScaler's DRS min/max overrides (Compatibility); game restart. Documented in the README.

### Cutscene letterbox
Trace (cutscene, 3440x1440, vignette off): the scene is rendered and copied into the back buffer
at full width (`0x6CFFD968`), then both bars are one `draw_indexed(12)` (2 quads) of the generic
sprite shader `0xF902BB07` (vs `0xFF7197B3`) into the back buffer, before the UI. The same shader
draws elsewhere offscreen (576x960, `draw(3)`). `OnDrawIndexedLetterbox` skips exactly that draw
(12 indices, back buffer, pixel shader hash). Verified in game (several cutscenes, menus, with and
without DLSS).

### Code review by Gemini (Dec 2026), verified against the code
Fixed: the sun `0x7C37C5A0` (no fake specular, not underwater, +m_Direction, never reads
m_Position) was a point light; the generator now classifies plain shadowless suns by that and
removes stale files by name. Stale cascade cameras (rows c22-c24 zeroed for uncaptured cascades),
depth-only atlas, one atlas per frame, negative viewport y; far map at least the near map plus an
edge fade; height maps allocated in OnPresent while enabled; AO history_valid (unbound t24 when
not valid); edge pack NaN at center_z 0; ReShade-before-UI back buffer check, runtime list copied
out of the lock, callback GetResourceViewInfo; swapchain cleanup guarded and reused on failure;
sincos register aliasing in asm_to_hlsl.py; generator stops on an unknown G-buffer 1 slot.
Follow-up review of the fixes: no runtime bugs; two script fixes accepted: sincos computes both
results into scoped temporaries when an output aliases the source register (the sort fix failed
when both outputs share it; 2 non-light shaders in the dump have aliased sincos), and SUN_DIRECTION
uses a lookbehind so m_Direction as the first dot() argument matches too. Output unchanged.
Rejected, with reason:
- "r24g8/r32g8 atlases map to depth-stencil formats": `format_to_default_typed` already maps
  r24_g8 -> r24_unorm_x8_uint and r32_g8 -> r32_float_x8_uint; only r16 needs the special case.
- "require viewport.x == 0 and y a multiple of the width": the game's viewports carry a half pixel
  offset (0.5, 2048.5, ...), that would disable the feature.
- "row 3 of the cascade matrix must be (0,0,0,1)": unverified in game, risk of losing the feature.
- Scatter lane utilization: doubling the shadow resolution cost no fps, the horizon search dominates.
- Sky occlusion loaded 9x in the temporal neighborhood: needed for the variance clamp, cached.
- Parenthesizing negations in asm_to_hlsl.py: the generator's direction regexes rely on
  `-g_LightParam.m_Direction`; the change turned 108 point lights into suns.
Open, not changed:
- destroy_resource on loader threads racing the render thread (ao_full game_outputs, sky atlas):
  not observed; a lock in OnPushDescriptors (about 60k calls per frame) costs more than it saves.
- Wrapped suns with fake specular scale o1 (incl. the rim lights) by the sun contact shadows.
- Ideas: normal-aware sky occlusion, depth-aware upsample of the half res result, fewer jittered
  directions per frame (temporal accumulation).
- Answered in game: with the game's vignette option off `0x712EB335` is skipped (ReShade Before UI
  fell back to after the UI). Now hooked on the scene copies `0x6CFFD968` / `0xB0CE42B9` (each
  draws into the back buffer exactly once per frame in all six traces) and `0x712EB335`, first one
  into the back buffer per frame wins (`reshade_rendered_before_ui`, reset at present). Effects now
  run before the vignette. Verified in game: DLSS on/off x vignette on/off.

## Open list

- **Render ReShade before UI** (tester request, replaces Gaolbreak/REST for that purpose): in and
  verified in game (Dec 2026). Setting "ReShade Before UI" (Effects), `OnVignetteCompositeDrawn` on
  `0x712EB335` calls `render_effects` on the back buffer clone (same as the Endfield mod; ReShade
  then skips its own pass at present). Traces (main menu, character select, outside and housing
  with DLSS via OptiScaler, both again with DLSS off and TAA): the back buffer always gets exactly
  this order: scene copy (`0x6CFFD968` with DLSS, `0xB0CE42B9` without; both shaders are also used
  elsewhere in the frame), then the vignette composite `0x712EB335` (once per frame, after the
  vignette mask `0xCDC56365`), then the UI (`0xE66DAE4E` and others). DLSS/OptiScaler runs before
  that (copies to its own resources, cs `0xCFE32FFF`), so the effects see the final full res image.
  Encoding (Dec 2026, B01scout's HDR analysis: 116 instead of 459 nits peak, 0.06 instead of 0 black):
  until the final pass the back buffer holds the game's image 2.2 encoded, 1 = UI white
  (RENODX_INTERMEDIATE_ENCODING); effects expect the swap chain's encoding. The effects now run
  between `reshade_before_ui_decode` and `_encode` (fullscreen RenderPass with state restore,
  reading a scratch copy of the back buffer clone; scRGB or PQ BT.2020 by
  RENODX_SWAP_CHAIN_OUTPUT_PRESET). If the decode pass fails, ReShade renders at present.
  The effects must render on the swap chain's current back buffer: ReShade's `render_effects` uses
  the default permutation only for that resource (runtime.cpp: any other target, even in the same
  format, gets a permutation with color space `unknown`), and effects whose uniforms/techniques
  depend on BUFFER_COLOR_SPACE (Lilium) fail there ("effect permutation defines different uniform
  variables"). scRGB: the game draws into the back buffer itself; HDR10: into an FP16 clone, the
  real back buffer (r10g10b10a2) is only written by the proxy at present. So: game image -> scratch
  -> decode into the back buffer -> effects -> back buffer -> effects_copy -> encode into the game
  image (scratch doubles as effects_copy when the formats match).
  Verified in game (Dec 2026): HDR10 and scRGB, Lilium's HDR analysis compiles and matches on/off
  (HDR10: 939 vs 965 nits peak, 3.05 vs 3.08 avg), UI correct, resolution change works.
- **Fog** (idea from the Endfield mod, MIT): hue preserving fog (find the fog shader).
- **VFX color clamp: tried and dropped (Dec 2026).** VFX particle shaders (about 2000 in the dump,
  `g_PS_InstanceExtraParameters` with BlendStateType, e.g. the Black Mage fire orbs `0xA6445174`,
  `0xAFEEED16`, `0xD7CC9D75`) clamp their premultiplied color per channel (`mov_sat` / `mul_sat`)
  before blending into the FP16 scene target. Unclamped, the colors are authored far above 1 and
  many effects use screen-style blending (`src + dst * (1 - src)`): above 1 the destination factor
  turns negative and the brightest core goes black. A hue preserving limit at 1 (max channel) looked
  identical to vanilla in game, so not worth patching 2000 shaders. Follow-up DevKit test: the clamp
  only cuts small parts (cores, trails); `g_PS_InstanceExtraParameters.BlendStateType` > 0 marks the
  soft glow quads, but unclamping only those (x2) shifted the orbs to blue white (the destination
  factor goes negative, screen-style blending), so BlendStateType > 0 is not "purely additive". The
  only way left would be reading the bound blend state per draw in the addon plus patching all
  variants (e.g. DirectXShaderPatcher); not worth it for what the clamp actually cuts. 3Dmigoto traps found on the way:
  `cb[0].yyyz` (CalculateColor for rgb, CalculateAlpha for a) was decompiled as CalculateColor for
  all four channels (alpha ignored, whole particle quads visible), and input masks narrower than
  float4 (TEXCOORD1 .xy) came out as float4. Compare every instruction against the .asm before
  trusting a decompiled game shader.
- **Motion blur after the upscaler: decided against for now (Dec 2026).** It runs in the tone map
  (`Tonemap_0x85E777EF`, `ApplyMotionBlur` on scene linear HDR), so before DLSS, which accumulates
  the blurred image. Tested with DLSS and FSR1 (fast camera turns, hair, grass, railings): no
  visible streaks or flicker, so it stays. Moving it would mean output resolution (about 2.25x the
  pixels with DLSS Quality, roughly 1 to 3 fps, not measured), velocity and depth read upscaled from
  render resolution (less exact edges), and display linear instead of scene linear input. Revisit
  only if someone reports smearing with DLSS. Order would then be: RCAS, motion blur, ReShade, grain.
- **Settings UI rework** (Tom wants it, he sketches the layout first): tabs instead of one long list
  (e.g. Image: tone mapping, grading, output / Effects / AO + Lighting / Info), a search field, an
  info page (GPU, driver, mod and ReShade versions, credits, links). Inspired by the look of the
  Endfield Enhancer menu (code not public, built from scratch with ImGui). Presets, Simple/Advanced,
  Reset and the per-setting reset buttons must keep working.
- **Bent normals + specular occlusion (one project, planned after the February 2027 expansion,
  together with regenerating the light shaders)**: only do both together. No texture changes: the
  bent normal comes from CORTAO's bitmask (`rayBits | skyBits` in `ao_cortao_main.hlsli`, view
  space), passed on in the spare channels of the AO result (r8g8b8a8, the game reads only .x). The
  consumers are the material shaders: ambient is an L1 SH per object (`g_AmbientParam.param.sh`,
  `saturate(dot(float4(normal, 1), sh.param[i]))`) plus cubemap reflections
  (`g_SamplerReflectionArray`, `envLocationIndex`); 999 pixel shaders read both `g_AmbientParam` and
  the AO (`g_SamplerOcclusion`, e.g. 0x00CC1862 in the Nov 2026 dump). Per object SH means no
  post-hoc correction in the AO pass: the shaders must be generated (like the light shaders,
  `asm_to_hlsl.py`): bent normal in the SH dot, specular occlusion from the bent normal and the
  open cone (bit count) against the reflection vector. Cost: ~1000 more shaders in the addon,
  regenerated after patches.
- **Sky occlusion**: in and verified (see Architecture); defaults strength 0 (off), range
  256 m; open: interiors with sun cascades. FFXIV shadow facts (BetterShadows, facts
  only): cascaded sun shadows, up to 5 split distances with blending, 512-4096 resolution, depth
  formats, texture groups Global (4), Near (5), Far (20, probably local lights), Distance (5).
- **Parallax (parked, too big)**: ~1630 bg material variants (528 decompiled, 1104 asm only, all
  with the same POM: height in NormalMap .z, scale `g_MaterialParameter[14].w`, linear march with
  `8 + 42 * (1 - N.V)^2` steps divided by (mip + 1), one linear refinement, only below mip 3.5,
  faded from mip 0.5). Improvable (steps, binary refinement, distance, strength) only with a
  generator over all variants; not worth the addon size and the risk.
  Tried and dropped (Dec 2026): a recipe for the separate DirectXShaderPatcher addon
  (github.com/Izueh/DirectXShaderPatcher, runtime DXBC patching, MIT), removed again in git history
  (commit 40c9a08f has the working version). It swapped constants only: `mad r, r, l(42), l(8)`
  (steps), `lt r, mip, l(3.5)` (cutoff), `add r, mip, l(1, -0.5)` (step divisor; layouts zw, yz, xy),
  `mul r, r, l(1/3)` and `mad r, -r, l(2/3), l(3)` (fade range); exactly one of each per POM layer
  in all 1104 asm variants. Pitfalls: the fade is an unclamped smoothstep of t = (mip - 0.5) / 3, so
  only its range may change, not its start; DXP 0.11.1 emits float env variables in
  `immediates_f32` as 64-bit integers, so values must be literals. Result with 16/64 steps and cutoff
  4.5: works, but the gain is minimal; the POM quality is limited by the height data itself.
- **GI** (bitmask GI after CORTGI, full MIT notice kept) and **SSR** (AMD SSSR, MIT).
- **Menu tabs** like the Endfield mod, once more features land.
- Smaller: POM, AO stability, Godot SSCS (waits for a confirmed MIT merge).
