/*
 * Copyright (C) 2024 Ersh
 * SPDX-License-Identifier: MIT
 */

#define ImTextureID ImU64

#define DEBUG_LEVEL_0

#include <d3d11.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <shared_mutex>
#include <span>
#include <vector>

#include <deps/imgui/imgui.h>
#include <include/reshade.hpp>

#include <embed/shaders.h>

#include "../../mods/shader.hpp"
#include "../../mods/swapchain.hpp"
#include "../../utils/platform.hpp"
#include "../../utils/random.hpp"
#include "../../utils/render.hpp"
#include "../../utils/settings.hpp"
#include "../../utils/state.hpp"
#include "../../utils/swapchain.hpp"
#include "./shared.h"

namespace {

ShaderInjectData shader_injection;

}  // namespace

#include "./ao_full.hpp"
#include "./ao_masks.hpp"
#include "./bloom.hpp"
#include "./exposure_debug.hpp"
#include "./scene_contrast.hpp"
#include "./irises.hpp"
#include "./point_lights.hpp"
#include "./pupils.hpp"
#include "./sky_occlusion.hpp"

namespace {

// AO debug view: the game's AO texture (u5 of the main pass; after its two denoise passes it
// holds the final, spatially denoised AO) shown in place of the image in the grading pass.
struct AoDebugView {
  reshade::api::resource resource = {0u};
  reshade::api::resource_view srv = {0u};
} ao_debug;

void ReleaseAoDebugView(reshade::api::device* device) {
  if (ao_debug.srv.handle != 0u) device->destroy_resource_view(ao_debug.srv);
  ao_debug = {};
}

void CaptureAoTexture(reshade::api::command_list* cmd_list) {
  auto uav = renodx::utils::state::GetBoundResourceView(
      cmd_list, reshade::api::shader_stage::compute, reshade::api::descriptor_type::unordered_access_view, 5u);
  if (uav.handle == 0u) return;
  auto* device = cmd_list->get_device();
  auto resource = device->get_resource_from_view(uav);
  if (resource.handle == 0u) return;
  if (resource.handle == ao_debug.resource.handle && ao_debug.srv.handle != 0u) return;

  ReleaseAoDebugView(device);
  auto desc = device->get_resource_desc(resource);
  reshade::api::resource_view srv = {0u};
  if (device->create_resource_view(
          resource, reshade::api::resource_usage::shader_resource,
          reshade::api::resource_view_desc(reshade::api::format_to_default_typed(desc.texture.format)), &srv)) {
    ao_debug.resource = resource;
    ao_debug.srv = srv;
  }
}

void PushAoDebugView(reshade::api::command_list* cmd_list, reshade::api::resource_view view) {
  cmd_list->push_descriptors(
      reshade::api::shader_stage::pixel, reshade::api::pipeline_layout{0u}, 0,
      reshade::api::descriptor_table_update{{}, 10, 0, 1, reshade::api::descriptor_type::texture_shader_resource_view, &view});
}

// Material G-buffers for the light pre-pass lights (not all of them bind them): captured at the
// sun draw, which comes first in the light pre-pass, and pushed to t20/t21. Every sun variant
// captures (the shadowless ones from point_lights::kSuns bind them at t3 or t5); kGBuffer1Slot is
// its G-buffer 1 register (G-buffer 2 follows). Dropped at present: stale views would show whatever the game reuses those
// textures for.
struct LightGBuffers {
  reshade::api::resource_view gbuffer1 = {0u};
  reshade::api::resource_view gbuffer2 = {0u};
} light_gbuffers;

template <uint32_t kGBuffer1Slot>
bool OnSunLightDraw(reshade::api::command_list* cmd_list) {
  light_gbuffers.gbuffer1 = renodx::utils::state::GetBoundResourceView(
      cmd_list, reshade::api::shader_stage::pixel, reshade::api::descriptor_type::shader_resource_view, kGBuffer1Slot);
  light_gbuffers.gbuffer2 = renodx::utils::state::GetBoundResourceView(
      cmd_list, reshade::api::shader_stage::pixel, reshade::api::descriptor_type::shader_resource_view, kGBuffer1Slot + 1u);
  return true;
}

// Also replaced while the sky occlusion is on: the generated lights read the AO without it (.y).
bool OnPointLightReplace(reshade::api::command_list*) {
  return shader_injection.custom_brdf_diffuse != 0.f
         || (shader_injection.custom_sss != 0.f && shader_injection.custom_sss_point_lights != 0.f
             && shader_injection.custom_sss_strength > 0.f)
         || sky_occlusion::Enabled();
}

bool OnPointLightDraw(reshade::api::command_list* cmd_list) {
  if (shader_injection.custom_brdf_diffuse == 0.f) return true;
  // Always bind both slots: without captured G-buffers they are cleared (the shader then stays
  // vanilla), otherwise the bloom pyramid or the motion blur inputs could still be bound there.
  const bool ready = light_gbuffers.gbuffer1.handle != 0u && light_gbuffers.gbuffer2.handle != 0u;
  reshade::api::resource_view views[2] = {ready ? light_gbuffers.gbuffer1 : reshade::api::resource_view{0u},
                                          ready ? light_gbuffers.gbuffer2 : reshade::api::resource_view{0u}};
  cmd_list->push_descriptors(
      reshade::api::shader_stage::pixel, reshade::api::pipeline_layout{0u}, 0,
      reshade::api::descriptor_table_update{{}, 20, 0, 2, reshade::api::descriptor_type::texture_shader_resource_view, views});
  return true;
}

// Motion blur inputs, bound by the game's AO temporal pass 0x595895C7 (compute t0 velocity,
// t3 hardware depth), pushed to the tone map at t20/t21.
struct {
  reshade::api::resource_view velocity = {0u};
  reshade::api::resource_view depth = {0u};
} motion_blur_inputs;

bool OnAoTemporalDraw(reshade::api::command_list* cmd_list) {
  motion_blur_inputs.velocity = renodx::utils::state::GetBoundResourceView(
      cmd_list, reshade::api::shader_stage::compute, reshade::api::descriptor_type::shader_resource_view, 0u);
  motion_blur_inputs.depth = renodx::utils::state::GetBoundResourceView(
      cmd_list, reshade::api::shader_stage::compute, reshade::api::descriptor_type::shader_resource_view, 3u);
  return true;
}

reshade::api::resource_view AoDebugSource() {
  if (ao_full::Active()) return ao_full::ResultView();
  return ao_debug.srv;
}

// AO debug view at t10 of the tone map pass and the grading pass. The tone map always runs, the
// grading pass is skipped in some areas (housing, gpose, some open world zones); where it runs it
// shows the same view again on top of the tone map's.
bool OnAoDebugDraw(reshade::api::command_list* cmd_list) {
  if (shader_injection.custom_ao_debug != 0.f) {
    auto view = AoDebugSource();
    if (view.handle != 0u) PushAoDebugView(cmd_list, view);
  }
  return true;
}

void OnAoDebugDrawn(reshade::api::command_list* cmd_list) {
  if (shader_injection.custom_ao_debug != 0.f && AoDebugSource().handle != 0u) {
    PushAoDebugView(cmd_list, {0u});
  }
}

float settings_mode = 0.f;

bool OnToneMapDraw(reshade::api::command_list* cmd_list) {
  OnAoDebugDraw(cmd_list);
  exposure_debug::active = settings_mode != 0.f;
  exposure_debug::Capture(cmd_list);
  scene_contrast::show_readout = settings_mode != 0.f;
  scene_contrast::Measure(cmd_list);
  if (shader_injection.custom_motion_blur == 0.f) return true;
  // Always bind both slots: without captured inputs they are cleared (the shader then skips the
  // blur), otherwise the point lights' G-buffers could still be bound at t20/t21.
  const bool ready = motion_blur_inputs.velocity.handle != 0u && motion_blur_inputs.depth.handle != 0u;
  reshade::api::resource_view views[2] = {ready ? motion_blur_inputs.velocity : reshade::api::resource_view{0u},
                                          ready ? motion_blur_inputs.depth : reshade::api::resource_view{0u}};
  cmd_list->push_descriptors(
      reshade::api::shader_stage::pixel, reshade::api::pipeline_layout{0u}, 0,
      reshade::api::descriptor_table_update{{}, 20, 0, 2, reshade::api::descriptor_type::texture_shader_resource_view, views});
  return true;
}

void OnDestroyResourceViewLights(reshade::api::device*, reshade::api::resource_view view) {
  if (view.handle == light_gbuffers.gbuffer1.handle) light_gbuffers.gbuffer1 = {0u};
  if (view.handle == light_gbuffers.gbuffer2.handle) light_gbuffers.gbuffer2 = {0u};
  if (view.handle == motion_blur_inputs.velocity.handle) motion_blur_inputs.velocity = {0u};
  if (view.handle == motion_blur_inputs.depth.handle) motion_blur_inputs.depth = {0u};
}

bool OnAoMainPass(reshade::api::command_list* cmd_list) {
  if (shader_injection.custom_ao_debug != 0.f) CaptureAoTexture(cmd_list);
  // Half res GT-VBAO in the game's pass. With the full res passes active, the game's own result
  // is replaced anyway, so its pass stays vanilla (cheap, and the fallback if full res fails).
  return shader_injection.custom_ao_mode == 1.f && shader_injection.custom_ao_resolution == 0.f;
}

// Behind the game's AO main pass: the sky occlusion (CORTAO's main pass reads its horizons), then
// the full res AO's main and denoise passes (both need the game's AO constants that are still bound).
void OnAoMainPassDrawn(reshade::api::command_list* cmd_list) {
  sky_occlusion::OnAoMainPassDrawn(cmd_list);
  ao_full::OnMainPassDrawn(cmd_list);
}

// Passes on the game's image behind the first scene draw into the back buffer, once per frame (after
// DLSS / FSR, before the UI): the scene copy (0x6CFFD968 behind DLSS, 0xB0CE42B9 without; both are
// used elsewhere in the frame too, the back buffer check picks the copy), else the vignette
// composite 0x712EB335 on top of it (the game skips it with its vignette option off). Frames without
// them (loading screens) get neither, ReShade then renders at present as usual.
// - Sharpening (RCAS) and film grain (scene_finish.ps_5_0.hlsl): after the upscaler, which would
//   otherwise accumulate the grain over frames (DLSS) or scale it (FSR1).
// - ReShade Before UI: until the final pass the game's image (the back buffer with scRGB output, its
//   FP16 clone with HDR10) is 2.2 encoded with 1 = UI white; the effects expect the swap chain's
//   encoding (scRGB, or PQ with HDR10 output). The image is copied (scratch) and decoded
//   (reshade_before_ui_*.ps_5_0.hlsl) into the swap chain's current back buffer, the effects run
//   on that, and it is copied (effects_copy) and encoded back into the game's image. The decode pass
//   sharpens, the encode pass adds the film grain. The final pass overwrites the back buffer at present anyway. The effects must render on
//   the back buffer itself: for any other render target ReShade compiles a permutation with an
//   unknown color space, which fails for effects whose uniforms or techniques depend on it (Lilium's
//   HDR shaders). If the passes can't be set up, ReShade renders at present.
float render_reshade_before_ui = 0.f;
bool scene_passes_done = false;

struct ScenePasses {
  reshade::api::resource scratch = {0u};  // copy of the game's image, read by the decode / finish pass
  reshade::api::resource_view scratch_srv = {0u};
  reshade::api::resource_view target = {0u};  // the game's image view the passes were set up for
  renodx::utils::render::RenderPass finish;  // sharpening + film grain without ReShade Before UI
  // ReShade Before UI, set up on first use:
  reshade::api::resource effects_copy = {0u};  // copy of the back buffer after the effects (scratch if same format)
  reshade::api::resource_view effects_copy_srv = {0u};
  reshade::api::resource back_buffer = {0u};
  reshade::api::resource_view back_buffer_rtv = {0u};
  renodx::utils::render::RenderPass decode;
  renodx::utils::render::RenderPass encode;
};
ScenePasses scene_passes;

void DestroyScenePasses(reshade::api::device* device) {
  auto& passes = scene_passes;
  passes.finish.DestroyAll(device);
  passes.decode.DestroyAll(device);
  passes.encode.DestroyAll(device);
  if (passes.effects_copy.handle == passes.scratch.handle) {
    passes.effects_copy = {0u};
    passes.effects_copy_srv = {0u};
  }
  for (auto view : {passes.scratch_srv, passes.effects_copy_srv, passes.back_buffer_rtv}) {
    if (view.handle != 0u) {
      device->destroy_resource_view(view);
    }
  }
  for (auto resource : {passes.scratch, passes.effects_copy}) {
    if (resource.handle != 0u) {
      device->destroy_resource(resource);
    }
  }
  passes = {};
}

// Full screen pass on the game's image size, with the shader data at b13.
void SetupScenePass(renodx::utils::render::RenderPass* pass, reshade::api::resource_view rtv, reshade::api::resource_view srv,
                    reshade::api::format format, std::span<const uint8_t> pixel_shader, const reshade::api::resource_desc& desc) {
  pass->render_target_slots.views = {rtv};
  pass->shader_resource_slots.views = {srv};
  pass->pipeline_subobjects.vertex_shader = __final_vertex_shader;
  pass->pipeline_subobjects.pixel_shader = pixel_shader;
  pass->pipeline_subobjects.render_target_formats = {format};
  pass->auto_generate_render_target_formats = false;
  pass->auto_generate_viewport = false;
  pass->viewports = {{
      .x = 0.f,
      .y = 0.f,
      .width = static_cast<float>(desc.texture.width),
      .height = static_cast<float>(desc.texture.height),
      .min_depth = 0.f,
      .max_depth = 1.f,
  }};
  pass->push_constants = {{{.slot = 13, .space = 0},
                           std::span<const float>(reinterpret_cast<const float*>(&shader_injection),
                                                  sizeof(shader_injection) / sizeof(float))}};
}

// The decode / encode passes and the back buffer view for ReShade Before UI. False if they can't be
// set up (ReShade then renders at present).
bool SetupReShadePasses(reshade::api::device* device, reshade::api::resource back_buffer, reshade::api::resource_view rtv,
                        const reshade::api::resource_desc& image_desc) {
  auto& passes = scene_passes;
  const auto back_buffer_desc = device->get_resource_desc(back_buffer);
  if (back_buffer_desc.texture.width != image_desc.texture.width
      || back_buffer_desc.texture.height != image_desc.texture.height) {
    return false;
  }
  const auto shader_resource = reshade::api::resource_usage::shader_resource;
  const auto image_format = reshade::api::format_to_default_typed(image_desc.texture.format);
  const auto back_buffer_format = reshade::api::format_to_default_typed(back_buffer_desc.texture.format);
  if (!device->create_resource_view(
          back_buffer, reshade::api::resource_usage::render_target,
          reshade::api::resource_view_desc(reshade::api::resource_view_type::texture_2d, back_buffer_format, 0, 1, 0, 1),
          &passes.back_buffer_rtv)) {
    return false;
  }
  passes.back_buffer = back_buffer;
  if (back_buffer_format == image_format) {
    passes.effects_copy = passes.scratch;
    passes.effects_copy_srv = passes.scratch_srv;
  } else if (!device->create_resource(
                 reshade::api::resource_desc(image_desc.texture.width, image_desc.texture.height, 1, 1,
                                             back_buffer_desc.texture.format, 1, reshade::api::memory_heap::gpu_only,
                                             shader_resource | reshade::api::resource_usage::copy_dest),
                 nullptr, shader_resource, &passes.effects_copy)
             || !device->create_resource_view(passes.effects_copy, shader_resource,
                                              reshade::api::resource_view_desc(back_buffer_format), &passes.effects_copy_srv)) {
    return false;
  }
  SetupScenePass(&passes.decode, passes.back_buffer_rtv, passes.scratch_srv, back_buffer_format, __reshade_before_ui_decode, image_desc);
  SetupScenePass(&passes.encode, rtv, passes.effects_copy_srv, image_format, __reshade_before_ui_encode, image_desc);
  return true;
}

// Saves the D3D11 pipeline state that the scene passes change and puts it back afterwards, directly
// on the device context. The game caches its bound state and does not rebind what it thinks is
// still bound (the vignette mask after the scene copy inherits the blend state), so anything the
// passes leave behind leaks into the game's later draws.
class D3D11StateBackup {
 public:
  explicit D3D11StateBackup(ID3D11DeviceContext* context) : context_(context) {
    if (context_ == nullptr) return;
    context_->IAGetInputLayout(&input_layout_);
    context_->IAGetPrimitiveTopology(&topology_);
    context_->IAGetVertexBuffers(0u, kVertexBuffers, vertex_buffers_.data(), strides_.data(), offsets_.data());
    context_->IAGetIndexBuffer(&index_buffer_, &index_format_, &index_offset_);

    context_->VSGetShader(&vertex_shader_, vs_instances_.data(), &vs_instance_count_);
    context_->VSGetConstantBuffers(0u, kConstantBuffers, vs_constant_buffers_.data());
    context_->HSGetShader(&hull_shader_, nullptr, nullptr);
    context_->DSGetShader(&domain_shader_, nullptr, nullptr);
    context_->GSGetShader(&geometry_shader_, nullptr, nullptr);
    context_->PSGetShader(&pixel_shader_, ps_instances_.data(), &ps_instance_count_);
    context_->PSGetConstantBuffers(0u, kConstantBuffers, ps_constant_buffers_.data());
    context_->PSGetShaderResources(0u, kShaderResources, ps_shader_resources_.data());
    context_->PSGetSamplers(0u, kSamplers, ps_samplers_.data());

    context_->RSGetState(&rasterizer_);
    viewport_count_ = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    context_->RSGetViewports(&viewport_count_, viewports_.data());
    scissor_count_ = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
    context_->RSGetScissorRects(&scissor_count_, scissors_.data());

    context_->OMGetBlendState(&blend_, blend_factor_.data(), &sample_mask_);
    context_->OMGetDepthStencilState(&depth_stencil_, &stencil_ref_);
    context_->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, render_targets_.data(), &depth_stencil_view_);
  }

