/*
 * Dynamic Contrast for FFXIV.
 *
 * Some zones look washed out and others harsh, so one contrast setting never fits both. This
 * measures how much contrast the current image has and steers a contrast gain towards a target:
 *
 * - In front of the tone map draw (0x85E777EF) a compute pass (scene_contrast_measure) writes a
 *   64x36 grid of the luminance ApplyPsychoV is about to receive, using the draw's own inputs
 *   (scene, tint LUT, constants).
 * - The grid is copied into a ring of readback textures and read on the CPU kFrames - 1 frames
 *   later (no stall): 10% / 50% / 90% percentiles of log2 luminance (pure black cells ignored).
 *   "Scene contrast" = the 10% - 90% range in stops, "mid" = the median.
 * - Both are smoothed over time (kSmoothingSeconds) so the contrast does not pump with the camera.
 * - gain = clamp((target / contrast)^strength, 1 / kMaxGain, kMaxGain), pivot = the median (plus
 *   the mod's Auto Exposure factor, which the measurement does not contain). The shader
 *   (ApplyDynamicContrast, common.hlsli) applies it in stops around the pivot, fading out towards
 *   black and the bright highlights.
 *
 * Not measured: the color grading LUT pass (0x1F264D17, after the tone map) and its black lift.
 */

#pragma once

#include <d3d11.h>
#include <d3d11_1.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>

#include <include/reshade.hpp>

#include "./ao_full.hpp"
#include "./shared.h"

namespace scene_contrast {

inline constexpr uint32_t kWidth = 64u;
inline constexpr uint32_t kHeight = 36u;
inline constexpr uint32_t kFrames = 4u;
inline constexpr UINT kConstantSlot = 11u;  // b11, b12 in the compute stage
inline constexpr float kSmoothingSeconds = 1.5f;
inline constexpr float kMaxGain = 1.5f;
inline constexpr float kBlackStops = -10.f;  // cells below 2^-10 (pure black, letterbox) are ignored
inline constexpr float kToneMapTypeNone = 1.f;  // TONE_MAP_TYPE_NONE (common.hlsli): every type but Vanilla

struct State {
  reshade::api::device* device = nullptr;  // owner of the pipeline, see ao_full::State
  reshade::api::pipeline measure = {0u};
  ao_full::Texture grid;
  std::array<reshade::api::resource, kFrames> readback = {};
  uint32_t copies = 0u;

  bool valid = false;        // smoothed values hold a measurement
  float contrast = 0.f;      // smoothed 10% - 90% range, stops
  float mid = 0.f;           // smoothed median, log2 of linear luminance
  float gain = 1.f;
  float pivot = 0.18f;
  std::chrono::steady_clock::time_point last_update = {};
};

inline State state;
inline ShaderInjectData* injection = nullptr;

// Settings (bound by the addon).
inline float setting_strength = 0.f;  // 0..1
inline float setting_target = 3.f;    // stops
inline bool show_readout = false;     // Advanced mode: measure even at strength 0

inline bool Active() {
  return injection != nullptr && injection->tone_map_type >= kToneMapTypeNone
         && (setting_strength > 0.f || show_readout);
}

inline void DestroyTextures(reshade::api::device* device) {
  ao_full::DestroyTexture(device, state.grid);
  for (auto& resource : state.readback) {
    if (resource.handle != 0u) device->destroy_resource(resource);
    resource = {0u};
  }
  state.copies = 0u;
}

inline bool CreateTextures(reshade::api::device* device) {
  const auto format = reshade::api::format::r32_float;
  if (!ao_full::CreateTexture(device, kWidth, kHeight, format, state.grid)) {
    DestroyTextures(device);
    return false;
  }
  reshade::api::resource_desc desc = {};
  desc.type = reshade::api::resource_type::texture_2d;
  desc.texture = {kWidth, kHeight, 1, 1, format, 1};
  desc.heap = reshade::api::memory_heap::gpu_to_cpu;
  desc.usage = reshade::api::resource_usage::copy_dest;
  desc.flags = reshade::api::resource_flags::none;
  for (auto& resource : state.readback) {
    if (!device->create_resource(desc, nullptr, reshade::api::resource_usage::copy_dest, &resource)) {
      DestroyTextures(device);
      return false;
    }
  }
  return true;
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d11 || state.device != nullptr) return;
  state.device = device;
  state.measure = ao_full::CreateComputePipeline(device, __scene_contrast_measure);
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  DestroyTextures(device);
  if (state.measure.handle != 0u) device->destroy_pipeline(state.measure);
  state = {};
  if (injection != nullptr) injection->custom_dynamic_contrast = 1.f;
}

