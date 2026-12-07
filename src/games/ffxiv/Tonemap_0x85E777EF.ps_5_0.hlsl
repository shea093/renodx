// Tone map pass: exposure, gamma 2.0 decode, luminance driven tint LUT (1024x1), sqrt encode.
// Vanilla relies on the saturate copy (0xF8F57F0A) afterwards for the SDR clip.
#include "./common.hlsli"
#include "./motion_blur.hlsli"

cbuffer cCommonTexParam : register(b0) {
  float4 cCommonTexParam : packoffset(c0);
}

cbuffer cToneMapParam : register(b1) {
  float4 cToneMapParam[2] : packoffset(c0);
}

SamplerState sInputS_s : register(s0);
SamplerState sToneMapS_s : register(s1);
Texture2D<float4> sInputT : register(t0);
Texture2D<float4> sToneMapT : register(t1);
Texture2D<float> sAODebugT : register(t10);  // bound by the addon for the AO debug view

void main(
    float4 v0 : SV_POSITION0,
    float2 v1 : TEXCOORD0,
    out float4 o0 : SV_TARGET0) {
  float4 r0 = sInputT.Sample(sInputS_s, v1.xy);
  if (CUSTOM_AO_DEBUG != 0.f) {
    uint2 ao_size, screen_size;
    sAODebugT.GetDimensions(ao_size.x, ao_size.y);
    sInputT.GetDimensions(screen_size.x, screen_size.y);
    if (ao_size.x != 0u) {
      int2 ao_pixel = int2(v0.xy * float2(ao_size) / float2(screen_size));
      float ao = saturate(sAODebugT.Load(int3(ao_pixel, 0)));
      o0 = float4(renodx::draw::RenderIntermediatePass(DecodeGame(ao.xxx)), r0.w);
      return;
    }
  }
  r0.xyz = max(float3(0, 0, 0), r0.xyz);
  r0.xyz = ApplyMotionBlur(sInputT, sInputS_s, v1.xy, r0.xyz, v0.xy);  // mod: off by default
  o0.w = r0.w;
  r0.xyz = cCommonTexParam.yyy * r0.xyz;
  r0.xyz = r0.xyz * r0.xyz;
  float luminance = dot(r0.xyz, float3(0.298909992, 0.586610019, 0.114480004));
  luminance = saturate(cToneMapParam[0].z * luminance);
  float2 lut_coord = float2(lerp(cToneMapParam[1].x, cToneMapParam[1].y, luminance), 0.5);
  float3 tint = sToneMapT.Sample(sToneMapS_s, lut_coord).xyz;
  r0.xyz = tint * r0.xyz;

  // RenoDX Auto Exposure (test 3): driven by the game's eye adaptation E (1x1 adaptation target,
  // read back by pupils.hpp: 1 in daylight, up to ~5 in the dark). Readout in game: cCommonTexParam.y
  // is NOT the adaptation, it follows sqrt(2 / E) (1.38 at E 1.06, 0.94 at E 2.32), so E must
  // brighten the image upstream (assumed: about E^2 in linear, E on the sqrt encoded scene) and
  // the tone map takes part of it back. Vanilla math above untouched; afterwards * E^(strength - 1):
  // anchored at daylight (E 1), lower strength darkens dark scenes only. Tested in game: works.
  // Min / Max then clamp the resulting exposure E^strength (same units as E, 1 = daylight).
  bool exposure_min_on = CUSTOM_AUTO_EXPOSURE_MIN > 0.f;
  bool exposure_max_on = CUSTOM_AUTO_EXPOSURE_MAX < 10.f;
  if (RENODX_TONE_MAP_TYPE != TONE_MAP_TYPE_VANILLA && CUSTOM_EYE_ADAPTATION > 0.f
      && (CUSTOM_AUTO_EXPOSURE != 1.f || exposure_min_on || exposure_max_on)) {
    float adaptation = CUSTOM_EYE_ADAPTATION;
    float target = exp2(CUSTOM_AUTO_EXPOSURE * log2(adaptation));
    if (exposure_min_on) target = max(target, CUSTOM_AUTO_EXPOSURE_MIN);
    if (exposure_max_on) target = min(target, CUSTOM_AUTO_EXPOSURE_MAX);
    r0.xyz *= target / adaptation;
  }

  // vanilla
  // o0.xyz = sqrt(r0.xyz);

  // RenoDX: the tint LUT is relative (coordinate clamped at 1), so above its range it
  // simply extends linearly. Map that extended vanilla signal in display linear.
  // The output is converted to the intermediate (game brightness relative to the UI) here, as the
  // tone map always runs; the color grading 0x1F264D17 is skipped in some places (housing, gpose).
  float3 encoded = sqrt(r0.xyz);
  if (RENODX_TONE_MAP_TYPE == TONE_MAP_TYPE_VANILLA) {
    // Vanilla clips in the saturate copy 0xF8F57F0A; clip here, before the brightness scale.
    o0.xyz = renodx::draw::RenderIntermediatePass(DecodeGame(saturate(encoded)));
    return;
  }

  float3 hdr = DecodeGame(encoded);
  // Vanilla clips every channel at 1, which turns bright saturated lights towards the strongest
  // channels (purple neon -> pink). Hue Shift blends the HDR hue towards that clipped look,
  // brightness and chrominance stay from the HDR signal. Where the clip went (nearly) white, its
  // hue carries no information (full strength turned those cores grey): the shift fades out below
  // an OKLab chroma of 0.1 of the clipped color (0 - 1 range, saturated colors are 0.15 - 0.3).
  if (CUSTOM_HUE_SHIFT > 0.f) {
    float3 vanilla = DecodeGame(saturate(encoded));
    float vanilla_chroma = length(renodx::color::oklab::from::BT709(vanilla).yz);
    float hue_strength = CUSTOM_HUE_SHIFT * saturate(vanilla_chroma * 10.f);
    hdr = renodx::color::correct::Hue(hdr, vanilla, hue_strength);
  }
  if (RENODX_TONE_MAP_TYPE == TONE_MAP_TYPE_PSYCHOV) {
    hdr = ApplyPsychoV(hdr);
  } else if (RENODX_TONE_MAP_TYPE == TONE_MAP_TYPE_RENODRT) {
    hdr = ApplyRenoDRT(hdr);
  } else if (RENODX_TONE_MAP_TYPE == TONE_MAP_TYPE_NEUTRAL) {
    hdr = ApplyNeutral(hdr);
  } else {
    hdr = ApplyModGrading(hdr) * RENODX_TONE_MAP_EXPOSURE;
  }
  // Film grain: after the upscaler (ApplyGrainIntermediate, film_grain.ps_5_0.hlsl).
  o0.xyz = renodx::draw::RenderIntermediatePass(hdr);
}
