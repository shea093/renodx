#ifndef SRC_GAMES_FFXIV_SHARED_H_
#define SRC_GAMES_FFXIV_SHARED_H_

// Pushed as 32-bit constants into a constant buffer: keep the size a multiple of 16 bytes
// (4 floats), pad the end when adding fields.
struct ShaderInjectData {
  float peak_white_nits;
  float diffuse_white_nits;
  float graphics_white_nits;
  float tone_map_type;

  float tone_map_exposure;
  float tone_map_highlights;
  float tone_map_shadows;
  float tone_map_contrast;

  float tone_map_saturation;
  float custom_lut_strength;
  float custom_black_floor_offset;
  float custom_film_grain;

  float custom_random;
  float custom_bloom_radius;
  float custom_vignette;
  float swap_chain_custom_color_space;

  float custom_bloom;
  float custom_bloom_saturation;
  float custom_bloom_threshold;
  float custom_bloom_knee;
  float swap_chain_output_preset;

  float custom_ao_mode;
  float custom_ao_quality;
  float custom_ao_strength;
  float custom_ao_radius;
  float custom_ao_thickness;
  float custom_ao_debug;
  float custom_ao_resolution;  // 0 = half (in the game's passes), 1 = full (mod's own passes)
  float custom_ao_backface_boost;
  float custom_ao_slope_compensation;
  float custom_brdf_diffuse;          // 0 = Lambert (vanilla), 1 = EON, 2 = Proxima (Callisto), 3 = Hammon
  float custom_brdf_smooth_terminator;
  float custom_sss;
  float custom_sss_length;
  float custom_sss_thickness;
  float custom_sss_strength;
  float custom_sss_point_lights;
  float custom_sdr_display;  // set by the addon: Windows HDR is off
  float custom_frame_index;  // set by the addon: 0..63, temporal noise offset
  float custom_frame_time_ms;  // set by the addon: smoothed frame time
  float custom_motion_blur;
  float custom_motion_blur_shutter;  // shutter speed, 1/x seconds
  float custom_motion_blur_samples;
  float custom_bloom_mode;  // 0 = the game's blur chain, 1 = the mod's pyramid (bloom.hpp)
  float custom_hue_shift;   // 0 = hue of the HDR signal, 1 = hue of the vanilla per channel clip
  float custom_sky_occlusion;        // 0..1, large scale AO from the height map (sky_occlusion.hpp)
  float custom_sky_occlusion_range;  // meters
  float custom_sky_occlusion_quality;  // 0 = 4 directions per frame, 1 = 8
  float custom_sharpening;  // 0..1, RCAS after the upscaler (rcas.hlsli)
  float custom_pupil_scale;  // reactive pupils: iris remap exponent scale, 1 = vanilla (pupils.hpp)
  float custom_lower_gray;  // curve handle at 0.045 (25% signal): offset in stops, 0 = vanilla
  float custom_upper_gray;  // curve handle at 0.54 (75% signal): offset in stops, 0 = vanilla
  float custom_auto_exposure;  // exponent on the game's eye adaptation exposure, 1 = vanilla, 0 = none
  // Per hue saturation (OKLab chroma scale, 1 = like the other colors), see ApplyHueSaturation.
  float custom_saturation_red;
  float custom_saturation_orange;
  float custom_saturation_yellow;
  float custom_saturation_green;
  float custom_saturation_cyan;
  float custom_saturation_blue;
  float custom_saturation_purple;
  float custom_eye_adaptation;  // the game's adaptation exposure (pupils.hpp readback, 1 = daylight), 0 = unknown
  float custom_auto_exposure_min;  // lowest adapted exposure (1 = daylight), 0 = off
  float custom_auto_exposure_max;  // highest adapted exposure, 10 = off
  float custom_dynamic_contrast;  // contrast gain from scene_contrast.hpp, 1 = off
  float custom_dynamic_contrast_pivot;  // its pivot: the scene's median luminance (linear)
  float custom_gamut_expansion;  // 0..1, extra chroma for strongly saturated colors
  float custom_dynamic_contrast_highlights;  // 0..1, how much Dynamic Contrast moves values above its pivot
  float padding9;
};

