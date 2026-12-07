# Changelog – RenoDX Final Fantasy XIV (modernize)

Each release takes its notes from the section matching its tag (`ffxiv-v1.0.0` -> `## 1.0.0`).
Before a release, `## Unreleased` is renamed to the version.

## Unreleased

### Added
- **Lower Gray** and **Upper Gray** (Color Grading): two handles on the tone curve, like a
  curves tool. They move the brightness of the lower midtones (around 25% of the signal) and the
  upper midtones (around 75%) by up to one stop each; 50 = vanilla. Lower Gray down + Upper Gray up
  gives more contrast, the reverse less. Black and bright HDR highlights stay, hue and saturation
  are kept.
- **Red / Orange / Yellow / Green / Cyan / Blue / Purple Saturation** (Color Grading):
  saturation per color family, on top of Saturation; 50 = like the other colors. Neighbouring colors
  blend smoothly.
- **Auto Exposure** (Color Grading, test): strength of the game's eye adaptation, 100% = vanilla.
  Advanced mode shows a live readout of the exposure values below it. **Auto Exposure Min / Max**
  limit how far it dims and brightens.
- **Dynamic Contrast** + **Dynamic Contrast Target** (Color Grading): measures the scene's
  contrast every frame and steers it towards a target, so washed out and harsh zones need less
  per-zone tweaking. HDR friendly (in stops before the tone mapper, black and highlights kept).
  **Dynamic Contrast Highlights** (50%) limits how much it changes the brighter half.
- **Gamut Expansion** (Color Grading): extra chroma for strongly saturated colors only.
- **Tone mappers RenoDRT and Neutral** (DICE: unchanged up to the game's white, highlights rolled
  off to the peak). The mod's grading sliders now work with every tone mapper except Vanilla.

### Fixed
- PsychoV: Shadows or Contrast near 0 gave speckled, blotchy shadows (PsychoV returns invalid
  values there and the clipped color showed through). The lower half of both sliders now maps to
  PsychoV's working range (0 = half as strong instead of zero).

## 1.7.0

### Added
- **Reactive Pupils** (new Characters section): pupils narrow in bright light and widen in the
  dark, following the game's eye adaptation (vanilla pupils never change). Works with every race,
  iris size and pupil shape. With strength slider; on by default.

