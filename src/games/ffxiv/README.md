# RenoDX for Final Fantasy XIV

An HDR mod for Final Fantasy XIV (DirectX 11) built on [RenoDX](https://github.com/clshortfuse/renodx).
It replaces the game's SDR output with real HDR and adds modern rendering features: better ambient
occlusion (including large scale sky occlusion), physically based diffuse lighting, contact shadows,
a new bloom, motion blur and more. Everything is set in the ReShade overlay, on the RenoDX tab.

Downloads: [Releases](https://github.com/ELITExTB/renodx/releases) (tags `ffxiv-v*`).
What changed in each version: [CHANGELOG.md](CHANGELOG.md).

## Installation

1. Install [ReShade](https://reshade.me) **with full add-on support** for `ffxiv_dx11.exe`.
2. Put `renodx-ffxiv.addon64` into the game folder next to `ffxiv_dx11.exe` (replace any older
   `renodx-ffxiv.addon64`).
3. Turn on HDR in Windows. On an SDR display (Windows HDR off) the mod detects it and runs at fixed
   80 nits.
4. In the game's graphics settings, turn on **ambient occlusion** (any setting): the mod's AO and
   the motion blur take their inputs from the game's AO passes.
5. Open the ReShade overlay (Home key) and go to the RenoDX tab.

**Settings Mode** at the top switches between *Simple* (the main settings) and *Advanced* (all
fine tuning sliders, marked *Advanced* below). Hidden sliders keep their values. **Reset All** under
Options restores the defaults.

Works with Dalamud (use scRGB output, see below), DLSS through OptiScaler and gpose.

## Features and settings

### Tone mapping

| Setting | Default | What it does |
|---|---|---|
| Tone Mapper | PsychoV | *Vanilla* (the game's own tone mapping), *None* (no tone mapping), *PsychoV* (ShortFuse's HDR tone mapper), *RenoDRT* (RenoDX's standard filmic mapper) or *Neutral* (keeps everything up to the game's white unchanged and only rolls the highlights above it off to the peak, DICE; closest to vanilla). The mod's own grading (Dynamic Contrast, Gamut Expansion, per color Saturation, Lower / Upper Gray) works with all of them except Vanilla; Highlights, Shadows, Contrast and Saturation with PsychoV, RenoDRT and Neutral. |
| Peak Brightness | 1000 nits | Brightest white your display can show. Set it to your display's peak. |
| Game Brightness | 203 nits | Brightness of 100% white in the game image. |
| UI Brightness | 203 nits | Brightness of the UI and HUD (also Dalamud windows with scRGB output). |
| White Point *(Advanced)* | US Modern (D65) | D65, or JPN Modern (D93) for the cooler Japanese TV look. Affects game and UI. |

On an SDR display (Windows HDR off, also when toggled while the game runs) peak, game and UI
brightness are fixed at 80 nits and the output matches vanilla SDR.

### Color grading

| Setting | Default | What it does |
|---|---|---|
| Exposure | 1.00 | Overall exposure. |
| Auto Exposure | 100% | Strength of the game's eye adaptation (100 = vanilla, 0 = off). In Advanced mode a live readout of the exposure values is shown below it (E = the adaptation). |
| Auto Exposure Min / Max | 0 / 10 (off) | Limits for the eye adaptation, in the same units as E (1 = bright daylight, dark interiors 3 – 5). Min keeps the image from dimming too much in bright light, Max keeps dark places from being brightened too much. Min above 1 also brightens daylight: lower Exposure to make up for it. |
| Highlights / Shadows | 50 | Brightens or darkens highlights and shadows (50 = neutral). |
| Contrast | 50 | The tone mapper's contrast (PsychoV: cone response), 50 = neutral. Stacks with Dynamic Contrast and Lower / Upper Gray: keep it at 50 when using those. |
| Dynamic Contrast | 0 | Evens out the contrast between zones: measures the contrast of the current image and adds contrast to flat, washed out scenes or takes some away from harsh ones, slowly (about 1.5 s). 0 = off. Works in HDR before the tone mapper; black and bright highlights are kept. |
| Dynamic Contrast Highlights | 50% | How much Dynamic Contrast changes the brighter half of the image: 100% = as much as the darker half, 0% = only the darker half. |
| Dynamic Contrast Target | 3.0 | The scene contrast it steers towards, in stops (range between the darker 10% and the brighter 10% of the image). Advanced mode shows the live value (F): set the target to what you read in a place that looks right. |
| Gamut Expansion | 0 | Pushes already strong colors further into the display's wide gamut; grays, pastels and skin barely change. Hue is kept. |
| Lower Gray / Upper Gray | 50 | Two handles on the curve, like a curves tool: brightness of the lower midtones (around 25% of the signal) and the upper midtones (around 75%). 50 = vanilla, 0 / 100 = one stop darker / brighter. Lower Gray down + Upper Gray up gives more contrast, the reverse less; both the same way moves the whole midtone range. Black and bright HDR highlights stay. |
| Saturation | 50 | 50 = neutral. |
| Red / Orange / Yellow / Green / Cyan / Blue / Purple Saturation | 50 | Saturation of one color family, on top of Saturation. 50 = like the other colors, 0 = gray, 100 = double. Neighbouring colors blend smoothly. Orange includes skin tones. |
| LUT Strength *(Advanced)* | 100 | Strength of the game's color grading LUT and color filters. |
| Black Floor Offset *(Advanced)* | -0.020 | The game lifts the blacks of darker scenes by about 0.02; -0.02 removes that. Never goes negative. |
| Hue Shift *(Advanced)* | 100 | The game clips each color channel, so bright saturated lights shift hue (purple neon turns pink). 100 keeps that vanilla look, 0 keeps the light's own color. Brightness stays HDR either way. |

### Effects

| Setting | Default | What it does |
|---|---|---|
| Vignette | 100 | Strength of the game's vignette, if it is on in the game options. |
| Sharpening | 0 | AMD FidelityFX RCAS after the upscaler (DLSS / FSR), before the film grain and the UI. 0 = off. Don't combine it with the upscaler's own sharpening (e.g. OptiScaler). |
| Film Grain | 0 | RenoDX perceptual film grain (0–200), on the game image only (UI stays clean), after DLSS / FSR and after ReShade Before UI's effects. |
| Remove Cutscene Letterbox | Off | Removes the black bars at the sides of cutscenes on displays wider than 16:9, without Dalamud (works right after game patches). The shots are framed for 16:9, so the sides can show unfinished scenery. |
| ReShade Before UI | Off | Runs your ReShade effects on the game image before the UI is drawn (after DLSS, works with the game's vignette on or off). Loading screens fall back to the end of the frame. |

### Bloom

| Setting | Default | What it does |
|---|---|---|
| Bloom | 100 | Strength of the game's bloom (0 = off). |
| Bloom Type | Vanilla | *Vanilla*: the game's two blur levels. *Pyramid*: six levels, a wider and smoother glow (after Jimenez, Call of Duty: Advanced Warfare). |
| Bloom Saturation *(Advanced)* | 50 | Color push of the bloom (50 = vanilla). |
| Bloom Threshold Lift *(Advanced)* | 0.00 | Raises the bloom threshold so mid-bright surfaces stop glowing. |
| Bloom Knee *(Advanced)* | 0.00 | Soft transition around the threshold. |
| Bloom Radius *(Advanced)* | 100 | How far the glow spreads (up to 200). |

### Motion blur

Per pixel motion blur (camera and objects) from the game's motion vectors, applied in HDR before
the UI. Needs the game's ambient occlusion turned on.

| Setting | Default | What it does |
|---|---|---|
| Motion Blur | Off | On / off. |
| Shutter Speed *(Advanced)* | 1/60 s | Exposure time; lower = longer streaks. Independent of the frame rate. |
| Quality *(Advanced)* | Medium | Samples per pixel: Low 8, Medium 12, High 16, Ultra 24. |

### Ambient occlusion

Needs the game's ambient occlusion turned on. The menu shows only the settings of the selected mode;
GT-VBAO and CORTAO keep their own values for Quality, Strength, Radius and the Sky Occlusion settings.

| Setting | Default | What it does |
|---|---|---|
| Ambient Occlusion | CORTAO | *Vanilla*: the game's XeGTAO. *GT-VBAO*: visibility bitmask AO, objects have a thickness so light passes behind thin ones (no dark halos). *CORTAO*: screen space ray traced AO against circular occluders (Daniel Isheden), always full resolution. |
| Resolution *(Advanced)* | Full | *Half*: inside the game's passes, like vanilla. *Full*: the mod's own full resolution passes (main, denoise, temporal). Falls back to Half if the game's inputs aren't found. |
| Quality | GT-VBAO Medium, CORTAO Ultra | GT-VBAO: directions x steps (Low 4x4 … Ultra 9x12). CORTAO: occluder samples per pixel (Low 8 … Ultra 24). |
| Strength | 100 | AO strength, 0–200 (with CORTAO, 100 is the physically based result). |
| Radius *(Advanced)* | 80 | Scales the game's AO radius. |
| Thickness *(Advanced)* | 20 | GT-VBAO: assumed object thickness. Lower = more light behind thin objects. |
| Backface Boost *(Advanced)* | 0 | CORTAO: enlarges occluders seen from behind (characters, under benches) for more contact shadow and less light leaking. Too high darkens stairs. |
| Slope Compensation *(Advanced)* | 1.0 | CORTAO: enlarges surfaces seen at a steep angle. Higher is more view independent but makes foliage and walls below ledges much too dark. 1 = off. |
| Sky Occlusion | Off | Large scale AO: darkens ambient light under roofs, trees and overhangs, between buildings and below cliffs, also where screen space AO can't see the cover (off screen, far away). Built from a top down height map of everything that casts sun shadows. With CORTAO it is part of CORTAO's own ray mask (nothing is darkened twice). Needs full resolution AO (CORTAO or GT-VBAO Full) and sun shadows: no effect in caves and some areas without open sky. |
| Sky Occlusion Strength | 30 | How much it darkens the ambient light. 100 is the full physical amount, too dark in many interiors (their ambient is already authored dark). |
| Sky Occlusion Range *(Advanced)* | 256 m | How far around each pixel it looks for cover (8–1024 m). Limited by the game's shadow distance. |
| Sky Occlusion Quality *(Advanced)* | Quality | *Performance* searches less per frame (a bit more noise right after fast camera moves). |
| Debug View *(Advanced)* | Off | Shows the ambient occlusion instead of the image. |
| Log Shadow Cascades *(Advanced)* | – | Writes the extent of the game's sun shadow cascades to `reshade.log`; the last cascade shows how far Sky Occlusion Range is useful. |

### Lighting (Experimental)

The mod replaces the game's light shaders (sun and all point, spot and area lights of the deferred
pass) to change their diffuse shading and add contact shadows.

| Setting | Default | What it does |
|---|---|---|
| Diffuse BRDF | Hammon | *Lambert*: vanilla. *EON*: energy preserving Oren-Nayar (Portsmouth, Kutz, Hill 2024), flatter rough surfaces, more back scattering. *Proxima*: the diffuse model of The Callisto Protocol (Jimenez et al. 2023), softer light-shadow transition. *Hammon*: GGX + Smith matched diffuse (Hammon 2017), the counterpart to the game's specular, with multi scattering. |
| Lights Off (Debug) *(Advanced)* | Off | Removes the diffuse sun and point lights, to check that the replaced light shaders run. |
| Smooth Terminator *(Advanced)* | 100 | Proxima: softens the hard edge where light turns into self shadow. |
| Contact Shadows | On | Short screen space shadows of details the shadow maps miss (feet, furniture, stones, folds of clothing). |
| Contact Shadow Length *(Advanced)* | 0.50 | Length in yalms. |
| Contact Shadow Thickness *(Advanced)* | 0.20 | Assumed object thickness. Lower = thin objects (grass, fences) cast less false shadow. |
| Contact Shadow Strength *(Advanced)* | 50 | Strength of the contact shadows. |
| Contact Shadows: Point Lights | On | Also for lamps, torches, spot and area lights (interiors, night). Costs more where many lights overlap. |
| Point Light Shadow Mask (Debug) *(Advanced)* | Off | Shows the contact shadow mask of those lights instead of their light. |

### Characters

| Setting | Default | What it does |
|---|---|---|
| Reactive Pupils | On | Pupils narrow in bright light and widen in the dark, following the game's eye adaptation (vanilla pupils never change). Works with every race, iris size and pupil shape. |
| Pupil Strength | 50 | How strongly the pupils react. |

### Display output

| Setting | Default | What it does |
|---|---|---|
| Output | scRGB | *scRGB*: FP16 output converted at present, after Dalamud has drawn, so plugin windows get the UI brightness. *HDR10*: PQ / BT.2020 through a swap chain proxy; Dalamud windows look wrong. Needs a game restart. |

## Known limitations

- Contact shadows and screen space AO only see what is on screen.
- Sky Occlusion needs the game's sun shadows; it has no effect where the game draws none.
- Forward lit objects (some effects and transparent materials) don't get the new diffuse BRDF or
  contact shadows.
- HDR10 output: Dalamud plugin windows look wrong, use scRGB with Dalamud.
- Switching the game's upscaler from DLSS to FSR1 and back can leave the game rendering below native
  resolution after the next loading screen (it lowers the render resolution on its own, even with
  dynamic resolution off). This only happens after switching; a game restart fixes it. With
  OptiScaler, ticking the DRS min/max overrides (Compatibility tab) keeps it at full resolution.
- After a game patch the light shaders may need to be regenerated; until then the affected lights
  fall back to vanilla.

## Credits

RenoDX by ShortFuse. FFXIV mod by Ersh with a lot of help from Pumbo, modernized by ELITExTB.
Bloom controls based on work by jann-hann. GT-VBAO after Therrien et al. and Mirko Salm.
CORTAO by Daniel Isheden (MIT). EON BRDF by Portsmouth, Kutz, Hill. Hammon BRDF after Earl Hammon Jr.
Proxima BRDF after Jimenez et al. (Callisto Protocol), port by ElSuicio (MIT). Contact shadows
inspired by Bend Studio (Days Gone), own implementation. Motion blur after McGuire et al. (2012),
inspired by ReBlur (4lex4nder), own implementation. Bloom pyramid after Jimenez (Call of Duty:
Advanced Warfare, SIGGRAPH 2014). PsychoV by ShortFuse. Sharpening: AMD FidelityFX RCAS (MIT).

Community: [HDR Den Discord](https://discord.gg/Z7kXxw5VDR).

## For developers

Build the `renodx-ffxiv` addon target (Windows, fxc, Shader Model 5.0); pushing a tag `ffxiv-vX.Y.Z`
builds and attaches it to the release (`.github/workflows/release-ffxiv.yml`). Technical notes, render
pipeline facts and the open list are in [HANDOVER.md](HANDOVER.md). Verify in game: the AO Debug View
(each AO mode), *Lights Off (Debug)* (the replaced light shaders run), and the toggles
above on and off.
