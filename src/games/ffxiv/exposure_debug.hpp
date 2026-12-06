/*
 * Exposure readout (Color Grading, Advanced): live values of the tone map's constants, to find out
 * which of them follow the game's eye adaptation.
 *
 * Behind the tone map draw (0x85E777EF) its two pixel shader constant buffers (b0 cCommonTexParam,
 * b1 cToneMapParam) are copied into a ring of staging buffers and read on the CPU kFrames frames
 * later (no stall). With D3D11.1 constant buffer offsets (the game's post constants may come from a
 * shared pool) the values are read at the bound offset.
 */

#pragma once

#include <d3d11.h>
#include <d3d11_1.h>

#include <array>
#include <cstdint>
#include <cstring>

#include <include/reshade.hpp>

namespace exposure_debug {

inline constexpr uint32_t kFrames = 4u;
inline constexpr UINT kBufferCount = 2u;
inline constexpr UINT kFloatsPerBuffer[kBufferCount] = {4u, 8u};

struct Slot {
  std::array<ID3D11Buffer*, kBufferCount> staging = {nullptr, nullptr};
  std::array<UINT, kBufferCount> offset_bytes = {0u, 0u};
  bool written = false;
};

struct State {
  ID3D11Device* device = nullptr;  // not owned
  std::array<UINT, kBufferCount> size = {0u, 0u};
  std::array<Slot, kFrames> ring = {};
  uint32_t copies = 0u;
  float common[4] = {};     // cCommonTexParam
  float tone_map[8] = {};   // cToneMapParam[0], cToneMapParam[1]
  bool valid = false;
};

inline State state;
inline bool active = false;  // set each frame by the addon: only captured while the readout is shown

inline void ReleaseBuffer(UINT index) {
  for (auto& slot : state.ring) {
    if (slot.staging[index] != nullptr) {
      slot.staging[index]->Release();
      slot.staging[index] = nullptr;
    }
    slot.written = false;
  }
  state.size[index] = 0u;
}

inline void ReleaseAll() {
  for (UINT i = 0u; i < kBufferCount; ++i) ReleaseBuffer(i);
  state = {};
}

// Behind the tone map draw.
inline void Capture(reshade::api::command_list* cmd_list) {
  if (!active) return;
  auto* device = cmd_list->get_device();
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  auto* native_device = reinterpret_cast<ID3D11Device*>(device->get_native());
  if (state.device == nullptr) state.device = native_device;
  if (state.device != native_device) return;

  auto* context = reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native());
  ID3D11Buffer* buffers[kBufferCount] = {nullptr, nullptr};
  UINT first_constant[kBufferCount] = {0u, 0u};
  UINT constant_count[kBufferCount] = {0u, 0u};
  ID3D11DeviceContext1* context1 = nullptr;
  if (SUCCEEDED(context->QueryInterface(__uuidof(ID3D11DeviceContext1), reinterpret_cast<void**>(&context1)))
      && context1 != nullptr) {
    context1->PSGetConstantBuffers1(0u, kBufferCount, buffers, first_constant, constant_count);
    context1->Release();
  } else {
    context->PSGetConstantBuffers(0u, kBufferCount, buffers);
  }

  auto& slot = state.ring[state.copies % kFrames];
  bool ok = true;
  for (UINT i = 0u; i < kBufferCount; ++i) {
    if (buffers[i] == nullptr) {
      ok = false;
      continue;
    }
    D3D11_BUFFER_DESC desc = {};
    buffers[i]->GetDesc(&desc);
    if (desc.ByteWidth != state.size[i]) {
      ReleaseBuffer(i);
      state.size[i] = desc.ByteWidth;
    }
    if (slot.staging[i] == nullptr) {
      D3D11_BUFFER_DESC staging_desc = {};
      staging_desc.ByteWidth = desc.ByteWidth;
      staging_desc.Usage = D3D11_USAGE_STAGING;
      staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
      if (FAILED(native_device->CreateBuffer(&staging_desc, nullptr, &slot.staging[i]))) {
        slot.staging[i] = nullptr;
        ok = false;
        continue;
      }
    }
    context->CopyResource(slot.staging[i], buffers[i]);
    slot.offset_bytes[i] = first_constant[i] * 16u;
  }
  for (auto* buffer : buffers) {
    if (buffer != nullptr) buffer->Release();
  }
  if (!ok) return;
  slot.written = true;
  ++state.copies;
}

inline void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain*, const reshade::api::rect*,
                      const reshade::api::rect*, uint32_t, const reshade::api::rect*) {
  if (!active || state.device == nullptr || state.copies < kFrames) return;
  if (reinterpret_cast<ID3D11Device*>(queue->get_device()->get_native()) != state.device) return;
  auto& slot = state.ring[state.copies % kFrames];  // the oldest copy
  if (!slot.written) return;

  ID3D11DeviceContext* context = nullptr;
  state.device->GetImmediateContext(&context);
  if (context == nullptr) return;
  float* targets[kBufferCount] = {state.common, state.tone_map};
  bool valid = true;
  for (UINT i = 0u; i < kBufferCount; ++i) {
    const UINT needed = slot.offset_bytes[i] + kFloatsPerBuffer[i] * sizeof(float);
    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (slot.staging[i] == nullptr || needed > state.size[i]
        || FAILED(context->Map(slot.staging[i], 0u, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped))) {
      valid = false;
      continue;
    }
    std::memcpy(targets[i], static_cast<const uint8_t*>(mapped.pData) + slot.offset_bytes[i],
                kFloatsPerBuffer[i] * sizeof(float));
    context->Unmap(slot.staging[i], 0u);
  }
  context->Release();
  if (valid) state.valid = true;
}

inline void OnDestroyDevice(reshade::api::device* device) {
  if (device->get_api() != reshade::api::device_api::d3d11) return;
  if (reinterpret_cast<ID3D11Device*>(device->get_native()) != state.device) return;
  ReleaseAll();
}

inline void Use(DWORD fdw_reason) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH:
      reshade::register_event<reshade::addon_event::present>(OnPresent);
      reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      break;
    case DLL_PROCESS_DETACH:
      reshade::unregister_event<reshade::addon_event::present>(OnPresent);
      reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      break;
  }
}

}  // namespace exposure_debug