  D3D11StateBackup(const D3D11StateBackup&) = delete;
  D3D11StateBackup& operator=(const D3D11StateBackup&) = delete;

  ~D3D11StateBackup() {
    if (context_ == nullptr) return;
    context_->IASetInputLayout(input_layout_);
    context_->IASetPrimitiveTopology(topology_);
    context_->IASetVertexBuffers(0u, kVertexBuffers, vertex_buffers_.data(), strides_.data(), offsets_.data());
    context_->IASetIndexBuffer(index_buffer_, index_format_, index_offset_);

    context_->VSSetShader(vertex_shader_, vs_instances_.data(), vs_instance_count_);
    context_->VSSetConstantBuffers(0u, kConstantBuffers, vs_constant_buffers_.data());
    context_->HSSetShader(hull_shader_, nullptr, 0u);
    context_->DSSetShader(domain_shader_, nullptr, 0u);
    context_->GSSetShader(geometry_shader_, nullptr, 0u);
    context_->PSSetShader(pixel_shader_, ps_instances_.data(), ps_instance_count_);
    context_->PSSetConstantBuffers(0u, kConstantBuffers, ps_constant_buffers_.data());
    context_->PSSetShaderResources(0u, kShaderResources, ps_shader_resources_.data());
    context_->PSSetSamplers(0u, kSamplers, ps_samplers_.data());

    context_->RSSetState(rasterizer_);
    context_->RSSetViewports(viewport_count_, viewports_.data());
    context_->RSSetScissorRects(scissor_count_, scissors_.data());

    context_->OMSetBlendState(blend_, blend_factor_.data(), sample_mask_);
    context_->OMSetDepthStencilState(depth_stencil_, stencil_ref_);
    context_->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, render_targets_.data(), depth_stencil_view_);

    // The getters add references.
    Release(input_layout_);
    for (auto* buffer : vertex_buffers_) Release(buffer);
    Release(index_buffer_);
    Release(vertex_shader_);
    for (UINT i = 0; i < vs_instance_count_; ++i) Release(vs_instances_[i]);
    for (auto* buffer : vs_constant_buffers_) Release(buffer);
    Release(hull_shader_);
    Release(domain_shader_);
    Release(geometry_shader_);
    Release(pixel_shader_);
    for (UINT i = 0; i < ps_instance_count_; ++i) Release(ps_instances_[i]);
    for (auto* buffer : ps_constant_buffers_) Release(buffer);
    for (auto* view : ps_shader_resources_) Release(view);
    for (auto* sampler : ps_samplers_) Release(sampler);
    Release(rasterizer_);
    Release(blend_);
    Release(depth_stencil_);
    for (auto* view : render_targets_) Release(view);
    Release(depth_stencil_view_);
  }

 private:
  static constexpr UINT kVertexBuffers = 4u;
  static constexpr UINT kConstantBuffers = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
  static constexpr UINT kShaderResources = 16u;
  static constexpr UINT kSamplers = D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT;
  static constexpr UINT kClassInstances = 256u;

  template <typename T>
  static void Release(T* object) {
    if (object != nullptr) object->Release();
  }

  ID3D11DeviceContext* context_ = nullptr;

  ID3D11InputLayout* input_layout_ = nullptr;
  D3D11_PRIMITIVE_TOPOLOGY topology_ = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
  std::array<ID3D11Buffer*, kVertexBuffers> vertex_buffers_ = {};
  std::array<UINT, kVertexBuffers> strides_ = {};
  std::array<UINT, kVertexBuffers> offsets_ = {};
  ID3D11Buffer* index_buffer_ = nullptr;
  DXGI_FORMAT index_format_ = DXGI_FORMAT_UNKNOWN;
  UINT index_offset_ = 0u;

  ID3D11VertexShader* vertex_shader_ = nullptr;
  std::array<ID3D11ClassInstance*, kClassInstances> vs_instances_ = {};
  UINT vs_instance_count_ = kClassInstances;
  std::array<ID3D11Buffer*, kConstantBuffers> vs_constant_buffers_ = {};
  ID3D11HullShader* hull_shader_ = nullptr;
  ID3D11DomainShader* domain_shader_ = nullptr;
  ID3D11GeometryShader* geometry_shader_ = nullptr;
  ID3D11PixelShader* pixel_shader_ = nullptr;
  std::array<ID3D11ClassInstance*, kClassInstances> ps_instances_ = {};
  UINT ps_instance_count_ = kClassInstances;
  std::array<ID3D11Buffer*, kConstantBuffers> ps_constant_buffers_ = {};
  std::array<ID3D11ShaderResourceView*, kShaderResources> ps_shader_resources_ = {};
  std::array<ID3D11SamplerState*, kSamplers> ps_samplers_ = {};

  ID3D11RasterizerState* rasterizer_ = nullptr;
  UINT viewport_count_ = 0u;
  std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports_ = {};
  UINT scissor_count_ = 0u;
  std::array<D3D11_RECT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> scissors_ = {};

  ID3D11BlendState* blend_ = nullptr;
  std::array<FLOAT, 4> blend_factor_ = {};
  UINT sample_mask_ = 0xFFFFFFFFu;
  ID3D11DepthStencilState* depth_stencil_ = nullptr;
  UINT stencil_ref_ = 0u;
  std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> render_targets_ = {};
  ID3D11DepthStencilView* depth_stencil_view_ = nullptr;
};

