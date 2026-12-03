/**************************************************************************/
/*  rendering_device_driver_deko3d.h                                      */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#pragma once

#ifdef DEKO3D_ENABLED

#include "rendering_shader_container_deko3d.h"

#include "core/os/mutex.h"
#include "core/templates/hash_map.h"
#include "servers/rendering/rendering_device_driver.h"

#include <deko3d.hpp>

#include <stdio.h>

class RenderingContextDriverDeko3d;

// RenderingDeviceDriverDeko3d
// ---------------------------
// deko3d backend for Godot 4's RenderingDevice, targeting the Tegra X1 (GM20B)
// on Horizon/libnx. This is a SCAFFOLD: every RenderingDeviceDriver entry point
// is overridden so the class is concrete and links, but the bodies are stubs.
// Resource creators return null ids, command recorders are no-ops, and queries
// return conservative defaults. See README.md for the porting plan and the
// entry-point -> deko3d mapping.

// Driver diagnostics (logging, GPU address registry, use-after-free guard, frame
// summaries, the '++ deko3d-skip/overlay' test switches). Compiled into debug
// templates (DEBUG_ENABLED) only; release templates get none of it. Force it off
// in a debug build with -DDEKO3D_NO_DIAG.
#if defined(DEBUG_ENABLED) && !defined(DEKO3D_NO_DIAG)
#define DEKO3D_DIAG 1
#endif

#ifdef DEKO3D_DIAG
#define DK_DIAG_LOG(...) print_line(__VA_ARGS__)
#define DK_RECORD_ALLOC(m_addr, m_size, m_what) deko3d_record_alloc(m_addr, m_size, m_what)
#define DK_RECORD_FREE(m_addr, m_present) deko3d_record_free(m_addr, m_present)
#elif defined(DEKO3D_TRACK_ALLOCS)
// deko3d_debug=yes release builds: only the GPU address registry, so a GPU page
// fault reported by libdeko3dd names the allocation (deko3d_errors.txt).
#define DK_RECORD_ALLOC(m_addr, m_size, m_what) deko3d_record_alloc(m_addr, m_size, m_what)
#define DK_RECORD_FREE(m_addr, m_present) deko3d_record_free(m_addr, m_present)
#endif

#ifdef DEKO3D_DIAG
// Evaluates the context string only when the object is NOT live.
#define DK_LIVE_OK(m_obj, m_what, m_ctx) (_live_has(m_obj) || _live_report(m_obj, m_what, m_ctx))
#define DK_LIVE_ADD(m_obj) _live_add(m_obj)
#define DK_LIVE_REMOVE(m_obj) _live_remove(m_obj)
#else
#define DK_DIAG_LOG(...) ((void)0)
#ifndef DEKO3D_TRACK_ALLOCS
#define DK_RECORD_ALLOC(m_addr, m_size, m_what) ((void)0)
#define DK_RECORD_FREE(m_addr, m_present) ((void)0)
#endif
#define DK_LIVE_OK(m_obj, m_what, m_ctx) (true)
#define DK_LIVE_ADD(m_obj) ((void)0)
#define DK_LIVE_REMOVE(m_obj) ((void)0)
#endif

// GPU address registry (fault diagnosis): every driver allocation is recorded with a
// description; deko3d page-fault reports are looked up here and the matching live or
// recently freed resources are written to the error log.
void deko3d_record_alloc(uint64_t p_addr, uint64_t p_size, const char *p_what);
void deko3d_record_free(uint64_t p_addr, uint64_t p_present);
void deko3d_describe_gpu_address(uint64_t p_addr, FILE *p_file);

#include "deko3d_status_overlay.h"

class RenderingDeviceDriverDeko3d : public RenderingDeviceDriver {
	RenderingContextDriverDeko3d *context_driver = nullptr;

	// Owned by the context driver; cached here for convenience. deko3d handles
	// are lightweight wrappers around a pointer, so copying is fine.
	dk::Device device;
	// "Loading" screen + "Compiling shaders" badge (deko3d_status_overlay.cpp).
	Deko3dStatusOverlay status_overlay;

	uint32_t frame_count = 1;

	Capabilities capabilities;
	MultiviewCapabilities multiview_capabilities;
	FragmentShadingRateCapabilities fsr_capabilities;
	FragmentDensityMapCapabilities fdm_capabilities;
	RenderingShaderContainerFormatDeko3d shader_container_format;

	// ---- Internal resource wrappers (opaque behind RDD IDs) ----
	// These back the queue/command/sync/memory/swapchain plumbing that
	// RenderingDevice::initialize() and the present loop exercise. Everything
	// else (textures, shaders, pipelines, uniform sets) is still stubbed.

	struct QueueInfo {
		dk::Queue queue;
	};

	struct CommandPoolInfo {
		dk::MemBlock mem;
		dk::CmdBuf cmdbuf;
		uint32_t size = 0;
		// Godot allocates several command buffers from one pool (e.g. the scene
		// buffer and the present/blit buffer each frame). Each needs its OWN deko3d
		// recorder + memory, or beginning one wipes the other's recorded commands.
		// These are the private per-command-buffer recorders owned by this pool.
		LocalVector<CommandPoolInfo *> buffer_recorders;
		// Overflow memory for this recorder (see _cmdbuf_add_mem): a big frame or
		// a level's worth of texture uploads can outgrow `mem`, and deko3d aborts
		// the process when a command buffer runs out with no callback. Kept and
		// reused after a reset; `extra_used` counts the ones in the current recording.
		DkDevice device = nullptr;
		LocalVector<dk::MemBlock> extra_mem;
		uint32_t extra_used = 0;
	};
	static void _cmdbuf_add_mem(void *p_user_data, DkCmdBuf p_cmdbuf, size_t p_min_size);
	static void _cmdbuf_restart(CommandPoolInfo *p_pool);

	struct RenderPassInfo; // Referenced by CommandBufferInfo below; defined later.
	struct FramebufferInfo;
	struct TextureInfo;
	struct SwapChainInfo;
	struct ShaderInfo;
	struct UniformSetInfo;
	// Diagnosis (--switch-env=DEKO3D_DUMP_FRAME=<n>): at present <n>, read back the
	// presented image and the first few 1024x1024 ETC2 textures to the SD card.
	void _diag_readback(dk::Queue &p_queue, const dk::Image &p_image, uint32_t p_mip, uint32_t p_width, uint32_t p_height, uint32_t p_bytes, const char *p_path);
	void _diag_dump_frame(dk::Queue &p_queue, SwapChainInfo *p_sc);

public:
	// Max Godot descriptor sets tracked per command buffer for texture resolution.
	static constexpr uint32_t MAX_BOUND_SETS = 8;

private:
	// deko3d texture bindings per stage.
	static constexpr uint32_t TEXTURE_BINDING_COUNT = 32;

