/*
 * Reactive pupils for FFXIV.
 *
 * The iris shaders remap the iris texture radially with r^m_IrisParam.z (r = 1 at the iris edge):
 * the edge stays, a larger exponent widens the pupil. The game never changes it with the light.
 * The generated iris shaders (irises/, scripts/generate_irises.py) scale the exponent by
 * CUSTOM_PUPIL_SCALE, set here from the game's eye adaptation.
 *
 * The adaptation pass (0xB5910EBC, 1x1) writes the adapted exposure: key / adapted scene luminance,
 * clamped to the game's range; the two targets alternate each frame. Behind that draw the target
 * is copied into a ring of staging textures and read on the CPU kReadbackFrames frames later
 * (no stall). Dark scenes have a high exposure, so the pupils widen with it.
 */

#pragma once

#include <DirectXPackedVector.h>
#include <d3d11.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>

#include <include/reshade.hpp>

#include "./shared.h"

namespace pupils {

inline constexpr uint32_t kReadbackFrames = 4u;
// Exposure with vanilla pupils, and the response at full strength (scale = (exposure / reference)^k).
// Measured (Dec 2026): bright daylight 1.0 (Limsa, Garlemald), Gate of Nald day 1.4 / night 2.7,
// Tuliyollal day 1.9 / night 3.3, taverns and houses 3.0, Tuliyollal tavern at night 5.0. The game
// clamps the exposure per zone (Garlemald stays at 1.0, Ul'dah's streets at 3.0 even at noon).
inline constexpr float kReferenceExposure = 2.f;
inline constexpr float kResponse = 1.f;
inline constexpr float kMinScale = 0.6f;  // pupils narrower than this or wider than kMaxScale look wrong
inline constexpr float kMaxScale = 1.6f;

struct State {
  reshade::api::device* device = nullptr;  // first D3D11 device, see ao_full::State
  std::array<reshade::api::resource, kReadbackFrames> readback = {};
  reshade::api::format format = reshade::api::format::unknown;
  uint32_t copies = 0u;
  float exposure = 0.f;  // last value read back, 0: none yet
  bool unsupported_logged = false;
};

inline State state;
inline ShaderInjectData* injection = nullptr;
inline float setting_enabled = 1.f;
inline float setting_strength = 50.f;  // percent

inline bool Enabled() {
  return setting_enabled != 0.f && setting_strength > 0.f;
}

// The readback also drives Auto Exposure (tone map), so it runs when either needs it.
inline bool ReadbackNeeded() {
  return Enabled()
         || (injection != nullptr
             && (injection->custom_auto_exposure != 1.f || injection->custom_auto_exposure_min > 0.f
                 || injection->custom_auto_exposure_max < 10.f));
}

inline void DestroyReadback(reshade::api::device* device) {
  for (auto& resource : state.readback) {
    if (resource.handle != 0u) {
      device->destroy_resource(resource);
    }
    resource = {0u};
  }
  state.format = reshade::api::format::unknown;
  state.copies = 0u;
  state.exposure = 0.f;
}

inline void OnInitDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d11 || state.device != nullptr) return;
  state.device = device;
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device != state.device) return;
  DestroyReadback(device);
  state = {};
}

// Behind the adaptation pass: copies its 1x1 target for the readback.
inline void OnAdaptationDrawn(reshade::api::command_list* cmd_list) {
  auto* device = cmd_list->get_device();
  if (!ReadbackNeeded() || device != state.device) return;

  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  ID3D11RenderTargetView* target_view = nullptr;
  context->OMGetRenderTargets(1u, &target_view, nullptr);
  if (target_view == nullptr) return;
  ID3D11Resource* target = nullptr;
  target_view->GetResource(&target);
  target_view->Release();
  // The game keeps the target alive; the handle (the native pointer) stays valid for the copy.
  const reshade::api::resource source = {reinterpret_cast<uint64_t>(target)};
  target->Release();

  const auto source_desc = device->get_resource_desc(source);
  if (source_desc.texture.format != state.format) {
    DestroyReadback(device);
    auto readback_desc = source_desc;
    readback_desc.heap = reshade::api::memory_heap::gpu_to_cpu;
    readback_desc.usage = reshade::api::resource_usage::copy_dest;
    readback_desc.flags = reshade::api::resource_flags::none;
    for (auto& resource : state.readback) {
      if (!device->create_resource(readback_desc, nullptr, reshade::api::resource_usage::copy_dest, &resource)) {
        DestroyReadback(device);
        return;
      }
    }
    state.format = source_desc.texture.format;
  }
  cmd_list->copy_resource(source, state.readback[state.copies % kReadbackFrames]);
  ++state.copies;
}

inline void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain*, const reshade::api::rect*,
                      const reshade::api::rect*, uint32_t, const reshade::api::rect*) {
  auto* device = queue->get_device();
  if (injection == nullptr || device != state.device) return;
  if (!ReadbackNeeded()) {
    injection->custom_pupil_scale = 1.f;
    injection->custom_eye_adaptation = 0.f;
    return;
  }

  // The oldest copy in the ring, written kReadbackFrames - 1 frames ago.
  if (state.copies >= kReadbackFrames) {
    const auto readback = state.readback[state.copies % kReadbackFrames];
    reshade::api::subresource_data mapped = {};
    if (device->map_texture_region(readback, 0u, nullptr, reshade::api::map_access::read_only, &mapped)
        && mapped.data != nullptr) {
      switch (state.format) {
        case reshade::api::format::r32_float:
        case reshade::api::format::r32g32_float:
        case reshade::api::format::r32g32b32_float:
        case reshade::api::format::r32g32b32a32_float:
          std::memcpy(&state.exposure, mapped.data, sizeof(float));
          break;
        case reshade::api::format::r16_float:
        case reshade::api::format::r16g16_float:
        case reshade::api::format::r16g16b16a16_float: {
          DirectX::PackedVector::HALF half = 0u;
          std::memcpy(&half, mapped.data, sizeof(half));
          state.exposure = DirectX::PackedVector::XMConvertHalfToFloat(half);
          break;
        }
        default:
          if (!state.unsupported_logged) {
            state.unsupported_logged = true;
            const std::string message = "ffxiv: reactive pupils: unsupported adaptation format "
                                        + std::to_string(static_cast<uint32_t>(state.format));
            reshade::log::message(reshade::log::level::warning, message.c_str());
          }
          break;
      }
      device->unmap_texture_region(readback, 0u);
    }
  }

  injection->custom_eye_adaptation = state.exposure;
  if (state.exposure > 0.f && Enabled()) {
    injection->custom_pupil_scale = std::clamp(std::pow(state.exposure / kReferenceExposure, kResponse * setting_strength / 100.f),
                                               kMinScale, kMaxScale);
  } else {
    injection->custom_pupil_scale = 1.f;
  }
}

inline void Use(DWORD fdw_reason, ShaderInjectData* data) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH:
      injection = data;
      injection->custom_pupil_scale = 1.f;
      injection->custom_eye_adaptation = 0.f;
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

}  // namespace pupils