void OnSceneToBackBufferDrawn(reshade::api::command_list* cmd_list) {
  const bool finish = shader_injection.custom_film_grain != 0.f || shader_injection.custom_sharpening > 0.f;
  if ((!finish && render_reshade_before_ui == 0.f) || scene_passes_done
      || !renodx::utils::swapchain::HasBackBufferRenderTarget(cmd_list)) {
    return;
  }
  auto* cmd_list_data = renodx::utils::data::Get<renodx::utils::swapchain::CommandListData>(cmd_list);
  if (cmd_list_data == nullptr || cmd_list_data->current_render_targets.empty()) return;
  auto rtv = cmd_list_data->current_render_targets[0];
  if (rtv.handle == 0u) return;
  // With HDR10 output the back buffer is cloned to FP16; the game's image is the clone.
  renodx::utils::resource::GetResourceViewInfo(rtv, [&rtv](const auto& info) {
    if (info.clone.handle != 0u) {
      rtv = info.clone;
    }
  });
  auto* device = cmd_list->get_device();
  auto* data = renodx::utils::data::Get<renodx::utils::swapchain::DeviceData>(device);
  if (data == nullptr) return;
  // Not under the lock while rendering: render_effects runs ReShade's effect events.
  std::vector<reshade::api::effect_runtime*> runtimes;
  if (render_reshade_before_ui != 0.f) {
    const std::shared_lock lock(data->mutex);
    runtimes.assign(data->effect_runtimes.begin(), data->effect_runtimes.end());
  }

  auto& passes = scene_passes;
  const auto image = device->get_resource_from_view(rtv);
  const auto image_desc = device->get_resource_desc(image);
  const auto back_buffer = runtimes.empty() ? reshade::api::resource{0u} : runtimes.front()->get_current_back_buffer();
  if (passes.scratch.handle != 0u) {
    const auto scratch_desc = device->get_resource_desc(passes.scratch);
    if (passes.target.handle != rtv.handle
        || (passes.back_buffer.handle != 0u && back_buffer.handle != 0u && passes.back_buffer.handle != back_buffer.handle)
        || scratch_desc.texture.width != image_desc.texture.width
        || scratch_desc.texture.height != image_desc.texture.height
        || scratch_desc.texture.format != image_desc.texture.format) {
      DestroyScenePasses(device);
    }
  }
  if (passes.scratch.handle == 0u) {
    const auto shader_resource = reshade::api::resource_usage::shader_resource;
    const auto image_format = reshade::api::format_to_default_typed(image_desc.texture.format);
    if (!device->create_resource(
            reshade::api::resource_desc(image_desc.texture.width, image_desc.texture.height, 1, 1,
                                        image_desc.texture.format, 1, reshade::api::memory_heap::gpu_only,
                                        shader_resource | reshade::api::resource_usage::copy_dest),
            nullptr, shader_resource, &passes.scratch)
        || !device->create_resource_view(passes.scratch, shader_resource,
                                         reshade::api::resource_view_desc(image_format), &passes.scratch_srv)) {
      DestroyScenePasses(device);
      return;
    }
    passes.target = rtv;
    SetupScenePass(&passes.finish, rtv, passes.scratch_srv, image_format, __scene_finish, image_desc);
  }
  const bool effects = back_buffer.handle != 0u;
  if (effects && passes.back_buffer_rtv.handle == 0u && !SetupReShadePasses(device, back_buffer, rtv, image_desc)) {
    DestroyScenePasses(device);
    return;
  }

  const D3D11StateBackup state_backup(reinterpret_cast<ID3D11DeviceContext*>(cmd_list->get_native()));
  cmd_list->copy_resource(image, passes.scratch);
  if (effects && passes.decode.Render(cmd_list)) {
    scene_passes_done = true;
    for (auto* runtime : runtimes) {
      runtime->render_effects(cmd_list, passes.back_buffer_rtv, passes.back_buffer_rtv);
    }
    cmd_list->copy_resource(back_buffer, passes.effects_copy);
    passes.encode.Render(cmd_list);
  } else if (finish && passes.finish.Render(cmd_list)) {
    scene_passes_done = true;
  }
}

// Cutscene letterbox on displays wider than 16:9: the game renders the full width, then draws both
// bars as one indexed draw (2 quads, 12 indices) of its generic sprite shader 0xF902BB07 into the
// back buffer, right after the scene copy. The shader is used elsewhere too (offscreen, 3 vertices).
float remove_cutscene_letterbox = 0.f;

bool OnDrawIndexedLetterbox(reshade::api::command_list* cmd_list, uint32_t index_count, uint32_t, uint32_t,
                            int32_t, uint32_t) {
  if (remove_cutscene_letterbox == 0.f || index_count != 12u) return false;
  return renodx::utils::state::GetCurrentShaderHash(cmd_list, reshade::api::pipeline_stage::pixel_shader) == 0xF902BB07u
         && renodx::utils::swapchain::HasBackBufferRenderTarget(cmd_list);
}

void OnDestroyResource(reshade::api::device* device, reshade::api::resource resource) {
  if (resource.handle != 0u && resource.handle == ao_debug.resource.handle) ReleaseAoDebugView(device);
}

void OnDestroyDeviceAoDebug(reshade::api::device* device) {
  ReleaseAoDebugView(device);
}

renodx::mods::shader::CustomShaders custom_shaders = {
    {0x85E777EF,
     {
         .crc32 = 0x85E777EF,
         .code = __0x85E777EF,
         .on_draw = &OnToneMapDraw,
         .on_drawn = &OnAoDebugDrawn,
     }},  // Tone map (luminance tint LUT), motion blur inputs at t20/t21, AO debug view at t10
    CustomShaderEntry(0xF8F57F0A),  // Saturate copy (SDR clip)
    {0x1F264D17,
     {
         .crc32 = 0x1F264D17,
         .code = __0x1F264D17,
         .on_draw = &OnAoDebugDraw,
         .on_drawn = &OnAoDebugDrawn,
     }},  // Color grading LUT + filters (7.2+), AO debug view
    {0xB88AE7DF,
     {
         .crc32 = 0xB88AE7DF,
         .code = __0xB88AE7DF,
         .on_replace = &OnAoMainPass,
         .on_drawn = &OnAoMainPassDrawn,
     }},  // AO main pass (XeGTAO -> GT-VBAO), full res main + denoise + sky occlusion behind it
    {0x595895C7,
     {
         .crc32 = 0x595895C7,
         .on_draw = &OnAoTemporalDraw,
         .on_drawn = &ao_full::OnTemporalPassDrawn,
     }},  // AO temporal pass (not replaced), full res temporal behind it
    {0x18A005E9,
     {
         .crc32 = 0x18A005E9,
         .on_draw = &ao_full::OnViewDepthDraw,
     }},  // Full res view depth (not replaced), capture of full res depth + normals
    {0xD31DE90F,
     {
         .crc32 = 0xD31DE90F,
         .code = __0xD31DE90F,
         .on_drawn = &bloom::OnBrightPassDrawn,
     }},  // Bloom bright pass (threshold, knee), bloom pyramid behind it
    {0x1E38C801,
     {
         .crc32 = 0x1E38C801,
         .code = __0x1E38C801,
         .on_draw = &bloom::OnMergeDraw,
         .on_drawn = &bloom::OnMergeDrawn,
     }},  // Bloom merge (strength, saturation), pyramid result at t20
    CustomShaderEntry(0xFE5B6B3E),  // Bloom pass 1 vs (radius)
    CustomShaderEntry(0x9B242D09),  // Bloom pass 2 vs (radius)
    CustomShaderEntry(0xCDC56365),  // Vignette
    // Scene copy into the back buffer (behind DLSS / without), vignette composite: ReShade before UI
    {0x6CFFD968, {.crc32 = 0x6CFFD968, .on_drawn = &OnSceneToBackBufferDrawn}},
    {0xB0CE42B9, {.crc32 = 0xB0CE42B9, .on_drawn = &OnSceneToBackBufferDrawn}},
    {0x712EB335, {.crc32 = 0x712EB335, .on_drawn = &OnSceneToBackBufferDrawn}},
    {0xB5910EBC, {.crc32 = 0xB5910EBC, .on_drawn = &pupils::OnAdaptationDrawn}},  // eye adaptation (1x1)
    CustomShaderEntry(0xF6E81A1B),  // Fullscreen gamma + filter LUT
    // Sun light (light pre-pass): diffuse BRDF and contact shadows. Every variant binds the material
    // G-buffers 1/2 at t4/t5 and captures them for the point lights drawn after it.
#define SUN_LIGHT_ENTRY(crc) {crc, {.crc32 = crc, .code = __##crc, .on_draw = &OnSunLightDraw<4u>}}
    SUN_LIGHT_ENTRY(0x9DC59665),  // opaque, 3 fake specular lights (main)
    SUN_LIGHT_ENTRY(0xEEB01C17),  // opaque, 2 fake specular lights
    SUN_LIGHT_ENTRY(0xEFF706B6),  // opaque, 1 fake specular light
    SUN_LIGHT_ENTRY(0xABA675C4),  // semi transparent layer
    SUN_LIGHT_ENTRY(0x5FA9D33C),  // underwater
    SUN_LIGHT_ENTRY(0x0E4B9506),  // underwater, 1 fake specular light
    SUN_LIGHT_ENTRY(0x71EEC21F),  // underwater, 2 fake specular lights
    SUN_LIGHT_ENTRY(0x6A2EEAD2),  // underwater, 3 fake specular lights
#undef SUN_LIGHT_ENTRY
};


renodx::utils::settings::Setting* output_mode_setting = nullptr;
renodx::utils::settings::Setting* peak_nits_setting = nullptr;
renodx::utils::settings::Setting* game_nits_setting = nullptr;
renodx::utils::settings::Setting* ui_nits_setting = nullptr;

bool IsHdrDisplay() { return shader_injection.custom_sdr_display == 0.f; }
float active_output_mode = 0.f;

// Simple hides the fine tuning sliders (their values still apply).
bool IsAdvancedMode() { return settings_mode != 0.f; }

// AO sliders each mode keeps for itself (GT-VBAO, CORTAO): one setting per mode on the same slider,
// shown only while its mode is active. ApplyDerivedSettings copies the active mode's values into the
// shader data. CORTAO keeps the keys from when the sliders were shared (users' values stay with it),
// GT-VBAO's keys end in "GTVBAO". Vanilla uses CORTAO's (only the debug view applies there).
struct AoModeValues {
  float quality = 0.f;
  float strength = 0.f;
  float radius = 0.f;
  float sky_occlusion_on = 0.f;
  float sky_occlusion = 0.f;
  float sky_occlusion_range = 0.f;
  float sky_occlusion_quality = 0.f;
};
AoModeValues ao_gtvbao_values;
AoModeValues ao_cortao_values;

// Resolution stays visible (greyed out) with CORTAO, so the sliders below don't jump; its tooltip
// then says why.
renodx::utils::settings::Setting* ao_resolution_setting = nullptr;
constexpr const char* AO_RESOLUTION_TOOLTIP =
    "Half: in the game's passes (half resolution, as vanilla).\n"
    "Full: the mod's own passes at full resolution (main, denoise, temporal), replaces the game's result.\n"
    "Falls back to half automatically if the game's full res inputs are not found.";
constexpr const char* AO_RESOLUTION_CORTAO_TOOLTIP =
    "CORTAO always runs at full resolution. This switch only applies to GT-VBAO.";

AoModeValues& AoValues(float mode) {
  if (mode == ao_full::kModeGtvbao) return ao_gtvbao_values;
  return ao_cortao_values;
}

// Menu values that reach the shaders combined (the shaders keep their encoding): Diffuse BRDF 4 =
// lights off (debug), point light contact shadows 2 = their mask (debug).
float brdf_diffuse = 3.f;
float brdf_lights_off = 0.f;
float sss_point_lights = 1.f;
float sss_point_lights_mask = 0.f;

void ApplyDerivedSettings() {
  const auto& values = AoValues(shader_injection.custom_ao_mode);
  shader_injection.custom_ao_quality = values.quality;
  shader_injection.custom_ao_strength = values.strength;
  shader_injection.custom_ao_radius = values.radius;
  shader_injection.custom_sky_occlusion = values.sky_occlusion_on != 0.f ? values.sky_occlusion : 0.f;
  shader_injection.custom_sky_occlusion_range = values.sky_occlusion_range;
  shader_injection.custom_sky_occlusion_quality = values.sky_occlusion_quality;
  shader_injection.custom_brdf_diffuse = brdf_lights_off != 0.f ? 4.f : std::min(brdf_diffuse, 3.f);
  shader_injection.custom_sss_point_lights = sss_point_lights == 0.f ? 0.f : (sss_point_lights_mask != 0.f ? 2.f : 1.f);
  if (ao_resolution_setting != nullptr) {
    ao_resolution_setting->tooltip = (shader_injection.custom_ao_mode == ao_full::kModeCortao
                                          ? AO_RESOLUTION_CORTAO_TOOLTIP
                                          : AO_RESOLUTION_TOOLTIP);
  }
}

renodx::utils::settings::Setting* AoModeSetting(float mode, renodx::utils::settings::Setting setting) {
  if (mode == ao_full::kModeGtvbao) {
    setting.key += "GTVBAO";
  }
  setting.is_visible = [mode, visible = setting.is_visible]() {
    return shader_injection.custom_ao_mode == mode && visible();
  };
  setting.on_change_value = [](float, float) { ApplyDerivedSettings(); };
  return new renodx::utils::settings::Setting(std::move(setting));
}