	struct CommandBufferInfo {
		CommandPoolInfo *pool = nullptr;
		DkCmdList list = 0; // Set by command_buffer_end(); consumed on submit.
		int32_t prof_gpu_slot = -1; // DEKO3D_PROFILE: GPU timestamp pair of this recording.
		DkPrimitive bound_primitive = DkPrimitive_Triangles; // Set at pipeline bind, used at draw.
		// Whether the currently-bound pipeline has a usable shader. A shader that
		// failed to bake/load has empty stages; recording a bind/draw/dispatch for
		// it makes deko3d dereference a null shader at submit time. These gate the
		// draw/dispatch recording so a missing shader is skipped, not crashed on.
		bool render_shader_valid = false;
		bool compute_shader_valid = false;
		bool current_fb_is_swapchain = false; // Set in begin_render_pass; for present diagnostics.
		// Multi-subpass tracking (mobile tonemap is a 2nd subpass). Set in
		// begin_render_pass, advanced in next_render_subpass.
		RenderPassInfo *cur_rp = nullptr;
		FramebufferInfo *cur_fb = nullptr;
		uint32_t cur_subpass = 0;
		Rect2i cur_render_area;
		// Currently bound shader + uniform sets, so sampled textures (whose image and
		// sampler may live in different sets) can be resolved at draw/dispatch time.
		ShaderInfo *gfx_shader = nullptr;
		ShaderInfo *cmp_shader = nullptr;
		UniformSetInfo *gfx_sets[MAX_BOUND_SETS] = {};
		UniformSetInfo *cmp_sets[MAX_BOUND_SETS] = {};
		bool gfx_tex_dirty = true;
		bool cmp_tex_dirty = true;
		// The uniform-set half of _draw_resources_ok passed for the bound shader +
		// sets; cleared wherever *_tex_dirty is set (shader or set (re)bound).
		bool gfx_sets_checked = false;
		bool cmp_sets_checked = false;
		// Draw-time checks (see _draw_resources_ok): vertex buffer slots bound in
		// this recording, the slots the bound pipeline reads, and the index buffer.
		uint32_t vtx_bound_mask = 0;
		uint32_t vtx_needed_mask = 0;
		bool idx_bound = false;
	};
	// Every buffer the bound shader reads must be bound, or the GPU reads address 0
	// and the whole queue faults ("GPU page fault ... Address: 0x0"). Checked at
	// each draw/dispatch; a draw with a missing buffer is skipped and reported once.
	bool _draw_resources_ok(CommandBufferInfo *p_cbi, const ShaderInfo *p_shader, UniformSetInfo *const *p_sets, bool p_indexed, bool p_compute, bool &r_sets_checked);

	struct FenceInfo {
		DkFence fence = {};
	};

	struct SemaphoreInfo {
		DkFence fence = {}; // deko3d uses fences for GPU<->GPU sync too.
	};

	// ---- GPU memory sub-allocation ----
	// Every deko3d memblock costs a kernel nvmap handle + its own GPU mapping, and the
	// per-process supply of those runs out long before RAM does: a real game with
	// thousands of small buffers/textures made dkMemBlockCreate fail (fatal). So
	// buffers, images and shader code are carved out of large pooled memblocks; only
	// very large resources get a dedicated block. GpuAlloc mirrors the bits of the
	// dk::MemBlock API the driver uses, so call sites read the same.
	enum GpuAllocKind : uint8_t {
		GPU_ALLOC_BUFFER,
		GPU_ALLOC_IMAGE,
		GPU_ALLOC_CODE,
		GPU_ALLOC_KIND_MAX,
	};
	struct GpuAlloc {
		dk::MemBlock block;
		uint64_t offset = 0;
		uint64_t size = 0;
		int32_t pool = -1; // Pool index within its kind, or -1 for a dedicated block.
		uint8_t kind = GPU_ALLOC_BUFFER;
		explicit operator bool() const { return (bool)block; }
		// dk::MemBlock's getters aren't const; it's a thin handle, so call via a copy.
		DkGpuAddr getGpuAddr() const { return dk::MemBlock(block).getGpuAddr() + offset; }
		void *getCpuAddr() const {
			void *p = dk::MemBlock(block).getCpuAddr();
			return p ? (void *)((uint8_t *)p + offset) : nullptr;
		}
		uint64_t getSize() const { return size; }
	};
	struct GpuFreeRange {
		uint64_t offset = 0;
		uint64_t size = 0;
	};
	struct GpuPool {
		dk::MemBlock block;
		uint64_t size = 0;
		LocalVector<GpuFreeRange> free_ranges; // Sorted by offset, coalesced.
	};
	static constexpr uint64_t GPU_POOL_SIZE = 32ull << 20;
	static constexpr uint64_t GPU_POOL_DEDICATED_THRESHOLD = 8ull << 20;
	LocalVector<GpuPool *> gpu_pools[GPU_ALLOC_KIND_MAX];
	Mutex gpu_alloc_mutex;
	static uint32_t _gpu_kind_flags(GpuAllocKind p_kind);
	GpuAlloc _gpu_alloc(GpuAllocKind p_kind, uint64_t p_size, uint64_t p_align);
	void _gpu_release(GpuAlloc &p_alloc);

	struct BufferInfo {
		GpuAlloc mem;
		uint64_t size = 0; // For dynamic-persistent buffers: the size of ONE frame's copy.
		// BUFFER_USAGE_DYNAMIC_PERSISTENT_BIT: frame_count copies back to back; the CPU
		// writes copy frame_idx each frame and binds add frame_idx * size (passed back
		// by RenderingDevice as packed dynamic offsets). Matches the Vulkan driver.
		bool dynamic = false;
		uint32_t frame_idx = 0;
		uint8_t *cpu_addr = nullptr;
	};

	// Forward declarations so SwapChainInfo can hold the per-image framebuffer
	// wrappers, and so the uniform-bind helpers can reference ShaderInfo before
	// its full definition further down.
	struct TextureInfo;
	struct RenderPassInfo;
	struct FramebufferInfo;
	struct ShaderInfo;

	struct SwapChainInfo {
		RenderingContextDriver::SurfaceID surface = 0;
		dk::Swapchain swapchain;
		dk::MemBlock image_mem;
		LocalVector<dk::Image> images;
		// Each acquired swapchain image is exposed to the compositor as a real
		// framebuffer (wrapping the image in a TextureInfo) plus a shared
		// single-color render pass, so the final composite/blit actually lands on
		// the presented image.
		LocalVector<TextureInfo *> image_textures;
		LocalVector<FramebufferInfo *> framebuffers;
		RenderPassInfo *render_pass = nullptr;
		uint32_t width = 0;
		uint32_t height = 0;
		int acquired_slot = -1;
		bool valid = false;
	};