// One compute stage constant buffer binding, with its D3D11.1 range (the game's constants may come
// from a shared pool, bound with an offset).
struct ConstantBinding {
  ID3D11Buffer* buffer = nullptr;
  UINT first_constant = 0u;
  UINT constant_count = 4096u;
};

inline void SetComputeConstants(ID3D11DeviceContext* context, ID3D11DeviceContext1* context1, UINT slot,
                                const ConstantBinding& binding) {
  ID3D11Buffer* buffer = binding.buffer;
  // 0 / 4096 is what the getters report for a binding without a range.
  if (context1 != nullptr && buffer != nullptr && (binding.first_constant != 0u || binding.constant_count != 4096u)) {
    UINT first_constant = binding.first_constant;
    UINT constant_count = binding.constant_count;
    context1->CSSetConstantBuffers1(slot, 1u, &buffer, &first_constant, &constant_count);
  } else {
    context->CSSetConstantBuffers(slot, 1u, &buffer);
  }
}

// In front of the tone map draw: its pixel shader inputs are bound.
inline void Measure(reshade::api::command_list* cmd_list) {
  if (!Active()) return;
  auto* device = cmd_list->get_device();
  if (device != state.device || state.measure.handle == 0u || ao_full::state.constants_layout.handle == 0u) return;
  if (state.grid.resource.handle == 0u && !CreateTextures(device)) return;

  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  ID3D11DeviceContext1* context1 = nullptr;
  if (FAILED(context->QueryInterface(__uuidof(ID3D11DeviceContext1), reinterpret_cast<void**>(&context1)))) {
    context1 = nullptr;
  }

  // The draw's inputs: scene (t0), tint LUT (t1), constants (b0, b1).
  ID3D11ShaderResourceView* inputs[2] = {nullptr, nullptr};
  context->PSGetShaderResources(0u, 2u, inputs);
  ConstantBinding constants[2];
  ConstantBinding saved[2];
  for (UINT i = 0u; i < 2u; ++i) {
    if (context1 != nullptr) {
      context1->PSGetConstantBuffers1(i, 1u, &constants[i].buffer, &constants[i].first_constant,
                                      &constants[i].constant_count);
      context1->CSGetConstantBuffers1(kConstantSlot + i, 1u, &saved[i].buffer, &saved[i].first_constant,
                                      &saved[i].constant_count);
    } else {
      context->PSGetConstantBuffers(i, 1u, &constants[i].buffer);
      context->CSGetConstantBuffers(kConstantSlot + i, 1u, &saved[i].buffer);
    }
  }

  if (inputs[0] != nullptr && inputs[1] != nullptr && constants[0].buffer != nullptr && constants[1].buffer != nullptr) {
    const auto saved_uavs = ao_full::SaveUavs(cmd_list);
    for (UINT i = 0u; i < 2u; ++i) SetComputeConstants(context, context1, kConstantSlot + i, constants[i]);
    // UAV first: D3D11 drops an SRV bind of a subresource still bound as UAV.
    ao_full::PushUavs(cmd_list, 0, {state.grid.uav});
    ao_full::PushSrvs(cmd_list, 20, {reshade::api::resource_view{reinterpret_cast<uint64_t>(inputs[0])},
                                     reshade::api::resource_view{reinterpret_cast<uint64_t>(inputs[1])}});
    ao_full::Dispatch(cmd_list, state.measure, kWidth, kHeight);
    ao_full::PushSrvs(cmd_list, 20, {{0u}, {0u}});
    ao_full::RestoreUavs(cmd_list, saved_uavs);
    for (UINT i = 0u; i < 2u; ++i) SetComputeConstants(context, context1, kConstantSlot + i, saved[i]);

    cmd_list->copy_resource(state.grid.resource, state.readback[state.copies % kFrames]);
    ++state.copies;
  }

  // The getters add references.
  for (auto* input : inputs) {
    if (input != nullptr) input->Release();
  }
  for (UINT i = 0u; i < 2u; ++i) {
    if (constants[i].buffer != nullptr) constants[i].buffer->Release();
    if (saved[i].buffer != nullptr) saved[i].buffer->Release();
  }
  if (context1 != nullptr) context1->Release();
}

