#ifndef SRC_GAMES_FFXIV_COMMON_HLSLI_
#define SRC_GAMES_FFXIV_COMMON_HLSLI_

// FFXIV post chain (DX11, all intermediates FP16):
//   0x85E777EF  tone map: exposure, gamma 2.0 decode, luminance LUT (1024x1), sqrt encode
//   0xF8F57F0A  saturate copy  <- the only real SDR clip of the game
//   0x1F264D17  per-channel 1D LUT (256x1) + color filter matrices + dark filter, LUT blend
//   ...         AA / vignette / UI, all in the encoded (display 2.2) domain
//   0xF6E81A1B  in-game gamma + optional 3D filter LUT
//
// Mod chain:
//   0x85E777EF  vanilla luminance LUT kept unclamped (extended vanilla), PsychoV display map
//   0xF8F57F0A  clip removed
//   0x1F264D17  SDR LUT bridge (gamut compress + max-channel Neutwo into 0-1, vanilla LUT,
//               undo), film grain, RenderIntermediatePass (game/UI brightness split)
//   proxy       SwapChainPass -> HDR10

#include "./shared.h"
#include "../../shaders/tonemap/psychov/test35.hlsl"

static const float TONE_MAP_TYPE_VANILLA = 0.f;
static const float TONE_MAP_TYPE_NONE = 1.f;
static const float TONE_MAP_TYPE_PSYCHOV = 2.f;
static const float TONE_MAP_TYPE_RENODRT = 3.f;
static const float TONE_MAP_TYPE_NEUTRAL = 4.f;

// fxc may fold isnan() away, check the exponent bits instead.
bool IsFiniteColor(float3 color) {
  uint3 exponent = asuint(color) & 0x7F800000u;
  return all(exponent != 0x7F800000u);
}

float3 SanitizeColor(float3 color, float3 fallback) {
  return IsFiniteColor(color) ? color : fallback;
}

// Encoded game value <-> display linear (the game is graded for a 2.2 display).
float3 DecodeGame(float3 encoded) {
  return renodx::color::gamma::DecodeSafe(encoded, 2.2f);
}

float3 EncodeGame(float3 linear_color) {
  return renodx::color::gamma::EncodeSafe(linear_color, 2.2f);
}

float PeakRatio() {
  return RENODX_PEAK_WHITE_NITS / RENODX_DIFFUSE_WHITE_NITS;
}

// Lower Gray / Upper Gray: two handles on the curve, like a curves tool. Each one moves the
// brightness around a fixed point of the vanilla signal up or down by its value in stops:
//   lower gray: 0.045 linear, 2 stops below 18% gray (25% of the encoded signal)
//   upper gray: 0.54 linear, 3x 18% gray (75% of the encoded signal)
// The offset is a sum of two Gaussians in stops (sigma 1.5), weighted so that each handle point
// moves by exactly its own value, whatever the other one is set to. Both set the same shift the
// whole midtone range evenly; opposite values give an S curve (more or less contrast). The offset
// fades out towards black and above ~4x white, so black and the highlights for the tone mapper
// stay. Applied to the luminance (RGB scaled together), so hue and saturation are kept. The curve
// is monotonic for values within +-1 stop (the slider range).
static const float GRAY_HANDLE_LOWER_STOPS = -2.f;         // log2(0.045 / 0.18)
static const float GRAY_HANDLE_UPPER_STOPS = 1.5849625f;   // log2(0.54 / 0.18)
static const float GRAY_HANDLE_SIGMA_STOPS = 1.5f;

float3 ApplyGrayHandles(float3 color) {
  float2 handles = float2(CUSTOM_LOWER_GRAY, CUSTOM_UPPER_GRAY);
  if (all(handles == 0.f)) return color;
  float y = renodx::color::y::from::BT709(color);
  if (!(y > 1e-7f)) return color;
  float stops = log2(y / 0.18f);
  float2 delta = (stops - float2(GRAY_HANDLE_LOWER_STOPS, GRAY_HANDLE_UPPER_STOPS)) / GRAY_HANDLE_SIGMA_STOPS;
  float2 bump = exp(-0.5f * delta * delta);
  // Each Gaussian still has some weight at the other handle: solve [1 g; g 1] * w = handles.
  float spacing = (GRAY_HANDLE_UPPER_STOPS - GRAY_HANDLE_LOWER_STOPS) / GRAY_HANDLE_SIGMA_STOPS;
  float overlap = exp(-0.5f * spacing * spacing);
  float2 weights = (handles - overlap * handles.yx) / (1.f - overlap * overlap);
  return color * exp2(dot(weights, bump));
}