	struct TextureInfo {
		dk::Image image;
		dk::ImageLayout layout;
		GpuAlloc mem;
		DkImageFormat dk_format = DkImageFormat_None;
		DataFormat godot_format = DATA_FORMAT_MAX;
		uint32_t width = 1;
		uint32_t height = 1;
		uint32_t depth = 1;
		uint32_t layers = 1;
		uint32_t mipmaps = 1;
		DkImageType dk_type = DkImageType_2D;
		uint32_t dk_flags = 0;
		bool is_depth = false;
		bool owns_memory = true; // false for shared / from-extension textures.
		uint32_t image_slot = UINT32_MAX; // Image descriptor, allocated lazily (_texture_image_slot).
		uint32_t storage_slot = UINT32_MAX; // Load/store image descriptor for imageLoad/imageStore (_texture_storage_slot).
		// Sub-range of a slice view (texture_create_shared_from_slice): which mip
		// levels / layers of the image this view covers. 0/0 = all (plain textures).
		// Applied wherever the view becomes a DkImageView (descriptors, render
		// targets); copy commands add the base to their view-relative indices.
		uint32_t view_base_mip = 0;
		uint32_t view_mip_count = 0;
		uint32_t view_base_layer = 0;
		uint32_t view_layer_count = 0;
		DkImageType view_type = DkImageType_None; // None = the image's own type.
		// Channel swizzle of this texture/view (Godot TextureView), applied in its image descriptor.
		DkImageSwizzle swizzle[4] = { DkImageSwizzle_Red, DkImageSwizzle_Green, DkImageSwizzle_Blue, DkImageSwizzle_Alpha };
		int godot_swizzle[4] = { 0, 0, 0, 0 }; // TEMP: raw Godot values for logging.
	};

	struct SamplerInfo {
		dk::Sampler sampler;
		uint32_t sampler_slot = UINT32_MAX; // Sampler descriptor, allocated lazily (_sampler_slot).
	};

	struct VertexFormatInfo {
		LocalVector<DkVtxAttribState> attribs;
		LocalVector<DkVtxBufferState> buffers;
	};

	// One resolved sampled-texture (combined image+sampler) binding: the packed
	// deko3d texture handle plus the descriptor slots it owns (freed with the set).
	struct TextureBinding {
		uint32_t binding = 0;
		DkResHandle handle = 0;
		uint32_t image_slot = UINT32_MAX;
		uint32_t sampler_slot = UINT32_MAX;
	};

	struct UniformSetInfo {
		LocalVector<BoundUniform> uniforms;
		LocalVector<TextureBinding> texture_bindings;
		uint32_t set_index = 0; // Godot descriptor-set index; needed for flat-binding lookup.
	};

	// Binds one uniform set's buffer resources onto the command buffer for the
	// given stages. Texture/image (descriptor) uniforms are handled separately.
	void _bind_uniform_set_buffers(CommandBufferInfo *p_cbi, const ShaderInfo *p_shader, const UniformSetInfo *p_set, const DkStage *p_stages, uint32_t p_stage_count, uint32_t p_dynamic_offsets, uint32_t &r_dynamic_shift);

	// ---- Sampled-texture resolution ----
	// The baker appends a per-stage table to each DKSH: which GL texture binding
	// samples which (image, sampler) pair, located by Godot (set, binding). Parsed in
	// shader_create_from_container; resolved against the bound sets at draw time.
	static constexpr uint32_t TEX_TABLE_MAGIC = 0x42544B44; // "DKTB"; MUST match the baker.
	static constexpr uint32_t TEX_TABLE_MAGIC_V2 = 0x32544B44; // "DKT2": + vertex-ID location.
	static constexpr uint32_t TEX_SAMPLER_SAME_UNIFORM = 0xFFFFFFFE; // SAMPLER_WITH_TEXTURE.
	static constexpr uint32_t TEX_SAMPLER_DEFAULT = 0xFFFFFFFF; // No sampler: default.
	struct TexEntry {
		uint32_t binding = 0;
		uint32_t count = 1;
		uint32_t image_set = 0;
		uint32_t image_binding = 0;
		uint32_t sampler_set = TEX_SAMPLER_DEFAULT;
		uint32_t sampler_binding = 0;
	};
	uint32_t default_sampler_slot = UINT32_MAX;
	struct DeferredSlot {
		uint32_t slot = 0;
		bool is_image = true;
		uint64_t present_index = 0;
	};
	LocalVector<DeferredSlot> deferred_slots;

	// TEMP use-after-free guard: every live TextureInfo/BufferInfo pointer. Bindings
	// check it so a freed object is reported (once) and skipped instead of turning
	// into a garbage GPU address / page fault.
	HashMap<const void *, uint8_t> dbg_live_objs;
	Mutex dbg_live_mutex;
	void _live_add(const void *p_obj);
	void _live_remove(const void *p_obj);
	bool _live_has(const void *p_obj);
	bool _live_report(const void *p_obj, const char *p_what, const String &p_ctx); // Logs; returns false.
	void _defer_slot_release(bool p_is_image, uint32_t p_slot);
	uint32_t _texture_image_slot(TextureInfo *p_tex);
	uint32_t _texture_storage_slot(TextureInfo *p_tex);
	uint32_t _sampler_slot(SamplerInfo *p_smp);
	static const BoundUniform *_find_bound_uniform(UniformSetInfo *const *p_sets, uint32_t p_set, uint32_t p_binding);
	void _resolve_textures(CommandBufferInfo *p_cbi, ShaderInfo *p_shader, UniformSetInfo *const *p_sets);

	// ---- Texture/image descriptor subsystem ----
	// deko3d samples through a bound image-descriptor set + sampler-descriptor
	// set; a texture handle (dkMakeTextureHandle) packs an (image, sampler)
	// descriptor-index pair. We keep one global pool of each, allocate slots per
	// uniform set (freed on uniform_set_free), rebind both sets at the start of
	// each command buffer, and bind the per-binding handles at draw setup.
	dk::MemBlock image_descriptor_mem;
	dk::MemBlock sampler_descriptor_mem;
	uint8_t *image_descriptor_cpu = nullptr;
	uint8_t *sampler_descriptor_cpu = nullptr;
	uint32_t image_descriptor_capacity = 0;
	uint32_t sampler_descriptor_capacity = 0;
	uint32_t image_descriptor_high_water = 0;
	uint32_t sampler_descriptor_high_water = 0;
	LocalVector<uint32_t> image_descriptor_free;
	LocalVector<uint32_t> sampler_descriptor_free;

	Error _init_descriptor_pools();
	uint32_t _descriptor_alloc(LocalVector<uint32_t> &p_free, uint32_t &r_high_water, uint32_t p_capacity);
	void _descriptor_release(LocalVector<uint32_t> &p_free, uint32_t p_slot);