// The mod's Auto Exposure factor (Tonemap_0x85E777EF.ps_5_0.hlsl), which the measurement lacks.
inline float AutoExposureFactor() {
  const float adaptation = injection->custom_eye_adaptation;
  const bool min_on = injection->custom_auto_exposure_min > 0.f;
  const bool max_on = injection->custom_auto_exposure_max < 10.f;
  if (!(adaptation > 0.f) || (injection->custom_auto_exposure == 1.f && !min_on && !max_on)) return 1.f;
  float target = std::pow(adaptation, injection->custom_auto_exposure);
  if (min_on) target = std::max(target, injection->custom_auto_exposure_min);
  if (max_on) target = std::min(target, injection->custom_auto_exposure_max);
  return target / adaptation;
}

inline void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain*, const reshade::api::rect*,
                      const reshade::api::rect*, uint32_t, const reshade::api::rect*) {
  auto* device = queue->get_device();
  if (injection == nullptr || device != state.device) return;
  if (!Active()) {
    injection->custom_dynamic_contrast = 1.f;
    state.valid = false;  // snap to the first measurement when it is switched on again
    state.gain = 1.f;
    return;
  }

  // The oldest copy in the ring, written kFrames - 1 frames ago.
  if (state.copies >= kFrames) {
    const auto readback = state.readback[state.copies % kFrames];
    std::array<float, kWidth * kHeight> stops = {};
    size_t count = 0u;
    reshade::api::subresource_data mapped = {};
    if (readback.handle != 0u
        && device->map_texture_region(readback, 0u, nullptr, reshade::api::map_access::read_only, &mapped)
        && mapped.data != nullptr) {
      for (uint32_t y = 0u; y < kHeight; ++y) {
        const auto* row = static_cast<const uint8_t*>(mapped.data) + static_cast<size_t>(y) * mapped.row_pitch;
        for (uint32_t x = 0u; x < kWidth; ++x) {
          float luminance = 0.f;
          std::memcpy(&luminance, row + x * sizeof(float), sizeof(float));
          if (!std::isfinite(luminance) || !(luminance > 0.f)) continue;
          const float value = std::log2(luminance);
          if (value > kBlackStops) stops[count++] = value;
        }
      }
      device->unmap_texture_region(readback, 0u);
    }

    // At least a quarter of the image must be something other than black (loading screens, fades).
    if (count >= (kWidth * kHeight) / 4u) {
      std::sort(stops.begin(), stops.begin() + count);
      const auto percentile = [&](float fraction) {
        return stops[std::min(static_cast<size_t>(fraction * static_cast<float>(count)), count - 1u)];
      };
      const float contrast = std::max(percentile(0.9f) - percentile(0.1f), 0.25f);
      const float mid = percentile(0.5f);

      const auto now = std::chrono::steady_clock::now();
      if (!state.valid) {
        state.contrast = contrast;
        state.mid = mid;
        state.valid = true;
      } else {
        const float seconds = std::clamp(std::chrono::duration<float>(now - state.last_update).count(), 0.f, 0.25f);
        const float blend = 1.f - std::exp(-seconds / kSmoothingSeconds);
        state.contrast += (contrast - state.contrast) * blend;
        state.mid += (mid - state.mid) * blend;
      }
      state.last_update = now;
    }
  }

  if (!state.valid || setting_strength <= 0.f) {
    injection->custom_dynamic_contrast = 1.f;
    state.gain = 1.f;
    return;
  }
  state.gain = std::clamp(std::pow(setting_target / state.contrast, setting_strength), 1.f / kMaxGain, kMaxGain);
  // hdr = (linear * factor)^1.1 in the tone map, see the measurement shader.
  state.pivot = std::clamp(std::exp2(state.mid + 1.1f * std::log2(AutoExposureFactor())), 0.02f, 1.f);
  injection->custom_dynamic_contrast = state.gain;
  injection->custom_dynamic_contrast_pivot = state.pivot;
}

inline void Use(DWORD fdw_reason, ShaderInjectData* data) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH:
      injection = data;
      injection->custom_dynamic_contrast = 1.f;
      injection->custom_dynamic_contrast_pivot = 0.18f;
      reshade::register_event<reshade::addon_event::init_device>(OnInitDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      reshade::register_event<reshade::addon_event::present>(OnPresent);
      break;
    case DLL_PROCESS_DETACH:
      reshade::unregister_event<reshade::addon_event::init_device>(OnInitDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::present>(OnPresent);
      break;
  }
}

}  // namespace scene_contrast