### Fixed
- **Sky Occlusion**: lamps with their own shadows (e.g. Ul'dah at night) no longer flicker on the
  ground as you walk up to them, and the sky occlusion no longer darkens their light. Their shadow
  masks multiplied in the AO including the sky term, which is meant for the ambient light only.
- **AO, bloom pyramid and sky occlusion** no longer stop working when another tool creates and
  destroys extra D3D11 devices after the game's own (seen with OptiScaler in the Dawntrail benchmark;
  the game itself isn't affected so far). Their compute passes stay on the game's device.

## 1.6.0

### Added
- **Sharpening** (Effects): AMD FidelityFX RCAS after the upscaler (DLSS, FSR) and before the film
  grain and the UI, in HDR. Default 0 (off). With ReShade Before UI it runs before the ReShade
  effects. Don't combine it with the upscaler's own sharpening (e.g. OptiScaler).

### Fixed
- **Sky Occlusion with CORTAO**: less noise on walls and ceilings under cover (the light from below is
  now reduced by its exact expected amount instead of random per ray, whose pattern lined up with
  CORTAO's own ray pattern), and on flat surfaces each pixel uses its own horizons again (they could
  come from 2 pixels up-left).
- **AO settings** apply in the same frame as the change, also when resetting a single slider or
  switching presets (they lagged one frame before).
- **Lights** replaced only for the sky occlusion (Diffuse BRDF Lambert, no point light contact
  shadows) skip the work they don't need.
- **Film Grain** is applied after the upscaler (DLSS, FSR) instead of in the tone map: DLSS
  accumulated the grain over frames, so it looked smeared, ghosted and seemed to update only a few
  times per second; with FSR1 it was scaled up and looked coarser. It now always has the output
  resolution and changes every frame. With ReShade Before UI it comes after the ReShade effects.
  (Thanks B01scout.)
- **ReShade Before UI**: the image no longer changes in other places while it is on (some bright
  haze, glow and ground looked darker). The passes behind the upscaler (also film grain and
  sharpening) now restore all of the game's render state afterwards; the game reuses state it
  thinks is still bound.

### Changed
- **Sky Occlusion** is an on/off switch with its own **Sky Occlusion Strength** slider below it
  (default 30; 100 is the full physical amount, too dark in many interiors). Separate per AO mode
  as before. If you had it on, switch it on again once after the update.
- **Debug options** moved out of the regular choices into their own switches (Advanced only):
  *Lights Off (Debug)* below Diffuse BRDF, *Point Light Shadow Mask (Debug)* below Contact
  Shadows: Point Lights (now a plain on/off switch).

## 1.5.4

### Changed
- **Ambient Occlusion menu**: only the settings of the selected mode are shown (Vanilla, GT-VBAO or
  CORTAO) instead of greyed out ones; Smooth Terminator only shows with Proxima.
- **GT-VBAO and CORTAO keep their own values** for Quality, Strength, Radius and the Sky Occlusion
  settings: switching modes brings back each mode's own settings. Your current values stay with
  CORTAO; GT-VBAO starts with the defaults, its Quality now defaults to Medium (Ultra costs a lot more).
- **Menu**: Bloom has its own section; Contact Shadows: Point Lights is shown in Simple mode; the AO
  Debug View comes before the Log Shadow Cascades button.

## 1.5.3

### Fixed
- **Sky Occlusion** no longer darkens lamps: the game's point, spot and area lights also read the
  AO, so the sky occlusion (meant for the ambient light only) dimmed them too, very visibly with
  GT-VBAO at high strength. The lights now get the AO without the sky occlusion. While Sky Occlusion
  is on, the mod's light shaders are always used (with Lambert they look like vanilla).
- **Sky Occlusion**: surfaces facing down (ceilings, undersides of arches) under cover no longer stay
  brighter than everything around them. The light they get from below comes from the ground, which
  only reflects the sky it gets itself, so it is now reduced like the sky over flat ground there.

## 1.5.2

### Fixed
- **ReShade Before UI** with HDR10 output: effects whose settings depend on the color space (e.g.
  Lilium's HDR shaders) failed to compile ("effect permutation defines different uniform
  variables"), and the others got the image in the wrong encoding. The effects now render on the
  swap chain's back buffer, the same as at the end of the frame.

## 1.5.1

### Changed
- **Film Grain** goes up to 200 (twice the previous maximum strength).

### Fixed
- **ReShade Before UI**: the effects got the game's image in its internal encoding (gamma 2.2,
  relative to UI white) instead of the swap chain's (scRGB, or PQ with HDR10 output), so HDR aware
  effects saw wrong brightness (HDR analysis showed about a quarter of the real peak, lifted
  blacks) and presets looked weaker than at the end of the frame. The image is now converted to the
  swap chain's encoding for the effects and back afterwards, limited to the peak brightness like
  the final output.

## 1.5.0

### Changed
- **Sky Occlusion** follows the surface normal: walls, cliffs and pillars are no longer darkened by
  their own building or rock (only the sky in front of a surface counts), and occluders within the
  screen space AO's radius are left to CORTAO / GT-VBAO, so close cover isn't darkened twice.
- **Sky Occlusion with CORTAO** is now part of CORTAO itself instead of a second layer on top: each of
  CORTAO's rays the screen space leaves open is tested against the horizons of the height maps, so
  both share one result (nothing counted twice), low horizons count down to the horizontal, and the
  AO's denoisers smooth the sky occlusion too. Only the sky above the horizontal is occluded (below
  it the game's ambient is ground bounce). GT-VBAO keeps the previous sky occlusion.
- **Slope Compensation** (CORTAO) defaults to 1.0 (off) instead of 3.0: at 3.0 distant foliage turned
  almost black and walls below ledges much too dark; 1.0 is close to GT-VBAO.

### Added
- **Sky Occlusion Quality** (Advanced): Performance searches less per frame (GT-VBAO: 4 directions
  instead of 8; CORTAO: 4 steps per direction instead of 6); the search rotates every frame and the
  AO's temporal pass averages it.

## 1.4.0

### Added
- **Sky Occlusion** (Ambient Occlusion, default 0 = off): large scale AO. Darkens the
  ambient light under roofs, trees and overhangs, between buildings and below cliffs, also where
  screen space AO can't see the cover (off screen, far away). The game's sun shadow maps are turned
  into two top down height maps (fine near the camera, coarse for the whole range); each pixel looks
  for the horizon around it, at half resolution, and it fades out towards the edge of the range.
  Sky Occlusion Range (Advanced, 8-1024 m, default 256 m) sets how far; the game's shadow distance
  is the useful limit ("Log Shadow Cascades" writes it to reshade.log). Needs full resolution AO
  (CORTAO or GT-VBAO Full). Only works where the game draws sun shadows: no effect in caves and
  some areas without open sky (e.g. dense forests). Its height maps (about 43 MB of VRAM) only
  exist while it is on.
- **ReShade Before UI** (Effects, default off): renders the ReShade effects onto the game image
  before the UI is drawn, after the game's upscaling (DLSS) and before its vignette. Works with the
  game's vignette option on or off. Where no game image is drawn (loading screens) they run at the
  end of the frame as before.
- **Remove Cutscene Letterbox** (Effects, default off): no black bars at the sides of cutscenes on
  displays wider than 16:9, without Dalamud (so it also works right after a game patch).

### Fixed
- AO Debug View showed nothing in areas where the game skips its color grading pass (housing, gpose,
  some open world zones). It is now drawn in the tone map pass, which always runs.
- Two sun variants without shadow map had no diffuse BRDF and no contact shadows: the underwater one
  without fake specular lights (`0x7236DD8D`) wasn't replaced at all, and the plain one
  (`0x7C37C5A0`) was treated as a point light, using a light position it doesn't have; the point
  lights drawn after it also lost their BRDF input.
- Full res AO: after switching it on, a resize or a loading screen the temporal pass could blend in
  stale or undefined history for a few frames.
- Final pass resources: a failed (re)creation could leave destroyed handles behind.

## 1.3.0

### Added
- **Bloom Type: Pyramid** (Effects, default Vanilla): the game's bright pass and merge stay, the two
  blur levels in between are replaced by a six level pyramid (13 tap downsample, tent upsample,
  after Jimenez, Call of Duty: Advanced Warfare). Same strength as the game's bloom, wider and
  smoother glow. Bloom Radius sets how far it spreads.
- **Settings Mode** (Simple / Advanced, top of the menu): Simple shows the main settings only, the
  fine tuning sliders (bloom shape, AO and contact shadow details, white point, LUT, hue shift…)
  appear in Advanced. Hidden sliders keep their values.
- Diffuse BRDF and contact shadows for the sun variants without a directional shadow map (6 more,
  also underwater), wrapped like the point lights.
- Bloom Radius goes up to 200 (Pyramid and Vanilla).

### Fixed
- EON / Proxima / Hammon on point lights: ghostly shapes in the light where the sun runs through a
  variant the mod doesn't replace (e.g. forests at night). The lights read stale G-buffer views
  from an earlier scene; every sun variant now captures them, and they are dropped each frame.
- Point lights: 828 more light variants are covered (diffuse BRDF, contact shadows). 3Dmigoto
  could not decompile them, they are now translated from their disassembly
  (scripts/asm_to_hlsl.py). Before, contact shadows popped in when the camera moved into a light's
  volume (the game switches to a covered variant there), e.g. many lamps in forests at night.
- Hammon BRDF: the 1.2.1 cap of its rough term was off. Below the cap the term fell back towards
  1x instead of staying at 2x, so very rough surfaces lit at low angles were slightly too dark.
- Point lights could read the bloom or motion blur textures as material G-buffers when the sun
  pass had not captured them yet (first frame, some scenes).
- AO Strength 0 left black specks on fully occluded pixels.
- NaN guards: negative HDR values in the bloom bright pass, motion blur on static pixels.
- CORTAO: back facing normals (two sided foliage) could divide by zero in its normal encoding.
- Motion blur no longer reuses last frame's velocity/depth when the game's AO pass doesn't run.

## 1.2.1

### Fixed
- Full res AO (CORTAO, GT-VBAO Full): with the character window open, the character preview's
  depth ended up under the world's AO (a huge dark silhouette over the scene).
- Hammon BRDF: bright and dark streaks on ground and plants, mostly at low sun angles. One of its
  terms grows up to 6x where the normal is almost perpendicular to the half vector, the game's
  detailed normal maps made that jump from pixel to pixel. Now capped at 2x.
- Diffuse BRDF: pixels whose normal faces away from the camera (two sided foliage) fade to the
  vanilla lighting, the view dependent models have no answer for them.

## 1.2.0

### Added
- **Motion blur**: per pixel (camera and objects) from the game's motion vectors, with a shutter
  speed (1/x s, independent of the frame rate) and quality setting. Applied in HDR before the UI.
  Off by default. Needs the game's ambient occlusion enabled (the motion vectors are taken from it).
- **Hue Shift** (Color Grading, default 100 = vanilla look): the game clips every color channel, which turns bright
  saturated lights towards their strongest channels (purple neon becomes pink). 0 keeps the light's
  own color in HDR, 100 takes the vanilla hue, brightness stays HDR either way. Where the clip
  went white the shift fades out, so bright cores keep their color instead of turning grey.

### Fixed
- Film grain showed a diagonal stripe pattern (its noise hash got pixel positions instead of
  texture coordinates, sin() loses precision there, mostly visible on AMD).
- Diffuse BRDF and contact shadows underwater: the game draws the underwater sun with a second
  permutation (0x6A2EEAD2) of the underwater shader, which is now replaced too.
- The sun shader comes in variants with 1, 2 or 3 fake specular lights (character rim lights).
  The two variants with 2 lights (0xEEB01C17, underwater 0x71EEC21F) are now replaced as well,
  and the underwater variant with 3 lights (0x6A2EEAD2) no longer drops lights 2 and 3.

## 1.1.1

### Fixed
- Hammon BRDF used V.H instead of L.V for its facing term, so rough surfaces were too bright
  with light from the side or behind. Hammon is the default, so the default look changes slightly.
- Contact shadows and the material G-buffer capture are added to the other four sun variants
  (semi transparent layer, fake specular, underwater). Underwater contact shadows don't show up
  yet, see known issues.
- Point lights fall back to vanilla if the material G-buffers weren't captured yet.
- SDR display detection (brightness) also works with HDR10 output.
- Contact shadow noise changes every frame, so TAA can smooth it.

### Performance
- No contact shadow ray march for sun pixels that are already in shadow, and no BRDF / contact
  shadow work for unlit point light pixels.

### Other
- Full res AO samples the motion vectors at the pixel center, and small robustness fixes.

### Known issues
- No contact shadows underwater yet (being investigated).

## 1.1.0

### Added
- SDR displays are detected automatically (Windows HDR off, also when toggled while the game runs):
  peak, game and UI brightness are fixed at 80 nits and the output is corrected for the sRGB
  encoding of the Windows compositor, so shadows match vanilla SDR.

## 1.0.1

### Fixed
- Game Brightness had no effect (and UI Brightness scaled the game too) where the game skips its
  color grading pass, e.g. in housing interiors and gpose. Game brightness and film grain are now
  applied in the tone map pass, which always runs.
- Full resolution AO: textures the game stops using as its AO output are no longer redirected
  (guards against rare AO stutter after zone changes when the game reuses pooled textures).

### Performance
- Contact shadows: the step count follows the ray's length on screen (fewer steps for distant
  pixels, mostly helps scenes with many overlapping lights), and the ray is marched directly in
  clip space with a cheaper depth reconstruction.