	// ---- Push constants ----
	// The shader bake emits Godot's push-constant block as a std140 UBO pinned to
	// this reserved binding (uam's native small-constant vehicle is a uniform
	// buffer). command_bind_push_constants uploads the data into a per-frame
	// scratch ring and binds it here. MUST match the baker's
	// DEKO3D_PUSH_CONSTANT_UBO_BINDING.
	static constexpr uint32_t PUSH_CONSTANT_UBO_BINDING = 4;
	// std430 push-constant blocks (mixed types / arrays) that can't be a std140 UBO
	// are baked as a std430 SSBO at this reserved binding instead. The push data is
	// bound to BOTH the UBO and SSBO slots every draw; each shader reads whichever
	// its bake chose. MUST match the baker's DEKO3D_PUSH_CONSTANT_SSBO_BINDING.
	static constexpr uint32_t PUSH_CONSTANT_SSBO_BINDING = 15;
	// Specialization constants. The baker rewrites every spec constant into a read
	// from this reserved UBO (std140 { uvec4 mask; uvec4 v[32]; }); each pipeline
	// gets an immutable block holding its values, bound on pipeline bind. MUST match
	// the baker's DEKO3D_SPEC_CONSTANT_UBO_BINDING.
	static constexpr uint32_t SPEC_CONSTANT_UBO_BINDING = 14;
	static constexpr uint32_t SPEC_CONSTANT_MAX = 128;
	static constexpr uint32_t SPEC_CONSTANT_BLOCK_SIZE = 16 + SPEC_CONSTANT_MAX * 4; // 528 bytes.
	static constexpr uint32_t SPEC_CONSTANT_SLOT_SIZE = 768; // Block rounded up to UBO alignment (256).
	static constexpr uint32_t SPEC_CONSTANT_ARENA_SIZE = 2u << 20;
	LocalVector<dk::MemBlock> spec_arenas;
	uint32_t spec_arena_offset = 0;
	DkGpuAddr _alloc_spec_block(VectorView<PipelineSpecializationConstant> p_consts);
	static constexpr uint64_t PUSH_CONSTANT_RING_SIZE = 4u << 20; // 4 MiB per frame ring (1 MiB overflowed at ~3100 draws, Disc Golf City).
	dk::MemBlock push_constant_mem;
	uint8_t *push_constant_cpu = nullptr;
	uint64_t push_constant_offset = 0; // Absolute offset into the ring (within the current region).
	uint32_t push_constant_region = 0; // Region of the frame currently being recorded.

	// deko3d/uam doesn't wire the gl_VertexID/gl_VertexIndex builtin, so the baker
	// rewrites it into a Location input (VERTEX_ID_LOCATION) fed by this buffer,
	// which holds [0,1,2,...]. Bound at VERTEX_ID_BUFFER_SLOT with stride 4, so the
	// attribute value at vertex/index N is N -- i.e., the correct vertex ID.
	// The vertex-ID input's LOCATION is chosen per shader by the baker (highest location
	// the shader leaves free; uam only accepts 0..15) and stored in the DKSH trailer
	// (ShaderInfo::vertex_id_location). Its buffer always uses the last slot.
	static constexpr uint32_t VERTEX_ID_BUFFER_SLOT = DK_MAX_VERTEX_BUFFERS - 1;
	static constexpr uint32_t VERTEX_ID_COUNT = 1u << 16; // Max distinct vertex IDs (65536).
	dk::MemBlock vertex_id_mem;
	// Deferred GPU-memory destruction (see _defer_destroy).
	struct DeferredMem {
		GpuAlloc mem;
		uint64_t present_index = 0;
	};
	static constexpr uint64_t DEFERRED_DESTROY_PRESENTS = 4;
	LocalVector<DeferredMem> deferred_mem;
	uint64_t present_counter = 0;
	void _defer_destroy(GpuAlloc &p_mem);
	void _process_deferred_destroys(bool p_all);

	// The single deko3d queue shared by every Godot command queue (see
	// command_queue_create).
	dk::Queue shared_queue;
	uint32_t shared_queue_refs = 0;

	int dbg_cb_events = 0; // TEMP command-buffer lifecycle trace.
	// TEMP periodic frame summary (printed every DBG_SUMMARY_PERIOD presents).
	static constexpr uint64_t DBG_SUMMARY_PERIOD = 300;
	uint32_t dbg_sum_passes = 0;
	uint32_t dbg_sum_swapchain_passes = 0;
	uint32_t dbg_sum_draws = 0;
	uint32_t dbg_sum_draws_skipped = 0;
	uint32_t dbg_sum_dispatches = 0;
	uint32_t dbg_sum_dispatches_skipped = 0;
	// DEKO3D_PROFILE=1 (release too): per-period timing, see _prof_present().
	uint64_t prof_period_start_us = 0;
	uint64_t prof_fence_wait_us = 0; // CPU blocked in fence_wait (waiting for the GPU).
	uint64_t prof_acquire_us = 0; // CPU blocked acquiring a swapchain image.
	uint64_t prof_submit_us = 0; // command_queue_execute_and_present (submit + present).
	uint64_t prof_record_us = 0; // command_buffer_begin -> command_buffer_end (recording).
	uint64_t prof_cb_begin_us = 0;
	uint32_t prof_barriers = 0;
	uint32_t prof_set_binds = 0;
	uint32_t prof_tex_resolves = 0;
	uint32_t prof_pipeline_binds = 0;
	uint32_t prof_passes = 0;
	// GPU busy time per frame (DEKO3D_PROFILE): a timestamp at the start and the
	// end of every recorded command buffer, in a ring of slot pairs. A slot is
	// read back when it comes round again (long after the GPU finished it).
	static constexpr uint32_t PROF_GPU_SLOTS = 256;
	dk::MemBlock prof_gpu_mem;
	uint32_t prof_gpu_next = 0;
	uint64_t prof_gpu_ticks = 0; // Summed (end - start) of harvested slots this period.
	uint32_t prof_gpu_buffers = 0;
	static bool _prof_enabled();
	void _prof_gpu_begin(CommandBufferInfo *p_cbi);
	void _prof_gpu_end(CommandBufferInfo *p_cbi);
	// GPU timing of one frame per profile period: a timestamp at the start and end
	// of every render pass (DkCounter_Timestamp, 16 bytes per report).
	static constexpr uint32_t PROF_MAX_PASSES = 256;
	dk::MemBlock prof_ts_mem;
	bool prof_capture_next = false; // Set at a report; the next recorded frame is timed.
	bool prof_capturing = false; // The frame being recorded writes pass timestamps (DEKO3D_PROFILE>=2).
	bool prof_capture_draws = false; // ...and per-draw timestamps (DEKO3D_PROFILE>=3).
	struct ProfPass {
		int w = 0, h = 0, colors = 0, fmt0 = -1;
		bool depth = false, swapchain = false;
		uint32_t draws_start = 0, draws = 0;
		String label; // Innermost Godot debug label open at the pass start, if any.
	};
	LocalVector<String> prof_label_stack; // command_begin_label / command_end_label.
	LocalVector<ProfPass> prof_pass_list;
	// Per-draw timing in the capture frame (each draw fenced by full barriers).
	static constexpr uint32_t PROF_MAX_DRAWS = 1024;
	struct ProfDraw {
		String shader;
		uint32_t count = 0, instances = 0, pass = 0;
		bool indexed = false;
	};
	LocalVector<ProfDraw> prof_draw_list;
	void _prof_draw_begin(CommandBufferInfo *p_cbi);
	void _prof_draw_end(CommandBufferInfo *p_cbi, uint32_t p_count, uint32_t p_instances, bool p_indexed);
	void _prof_timestamp(DkCmdBuf p_cmd, uint32_t p_index);
	void _prof_gpu_report(dk::Queue &p_queue);
	uint32_t prof_frames = 0;
	void _prof_present();
	HashMap<uint64_t, uint32_t> dbg_sum_pass_sizes; // (w << 32 | h) -> count
	int dbg_mem_logs = 0; // TEMP GPU memory create/free/destroy trace.
	int64_t dbg_mem_total = 0; // TEMP memory accounting (see _dbg_mem_account).
	int64_t dbg_mem_logged_step = 0;
	void _dbg_mem_account(int64_t p_delta, const char *p_what);