bool IsAoModeAdvanced(float mode) { return shader_injection.custom_ao_mode == mode && IsAdvancedMode(); }

renodx::utils::settings::Setting* AoQualitySetting(float mode) {
  const bool gtvbao = mode == ao_full::kModeGtvbao;
  return AoModeSetting(mode, {
      .key = "AOQuality",
      .binding = &AoValues(mode).quality,
      .value_type = renodx::utils::settings::SettingValueType::INTEGER,
      .default_value = gtvbao ? 1.f : 3.f,
      .label = "Quality",
      .section = "Ambient Occlusion",
      .tooltip = gtvbao ? "Directions x steps per pixel. Low 4x4, Medium 6x6, High 8x8, Ultra 9x12 (vanilla 6x3).\n"
                          "Ultra costs a lot more than Medium."
                        : "Occluder samples per pixel (16 rays). Low 8, Medium 12, High 16, Ultra 24.",
      .labels = {"Low", "Medium", "High", "Ultra"},
  });
}

renodx::utils::settings::Setting* AoStrengthSetting(float mode) {
  return AoModeSetting(mode, {
      .key = "AOStrength",
      .binding = &AoValues(mode).strength,
      .default_value = 100.f,
      .label = "Strength",
      .section = "Ambient Occlusion",
      .max = 200.f,
      .parse = [](float value) { return value * 0.01f; },
  });
}

renodx::utils::settings::Setting* AoRadiusSetting(float mode) {
  return AoModeSetting(mode, {
      .key = "AORadius",
      .binding = &AoValues(mode).radius,
      .default_value = 80.f,
      .label = "Radius",
      .section = "Ambient Occlusion",
      .tooltip = "Scales the game's AO radius.",
      .min = 25.f,
      .max = 300.f,
      .parse = [](float value) { return value * 0.01f; },
      .is_visible = &IsAdvancedMode,
  });
}

bool SkyOcclusionAvailable() {
  return shader_injection.custom_ao_mode == ao_full::kModeCortao || shader_injection.custom_ao_resolution != 0.f;
}

renodx::utils::settings::Setting* SkyOcclusionToggleSetting(float mode) {
  return AoModeSetting(mode, {
      .key = "AOSkyOcclusionOn",
      .binding = &AoValues(mode).sky_occlusion_on,
      .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
      .default_value = 0.f,
      .label = "Sky Occlusion",
      .section = "Ambient Occlusion",
      .tooltip = "Large scale AO: darkens the ambient light under roofs, trees and overhangs, between buildings and\n"
                 "below cliffs, also where screen space AO can't see the cover. Built from a top down height map of\n"
                 "everything that casts sun shadows.\n"
                 "Only works where the game draws sun shadows: no effect in caves and some areas without open sky\n"
                 "(e.g. dense forests).\n"
                 "Needs full resolution AO (CORTAO or GT-VBAO Full).",
      .is_enabled = &SkyOcclusionAvailable,
  });
}

renodx::utils::settings::Setting* SkyOcclusionSetting(float mode) {
  return AoModeSetting(mode, {
      .key = "AOSkyOcclusionStrength",
      .binding = &AoValues(mode).sky_occlusion,
      .default_value = 30.f,
      .label = "Sky Occlusion Strength",
      .section = "Ambient Occlusion",
      .tooltip = "How much the sky occlusion darkens the ambient light. 100 = the full physical amount, which looks\n"
                 "too dark in many interiors (the game's ambient there is already authored dark).",
      .max = 100.f,
      .is_enabled = [mode]() { return AoValues(mode).sky_occlusion_on != 0.f && SkyOcclusionAvailable(); },
      .parse = [](float value) { return value * 0.01f; },
  });
}

renodx::utils::settings::Setting* SkyOcclusionRangeSetting(float mode) {
  return AoModeSetting(mode, {
      .key = "AOSkyOcclusionRange",
      .binding = &AoValues(mode).sky_occlusion_range,
      .default_value = 256.f,
      .label = "Sky Occlusion Range",
      .section = "Ambient Occlusion",
      .tooltip = "How far around each pixel the sky occlusion looks for cover, in meters.\n"
                 "Large values let mountains and big buildings give cover far away. Limited by the game's\n"
                 "shadow distance: beyond it the game draws no shadow casters (the log lists the cascades' extent).",
      .min = 8.f,
      .max = 1024.f,
      .format = "%.0f m",
      .is_enabled = &sky_occlusion::Enabled,
      .is_visible = &IsAdvancedMode,
  });
}

renodx::utils::settings::Setting* SkyOcclusionQualitySetting(float mode) {
  return AoModeSetting(mode, {
      .key = "AOSkyOcclusionQuality",
      .binding = &AoValues(mode).sky_occlusion_quality,
      .value_type = renodx::utils::settings::SettingValueType::INTEGER,
      .default_value = 1.f,
      .label = "Sky Occlusion Quality",
      .section = "Ambient Occlusion",
      .tooltip = mode == ao_full::kModeGtvbao
                     ? "Directions searched per frame: Performance 4, Quality 8.\n"
                       "The search rotates every frame and the AO's temporal pass averages it; Performance can\n"
                       "show a little more noise right after fast camera moves."
                     : "Steps per direction: Performance 4, Quality 6.\n"
                       "The search rotates every frame and the AO's temporal pass averages it; Performance can\n"
                       "show a little more noise right after fast camera moves.",
      .labels = {"Performance", "Quality"},
      .is_enabled = &sky_occlusion::Enabled,
      .is_visible = &IsAdvancedMode,
  });
}