// Per hue saturation (Red ... Purple sliders): the Saturation slider (PsychoV purity) moves some
// colors much more than others (greens turn neon and light oranges get loud while reds stay flat).
// This scales the OKLab chroma by a value that depends on the hue, before PsychoV, so each color
// family can be pushed or held back on its own. Each slider sets the scale exactly at its hue
// center; between two neighbouring centers it blends smoothly, so all sliders at the same value
// scale every color the same way. Lightness and hue are kept. OKLab hue centers (deg):
//   red 29 (BT.709 red), orange 58 (skin tones are 50 - 55!), yellow 108, green 142 (BT.709 green,
//   foliage 125 - 140), cyan 195, blue 262 (sky 255), purple 320 (magenta 328).
static const int HUE_SATURATION_COUNT = 7;
static const float HUE_SATURATION_CENTERS[HUE_SATURATION_COUNT] = {29.f, 58.f, 108.f, 142.f, 195.f, 262.f, 320.f};

float HueSaturationScale(float hue_degrees) {
  float values[HUE_SATURATION_COUNT] = {
    CUSTOM_SATURATION_RED, CUSTOM_SATURATION_ORANGE, CUSTOM_SATURATION_YELLOW, CUSTOM_SATURATION_GREEN,
    CUSTOM_SATURATION_CYAN, CUSTOM_SATURATION_BLUE, CUSTOM_SATURATION_PURPLE,
  };
  // Below the first center (pink, 320 -> 389 wraps to 29): the segment purple -> red.
  float h = hue_degrees < HUE_SATURATION_CENTERS[0] ? hue_degrees + 360.f : hue_degrees;
  float result = values[0];
  [unroll]
  for (int i = 0; i < HUE_SATURATION_COUNT; ++i) {
    int next = (i + 1) % HUE_SATURATION_COUNT;
    float from = HUE_SATURATION_CENTERS[i];
    float to = HUE_SATURATION_CENTERS[next] + (next == 0 ? 360.f : 0.f);
    if (h >= from && h < to) {
      float t = smoothstep(0.f, 1.f, (h - from) / (to - from));
      result = lerp(values[i], values[next], t);
    }
  }
  return result;
}

float3 ApplyHueSaturation(float3 color) {
  if (CUSTOM_SATURATION_RED == 1.f && CUSTOM_SATURATION_ORANGE == 1.f && CUSTOM_SATURATION_YELLOW == 1.f
      && CUSTOM_SATURATION_GREEN == 1.f && CUSTOM_SATURATION_CYAN == 1.f && CUSTOM_SATURATION_BLUE == 1.f
      && CUSTOM_SATURATION_PURPLE == 1.f) {
    return color;
  }
  float3 lab = renodx::color::oklab::from::BT709(color);
  float chroma = length(lab.yz);
  if (!(chroma > 1e-6f)) return color;
  float hue = degrees(atan2(lab.z, lab.y));
  if (hue < 0.f) hue += 360.f;
  lab.yz *= HueSaturationScale(hue);
  return SanitizeColor(renodx::color::bt709::from::OkLab(lab), color);
}

// Dynamic Contrast: the addon measures the scene's contrast (scene_contrast.hpp) and sends a gain
// (above 1 for flat scenes, below 1 for harsh ones) and a pivot (the scene's median luminance).
// Applied to the luminance in stops around the pivot: offset = (gain - 1) * s * exp(-0.5 (s / w)^2)
// with s = stops from the pivot, w = 2.5. Near the pivot that is a plain contrast (slope = gain),
// its effect peaks 2.5 stops away and fades out beyond: black stays black and bright HDR highlights
// keep their values instead of being pushed up (or pulled down) with the midtones. Monotonic for
// the gains the addon sends (0.67 - 1.5). Hue and saturation are kept (RGB scaled together).
// Dynamic Contrast Highlights scales the bright side: the offset is weighted by
// lerp(1, highlights, smoothstep(-1, 1, s)), full below the pivot, the setting from 1 stop above it
// (a smooth blend, no kink at the pivot, where the offset is ~0 anyway). Stays monotonic.
static const float DYNAMIC_CONTRAST_WIDTH_STOPS = 2.5f;