	// Default texture bound to every texture slot at command-buffer start (see
	// _bind_default_textures).
	TextureInfo *default_texture = nullptr;
	DkResHandle default_texture_handle = 0;
	void _bind_default_textures(DkCmdBuf p_cmd);
	int dbg_skip_mask = -1; // TEMP draw-isolation switch (see _dbg_skip_mask).
	// TEMP debug overlay ('++ deko3d-overlay=WxH'): blit the most recent offscreen
	// color target of that size into the screen's top-left corner.
	int dbg_overlay_w = -1;
	int dbg_overlay_h = -1;
	TextureInfo *dbg_overlay_src = nullptr;
	int _dbg_skip_mask();

	// deko3d has no render-pass object; rendering binds render targets directly.
	// RenderPassInfo just records the attachment load/store config + which
	// attachment indices are color vs depth, consumed at command_begin_render_pass.
	struct SubpassData {
		LocalVector<uint32_t> color_attachments; // indices into RenderPassInfo::attachments
		LocalVector<uint32_t> input_attachments; // read as textures (deko3d has no native subpass input)
		// MSAA resolve targets, paired with color_references by index (UINT32_MAX = none).
		// deko3d textures here are always single-sample, so a "resolve" is a plain copy
		// performed when the subpass ends (_resolve_subpass).
		LocalVector<uint32_t> resolve_pairs_src; // attachment index of the color source
		LocalVector<uint32_t> resolve_pairs_dst; // attachment index of the resolve target
		int32_t depth_attachment = -1;
	};
	void _resolve_subpass(CommandBufferInfo *p_cbi);
	void _copy_whole_image(DkCmdBuf p_cmd, TextureInfo *p_src, TextureInfo *p_dst, uint32_t p_src_layer, uint32_t p_src_mip, uint32_t p_dst_layer, uint32_t p_dst_mip);

	struct RenderPassInfo {
		LocalVector<Attachment> attachments;
		LocalVector<SubpassData> subpasses;
		// Subpass 0's color/depth, kept for the existing begin-pass path.
		LocalVector<uint32_t> color_attachments;
		int32_t depth_attachment = -1;
	};

	struct FramebufferInfo {
		LocalVector<TextureID> attachments;
		uint32_t width = 0;
		uint32_t height = 0;
		bool is_swapchain = false; // Presented image; used for present-path diagnostics.
	};

	struct ShaderInfo {
		LocalVector<dk::Shader> stages; // One dk::Shader per pipeline stage.
		LocalVector<GpuAlloc> code_blocks; // GPU code backing each stage; must outlive the shader.
		LocalVector<ShaderStage> stage_kinds;
		ShaderReflection reflection;
		// (set<<20 | binding) -> flat per-type GL binding, matching the bake. See
		// _build_flat_binding_map / the baker's identical derivation.
		HashMap<uint64_t, uint32_t> flat_binding;
		LocalVector<LocalVector<TexEntry>> tex_tables; // Per stage, parallel to stages.
		uint32_t vertex_id_location = UINT32_MAX; // Vertex-ID input location (baker-chosen), or none.
		String name; // Shader name from the container (diagnostics).
		bool valid = false;
		// Per-pipeline specialization (see _specialize_pipeline): each stage's GLSL
		// with spec constants as SPIRV_CROSS_CONSTANT_ID_N macros (empty if the stage
		// has none / the bake didn't store it), parallel to stages, and the GLSL type
		// of each constant_id ("bool", "int", "uint", "float").
		LocalVector<CharString> spec_glsl;
		HashMap<uint32_t, String> spec_types;
		uint64_t spec_glsl_hash = 0; // Hash of all stages' GLSL (part of the cache key).
		// Compiled specializations, keyed by their #define block; shared by every
		// pipeline with the same values, freed with the shader.
		struct SpecVariant {
			LocalVector<dk::Shader> stages; // Parallel to ShaderInfo::stages.
			LocalVector<GpuAlloc> code_blocks; // Only the stages compiled for this variant.
			bool ok = false; // false: compile failed, pipelines use the base stages.
		};
		HashMap<String, SpecVariant *> spec_variants;
		Mutex spec_mutex;
	};

	// Builds the shared flat per-type binding map from a shader's reflection.
	static void _build_flat_binding_map(ShaderInfo *p_shader);
	// Looks up the flat binding for (set, binding); returns p_binding unchanged if
	// absent (shouldn't happen for reflected uniforms).
	static uint32_t _flat_binding(const ShaderInfo *p_shader, uint32_t p_set, uint32_t p_binding);

	struct PipelineInfo {
		ShaderInfo *shader = nullptr;
		VertexFormatInfo *vertex_format = nullptr; // Null for compute / no vertex input.
		bool is_compute = false;
		// Fixed-function state, translated from the RD pipeline params and replayed
		// onto the command buffer at bind time (deko3d has no monolithic PSO).
		dk::RasterizerState rasterizer;
		dk::ColorState color;
		dk::ColorWriteState color_write;
		dk::DepthStencilState depth_stencil;
		// Per-color-attachment blend equations (bound with dkCmdBufBindBlendStates).
		dk::BlendState blend[8];
		uint32_t blend_count = 0;
		DkPrimitive primitive = DkPrimitive_Triangles;
		DkGpuAddr spec_addr = 0; // This pipeline's spec-constant block (see SPEC_CONSTANT_UBO_BINDING).
		// Stages specialized for this pipeline's constant values (owned by the
		// shader's spec_variants); bound instead of shader->stages when set.
		const LocalVector<dk::Shader> *spec_stages = nullptr;
	};
	static constexpr uint32_t SPEC_GLSL_MAGIC = 0x4C474B44; // "DKGL": baker's specializable-GLSL trailer.
	void _specialize_pipeline(PipelineInfo *p_pipeline, VectorView<PipelineSpecializationConstant> p_constants);