renodx::utils::settings::Settings settings = {
    new renodx::utils::settings::Setting{
        .key = "SettingsMode",
        .binding = &settings_mode,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .can_reset = false,
        .label = "Settings Mode",
        .tooltip = "Simple: the main settings. Advanced: all sliders for fine tuning.\n"
                   "Hidden sliders keep their values.",
        .labels = {"Simple", "Advanced"},
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .key = "ToneMapType",
        .binding = &shader_injection.tone_map_type,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 2.f,
        .can_reset = true,
        .label = "Tone Mapper",
        .section = "Tone Mapping",
        .tooltip = "Vanilla: the game's SDR look (clipped).\n"
                   "None: no tone mapping, highlights clip at the peak.\n"
                   "PsychoV: perceptual mapper, its Contrast / Saturation work on cone response.\n"
                   "RenoDRT: RenoDX's standard filmic mapper, soft highlight rolloff.\n"
                   "Neutral: keeps everything up to the game's white as it is, only rolls the\n"
                   "highlights above it off towards the peak. Closest to vanilla.",
        .labels = {"Vanilla", "None", "PsychoV", "RenoDRT", "Neutral"},
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::TEXT,
        .label = "SDR display (Windows HDR off): brightness fixed at 80 nits (and SDR gamma with scRGB output).",
        .section = "Tone Mapping",
        .tint = 0x5F9FFF,
        .is_visible = []() { return !IsHdrDisplay(); },
    },
    peak_nits_setting = new renodx::utils::settings::Setting{
        .key = "ToneMapPeakNits",
        .binding = &shader_injection.peak_white_nits,
        .default_value = 1000.f,
        .can_reset = true,
        .label = "Peak Brightness",
        .section = "Tone Mapping",
        .tooltip = "Sets the value of peak white in nits",
        .min = 48.f,
        .max = 4000.f,
        .is_enabled = &IsHdrDisplay,
    },
    game_nits_setting = new renodx::utils::settings::Setting{
        .key = "ToneMapGameNits",
        .binding = &shader_injection.diffuse_white_nits,
        .default_value = 203.f,
        .label = "Game Brightness",
        .section = "Tone Mapping",
        .tooltip = "Sets the value of 100% white in nits",
        .min = 48.f,
        .max = 500.f,
        .is_enabled = &IsHdrDisplay,
    },
    ui_nits_setting = new renodx::utils::settings::Setting{
        .key = "ToneMapUINits",
        .binding = &shader_injection.graphics_white_nits,
        .default_value = 203.f,
        .label = "UI Brightness",
        .section = "Tone Mapping",
        .tooltip = "Sets the brightness of UI and HUD elements in nits",
        .min = 48.f,
        .max = 500.f,
        .is_enabled = &IsHdrDisplay,
    },
    new renodx::utils::settings::Setting{
        .key = "WhitePoint",
        .binding = &shader_injection.swap_chain_custom_color_space,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "White Point",
        .section = "Tone Mapping",
        .tooltip = "Applied at the output, affects game and UI.",
        .labels = {"US Modern (D65)", "JPN Modern (D93)"},
        .is_visible = &IsAdvancedMode,
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeExposure",
        .binding = &shader_injection.tone_map_exposure,
        .default_value = 1.f,
        .label = "Exposure",
        .section = "Color Grading",
        .max = 2.f,
        .format = "%.2f",
        .is_enabled = []() { return shader_injection.tone_map_type >= 1; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeAutoExposure",
        .binding = &shader_injection.custom_auto_exposure,
        .default_value = 100.f,
        .label = "Auto Exposure",
        .section = "Color Grading",
        .tooltip = "Strength of the game's eye adaptation. 100 = vanilla, 0 = off.\n"
                   "Advanced mode shows the live value (E) below.",
        .max = 150.f,
        .format = "%.0f%%",
        .is_enabled = []() { return shader_injection.tone_map_type >= 1; },
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeAutoExposureMin",
        .binding = &shader_injection.custom_auto_exposure_min,
        .default_value = 0.f,
        .label = "Auto Exposure Min",
        .section = "Color Grading",
        .tooltip = "The eye adaptation never goes below this (1 = bright daylight). 0 = off.\n"
                   "Raise it so the image doesn't dim as much when you walk into bright light.\n"
                   "Above 1 also brightens daylight: lower Exposure to make up for it.",
        .max = 5.f,
        .format = "%.2f",
        .is_enabled = []() { return shader_injection.tone_map_type >= 1; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeAutoExposureMax",
        .binding = &shader_injection.custom_auto_exposure_max,
        .default_value = 10.f,
        .label = "Auto Exposure Max",
        .section = "Color Grading",
        .tooltip = "The eye adaptation never goes above this (dark interiors are around 3 - 5). 10 = off.\n"
                   "Lower it so dark places don't get brightened as much.",
        .min = 1.f,
        .max = 10.f,
        .format = "%.2f",
        .is_enabled = []() { return shader_injection.tone_map_type >= 1; },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::CUSTOM,
        .section = "Color Grading",
        .on_draw = []() {
          if (!exposure_debug::state.valid) {
            ImGui::TextUnformatted("Exposure readout: waiting for the tone map...");
            return false;
          }
          const auto& s = exposure_debug::state;
          ImGui::Text("A  game exposure      %.4f", s.common[1]);
          ImGui::Text("B  common (x, z, w)   %.4f  %.4f  %.4f", s.common[0], s.common[2], s.common[3]);
          ImGui::Text("C  tone map [0]       %.4f  %.4f  %.4f  %.4f", s.tone_map[0], s.tone_map[1], s.tone_map[2], s.tone_map[3]);
          ImGui::Text("D  tone map [1]       %.4f  %.4f  %.4f  %.4f", s.tone_map[4], s.tone_map[5], s.tone_map[6], s.tone_map[7]);
          if (pupils::state.exposure > 0.f) {
            ImGui::Text("E  eye adaptation     %.4f", pupils::state.exposure);
          } else {
            ImGui::TextUnformatted("E  eye adaptation     (move Auto Exposure or turn on Reactive Pupils)");
          }
          if (scene_contrast::state.valid) {
            ImGui::Text("F  scene contrast     %.2f stops   (gain %.2f, mid %.3f)", scene_contrast::state.contrast,
                        scene_contrast::state.gain, std::exp2(scene_contrast::state.mid));
          } else {
            ImGui::TextUnformatted("F  scene contrast     (not with Vanilla, waiting...)");
          }
          return false;
        },
        .is_visible = []() { return IsAdvancedMode(); },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeHighlights",
        .binding = &shader_injection.tone_map_highlights,
        .default_value = 50.f,
        .label = "Highlights",
        .section = "Color Grading",
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 2.f; },
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeShadows",
        .binding = &shader_injection.tone_map_shadows,
        .default_value = 50.f,
        .label = "Shadows",
        .section = "Color Grading",
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 2.f; },
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeContrast",
        .binding = &shader_injection.tone_map_contrast,
        .default_value = 50.f,
        .label = "Contrast",
        .section = "Color Grading",
        .tooltip = "Contrast of the tone mapper (PsychoV: cone response). 50 = neutral.\n"
                   "Dynamic Contrast and Lower / Upper Gray stack with it: keep it at 50 when using them.",
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 2.f; },
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeDynamicContrast",
        .binding = &scene_contrast::setting_strength,
        .default_value = 0.f,
        .label = "Dynamic Contrast",
        .section = "Color Grading",
        .tooltip = "Evens out the contrast between zones: adds contrast to flat, washed out scenes and\n"
                   "takes some away from harsh ones, steering towards the Target below. 0 = off.\n"
                   "Works in HDR before the tone mapper; black and bright highlights are kept.",
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeDynamicContrastHighlights",
        .binding = &shader_injection.custom_dynamic_contrast_highlights,
        .default_value = 50.f,
        .label = "Dynamic Contrast Highlights",
        .section = "Color Grading",
        .tooltip = "How much Dynamic Contrast changes the brighter half of the image.\n"
                   "100 = as much as the darker half, 0 = it only works on the darker half.",
        .max = 100.f,
        .format = "%.0f%%",
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeDynamicContrastTarget",
        .binding = &scene_contrast::setting_target,
        .default_value = 3.f,
        .label = "Dynamic Contrast Target",
        .section = "Color Grading",
        .tooltip = "The scene contrast Dynamic Contrast steers towards, in stops.\n"
                   "Advanced mode shows the live value (F, scene contrast): stand in a place that looks\n"
                   "right to you and set this to that number.",
        .min = 1.f,
        .max = 6.f,
        .format = "%.1f",
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeLowerGray",
        .binding = &shader_injection.custom_lower_gray,
        .default_value = 50.f,
        .label = "Lower Gray",
        .section = "Color Grading",
        .tooltip = "Curve handle in the lower midtones (around 25% of the signal, 2 stops below mid gray).\n"
                   "50 = vanilla, lower darkens them, higher brightens them (0 / 100 = one stop).\n"
                   "Black stays black. Lower Gray down + Upper Gray up = more contrast, the reverse = less.",
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
        .parse = [](float value) { return (value - 50.f) * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeUpperGray",
        .binding = &shader_injection.custom_upper_gray,
        .default_value = 50.f,
        .label = "Upper Gray",
        .section = "Color Grading",
        .tooltip = "Curve handle in the upper midtones (around 75% of the signal, 1.6 stops above mid gray).\n"
                   "50 = vanilla, lower darkens them, higher brightens them (0 / 100 = one stop).\n"
                   "Bright HDR highlights stay. Set both the same way to move the whole midtone range.",
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
        .parse = [](float value) { return (value - 50.f) * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeSaturation",
        .binding = &shader_injection.tone_map_saturation,
        .default_value = 50.f,
        .label = "Saturation",
        .section = "Color Grading",
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 2.f; },
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeGamutExpansion",
        .binding = &shader_injection.custom_gamut_expansion,
        .default_value = 0.f,
        .label = "Gamut Expansion",
        .section = "Color Grading",
        .tooltip = "Pushes colors that are already strong further into your display's wide color gamut.\n"
                   "Grays, pastels and skin barely change. 0 = off. Hue is kept; use the per color\n"
                   "Saturation sliders below to hold single colors back.",
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeRedSaturation",
        .binding = &shader_injection.custom_saturation_red,
        .default_value = 50.f,
        .label = "Red Saturation",
        .section = "Color Grading",
        .tooltip = "Reds (BT.709 red, blood, red cloth).\n"
                   "50 = like the other colors (the Saturation slider), lower = less, higher = more (100 = double).",
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeOrangeSaturation",
        .binding = &shader_injection.custom_saturation_orange,
        .default_value = 50.f,
        .label = "Orange Saturation",
        .section = "Color Grading",
        .tooltip = "Oranges, also skin tones: lower it carefully.\n"
                   "50 = like the other colors (the Saturation slider), lower = less, higher = more (100 = double).",
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeYellowSaturation",
        .binding = &shader_injection.custom_saturation_yellow,
        .default_value = 50.f,
        .label = "Yellow Saturation",
        .section = "Color Grading",
        .tooltip = "Yellows, gold, sand, dry grass.\n"
                   "50 = like the other colors (the Saturation slider), lower = less, higher = more (100 = double).",
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeGreenSaturation",
        .binding = &shader_injection.custom_saturation_green,
        .default_value = 50.f,
        .label = "Green Saturation",
        .section = "Color Grading",
        .tooltip = "Greens: grass, foliage, green lights.\n"
                   "50 = like the other colors (the Saturation slider), lower = less, higher = more (100 = double).",
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeCyanSaturation",
        .binding = &shader_injection.custom_saturation_cyan,
        .default_value = 50.f,
        .label = "Cyan Saturation",
        .section = "Color Grading",
        .tooltip = "Cyans and teals: water, aether glow.\n"
                   "50 = like the other colors (the Saturation slider), lower = less, higher = more (100 = double).",
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeBlueSaturation",
        .binding = &shader_injection.custom_saturation_blue,
        .default_value = 50.f,
        .label = "Blue Saturation",
        .section = "Color Grading",
        .tooltip = "Blues, also the sky.\n"
                   "50 = like the other colors (the Saturation slider), lower = less, higher = more (100 = double).",
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradePurpleSaturation",
        .binding = &shader_injection.custom_saturation_purple,
        .default_value = 50.f,
        .label = "Purple Saturation",
        .section = "Color Grading",
        .tooltip = "Purples, magentas and pinks.\n"
                   "50 = like the other colors (the Saturation slider), lower = less, higher = more (100 = double).",
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 1.f; },
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeLUTStrength",
        .binding = &shader_injection.custom_lut_strength,
        .default_value = 100.f,
        .label = "LUT Strength",
        .section = "Color Grading",
        .tooltip = "Strength of the game's color grading LUT and filters.",
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 1; },
        .parse = [](float value) { return value * 0.01f; },
        .is_visible = &IsAdvancedMode,
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeBlackFloorOffset",
        .binding = &shader_injection.custom_black_floor_offset,
        .default_value = -0.02f,
        .label = "Black Floor Offset",
        .section = "Color Grading",
        .tooltip = "Offset for the black lift of the game's color filter. It never goes negative.\n"
                   "The game often uses about 0.02 to brighten darker scenes slightly, -0.02 removes that.",
        .min = -0.1f,
        .max = 0.f,
        .format = "%.3f",
        .is_enabled = []() { return shader_injection.tone_map_type >= 1; },
        .is_visible = &IsAdvancedMode,
    },
    new renodx::utils::settings::Setting{
        .key = "ColorGradeHueShift",
        .binding = &shader_injection.custom_hue_shift,
        .default_value = 100.f,
        .label = "Hue Shift",
        .section = "Color Grading",
        .tooltip = "Hue of bright saturated colors. 0 = the light's own color, 100 = the vanilla look\n"
                   "(the game clips every color channel, e.g. purple neon turns pink).",
        .max = 100.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 1; },
        .parse = [](float value) { return value * 0.01f; },
        .is_visible = &IsAdvancedMode,
    },
    new renodx::utils::settings::Setting{
        .key = "FxVignette",
        .binding = &shader_injection.custom_vignette,
        .default_value = 100.f,
        .label = "Vignette",
        .section = "Effects",
        .tooltip = "Vignette strength, if enabled in the game options.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "FxSharpening",
        .binding = &shader_injection.custom_sharpening,
        .default_value = 0.f,
        .label = "Sharpening",
        .section = "Effects",
        .tooltip = "AMD FidelityFX RCAS (robust contrast adaptive sharpening) after the upscaler (DLSS, FSR), before the\n"
                   "film grain and the UI. Sharpens edges without halos or clipping. 0 = off.\n"
                   "Don't combine it with the upscaler's own sharpening (e.g. OptiScaler).",
        .max = 100.f,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "FxFilmGrain",
        .binding = &shader_injection.custom_film_grain,
        .default_value = 0.f,
        .label = "Film Grain",
        .section = "Effects",
        .tooltip = "RenoDX perceptual film grain, game image only. Above 100 stronger than RenoDX's usual maximum.",
        .max = 200.f,
        .is_enabled = []() { return shader_injection.tone_map_type >= 1; },
        .parse = [](float value) { return value * 0.02f; },
    },
    new renodx::utils::settings::Setting{
        .key = "RemoveCutsceneLetterbox",
        .binding = &remove_cutscene_letterbox,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Remove Cutscene Letterbox",
        .section = "Effects",
        .tooltip = "Removes the black bars at the sides of cutscenes on displays wider than 16:9.\n"
                   "The shots are framed for 16:9: the sides can show unfinished scenery.",
    },
    new renodx::utils::settings::Setting{
        .key = "RenderReShadeBeforeUI",
        .binding = &render_reshade_before_ui,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "ReShade Before UI",
        .section = "Effects",
        .tooltip = "Renders the ReShade effects onto the game image before the UI is drawn.\n"
                   "Where the game draws no scene (loading screens), they run at the end of the frame as usual.",
    },
    new renodx::utils::settings::Setting{
        .key = "FxBloom",
        .binding = &shader_injection.custom_bloom,
        .default_value = 100.f,
        .label = "Bloom",
        .section = "Bloom",
        .tooltip = "Linear scale of the game's bloom. 100 = vanilla, 0 = off.",
        .max = 200.f,
        .parse = [](float value) { return value * 0.01f; },
    },
    new renodx::utils::settings::Setting{
        .key = "FxBloomMode",
        .binding = &shader_injection.custom_bloom_mode,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .label = "Bloom Type",
        .section = "Bloom",
        .tooltip = "Vanilla: the game's two blur levels.\n"
                   "Pyramid: six levels, a wider and smoother glow (Jimenez, Call of Duty: AW).\n"
                   "Both use the game's threshold and the settings below.",
        .labels = {"Vanilla", "Pyramid"},
    },
    new renodx::utils::settings::Setting{
        .key = "FxBloomSaturation",
        .binding = &shader_injection.custom_bloom_saturation,
        .default_value = 50.f,
        .label = "Bloom Saturation",
        .section = "Bloom",
        .tooltip = "Brightness driven color push of the bloom. 50 = vanilla, lower is greyer, higher more colorful.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.02f; },
        .is_visible = &IsAdvancedMode,
    },
    new renodx::utils::settings::Setting{
        .key = "FxBloomThreshold",
        .binding = &shader_injection.custom_bloom_threshold,
        .default_value = 0.f,
        .label = "Bloom Threshold Lift",
        .section = "Bloom",
        .tooltip = "Added to the game's bloom threshold. 0 = vanilla, higher stops mid-bright surfaces from glowing.",
        .max = 1.f,
        .format = "%.2f",
        .is_visible = &IsAdvancedMode,
    },
    new renodx::utils::settings::Setting{
        .key = "FxBloomKnee",
        .binding = &shader_injection.custom_bloom_knee,
        .default_value = 0.f,
        .label = "Bloom Knee",
        .section = "Bloom",
        .tooltip = "Soft transition around the threshold. A lifted threshold already gets half its lift as knee.",
        .max = 1.f,
        .format = "%.2f",
        .is_visible = &IsAdvancedMode,
    },
    new renodx::utils::settings::Setting{
        .key = "FxBloomRadius",
        .binding = &shader_injection.custom_bloom_radius,
        .default_value = 100.f,
        .label = "Bloom Radius",
        .section = "Bloom",
        .tooltip = "Radius of the game's bloom. Pyramid: how much of the glow goes to the wide levels.\n"
                   "Above 100 the glow spreads further than the game's.",
        .max = 200.f,
        .parse = [](float value) { return value * 0.01f; },
        .is_visible = &IsAdvancedMode,
    },
    new renodx::utils::settings::Setting{
        .key = "MotionBlur",
        .binding = &shader_injection.custom_motion_blur,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Motion Blur",
        .section = "Motion Blur",
        .tooltip = "Per pixel motion blur (camera and objects) from the game's motion vectors.\n"
                   "Applied before the UI, needs the game's ambient occlusion enabled in the graphics settings.",
    },
    new renodx::utils::settings::Setting{
        .key = "MotionBlurShutter",
        .binding = &shader_injection.custom_motion_blur_shutter,
        .default_value = 60.f,
        .label = "Shutter Speed",
        .section = "Motion Blur",
        .tooltip = "Exposure time in seconds (1/x). Lower = longer streaks. Independent of the frame rate.",
        .min = 24.f,
        .max = 1000.f,
        .format = "1/%.0f s",
        .is_enabled = []() { return shader_injection.custom_motion_blur != 0.f; },
        .is_visible = &IsAdvancedMode,
    },
    new renodx::utils::settings::Setting{
        .key = "MotionBlurQuality",
        .binding = &shader_injection.custom_motion_blur_samples,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "Quality",
        .section = "Motion Blur",
        .tooltip = "Samples per pixel: Low 8, Medium 12, High 16, Ultra 24.",
        .labels = {"Low", "Medium", "High", "Ultra"},
        .is_enabled = []() { return shader_injection.custom_motion_blur != 0.f; },
        .parse = [](float value) { return value < 0.5f ? 8.f : (value < 1.5f ? 12.f : (value < 2.5f ? 16.f : 24.f)); },
        .is_visible = &IsAdvancedMode,
    },
    new renodx::utils::settings::Setting{
        .key = "AOMode",
        .binding = &shader_injection.custom_ao_mode,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 2.f,
        .label = "Ambient Occlusion",
        .section = "Ambient Occlusion",
        .tooltip = "Vanilla: the game's XeGTAO (horizon based).\n"
                   "GT-VBAO: visibility bitmask, objects have a thickness, so light passes behind thin ones (no dark halos).\n"
                   "CORTAO: screen space ray traced against circular occluders (Daniel Isheden), always full resolution.\n"
                   "Needs the game's ambient occlusion enabled.",
        .labels = {"Vanilla", "GT-VBAO", "CORTAO"},
        .on_change_value = [](float, float) { ApplyDerivedSettings(); },
    },
    ao_resolution_setting = new renodx::utils::settings::Setting{
        .key = "AOResolution",
        .binding = &shader_injection.custom_ao_resolution,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 1.f,
        .label = "Resolution",
        .section = "Ambient Occlusion",
        .tooltip = AO_RESOLUTION_TOOLTIP,
        .labels = {"Half", "Full"},
        .is_enabled = []() { return shader_injection.custom_ao_mode == ao_full::kModeGtvbao; },
        .is_visible = []() { return shader_injection.custom_ao_mode != 0.f && IsAdvancedMode(); },
    },
    AoQualitySetting(ao_full::kModeGtvbao),
    AoQualitySetting(ao_full::kModeCortao),
    AoStrengthSetting(ao_full::kModeGtvbao),
    AoStrengthSetting(ao_full::kModeCortao),
    AoRadiusSetting(ao_full::kModeGtvbao),
    AoRadiusSetting(ao_full::kModeCortao),
    new renodx::utils::settings::Setting{
        .key = "AOThickness",
        .binding = &shader_injection.custom_ao_thickness,
        .default_value = 20.f,
        .label = "Thickness",
        .section = "Ambient Occlusion",
        .tooltip = "GT-VBAO: assumed thickness of objects, relative to the radius. Lower: more light behind thin objects.",
        .min = 5.f,
        .max = 200.f,
        .parse = [](float value) { return value * 0.01f; },
        .is_visible = []() { return IsAoModeAdvanced(ao_full::kModeGtvbao); },
    },
    new renodx::utils::settings::Setting{
        .key = "AOBackfaceBoost",
        .binding = &shader_injection.custom_ao_backface_boost,
        .default_value = 0.f,
        .label = "Backface Boost",
        .section = "Ambient Occlusion",
        .tooltip = "CORTAO: enlarges occluders seen from behind (thin objects, characters, under benches).\n"
                   "More contact shadow and less light leaking, flat ground is not affected. Too high: overshadowing on stairs.",
        .max = 100.f,
        .parse = [](float value) { return value * 0.01f; },
        .is_visible = []() { return IsAoModeAdvanced(ao_full::kModeCortao); },
    },
    new renodx::utils::settings::Setting{
        .key = "AOSlopeCompensation",
        .binding = &shader_injection.custom_ao_slope_compensation,
        .default_value = 1.f,
        .label = "Slope Compensation",
        .section = "Ambient Occlusion",
        .tooltip = "CORTAO: how much surfaces seen at a steep angle are enlarged to keep their occlusion.\n"
                   "Lower: fades out sooner on slopes (less popping and blotches). Higher: more view independent,\n"
                   "but foliage and walls below ledges get much too dark. 1 = off.",
        .min = 1.f,
        .max = 8.f,
        .format = "%.1f",
        .is_visible = []() { return IsAoModeAdvanced(ao_full::kModeCortao); },
    },
    SkyOcclusionToggleSetting(ao_full::kModeGtvbao),
    SkyOcclusionToggleSetting(ao_full::kModeCortao),
    SkyOcclusionSetting(ao_full::kModeGtvbao),
    SkyOcclusionSetting(ao_full::kModeCortao),
    SkyOcclusionRangeSetting(ao_full::kModeGtvbao),
    SkyOcclusionRangeSetting(ao_full::kModeCortao),
    SkyOcclusionQualitySetting(ao_full::kModeGtvbao),
    SkyOcclusionQualitySetting(ao_full::kModeCortao),
    new renodx::utils::settings::Setting{
        .key = "AODebug",
        .binding = &shader_injection.custom_ao_debug,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Debug View",
        .section = "Ambient Occlusion",
        .tooltip = "Shows the ambient occlusion instead of the image (Half: after the game's denoiser, Full: the mod's final full res result).",
        .is_visible = &IsAdvancedMode,
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BUTTON,
        .label = "Log Shadow Cascades",
        .section = "Ambient Occlusion",
        .tooltip = "Writes the extent of the game's sun shadow cascades to reshade.log (with Sky Occlusion on, at the\n"
                   "next frame with sun shadows). The last cascade shows how far Sky Occlusion Range is useful.",
        .is_enabled = &sky_occlusion::Enabled,
        .on_change = []() { sky_occlusion::state.log_requested = true; },
        .is_visible = []() { return shader_injection.custom_ao_mode != 0.f && IsAdvancedMode(); },
    },
    new renodx::utils::settings::Setting{
        .key = "BRDFDiffuse",
        .binding = &brdf_diffuse,
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 3.f,
        .label = "Diffuse BRDF",
        .section = "Lighting (Experimental)",
        .tooltip = "Diffuse shading of the sun and the point, spot and area lights.\n"
                   "Lambert: vanilla.\n"
                   "EON: energy preserving Oren-Nayar (Portsmouth, Kutz, Hill 2024). Rough surfaces look flatter, more back scattering, no energy loss.\n"
                   "Proxima: the diffuse model of The Callisto Protocol (Jimenez et al. 2023). Roughness dependent, softer light-shadow transition.\n"
                   "Hammon: GGX + Smith matched diffuse (Hammon 2017), the counterpart to the game's specular, with multi scattering.",
        .labels = {"Lambert (Vanilla)", "EON", "Proxima (Callisto)", "Hammon"},
        .on_change_value = [](float, float) { ApplyDerivedSettings(); },
    },
    new renodx::utils::settings::Setting{
        .key = "BRDFLightsOff",
        .binding = &brdf_lights_off,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Lights Off (Debug)",
        .section = "Lighting (Experimental)",
        .tooltip = "Removes the diffuse sun and point, spot and area light, to check that the replaced light shaders run\n"
                   "(what stays lit comes from shaders the mod doesn't replace).",
        .on_change_value = [](float, float) { ApplyDerivedSettings(); },
        .is_visible = &IsAdvancedMode,
    },
    new renodx::utils::settings::Setting{
        .key = "BRDFSmoothTerminator",
        .binding = &shader_injection.custom_brdf_smooth_terminator,
        .default_value = 100.f,
        .label = "Smooth Terminator",
        .section = "Lighting (Experimental)",
        .tooltip = "Proxima: softens the hard edge where light turns into self shadow (low poly faceting).",
        .max = 100.f,
        .parse = [](float value) { return value * 0.01f; },
        .is_visible = []() { return brdf_diffuse == 2.f && IsAdvancedMode(); },
    },
    new renodx::utils::settings::Setting{
        .key = "SSSEnable",
        .binding = &shader_injection.custom_sss,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Contact Shadows",
        .section = "Lighting (Experimental)",
        .tooltip = "Screen space contact shadows: short shadows of small details the shadow maps miss\n"
                   "(feet, furniture, stones, folds of clothing).",
    },
    new renodx::utils::settings::Setting{
        .key = "SSSLength",
        .binding = &shader_injection.custom_sss_length,
        .default_value = 0.5f,
        .label = "Contact Shadow Length",
        .section = "Lighting (Experimental)",
        .tooltip = "Length of the contact shadows in world units (yalms).",
        .min = 0.05f,
        .max = 2.f,
        .format = "%.2f",
        .is_enabled = []() { return shader_injection.custom_sss != 0.f; },
        .is_visible = &IsAdvancedMode,
    },
    new renodx::utils::settings::Setting{
        .key = "SSSThickness",
        .binding = &shader_injection.custom_sss_thickness,
        .default_value = 0.2f,
        .label = "Contact Shadow Thickness",
        .section = "Lighting (Experimental)",
        .tooltip = "Assumed thickness of objects. Lower: thin objects (grass, fences) cast less false shadow.",
        .min = 0.02f,
        .max = 1.f,
        .format = "%.2f",
        .is_enabled = []() { return shader_injection.custom_sss != 0.f; },
        .is_visible = &IsAdvancedMode,
    },
    new renodx::utils::settings::Setting{
        .key = "SSSStrength",
        .binding = &shader_injection.custom_sss_strength,
        .default_value = 50.f,
        .label = "Contact Shadow Strength",
        .section = "Lighting (Experimental)",
        .max = 100.f,
        .is_enabled = []() { return shader_injection.custom_sss != 0.f; },
        .parse = [](float value) { return value * 0.01f; },
        .is_visible = &IsAdvancedMode,
    },
    new renodx::utils::settings::Setting{
        .key = "SSSPointLights",
        .binding = &sss_point_lights,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Contact Shadows: Point Lights",
        .section = "Lighting (Experimental)",
        .tooltip = "Also trace contact shadows for lamps, torches, spot and area lights (interiors, night).\n"
                   "Costs more where many lights overlap.",
        .is_enabled = []() { return shader_injection.custom_sss != 0.f; },
        .on_change_value = [](float, float) { ApplyDerivedSettings(); },
    },
    new renodx::utils::settings::Setting{
        .key = "SSSPointLightsMask",
        .binding = &sss_point_lights_mask,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 0.f,
        .label = "Point Light Shadow Mask (Debug)",
        .section = "Lighting (Experimental)",
        .tooltip = "Shows the contact shadow mask of the point, spot and area lights instead of their light\n"
                   "(white = lit, dark = shadowed).",
        .is_enabled = []() { return shader_injection.custom_sss != 0.f && sss_point_lights != 0.f; },
        .on_change_value = [](float, float) { ApplyDerivedSettings(); },
        .is_visible = &IsAdvancedMode,
    },
    new renodx::utils::settings::Setting{
        .key = "ReactivePupils",
        .binding = &pupils::setting_enabled,
        .value_type = renodx::utils::settings::SettingValueType::BOOLEAN,
        .default_value = 1.f,
        .label = "Reactive Pupils",
        .section = "Characters",
        .tooltip = "Pupils narrow in bright light and widen in the dark, following the game's eye adaptation\n"
                   "(vanilla pupils never change). Works with every race, iris size and pupil shape.",
    },
    new renodx::utils::settings::Setting{
        .key = "PupilStrength",
        .binding = &pupils::setting_strength,
        .default_value = 50.f,
        .label = "Pupil Strength",
        .section = "Characters",
        .tooltip = "How strongly the pupils react to the brightness.",
        .is_enabled = []() { return pupils::setting_enabled != 0.f; },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::CUSTOM,
        .section = "Characters",
        .on_draw = []() {
          ImGui::Text("Eye adaptation: exposure %.4f, pupil scale %.2f", pupils::state.exposure,
                      shader_injection.custom_pupil_scale);
          return false;
        },
        .is_visible = []() { return pupils::Enabled() && IsAdvancedMode(); },
    },
    output_mode_setting = new renodx::utils::settings::Setting{
        .key = "OutputMode",
        .value_type = renodx::utils::settings::SettingValueType::INTEGER,
        .default_value = 0.f,
        .can_reset = false,
        .label = "Output",
        .section = "Display Output",
        .tooltip = "scRGB: Dalamud plugin windows are shown correctly (UI brightness).\n"
                   "HDR10: swap chain proxy, Dalamud windows look broken.\n"
                   "Needs a game restart.",
        .labels = {"scRGB", "HDR10"},
        .is_global = true,
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::TEXT,
        .label = "Restart the game to apply the output change.",
        .section = "Display Output",
        .tint = 0xFF5F5F,
        .is_visible = []() { return output_mode_setting->GetValue() != active_output_mode; },
        .is_sticky = true,
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BUTTON,
        .label = "Reset All",
        .section = "Options",
        .group = "button-line-1",
        .on_change = []() { renodx::utils::settings::ResetSettings(); },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BUTTON,
        .label = "HDR Den Discord",
        .section = "Options",
        .group = "button-line-2",
        .tint = 0x5865F2,
        .on_change = []() {
          renodx::utils::platform::LaunchURL("https://discord.gg/Z7kXxw5VDR");
        },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BUTTON,
        .label = "Ersh's Ko-Fi",
        .section = "Options",
        .group = "button-line-2",
        .tint = 0xFF5F5F,
        .on_change = []() {
          renodx::utils::platform::LaunchURL("https://ko-fi.com/ershin");
        },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BUTTON,
        .label = "Pumbo's Ko-Fi",
        .section = "Options",
        .group = "button-line-2",
        .tint = 0xFF5F5F,
        .on_change = []() {
          renodx::utils::platform::LaunchURL("https://buymeacoffee.com/realfiloppi");
        },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::BUTTON,
        .label = "ShortFuse's Ko-Fi",
        .section = "Options",
        .group = "button-line-2",
        .tint = 0xFF5F5F,
        .on_change = []() {
          renodx::utils::platform::LaunchURL("https://ko-fi.com/shortfuse");
        },
    },
    new renodx::utils::settings::Setting{
        .value_type = renodx::utils::settings::SettingValueType::TEXT,
        .label = "RenoDX by ShortFuse. FFXIV mod by Ersh with a lot of help from Pumbo. Bloom controls based on work by jann-hann. GT-VBAO after Therrien et al. and Mirko Salm. CORTAO by Daniel Isheden (MIT). EON BRDF by Portsmouth, Kutz, Hill. Hammon BRDF after Earl Hammon Jr. Contact shadows inspired by Bend Studio (Days Gone), own implementation. Motion blur after McGuire et al. (2012), inspired by ReBlur (4lex4nder), own implementation. Bloom pyramid after Jimenez (Call of Duty: Advanced Warfare, SIGGRAPH 2014). Proxima BRDF after Jimenez et al. (Callisto Protocol), port by ElSuicio (MIT). PsychoV by ShortFuse.",
        .section = "About",
    },
};