- Full resolution AO: only the active mode's depth pyramid is allocated (saves ~25 MB at 3440x1440,
  ~45 MB at 4K).

### Other
- Point light shaders are generated by `scripts/generate_point_lights.py`, so they can be
  regenerated from a new shader dump after a game patch.
- Constant buffer struct padded to a multiple of 16 bytes.

## 1.0.0

First release of the modernized FFXIV mod. Install: put `renodx-ffxiv.addon64` next to ReShade
(addon support required) and replace any older `renodx-ffxiv.addon64`.

> **Settings were renamed and reorganized.** Old values are not carried over, check your settings
> after updating.

### Output and tone mapping
- **New output path**: scRGB (default) upgrades the back buffer to FP16 and converts on present,
  after Dalamud has drawn, so plugin windows get the same brightness as the game UI.
  HDR10 (PQ, BT.2020) now uses the swap chain proxy. Changing the output needs a game restart.
- **PsychoV** tone mapper replaces DICE (Vanilla / None / PsychoV).
- **White Point** setting: US Modern (D65) or JPN Modern (D93), applied at the output for game and UI.
- Color grading: **LUT Strength** for the game's grading LUT and filters, **Black Floor Offset** for
  the black lift of the game's color filter (never goes negative). Contrast now uses PsychoV's cone
  response (50 = vanilla). Removed: Blowout, Hue Correction, Gamut Expansion, DICE Shoulder Start.