	// Loads one DKSH module (control + code) into a dk::Shader, allocating a GPU
	// code block. Returns false on a bad/again-unbaked (non-DKSH) blob.
	bool _load_dksh(const uint8_t *p_data, uint64_t p_size, dk::Shader &r_shader, GpuAlloc &r_code_block);

	// Command buffers append to a scratch memory ring; grown lazily. Kept simple
	// for bring-up (single fixed block per pool).
	static constexpr uint32_t COMMAND_POOL_MEM_SIZE = 1u << 20; // 1 MiB per pool.
	static constexpr uint32_t SWAP_CHAIN_IMAGE_COUNT = 2; // Double-buffered.

public:
	/*****************/
	/**** GENERIC ****/
	/*****************/

	virtual Error initialize(uint32_t p_device_index, uint32_t p_frame_count) override;

	/*****************/
	/**** BUFFERS ****/
	/*****************/

	virtual BufferID buffer_create(uint64_t p_size, BitField<BufferUsageBits> p_usage, MemoryAllocationType p_allocation_type, uint64_t p_frames_drawn) override;
	virtual bool buffer_set_texel_format(BufferID p_buffer, DataFormat p_format) override;
	virtual void buffer_free(BufferID p_buffer) override;
	virtual uint64_t buffer_get_allocation_size(BufferID p_buffer) override;
	virtual uint8_t *buffer_map(BufferID p_buffer) override;
	virtual void buffer_unmap(BufferID p_buffer) override;
	virtual uint8_t *buffer_persistent_map_advance(BufferID p_buffer, uint64_t p_frames_drawn) override;
	virtual uint64_t buffer_get_dynamic_offsets(Span<BufferID> p_buffers) override;
	virtual uint64_t buffer_get_device_address(BufferID p_buffer) override;

	/*****************/
	/**** TEXTURE ****/
	/*****************/

	virtual TextureID texture_create(const TextureFormat &p_format, const TextureView &p_view) override;
	virtual TextureID texture_create_from_extension(uint64_t p_native_texture, TextureType p_type, DataFormat p_format, uint32_t p_array_layers, bool p_depth_stencil, uint32_t p_mipmaps) override;
	virtual TextureID texture_create_shared(TextureID p_original_texture, const TextureView &p_view) override;
	virtual TextureID texture_create_shared_from_slice(TextureID p_original_texture, const TextureView &p_view, TextureSliceType p_slice_type, uint32_t p_layer, uint32_t p_layers, uint32_t p_mipmap, uint32_t p_mipmaps) override;
	virtual void texture_free(TextureID p_texture) override;
	virtual uint64_t texture_get_allocation_size(TextureID p_texture) override;
	virtual void texture_get_copyable_layout(TextureID p_texture, const TextureSubresource &p_subresource, TextureCopyableLayout *r_layout) override;
	virtual Vector<uint8_t> texture_get_data(TextureID p_texture, uint32_t p_layer) override;
	virtual BitField<TextureUsageBits> texture_get_usages_supported_by_format(DataFormat p_format, bool p_cpu_readable) override;
	virtual bool texture_can_make_shared_with_format(TextureID p_texture, DataFormat p_format, bool &r_raw_reinterpretation) override;

	/*****************/
	/**** SAMPLER ****/
	/*****************/

	virtual SamplerID sampler_create(const SamplerState &p_state) override;
	virtual void sampler_free(SamplerID p_sampler) override;
	virtual bool sampler_is_format_supported_for_filter(DataFormat p_format, SamplerFilter p_filter) override;

	/**********************/
	/**** VERTEX ARRAY ****/
	/**********************/

	virtual VertexFormatID vertex_format_create(Span<VertexAttribute> p_vertex_attribs, const VertexAttributeBindingsMap &p_vertex_bindings) override;
	virtual void vertex_format_free(VertexFormatID p_vertex_format) override;

	/******************/
	/**** BARRIERS ****/
	/******************/

	virtual void command_pipeline_barrier(CommandBufferID p_cmd_buffer, BitField<PipelineStageBits> p_src_stages, BitField<PipelineStageBits> p_dst_stages, VectorView<MemoryAccessBarrier> p_memory_barriers, VectorView<BufferBarrier> p_buffer_barriers, VectorView<TextureBarrier> p_texture_barriers, VectorView<AccelerationStructureBarrier> p_acceleration_structure_barriers) override;

	/****************/
	/**** FENCES ****/
	/****************/

	virtual FenceID fence_create() override;
	virtual Error fence_wait(FenceID p_fence) override;
	virtual void fence_free(FenceID p_fence) override;

	/********************/
	/**** SEMAPHORES ****/
	/********************/

	virtual SemaphoreID semaphore_create() override;
	virtual void semaphore_free(SemaphoreID p_semaphore) override;

	/*************************/
	/**** COMMAND BUFFERS ****/
	/*************************/

	virtual CommandQueueFamilyID command_queue_family_get(BitField<CommandQueueFamilyBits> p_cmd_queue_family_bits, RenderingContextDriver::SurfaceID p_surface) override;
	virtual CommandQueueID command_queue_create(CommandQueueFamilyID p_cmd_queue_family, bool p_identify_as_main_queue) override;
	virtual Error command_queue_execute_and_present(CommandQueueID p_cmd_queue, VectorView<SemaphoreID> p_wait_semaphores, VectorView<CommandBufferID> p_cmd_buffers, VectorView<SemaphoreID> p_cmd_semaphores, FenceID p_cmd_fence, VectorView<SwapChainID> p_swap_chains) override;
	virtual void command_queue_free(CommandQueueID p_cmd_queue) override;

	virtual CommandPoolID command_pool_create(CommandQueueFamilyID p_cmd_queue_family, CommandBufferType p_cmd_buffer_type) override;
	virtual bool command_pool_reset(CommandPoolID p_cmd_pool) override;
	virtual void command_pool_free(CommandPoolID p_cmd_pool) override;

	virtual CommandBufferID command_buffer_create(CommandPoolID p_cmd_pool) override;
	virtual bool command_buffer_begin(CommandBufferID p_cmd_buffer) override;
	virtual bool command_buffer_begin_secondary(CommandBufferID p_cmd_buffer, RenderPassID p_render_pass, uint32_t p_subpass, FramebufferID p_framebuffer) override;
	virtual void command_buffer_end(CommandBufferID p_cmd_buffer) override;
	virtual void command_buffer_execute_secondary(CommandBufferID p_cmd_buffer, VectorView<CommandBufferID> p_secondary_cmd_buffers) override;

	/********************/
	/**** SWAP CHAIN ****/
	/********************/