void OnPresetOff() {
  renodx::utils::settings::UpdateSettings({
      {"ToneMapType", 0.f},
      {"ToneMapPeakNits", 203.f},
      {"ToneMapGameNits", 203.f},
      {"ToneMapUINits", 203.f},
      {"WhitePoint", 0.f},
      {"ColorGradeExposure", 1.f},
      {"ColorGradeAutoExposure", 100.f},
      {"ColorGradeAutoExposureMin", 0.f},
      {"ColorGradeAutoExposureMax", 10.f},
      {"ColorGradeHighlights", 50.f},
      {"ColorGradeShadows", 50.f},
      {"ColorGradeContrast", 50.f},
      {"ColorGradeDynamicContrast", 0.f},
      {"ColorGradeDynamicContrastTarget", 3.f},
      {"ColorGradeDynamicContrastHighlights", 50.f},
      {"ColorGradeGamutExpansion", 0.f},
      {"ColorGradeLowerGray", 50.f},
      {"ColorGradeUpperGray", 50.f},
      {"ColorGradeSaturation", 50.f},
      {"ColorGradeRedSaturation", 50.f},
      {"ColorGradeOrangeSaturation", 50.f},
      {"ColorGradeYellowSaturation", 50.f},
      {"ColorGradeGreenSaturation", 50.f},
      {"ColorGradeCyanSaturation", 50.f},
      {"ColorGradeBlueSaturation", 50.f},
      {"ColorGradePurpleSaturation", 50.f},
      {"ColorGradeLUTStrength", 100.f},
      {"ColorGradeBlackFloorOffset", 0.f},
      {"FxBloom", 100.f},
      {"FxBloomMode", 0.f},
      {"ColorGradeHueShift", 0.f},
      {"FxBloomSaturation", 50.f},
      {"FxBloomThreshold", 0.f},
      {"FxBloomKnee", 0.f},
      {"FxBloomRadius", 100.f},
      {"FxVignette", 100.f},
      {"FxSharpening", 0.f},
      {"ReactivePupils", 0.f},
      {"FxFilmGrain", 0.f},
      {"MotionBlur", 0.f},
      {"AOMode", 0.f},
      {"BRDFDiffuse", 0.f},
      {"BRDFLightsOff", 0.f},
      {"SSSEnable", 0.f},
      {"SSSPointLightsMask", 0.f},
      {"AOResolution", 0.f},
      {"AODebug", 0.f},
      {"AOSkyOcclusionOn", 0.f},
      {"AOSkyOcclusionOnGTVBAO", 0.f},
  });
}