float3 ApplyDynamicContrast(float3 color) {
  float gain = CUSTOM_DYNAMIC_CONTRAST;
  float pivot = CUSTOM_DYNAMIC_CONTRAST_PIVOT;
  if (!(gain > 0.f) || gain == 1.f || !(pivot > 0.f)) return color;
  float y = renodx::color::y::from::BT709(color);
  if (!(y > 1e-7f)) return color;
  float stops = log2(y / pivot);
  float x = stops / DYNAMIC_CONTRAST_WIDTH_STOPS;
  float offset = (gain - 1.f) * stops * exp(-0.5f * x * x);
  offset *= lerp(1.f, saturate(CUSTOM_DYNAMIC_CONTRAST_HIGHLIGHTS), smoothstep(-1.f, 1.f, stops));
  return color * exp2(offset);
}

// Gamut Expansion: extra OKLab chroma for colors that are already strongly saturated, so they can
// leave BT.709 into the display's wider gamut (PsychoV compresses to BT.2020 afterwards). Weighted
// by the purity of the color (1 - min / max channel, cubed): grays, pastels and skin barely move,
// pure colors get up to +35% chroma at 100%. Lightness and hue are kept.
float3 ApplyGamutExpansion(float3 color) {
  if (CUSTOM_GAMUT_EXPANSION == 0.f) return color;
  float highest = max(color.r, max(color.g, color.b));
  if (!(highest > 1e-6f)) return color;
  float lowest = min(color.r, min(color.g, color.b));
  float purity = saturate(1.f - lowest / highest);
  float weight = purity * purity * purity;
  float3 lab = renodx::color::oklab::from::BT709(color);
  lab.yz *= 1.f + 0.35f * CUSTOM_GAMUT_EXPANSION * weight;
  return SanitizeColor(renodx::color::bt709::from::OkLab(lab), color);
}

// The mod's own grading, in front of every tone mapper except Vanilla.
float3 ApplyModGrading(float3 hdr) {
  hdr = ApplyDynamicContrast(hdr);
  hdr = ApplyGamutExpansion(hdr);
  hdr = ApplyHueSaturation(hdr);
  hdr = ApplyGrayHandles(hdr);
  return hdr;
}

// FFXIV has no real tone curve: its luminance LUT is a relative tint and the
// SDR look comes from the saturate copy afterwards. So the extended (unclamped)
// vanilla signal is mapped with a neutral 18% anchor and contrast 1 = vanilla.
float3 ApplyPsychoV(float3 hdr) {
  hdr = ApplyModGrading(hdr);
  float3 clipped = clamp(hdr, 0.f, PeakRatio());
  // PsychoV's working range (test35): Contrast 0 divides by zero (purity / contrast) and flattens
  // the cone response (power 0); Shadows near 0 push dark values negative (graded * (1 + a^2) -
  // a^3 * ratio^shadows, below ~3% of mid gray at 0). Both return NaN, which SanitizeColor replaces
  // with the clipped color: speckled, blotchy shadows. The lower half of both sliders is remapped
  // from 0 - 1 to 0.5 - 1 (at 0.5 only values below ~0.1% of mid gray, practically black, are hit).
  float contrast = RENODX_TONE_MAP_CONTRAST;
  if (contrast < 1.f) contrast = lerp(0.5f, 1.f, contrast);
  float shadows = RENODX_TONE_MAP_SHADOWS;
  if (shadows < 1.f) shadows = lerp(0.5f, 1.f, shadows);
  float3 mapped = renodx::tonemap::psychov::psychotm_test35(
      hdr, PeakRatio(),
      RENODX_TONE_MAP_EXPOSURE, RENODX_TONE_MAP_HIGHLIGHTS, shadows,
      contrast, RENODX_TONE_MAP_SATURATION,
      1.f, 100.f, 1.f, 1.f, 0,
      1.f, 0.18f.xxx, 0.18f.xxx,
      1.f, 1);
  return SanitizeColor(mapped, clipped);
}