	virtual SwapChainID swap_chain_create(RenderingContextDriver::SurfaceID p_surface) override;
	virtual Error swap_chain_resize(CommandQueueID p_cmd_queue, SwapChainID p_swap_chain, uint32_t p_desired_framebuffer_count) override;
	virtual FramebufferID swap_chain_acquire_framebuffer(CommandQueueID p_cmd_queue, SwapChainID p_swap_chain, bool &r_resize_required) override;
	virtual RenderPassID swap_chain_get_render_pass(SwapChainID p_swap_chain) override;
	virtual DataFormat swap_chain_get_format(SwapChainID p_swap_chain) override;
	virtual ColorSpace swap_chain_get_color_space(SwapChainID p_swap_chain) override;
	virtual bool swap_chain_get_hdr_output_supported(SwapChainID p_swap_chain) override;
	virtual void swap_chain_free(SwapChainID p_swap_chain) override;

	/*********************/
	/**** FRAMEBUFFER ****/
	/*********************/

	virtual FramebufferID framebuffer_create(RenderPassID p_render_pass, VectorView<TextureID> p_attachments, uint32_t p_width, uint32_t p_height) override;
	virtual void framebuffer_free(FramebufferID p_framebuffer) override;

	/****************/
	/**** SHADER ****/
	/****************/

	virtual ShaderID shader_create_from_container(const Ref<RenderingShaderContainer> &p_shader_container, const Vector<ImmutableSampler> &p_immutable_samplers) override;
	virtual void shader_free(ShaderID p_shader) override;
	virtual void shader_destroy_modules(ShaderID p_shader) override;

	/*********************/
	/**** UNIFORM SET ****/
	/*********************/

	virtual UniformSetID uniform_set_create(VectorView<BoundUniform> p_uniforms, ShaderID p_shader, uint32_t p_set_index, int p_linear_pool_index) override;
	virtual void uniform_set_free(UniformSetID p_uniform_set) override;
	virtual uint32_t uniform_sets_get_dynamic_offsets(VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count) const override;
	virtual void command_uniform_set_prepare_for_use(CommandBufferID p_cmd_buffer, UniformSetID p_uniform_set, ShaderID p_shader, uint32_t p_set_index) override;

	/******************/
	/**** TRANSFER ****/
	/******************/

	virtual void command_clear_buffer(CommandBufferID p_cmd_buffer, BufferID p_buffer, uint64_t p_offset, uint64_t p_size) override;
	virtual void command_copy_buffer(CommandBufferID p_cmd_buffer, BufferID p_src_buffer, BufferID p_dst_buffer, VectorView<BufferCopyRegion> p_regions) override;
	virtual void command_copy_texture(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, VectorView<TextureCopyRegion> p_regions) override;
	virtual void command_resolve_texture(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, uint32_t p_src_layer, uint32_t p_src_mipmap, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, uint32_t p_dst_layer, uint32_t p_dst_mipmap) override;
	virtual void command_clear_color_texture(CommandBufferID p_cmd_buffer, TextureID p_texture, TextureLayout p_texture_layout, const Color &p_color, const TextureSubresourceRange &p_subresources) override;
	virtual void command_clear_depth_stencil_texture(CommandBufferID p_cmd_buffer, TextureID p_texture, TextureLayout p_texture_layout, float p_depth, uint8_t p_stencil, const TextureSubresourceRange &p_subresources) override;
	virtual void command_copy_buffer_to_texture(CommandBufferID p_cmd_buffer, BufferID p_src_buffer, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, VectorView<BufferTextureCopyRegion> p_regions) override;
	virtual void command_copy_texture_to_buffer(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, BufferID p_dst_buffer, VectorView<BufferTextureCopyRegion> p_regions) override;

	/******************/
	/**** PIPELINE ****/
	/******************/

	virtual void pipeline_free(PipelineID p_pipeline) override;
	virtual void command_bind_push_constants(CommandBufferID p_cmd_buffer, ShaderID p_shader, uint32_t p_first_index, VectorView<uint32_t> p_data) override;
	virtual bool pipeline_cache_create(const Vector<uint8_t> &p_data) override;
	virtual void pipeline_cache_free() override;
	virtual size_t pipeline_cache_query_size() override;
	virtual Vector<uint8_t> pipeline_cache_serialize() override;

	/*******************/
	/**** RENDERING ****/
	/*******************/

	virtual RenderPassID render_pass_create(VectorView<Attachment> p_attachments, VectorView<Subpass> p_subpasses, VectorView<SubpassDependency> p_subpass_dependencies, uint32_t p_view_count, AttachmentReference p_fragment_density_map_attachment) override;
	virtual void render_pass_free(RenderPassID p_render_pass) override;

	virtual void command_begin_render_pass(CommandBufferID p_cmd_buffer, RenderPassID p_render_pass, FramebufferID p_framebuffer, CommandBufferType p_cmd_buffer_type, const Rect2i &p_rect, VectorView<RenderPassClearValue> p_clear_values) override;
	virtual void command_end_render_pass(CommandBufferID p_cmd_buffer) override;
	virtual void command_next_render_subpass(CommandBufferID p_cmd_buffer, CommandBufferType p_cmd_buffer_type) override;
	virtual void command_render_set_viewport(CommandBufferID p_cmd_buffer, VectorView<Rect2i> p_viewports) override;
	virtual void command_render_set_scissor(CommandBufferID p_cmd_buffer, VectorView<Rect2i> p_scissors) override;
	virtual void command_render_clear_attachments(CommandBufferID p_cmd_buffer, VectorView<AttachmentClear> p_attachment_clears, VectorView<Rect2i> p_rects) override;

	virtual void command_bind_render_pipeline(CommandBufferID p_cmd_buffer, PipelineID p_pipeline) override;
	virtual void command_bind_render_uniform_sets(CommandBufferID p_cmd_buffer, VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count, uint32_t p_dynamic_offsets) override;

