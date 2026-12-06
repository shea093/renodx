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

// Green Saturation: the Saturation slider (PsychoV purity) pushes greens much further than the
// other colors look like they move (grass and foliage turn neon before skin, sky and reds look
// right). This scales the OKLab chroma of green hues only, before PsychoV, so greens can be held
// back (or pushed) on their own. Window: centered on OKLab hue 142 deg (the BT.709 green
// primary; grass and foliage are 125 - 140), fading to nothing 35 deg to either side: yellow and
// olive (110) are affected ~5%, teal and cyan (185+) not at all. Lightness and hue are kept.
static const float2 GREEN_HUE_DIRECTION = float2(-0.7880108f, 0.6156615f);  // cos / sin of 142 deg
static const float GREEN_HUE_WINDOW_COS = 0.8191520f;                       // cos of 35 deg

float3 ApplyGreenSaturation(float3 color) {
  if (CUSTOM_GREEN_SATURATION == 1.f) return color;
  float3 lab = renodx::color::oklab::from::BT709(color);
  float chroma = length(lab.yz);
  if (!(chroma > 1e-6f)) return color;
  float alignment = dot(lab.yz / chroma, GREEN_HUE_DIRECTION);
  float weight = smoothstep(GREEN_HUE_WINDOW_COS, 1.f, alignment);
  lab.yz *= lerp(1.f, CUSTOM_GREEN_SATURATION, weight);
  return SanitizeColor(renodx::color::bt709::from::OkLab(lab), color);
}

// FFXIV has no real tone curve: its luminance LUT is a relative tint and the
// SDR look comes from the saturate copy afterwards. So the extended (unclamped)
// vanilla signal is mapped with a neutral 18% anchor and contrast 1 = vanilla.
float3 ApplyPsychoV(float3 hdr) {
  hdr = ApplyGreenSaturation(hdr);
  hdr = ApplyGrayHandles(hdr);
  float3 clipped = clamp(hdr, 0.f, PeakRatio());
  float3 mapped = renodx::tonemap::psychov::psychotm_test35(
      hdr, PeakRatio(),
      RENODX_TONE_MAP_EXPOSURE, RENODX_TONE_MAP_HIGHLIGHTS, RENODX_TONE_MAP_SHADOWS,
      RENODX_TONE_MAP_CONTRAST, RENODX_TONE_MAP_SATURATION,
      1.f, 100.f, 1.f, 1.f, 0,
      1.f, 0.18f.xxx, 0.18f.xxx,
      1.f, 1);
  return SanitizeColor(mapped, clipped);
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