### Effects
- **Bloom** controls: strength (0 = off), saturation, threshold and knee, in addition to the
  existing radius. Works on the game's own bloom passes.
- **Film Grain**: RenoDX perceptual film grain on the game image only (UI stays clean).

### Lighting and ambient occlusion
- **Full resolution ambient occlusion**: GT-VBAO at full resolution with a depth pyramid, as an
  alternative to the game's half resolution AO.
- **CORTAO** as a third AO option (quality Low/Medium/High/Ultra), with Backface Boost and Slope
  Compensation controls. Default: CORTAO, Full, Ultra.
- **Diffuse BRDF** for the sun and all light pre-pass lights (point, spot, area):
  Lambert (vanilla), EON, Proxima (Callisto Protocol, with Smooth Terminator) and Hammon.
  Default: Hammon.
- **Screen space contact shadows** for the sun and for point, spot and area lights: short shadows
  for details the shadow maps miss (feet, furniture, stones, folds of clothing). Controls for length,
  thickness, strength (default 50) and a separate toggle for point lights.

### Other
- AO temporal filter ported so the new AO paths keep the game's temporal stability.
- "Off" preset also turns off the new AO, BRDF and contact shadow features.

### Known issues
- HDR10 output: Dalamud plugin windows look wrong, use scRGB if you use Dalamud.
- Contact shadows are screen space: objects outside the screen don't cast them.
- Point light contact shadows cost more where many lights overlap; turn off
  "Contact Shadows: Point Lights" if a scene drops too much.

### Credits
CORTAO by Daniel Isheden (MIT). EON BRDF by Portsmouth, Kutz, Hill. Hammon BRDF after Earl Hammon Jr.
Proxima BRDF after Jimenez et al., port by ElSuicio (MIT). GT-VBAO after Therrien et al. and Mirko Salm.
Contact shadows inspired by Bend Studio (Days Gone), own implementation.
Motion blur after McGuire et al. (2012), inspired by ReBlur (4lex4nder), own implementation.
Bloom controls based on work by jann-hann. PsychoV by ShortFuse.