#ifdef __cplusplus
static_assert(sizeof(ShaderInjectData) % 16 == 0, "ShaderInjectData must be a multiple of 16 bytes");
#endif

#ifndef __cplusplus
#if ((__SHADER_TARGET_MAJOR == 5 && __SHADER_TARGET_MINOR >= 1) || __SHADER_TARGET_MAJOR >= 6)
cbuffer shader_injection : register(b13, space50) {
#elif (__SHADER_TARGET_MAJOR < 5) || ((__SHADER_TARGET_MAJOR == 5) && (__SHADER_TARGET_MINOR < 1))
cbuffer shader_injection : register(b13) {
#endif
  ShaderInjectData shader_injection : packoffset(c0);
}

#define RENODX_TONE_MAP_TYPE        shader_injection.tone_map_type
#define RENODX_PEAK_WHITE_NITS      shader_injection.peak_white_nits
#define RENODX_DIFFUSE_WHITE_NITS   shader_injection.diffuse_white_nits
#define RENODX_GRAPHICS_WHITE_NITS  shader_injection.graphics_white_nits
#define RENODX_TONE_MAP_EXPOSURE    shader_injection.tone_map_exposure
#define RENODX_TONE_MAP_HIGHLIGHTS  shader_injection.tone_map_highlights
#define RENODX_TONE_MAP_SHADOWS     shader_injection.tone_map_shadows
#define RENODX_TONE_MAP_CONTRAST    shader_injection.tone_map_contrast
#define RENODX_TONE_MAP_SATURATION  shader_injection.tone_map_saturation

// The game's encoded values are displayed on a 2.2 screen, so 2.2 is the decode
// everywhere and no extra sRGB -> 2.2 correction is applied.
#define RENODX_GAMMA_CORRECTION              0.f  // GAMMA_CORRECTION_NONE
#define RENODX_INTERMEDIATE_ENCODING         2.f  // ENCODING_GAMMA_2_2
#define RENODX_SWAP_CHAIN_DECODING           2.f  // ENCODING_GAMMA_2_2
#define RENODX_SWAP_CHAIN_GAMMA_CORRECTION   0.f  // GAMMA_CORRECTION_NONE
#define RENODX_SWAP_CHAIN_CUSTOM_COLOR_SPACE shader_injection.swap_chain_custom_color_space
#define RENODX_SWAP_CHAIN_OUTPUT_PRESET      shader_injection.swap_chain_output_preset

#define CUSTOM_LUT_STRENGTH        shader_injection.custom_lut_strength
#define CUSTOM_BLACK_FLOOR_OFFSET  shader_injection.custom_black_floor_offset
#define CUSTOM_FILM_GRAIN          shader_injection.custom_film_grain
#define CUSTOM_RANDOM              shader_injection.custom_random
#define CUSTOM_BLOOM               shader_injection.custom_bloom
#define CUSTOM_BLOOM_SATURATION    shader_injection.custom_bloom_saturation
#define CUSTOM_BLOOM_THRESHOLD     shader_injection.custom_bloom_threshold
#define CUSTOM_BLOOM_KNEE          shader_injection.custom_bloom_knee
#define CUSTOM_AO_MODE             shader_injection.custom_ao_mode
#define CUSTOM_AO_QUALITY          shader_injection.custom_ao_quality
#define CUSTOM_AO_STRENGTH         shader_injection.custom_ao_strength
#define CUSTOM_AO_RADIUS           shader_injection.custom_ao_radius
#define CUSTOM_AO_THICKNESS        shader_injection.custom_ao_thickness
#define CUSTOM_AO_DEBUG            shader_injection.custom_ao_debug
#define CUSTOM_AO_BACKFACE_BOOST   shader_injection.custom_ao_backface_boost
#define CUSTOM_AO_SLOPE_COMP       shader_injection.custom_ao_slope_compensation
#define CUSTOM_BRDF_DIFFUSE        shader_injection.custom_brdf_diffuse
#define CUSTOM_BRDF_TERMINATOR     shader_injection.custom_brdf_smooth_terminator
#define CUSTOM_SSS                 shader_injection.custom_sss
#define CUSTOM_SSS_LENGTH          shader_injection.custom_sss_length
#define CUSTOM_SSS_THICKNESS       shader_injection.custom_sss_thickness
#define CUSTOM_SSS_STRENGTH        shader_injection.custom_sss_strength
#define CUSTOM_SSS_POINT_LIGHTS    shader_injection.custom_sss_point_lights
#define CUSTOM_SDR_DISPLAY         shader_injection.custom_sdr_display
#define CUSTOM_FRAME_INDEX         shader_injection.custom_frame_index
#define CUSTOM_FRAME_TIME_MS       shader_injection.custom_frame_time_ms
#define CUSTOM_MOTION_BLUR         shader_injection.custom_motion_blur
#define CUSTOM_MOTION_BLUR_SHUTTER shader_injection.custom_motion_blur_shutter
#define CUSTOM_MOTION_BLUR_SAMPLES shader_injection.custom_motion_blur_samples
#define CUSTOM_BLOOM_RADIUS        shader_injection.custom_bloom_radius
#define CUSTOM_BLOOM_MODE          shader_injection.custom_bloom_mode
#define CUSTOM_HUE_SHIFT           shader_injection.custom_hue_shift
#define CUSTOM_VIGNETTE            shader_injection.custom_vignette
#define CUSTOM_SKY_OCCLUSION       shader_injection.custom_sky_occlusion
#define CUSTOM_SKY_OCCLUSION_RANGE shader_injection.custom_sky_occlusion_range
#define CUSTOM_SKY_OCCLUSION_QUALITY shader_injection.custom_sky_occlusion_quality
#define CUSTOM_SHARPENING          shader_injection.custom_sharpening
#define CUSTOM_PUPIL_SCALE         shader_injection.custom_pupil_scale
#define CUSTOM_LOWER_GRAY          shader_injection.custom_lower_gray
#define CUSTOM_UPPER_GRAY          shader_injection.custom_upper_gray
#define CUSTOM_AUTO_EXPOSURE        shader_injection.custom_auto_exposure
#define CUSTOM_SATURATION_RED      shader_injection.custom_saturation_red
#define CUSTOM_SATURATION_ORANGE   shader_injection.custom_saturation_orange
#define CUSTOM_SATURATION_YELLOW   shader_injection.custom_saturation_yellow
#define CUSTOM_SATURATION_GREEN    shader_injection.custom_saturation_green
#define CUSTOM_SATURATION_CYAN     shader_injection.custom_saturation_cyan
#define CUSTOM_SATURATION_BLUE     shader_injection.custom_saturation_blue
#define CUSTOM_SATURATION_PURPLE   shader_injection.custom_saturation_purple
#define CUSTOM_EYE_ADAPTATION      shader_injection.custom_eye_adaptation
#define CUSTOM_AUTO_EXPOSURE_MIN   shader_injection.custom_auto_exposure_min
#define CUSTOM_AUTO_EXPOSURE_MAX   shader_injection.custom_auto_exposure_max
#define CUSTOM_DYNAMIC_CONTRAST    shader_injection.custom_dynamic_contrast
#define CUSTOM_DYNAMIC_CONTRAST_PIVOT shader_injection.custom_dynamic_contrast_pivot
#define CUSTOM_GAMUT_EXPANSION     shader_injection.custom_gamut_expansion
#define CUSTOM_DYNAMIC_CONTRAST_HIGHLIGHTS shader_injection.custom_dynamic_contrast_highlights

#include "../../shaders/renodx.hlsl"
#endif

#endif  // SRC_GAMES_FFXIV_SHARED_H_
