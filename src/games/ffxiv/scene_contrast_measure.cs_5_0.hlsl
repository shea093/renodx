// Dynamic Contrast: measures the image the tone map (0x85E777EF) is about to map.
// Dispatched by scene_contrast.hpp in front of the tone map draw, with the draw's own inputs:
//   t20 = the tone map's scene input (its t0), t21 = its tint LUT (its t1),
//   b11 / b12 = its constants (cCommonTexParam / cToneMapParam).
// Output: a 64x36 grid of linear luminance, each cell the average of 4x4 pixels spread over the
// cell, with the tone map's vanilla math up to the HDR signal ApplyPsychoV receives (without the
// mod's Auto Exposure and Hue Shift; the CPU side adds the Auto Exposure factor to the midpoint).

cbuffer cCommonTexParam : register(b11) {
  float4 cCommonTexParam : packoffset(c0);
}

cbuffer cToneMapParam : register(b12) {
  float4 cToneMapParam[2] : packoffset(c0);
}

Texture2D<float4> g_SceneT : register(t20);
Texture2D<float4> g_TintLutT : register(t21);
RWTexture2D<float> g_OutputU : register(u0);

static const uint GRID_WIDTH = 64u;
static const uint GRID_HEIGHT = 36u;
static const int TAPS = 4;

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID) {
  if (id.x >= GRID_WIDTH || id.y >= GRID_HEIGHT) return;

  uint scene_width, scene_height;
  g_SceneT.GetDimensions(scene_width, scene_height);
  uint lut_width, lut_height;
  g_TintLutT.GetDimensions(lut_width, lut_height);
  if (scene_width == 0u || scene_height == 0u || lut_width == 0u) {
    g_OutputU[id.xy] = 0.f;
    return;
  }

  const float2 cell = float2(scene_width, scene_height) / float2(GRID_WIDTH, GRID_HEIGHT);
  const int2 last_pixel = int2(scene_width, scene_height) - 1;
  const float last_texel = float(lut_width - 1u);

  float3 sum = 0.f;
  for (int y = 0; y < TAPS; ++y) {
    for (int x = 0; x < TAPS; ++x) {
      float2 position = (float2(id.xy) + (float2(x, y) + 0.5f) / float(TAPS)) * cell;
      int2 coord = clamp(int2(position), int2(0, 0), last_pixel);
      float3 color = max(g_SceneT.Load(int3(coord, 0)).rgb, 0.f);

      // The tone map's math: exposure, gamma 2.0 decode, luminance driven tint LUT.
      color = cCommonTexParam.y * color;
      color = color * color;
      float luminance = saturate(cToneMapParam[0].z * dot(color, float3(0.298909992f, 0.586610019f, 0.114480004f)));
      float texel = lerp(cToneMapParam[1].x, cToneMapParam[1].y, luminance) * float(lut_width) - 0.5f;
      texel = clamp(texel, 0.f, last_texel);
      int texel0 = int(floor(texel));
      int texel1 = min(texel0 + 1, int(lut_width) - 1);
      float3 tint0 = g_TintLutT.Load(int3(texel0, 0, 0)).rgb;
      float3 tint1 = g_TintLutT.Load(int3(texel1, 0, 0)).rgb;
      color *= lerp(tint0, tint1, texel - float(texel0));

      // DecodeGame(sqrt(color)): the sqrt encode decoded with gamma 2.2.
      sum += pow(abs(color), 1.1f);
    }
  }

  float3 average = sum / float(TAPS * TAPS);
  g_OutputU[id.xy] = dot(average, float3(0.2126390059f, 0.7151686788f, 0.0721923154f));
}