	virtual void command_render_draw(CommandBufferID p_cmd_buffer, uint32_t p_vertex_count, uint32_t p_instance_count, uint32_t p_base_vertex, uint32_t p_first_instance) override;
	virtual void command_render_draw_indexed(CommandBufferID p_cmd_buffer, uint32_t p_index_count, uint32_t p_instance_count, uint32_t p_first_index, int32_t p_vertex_offset, uint32_t p_first_instance) override;
	virtual void command_render_draw_indexed_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, uint32_t p_draw_count, uint32_t p_stride) override;
	virtual void command_render_draw_indexed_indirect_count(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, BufferID p_count_buffer, uint64_t p_count_buffer_offset, uint32_t p_max_draw_count, uint32_t p_stride) override;
	virtual void command_render_draw_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, uint32_t p_draw_count, uint32_t p_stride) override;
	virtual void command_render_draw_indirect_count(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, BufferID p_count_buffer, uint64_t p_count_buffer_offset, uint32_t p_max_draw_count, uint32_t p_stride) override;

	virtual void command_render_bind_vertex_buffers(CommandBufferID p_cmd_buffer, uint32_t p_binding_count, const BufferID *p_buffers, const uint64_t *p_offsets, uint64_t p_dynamic_offsets) override;
	virtual void command_render_bind_index_buffer(CommandBufferID p_cmd_buffer, BufferID p_buffer, IndexBufferFormat p_format, uint64_t p_offset) override;

	virtual void command_render_set_blend_constants(CommandBufferID p_cmd_buffer, const Color &p_constants) override;
	virtual void command_render_set_line_width(CommandBufferID p_cmd_buffer, float p_width) override;

	virtual PipelineID render_pipeline_create(ShaderID p_shader, VertexFormatID p_vertex_format, RenderPrimitive p_render_primitive, PipelineRasterizationState p_rasterization_state, PipelineMultisampleState p_multisample_state, PipelineDepthStencilState p_depth_stencil_state, PipelineColorBlendState p_blend_state, VectorView<int32_t> p_color_attachments, BitField<PipelineDynamicStateFlags> p_dynamic_state, RenderPassID p_render_pass, uint32_t p_render_subpass, VectorView<PipelineSpecializationConstant> p_specialization_constants) override;

	/*****************/
	/**** COMPUTE ****/
	/*****************/

	virtual void command_bind_compute_pipeline(CommandBufferID p_cmd_buffer, PipelineID p_pipeline) override;
	virtual void command_bind_compute_uniform_sets(CommandBufferID p_cmd_buffer, VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count, uint32_t p_dynamic_offsets) override;
	virtual void command_compute_dispatch(CommandBufferID p_cmd_buffer, uint32_t p_x_groups, uint32_t p_y_groups, uint32_t p_z_groups) override;
	virtual void command_compute_dispatch_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset) override;
	virtual PipelineID compute_pipeline_create(ShaderID p_shader, VectorView<PipelineSpecializationConstant> p_specialization_constants) override;

	/********************/
	/**** RAYTRACING ****/
	/********************/

	virtual AccelerationStructureID blas_create(VectorView<AccelerationStructureGeometry> p_geometries, BitField<AccelerationStructureFlagBits> p_flags) override;
	virtual AccelerationStructureID tlas_create(uint32_t p_max_instance_count, BitField<AccelerationStructureFlagBits> p_flags) override;
	virtual void acceleration_structure_instance_write(uint8_t *r_driver_instance, const AccelerationStructureInstance &p_instance) override;
	virtual void acceleration_structure_free(AccelerationStructureID p_acceleration_structure) override;
	virtual uint32_t acceleration_structure_get_scratch_size_bytes(AccelerationStructureID p_acceleration_structure) override;
	virtual RaytracingPipelineID raytracing_pipeline_create(VectorView<PipelineShader> p_shaders, VectorView<uint32_t> p_raygen_shader_indices, VectorView<uint32_t> p_miss_shader_indices, VectorView<HitGroup> p_hit_groups, uint32_t p_max_trace_recursion_depth, ShaderID p_layout_defining_shader) override;
	virtual void raytracing_pipeline_free(RaytracingPipelineID p_pipeline) override;
	virtual bool raytracing_pipeline_get_shader_group_handles(RaytracingPipelineID p_pipeline, uint32_t p_group_index_offset, VectorView<uint32_t> p_group_indices, uint8_t *r_data, uint32_t p_data_stride_bytes) override;
	virtual void command_build_blas(CommandBufferID p_cmd_buffer, AccelerationStructureID p_acceleration_structure, BufferID p_scratch_buffer) override;
	virtual void command_build_tlas(CommandBufferID p_cmd_buffer, AccelerationStructureID p_acceleration_structure, BufferID p_scratch_buffer, BufferID p_instance_buffer, uint32_t p_instance_offset, uint32_t p_instance_count) override;
	virtual void command_bind_raytracing_pipeline(CommandBufferID p_cmd_buffer, RaytracingPipelineID p_pipeline) override;
	virtual void command_bind_raytracing_uniform_set(CommandBufferID p_cmd_buffer, UniformSetID p_uniform_set, ShaderID p_shader, uint32_t p_set_index) override;
	virtual void command_trace_rays(CommandBufferID p_cmd_buffer, const ShaderBindingTable &p_raygen_sbt, const ShaderBindingTable &p_miss_sbt, const ShaderBindingTable &p_hit_sbt, uint32_t p_width, uint32_t p_height, uint32_t p_depth) override;

	/*****************/
	/**** QUERIES ****/
	/*****************/

	virtual QueryPoolID timestamp_query_pool_create(uint32_t p_query_count) override;
	virtual void timestamp_query_pool_free(QueryPoolID p_pool_id) override;
	virtual void timestamp_query_pool_get_results(QueryPoolID p_pool_id, uint32_t p_query_count, uint64_t *r_results) override;
	virtual uint64_t timestamp_query_result_to_time(uint64_t p_result) override;
	virtual void command_timestamp_query_pool_reset(CommandBufferID p_cmd_buffer, QueryPoolID p_pool_id, uint32_t p_query_count) override;
	virtual void command_timestamp_write(CommandBufferID p_cmd_buffer, QueryPoolID p_pool_id, uint32_t p_index) override;

	/****************/
	/**** LABELS ****/
	/****************/

	virtual void command_begin_label(CommandBufferID p_cmd_buffer, const char *p_label_name, const Color &p_color) override;
	virtual void command_end_label(CommandBufferID p_cmd_buffer) override;

	/****************/
	/**** DEBUG *****/
	/****************/

	virtual void command_insert_breadcrumb(CommandBufferID p_cmd_buffer, uint32_t p_data) override;

	/********************/
	/**** SUBMISSION ****/
	/********************/

	virtual void begin_segment(uint32_t p_frame_index, uint32_t p_frames_drawn) override;
	virtual void end_segment() override;

	/**************/
	/**** MISC ****/
	/**************/

	virtual void set_object_name(ObjectType p_type, ID p_driver_id, const String &p_name) override;
	virtual uint64_t get_resource_native_handle(DriverResource p_type, ID p_driver_id) override;
	virtual uint64_t get_total_memory_used() override;
	virtual uint64_t get_lazily_memory_used() override;
	virtual uint64_t limit_get(Limit p_limit) override;
	virtual bool has_feature(Features p_feature) override;
	virtual const MultiviewCapabilities &get_multiview_capabilities() override;
	virtual const FragmentShadingRateCapabilities &get_fragment_shading_rate_capabilities() override;
	virtual const FragmentDensityMapCapabilities &get_fragment_density_map_capabilities() override;
	virtual String get_api_name() const override;
	virtual String get_api_version() const override;
	virtual String get_pipeline_cache_uuid() const override;
	virtual const Capabilities &get_capabilities() const override;
	virtual const RenderingShaderContainerFormat &get_shader_container_format() const override;

	RenderingDeviceDriverDeko3d(RenderingContextDriverDeko3d *p_context_driver);
	virtual ~RenderingDeviceDriverDeko3d() override;
};

#endif // DEKO3D_ENABLED