// RenoDRT: RenoDX's default filmic display mapper (Daniele curve on luminance, hue kept in OkLab),
// as most RenoDX mods ship it. Mid gray stays at 18% of game brightness; Highlights, Shadows,
// Contrast and Saturation are its own (1 = neutral). No dechroma / flare: the game has neither.
float3 ApplyRenoDRT(float3 hdr) {
  hdr = ApplyModGrading(hdr);
  float3 clipped = clamp(hdr, 0.f, PeakRatio());
  renodx::tonemap::renodrt::Config config = renodx::tonemap::renodrt::config::Create();
  config.nits_peak = PeakRatio() * 100.f;
  config.mid_gray_value = 0.18f;
  config.mid_gray_nits = 18.f;
  config.exposure = RENODX_TONE_MAP_EXPOSURE;
  config.highlights = RENODX_TONE_MAP_HIGHLIGHTS;
  config.shadows = RENODX_TONE_MAP_SHADOWS;
  config.contrast = RENODX_TONE_MAP_CONTRAST;
  config.saturation = RENODX_TONE_MAP_SATURATION;
  config.dechroma = 0.f;
  config.flare = 0.f;
  config.hue_correction_strength = 0.f;
  config.tone_map_method = renodx::tonemap::renodrt::config::tone_map_method::DANIELE;
  config.working_color_space = 2.f;  // AP1
  config.per_channel = false;
  return SanitizeColor(renodx::tonemap::renodrt::BT709(hdr, config), clipped);
}

// Neutral (DICE): leaves everything up to the game's own white (1, where vanilla clipped) as it is
// and only rolls the brightness above it off towards the peak, by luminance (hue kept). The closest
// to vanilla with HDR highlights. Highlights / Shadows / Contrast / Saturation: RenoDX's standard
// user grading in front (1 = neutral).
float3 ApplyNeutral(float3 hdr) {
  hdr = ApplyModGrading(hdr);
  float3 clipped = clamp(hdr, 0.f, PeakRatio());
  hdr = renodx::color::grade::UserColorGrading(
      hdr, RENODX_TONE_MAP_EXPOSURE, RENODX_TONE_MAP_HIGHLIGHTS, RENODX_TONE_MAP_SHADOWS,
      RENODX_TONE_MAP_CONTRAST, RENODX_TONE_MAP_SATURATION);
  hdr = renodx::color::bt709::clamp::BT2020(hdr);
  float shoulder = min(1.f, 0.5f * PeakRatio());
  hdr = renodx::tonemap::dice::BT709(hdr, PeakRatio(), shoulder);
  return SanitizeColor(hdr, clipped);
}

// SDR LUT bridge: brings an HDR color into 0-1 for the vanilla SDR LUTs and back.
struct SdrBridge {
  float3 adaptive_state_lms;
  float gamut_scale;
  float channel_scale;
};

float3 BridgeToSdr(float3 hdr, float clip, out SdrBridge bridge) {
  bridge.adaptive_state_lms = renodx::color::lms::from::BT709(1.f.xxx);
  bridge.gamut_scale = renodx::color::gamut::ComputeGamutCompressionScaleBT709AdaptiveD65(
      hdr, bridge.adaptive_state_lms, 1.f);
  float3 compressed = renodx::color::gamut::GamutCompressBT709AdaptiveD65(
      hdr, bridge.adaptive_state_lms, bridge.gamut_scale);
  bridge.channel_scale = renodx::tonemap::neutwo::ComputeMaxChannelScale(compressed, 1.f, max(clip, 1.f));
  return saturate(compressed * bridge.channel_scale);
}

float3 BridgeFromSdr(float3 sdr, SdrBridge bridge, float3 fallback) {
  float3 restored = renodx::math::DivideSafe(sdr, bridge.channel_scale.xxx, sdr);
  restored = renodx::color::gamut::GamutDecompressBT709AdaptiveD65(
      restored, bridge.adaptive_state_lms, bridge.gamut_scale);
  return SanitizeColor(restored, fallback);
}

// RenoDX perceptual film grain, game image only (UI is drawn later).
// uv: texture coordinates (0-1). The grain hash is sin() based; pixel positions (thousands) push it
// out of the range GPUs compute sin() precisely in, which shows as diagonal stripes.
float3 ApplyGrain(float3 linear_color, float2 uv) {
  if (CUSTOM_FILM_GRAIN == 0.f) return linear_color;
  return renodx::effects::ApplyFilmGrain(linear_color, uv, CUSTOM_RANDOM, CUSTOM_FILM_GRAIN * 0.03f, 1.f);
}

// Film grain on the game's image in the back buffer (intermediate encoding), after the upscaler:
// in the tone map pass DLSS accumulated the grain over frames (smeared, ghosting). Applied in the
// tone map's linear scale, so it looks the same.
float3 ApplyGrainIntermediate(float3 intermediate, float2 uv) {
  if (CUSTOM_FILM_GRAIN == 0.f) return intermediate;
  return renodx::draw::RenderIntermediatePass(ApplyGrain(renodx::draw::InvertIntermediatePass(intermediate), uv));
}

#endif  // SRC_GAMES_FFXIV_COMMON_HLSLI_