bool initialized = false;
bool use_hdr10 = false;

}  // namespace

// scRGB output: the back buffer itself is upgraded to FP16 and converted on present.
// Runs after everything that draws into the back buffer before ReShade's present event,
// including Dalamud's plugin windows, so they get the same decode as the game UI.
struct __declspec(uuid("1228220F-364A-46A2-BB29-1CCE591A018A")) DeviceData {
  std::vector<reshade::api::resource_view> swapchain_rtvs;
  reshade::api::pipeline final_pipeline = {};
  reshade::api::resource final_texture = {};
  reshade::api::resource_view final_texture_view = {};
  reshade::api::sampler final_texture_sampler = {};
  reshade::api::pipeline_layout final_layout = {};
};

constexpr reshade::api::pipeline_layout PIPELINE_LAYOUT{0};

void OnInitDevice(reshade::api::device* device) {
  auto* data = device->create_private_data<DeviceData>();

  {
    std::vector<reshade::api::pipeline_subobject> subobjects;

    reshade::api::shader_desc vs_desc = {};
    vs_desc.code = __final_vertex_shader.data();
    vs_desc.code_size = __final_vertex_shader.size();
    subobjects.push_back({reshade::api::pipeline_subobject_type::vertex_shader, 1, &vs_desc});

    reshade::api::shader_desc ps_desc = {};
    ps_desc.code = __final_pixel_shader.data();
    ps_desc.code_size = __final_pixel_shader.size();
    subobjects.push_back({reshade::api::pipeline_subobject_type::pixel_shader, 1, &ps_desc});

    reshade::api::format format = reshade::api::format::r16g16b16a16_float;
    subobjects.push_back({reshade::api::pipeline_subobject_type::render_target_formats, 1, &format});

    uint32_t num_vertices = 3;
    subobjects.push_back({reshade::api::pipeline_subobject_type::max_vertex_count, 1, &num_vertices});

    auto topology = reshade::api::primitive_topology::triangle_list;
    subobjects.push_back({reshade::api::pipeline_subobject_type::primitive_topology, 1, &topology});

    reshade::api::blend_desc blend_state = {};
    subobjects.push_back({reshade::api::pipeline_subobject_type::blend_state, 1, &blend_state});

    reshade::api::rasterizer_desc rasterizer_state = {};
    rasterizer_state.cull_mode = reshade::api::cull_mode::none;
    subobjects.push_back({reshade::api::pipeline_subobject_type::rasterizer_state, 1, &rasterizer_state});

    reshade::api::depth_stencil_desc depth_stencil_state = {};
    depth_stencil_state.depth_enable = false;
    depth_stencil_state.depth_write_mask = false;
    depth_stencil_state.depth_func = reshade::api::compare_op::always;
    depth_stencil_state.stencil_enable = false;
    subobjects.push_back({reshade::api::pipeline_subobject_type::depth_stencil_state, 1, &depth_stencil_state});

    device->create_pipeline(PIPELINE_LAYOUT, static_cast<uint32_t>(subobjects.size()), subobjects.data(), &data->final_pipeline);
  }

  {
    reshade::api::constant_range constants = {};
    constants.count = sizeof(shader_injection) / 4;  // matches the push in OnPresent
    constants.dx_register_index = 13;
    constants.visibility = reshade::api::shader_stage::vertex | reshade::api::shader_stage::pixel | reshade::api::shader_stage::compute;
    const reshade::api::pipeline_layout_param new_params(constants);
    device->create_pipeline_layout(1, &new_params, &data->final_layout);
  }
}

void OnDestroyDevice(reshade::api::device* device) {
  DestroyScenePasses(device);
  auto* data = device->get_private_data<DeviceData>();
  if (data == nullptr) return;
  device->destroy_pipeline(data->final_pipeline);
  device->destroy_pipeline_layout(data->final_layout);
  device->destroy_private_data<DeviceData>();
}

void OnDestroySwapchain(reshade::api::swapchain* swapchain, bool resize) {
  auto* device = swapchain->get_device();
  auto* data = device->get_private_data<DeviceData>();
  if (data == nullptr) return;

  for (const auto& rtv : data->swapchain_rtvs) {
    device->destroy_resource_view(rtv);
  }
  data->swapchain_rtvs.clear();

  if (data->final_texture_sampler.handle != 0u) {
    device->destroy_sampler(data->final_texture_sampler);
  }
  if (data->final_texture_view.handle != 0u) {
    device->destroy_resource_view(data->final_texture_view);
  }
  if (data->final_texture.handle != 0u) {
    device->destroy_resource(data->final_texture);
  }
  data->final_texture_sampler = {0u};
  data->final_texture_view = {0u};
  data->final_texture = {0u};
}

void OnInitSwapchain(reshade::api::swapchain* swapchain, bool resize) {
  auto* device = swapchain->get_device();
  auto* data = device->get_private_data<DeviceData>();
  if (data == nullptr) return;

  for (uint32_t i = 0; i < swapchain->get_back_buffer_count(); ++i) {
    auto back_buffer_resource = swapchain->get_back_buffer(i);
    auto back_buffer_desc = device->get_resource_desc(back_buffer_resource);
    auto desc = reshade::api::resource_view_desc(reshade::api::resource_view_type::texture_2d, reshade::api::format_to_default_typed(back_buffer_desc.texture.format), 0, 1, 0, 1);
    device->create_resource_view(back_buffer_resource, reshade::api::resource_usage::render_target, desc, &data->swapchain_rtvs.emplace_back());
  }

  auto back_buffer_desc = device->get_resource_desc(swapchain->get_back_buffer(0));
  reshade::api::resource_desc desc = {};
  desc.type = reshade::api::resource_type::texture_2d;
  desc.texture = {
      back_buffer_desc.texture.width,
      back_buffer_desc.texture.height,
      1,
      1,
      reshade::api::format_to_typeless(back_buffer_desc.texture.format),
      1,
  };
  desc.heap = reshade::api::memory_heap::gpu_only;
  desc.usage = reshade::api::resource_usage::copy_dest | reshade::api::resource_usage::shader_resource;
  desc.flags = reshade::api::resource_flags::none;
  const bool ok = device->create_resource(desc, nullptr, reshade::api::resource_usage::shader_resource, &data->final_texture)
                  && device->create_resource_view(data->final_texture, reshade::api::resource_usage::shader_resource, reshade::api::resource_view_desc(reshade::api::format_to_default_typed(desc.texture.format)), &data->final_texture_view)
                  && device->create_sampler({}, &data->final_texture_sampler);
  if (!ok) {
    // OnPresent skips the final pass without render targets.
    reshade::log::message(reshade::log::level::error, "ffxiv: failed to create the final pass resources");
    OnDestroySwapchain(swapchain, resize);
  }
}


// Windows HDR on/off can change at any time (Win+Alt+B): checked about every 2 seconds.
// With HDR off, SDR white is scRGB 1.0 = 80 nits, so all three brightness values are 80.
void UpdateDisplayMode(reshade::api::swapchain* swapchain) {
  static uint32_t frames_until_check = 0u;
  if (frames_until_check == 0u) {
    frames_until_check = 120u;
    auto info = renodx::utils::swapchain::GetDisplayInfo(swapchain);
    if (info.display_config.has_value()) {  // keep the last state if the display can't be queried
      const bool sdr = !info.hdr_supported || !info.hdr_enabled;
      if (!sdr && !IsHdrDisplay()) {
        shader_injection.peak_white_nits = peak_nits_setting->GetValue();
        shader_injection.diffuse_white_nits = game_nits_setting->GetValue();
        shader_injection.graphics_white_nits = ui_nits_setting->GetValue();
      }
      shader_injection.custom_sdr_display = sdr ? 1.f : 0.f;
    }
  }
  --frames_until_check;
  if (!IsHdrDisplay()) {  // every frame: presets and resets write the bound values
    shader_injection.peak_white_nits = 80.f;
    shader_injection.diffuse_white_nits = 80.f;
    shader_injection.graphics_white_nits = 80.f;
  }
}

// Runs in both output modes (the final pass below only with scRGB).
void OnPresentAlways(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain, const reshade::api::rect* source_rect, const reshade::api::rect* dest_rect, uint32_t dirty_rect_count, const reshade::api::rect* dirty_rects) {
  UpdateDisplayMode(swapchain);
  ApplyDerivedSettings();
  static uint32_t frame = 0u;
  shader_injection.custom_frame_index = static_cast<float>(++frame % 64u);
  // Captured again each frame by the AO temporal pass (before the tone map). Without it (game AO
  // off, some cutscenes) the old views would stay, the game may reuse those textures.
  motion_blur_inputs = {};
  scene_passes_done = false;
  light_gbuffers = {};

  // Smoothed frame time for the motion blur shutter.
  static auto last = std::chrono::steady_clock::now();
  const auto now = std::chrono::steady_clock::now();
  const float ms = std::clamp(std::chrono::duration<float, std::milli>(now - last).count(), 1.f, 100.f);
  last = now;
  shader_injection.custom_frame_time_ms = shader_injection.custom_frame_time_ms <= 0.f
                                              ? ms
                                              : shader_injection.custom_frame_time_ms + (ms - shader_injection.custom_frame_time_ms) * 0.1f;
}

void OnPresent(reshade::api::command_queue* queue, reshade::api::swapchain* swapchain, const reshade::api::rect* source_rect, const reshade::api::rect* dest_rect, uint32_t dirty_rect_count, const reshade::api::rect* dirty_rects) {
  auto* device = queue->get_device();
  auto* cmd_list = queue->get_immediate_command_list();
  auto* data = device->get_private_data<DeviceData>();
  if (data == nullptr || data->swapchain_rtvs.empty()) return;

  auto back_buffer_resource = swapchain->get_current_back_buffer();
  auto back_buffer_desc = device->get_resource_desc(back_buffer_resource);
  if (back_buffer_desc.texture.format != reshade::api::format::r16g16b16a16_float
      && back_buffer_desc.texture.format != reshade::api::format::r16g16b16a16_typeless) return;

  {
    const reshade::api::resource resources[2] = {back_buffer_resource, data->final_texture};
    const reshade::api::resource_usage state_old[2] = {reshade::api::resource_usage::render_target, reshade::api::resource_usage::shader_resource};
    const reshade::api::resource_usage state_new[2] = {reshade::api::resource_usage::copy_source, reshade::api::resource_usage::copy_dest};

    cmd_list->barrier(2, resources, state_old, state_new);
    cmd_list->copy_texture_region(back_buffer_resource, 0, nullptr, data->final_texture, 0, nullptr);
    cmd_list->barrier(2, resources, state_new, state_old);
  }

  cmd_list->bind_pipeline(reshade::api::pipeline_stage::all_graphics, data->final_pipeline);

  reshade::api::render_pass_render_target_desc render_target = {};
  render_target.view = data->swapchain_rtvs.at(swapchain->get_current_back_buffer_index());
  cmd_list->begin_render_pass(1, &render_target, nullptr);

  cmd_list->push_descriptors(reshade::api::shader_stage::all_graphics, PIPELINE_LAYOUT, 0, reshade::api::descriptor_table_update{{}, 0, 0, 1, reshade::api::descriptor_type::texture_shader_resource_view, &data->final_texture_view});
  cmd_list->push_descriptors(reshade::api::shader_stage::all_graphics, PIPELINE_LAYOUT, 0, reshade::api::descriptor_table_update{{}, 0, 0, 1, reshade::api::descriptor_type::sampler, &data->final_texture_sampler});
  cmd_list->push_constants(reshade::api::shader_stage::all_graphics, data->final_layout, 0, 0, sizeof(shader_injection) / 4, &shader_injection);

  const reshade::api::viewport viewport = {
      0.0f, 0.0f,
      static_cast<float>(back_buffer_desc.texture.width),
      static_cast<float>(back_buffer_desc.texture.height),
      0.0f, 1.0f};
  cmd_list->bind_viewports(0, 1, &viewport);

  cmd_list->draw(3, 1, 0, 0);
  cmd_list->end_render_pass();
}

extern "C" __declspec(dllexport) constexpr const char* NAME = "RenoDX";
extern "C" __declspec(dllexport) constexpr const char* DESCRIPTION = "RenoDX for Final Fantasy XIV Online";

BOOL APIENTRY DllMain(HMODULE h_module, DWORD fdw_reason, LPVOID lpv_reserved) {
  switch (fdw_reason) {
    case DLL_PROCESS_ATTACH:
      if (!reshade::register_addon(h_module)) return FALSE;

      if (!initialized) {
        renodx::mods::shader::force_pipeline_cloning = true;
        renodx::mods::shader::expected_constant_buffer_space = 50;
        renodx::mods::shader::expected_constant_buffer_index = 13;
        renodx::mods::shader::allow_multiple_push_constants = true;

        // Output mode is read once at startup (swap chain format can't change live).
        renodx::utils::settings::LoadSetting(renodx::utils::settings::global_name, output_mode_setting);
        active_output_mode = output_mode_setting->GetValue();
        use_hdr10 = active_output_mode >= 0.5f;
        shader_injection.swap_chain_output_preset = use_hdr10 ? 1.f : 2.f;

        renodx::mods::swapchain::SetUseHDR10(use_hdr10);
        renodx::mods::swapchain::use_resize_buffer = false;
        if (use_hdr10) {
          // HDR10 (PQ, BT.2020) through the swap chain proxy.
          renodx::mods::swapchain::use_resource_cloning = true;
          renodx::mods::swapchain::expected_constant_buffer_index = 13;
          renodx::mods::swapchain::expected_constant_buffer_space = 50;
          renodx::mods::swapchain::swap_chain_proxy_shaders = {
              {
                  reshade::api::device_api::d3d11,
                  {
                      .vertex_shader = __swap_chain_proxy_vertex_shader_dx11,
                      .pixel_shader = __swap_chain_proxy_pixel_shader_dx11,
                  },
              },
          };
        }

        // Back buffer sized RGBA8/BGRA8 render targets (UI, final composition)
        renodx::mods::swapchain::resource_upgrade_infos.push_back({
            .old_format = reshade::api::format::r8g8b8a8_unorm,
            .new_format = reshade::api::format::r16g16b16a16_float,
            .use_resource_view_cloning = use_hdr10,
            .usage_include = reshade::api::resource_usage::render_target,
        });
        renodx::mods::swapchain::resource_upgrade_infos.push_back({
            .old_format = reshade::api::format::b8g8r8a8_unorm,
            .new_format = reshade::api::format::r16g16b16a16_float,
            .use_resource_view_cloning = use_hdr10,
            .usage_include = reshade::api::resource_usage::render_target,
        });

        initialized = true;
      }

      break;
    case DLL_PROCESS_DETACH:
      reshade::unregister_addon(h_module);
      break;
  }

  // ApplyDerivedSettings after the values are written: on load, on preset changes (settings::Use)
  // and on changes and resets in the menu (on_change_value, on_change runs before the write).
  renodx::utils::settings::Use(fdw_reason, &settings, &OnPresetOff, &ApplyDerivedSettings);
  if (fdw_reason == DLL_PROCESS_ATTACH) {
    ApplyDerivedSettings();
  }
  renodx::mods::swapchain::Use(fdw_reason, &shader_injection);

  if (fdw_reason == DLL_PROCESS_ATTACH) {
    reshade::register_event<reshade::addon_event::present>(OnPresentAlways);
  } else if (fdw_reason == DLL_PROCESS_DETACH) {
    reshade::unregister_event<reshade::addon_event::present>(OnPresentAlways);
  }

  if (!use_hdr10) {
    if (fdw_reason == DLL_PROCESS_ATTACH) {
      reshade::register_event<reshade::addon_event::init_device>(OnInitDevice);
      reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      reshade::register_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
      reshade::register_event<reshade::addon_event::destroy_swapchain>(OnDestroySwapchain);
      reshade::register_event<reshade::addon_event::present>(OnPresent);
    } else if (fdw_reason == DLL_PROCESS_DETACH) {
      reshade::unregister_event<reshade::addon_event::init_device>(OnInitDevice);
      reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDevice);
      reshade::unregister_event<reshade::addon_event::init_swapchain>(OnInitSwapchain);
      reshade::unregister_event<reshade::addon_event::destroy_swapchain>(OnDestroySwapchain);
      reshade::unregister_event<reshade::addon_event::present>(OnPresent);
    }
  }
  if (fdw_reason == DLL_PROCESS_ATTACH) {
    for (const auto& [crc32, code] : point_lights::kShaders) {
      custom_shaders[crc32] = renodx::mods::shader::CustomShader{
          .crc32 = crc32,
          .code = code,
          .on_replace = &OnPointLightReplace,
          .on_draw = &OnPointLightDraw,
      };
    }
    for (const auto& sun : point_lights::kSuns) {
      custom_shaders[sun.crc32] = renodx::mods::shader::CustomShader{
          .crc32 = sun.crc32,
          .code = sun.code,
          .on_draw = (sun.gbuffer1_slot == 3u ? &OnSunLightDraw<3u> : &OnSunLightDraw<5u>),
      };
    }
    // Lamp shadow and occlusion volume masks multiply in the AO; with the sky occlusion they read the
    // AO without it (y), like the generated lights.
    for (const auto& [crc32, code] : ao_masks::kShaders) {
      custom_shaders[crc32] = renodx::mods::shader::CustomShader{
          .crc32 = crc32,
          .code = code,
          .on_replace = [](reshade::api::command_list*) { return sky_occlusion::Enabled(); },
      };
    }
    for (const auto& [crc32, code] : irises::kShaders) {
      custom_shaders[crc32] = renodx::mods::shader::CustomShader{
          .crc32 = crc32,
          .code = code,
          .on_replace = [](reshade::api::command_list*) { return pupils::Enabled(); },
      };
    }
    reshade::register_event<reshade::addon_event::destroy_resource_view>(OnDestroyResourceViewLights);
  } else if (fdw_reason == DLL_PROCESS_DETACH) {
    reshade::unregister_event<reshade::addon_event::destroy_resource_view>(OnDestroyResourceViewLights);
  }
  renodx::mods::shader::Use(fdw_reason, custom_shaders, &shader_injection);
  ao_full::Use(fdw_reason, &shader_injection);
  sky_occlusion::Use(fdw_reason, &shader_injection);
  bloom::Use(fdw_reason, &shader_injection);
  pupils::Use(fdw_reason, &shader_injection);
  exposure_debug::Use(fdw_reason);
  scene_contrast::Use(fdw_reason, &shader_injection);
  renodx::utils::random::Use(fdw_reason, {&shader_injection.custom_random});

  if (fdw_reason == DLL_PROCESS_ATTACH) {
    reshade::register_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
    reshade::register_event<reshade::addon_event::destroy_device>(OnDestroyDeviceAoDebug);
    reshade::register_event<reshade::addon_event::draw_indexed>(OnDrawIndexedLetterbox);
  } else if (fdw_reason == DLL_PROCESS_DETACH) {
    reshade::unregister_event<reshade::addon_event::destroy_resource>(OnDestroyResource);
    reshade::unregister_event<reshade::addon_event::destroy_device>(OnDestroyDeviceAoDebug);
    reshade::unregister_event<reshade::addon_event::draw_indexed>(OnDrawIndexedLetterbox);
  }

  return TRUE;
}
