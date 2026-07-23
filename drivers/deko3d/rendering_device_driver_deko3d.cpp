/**************************************************************************/
/*  rendering_device_driver_deko3d.cpp                                    */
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

#ifdef DEKO3D_ENABLED

#include "rendering_device_driver_deko3d.h"

#include "rendering_context_driver_deko3d.h"

#include "core/string/print_string.h"

// The deko3d backend is a scaffold. Every entry point below is intentionally
// inert. Resource creators return a null ID (0), command recorders are no-ops,
// and queries return conservative defaults. This lets RenderingDevice link and
// instantiate against the driver, which is enough to build the object graph and
// exercise selection/registration without any GPU work happening.
//
// A macro keeps the "not implemented yet" signal from flooding logs: it fires
// once per call site. It is deliberately NOT used inside per-draw command
// recorders, which must stay silent.
#define DEKO3D_TODO() ERR_PRINT_ONCE("deko3d: " + String(__func__) + "() is not implemented yet (scaffold).")

RenderingDeviceDriverDeko3d::RenderingDeviceDriverDeko3d(RenderingContextDriverDeko3d *p_context_driver) {
	context_driver = p_context_driver;
}

RenderingDeviceDriverDeko3d::~RenderingDeviceDriverDeko3d() {
}

/*****************/
/**** GENERIC ****/
/*****************/

Error RenderingDeviceDriverDeko3d::initialize(uint32_t p_device_index, uint32_t p_frame_count) {
	frame_count = p_frame_count;

	ERR_FAIL_NULL_V(context_driver, ERR_UNCONFIGURED);
	device = context_driver->get_device();
	ERR_FAIL_COND_V_MSG(!device, ERR_UNCONFIGURED, "deko3d: context driver has no device.");

	// Reported as UNKNOWN on purpose: RenderingDevice special-cases Vulkan/D3D12/
	// Metal layouts, and deko3d matches none of them. A real backend would define
	// its own trait answers rather than borrow another family's assumptions.
	capabilities.device_family = DEVICE_UNKNOWN;
	capabilities.version_major = 1;
	capabilities.version_minor = 0;

	print_verbose("deko3d: RenderingDeviceDriver initialized (queue/command/swapchain plumbing; no shaders yet).");
	return OK;
}

/*****************/
/**** BUFFERS ****/
/*****************/

RDD::BufferID RenderingDeviceDriverDeko3d::buffer_create(uint64_t p_size, BitField<BufferUsageBits> p_usage, MemoryAllocationType p_allocation_type, uint64_t p_frames_drawn) {
	// deko3d memory blocks must be a multiple of DK_MEMBLOCK_ALIGNMENT (0x1000).
	const uint64_t aligned = (p_size + DK_MEMBLOCK_ALIGNMENT - 1) & ~uint64_t(DK_MEMBLOCK_ALIGNMENT - 1);

	// Bring-up simplification: always allocate CPU-visible (uncached) + GPU-cached
	// so both staging (mapped) and device buffers work through one path. A real
	// backend would make GPU-only buffers GpuCached without CPU visibility.
	dk::MemBlock mem = dk::MemBlockMaker{ device, (uint32_t)aligned }
							   .setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached)
							   .create();
	if (!mem) {
		ERR_PRINT("deko3d: buffer memory block allocation failed.");
		return BufferID();
	}

	BufferInfo *bi = memnew(BufferInfo);
	bi->mem = mem;
	bi->size = aligned;
	bi->cpu_addr = (uint8_t *)mem.getCpuAddr();
	return BufferID(bi);
}

bool RenderingDeviceDriverDeko3d::buffer_set_texel_format(BufferID p_buffer, DataFormat p_format) {
	// Texel buffer views are not wired yet; harmless no-op for plain buffers.
	return true;
}

void RenderingDeviceDriverDeko3d::buffer_free(BufferID p_buffer) {
	BufferInfo *bi = (BufferInfo *)p_buffer.id;
	if (!bi) {
		return;
	}
	if (bi->mem) {
		bi->mem.destroy();
	}
	memdelete(bi);
}

uint64_t RenderingDeviceDriverDeko3d::buffer_get_allocation_size(BufferID p_buffer) {
	BufferInfo *bi = (BufferInfo *)p_buffer.id;
	return bi ? bi->size : 0;
}

uint8_t *RenderingDeviceDriverDeko3d::buffer_map(BufferID p_buffer) {
	BufferInfo *bi = (BufferInfo *)p_buffer.id;
	ERR_FAIL_NULL_V(bi, nullptr);
	return bi->cpu_addr;
}

void RenderingDeviceDriverDeko3d::buffer_unmap(BufferID p_buffer) {
	// deko3d memory stays persistently mapped; nothing to do.
}

uint8_t *RenderingDeviceDriverDeko3d::buffer_persistent_map_advance(BufferID p_buffer, uint64_t p_frames_drawn) {
	DEKO3D_TODO();
	return nullptr;
}

uint64_t RenderingDeviceDriverDeko3d::buffer_get_dynamic_offsets(Span<BufferID> p_buffers) {
	return 0;
}

uint64_t RenderingDeviceDriverDeko3d::buffer_get_device_address(BufferID p_buffer) {
	DEKO3D_TODO();
	return 0;
}

/*****************/
/**** TEXTURE ****/
/*****************/

RDD::TextureID RenderingDeviceDriverDeko3d::texture_create(const TextureFormat &p_format, const TextureView &p_view) {
	DEKO3D_TODO();
	return TextureID();
}

RDD::TextureID RenderingDeviceDriverDeko3d::texture_create_from_extension(uint64_t p_native_texture, TextureType p_type, DataFormat p_format, uint32_t p_array_layers, bool p_depth_stencil, uint32_t p_mipmaps) {
	DEKO3D_TODO();
	return TextureID();
}

RDD::TextureID RenderingDeviceDriverDeko3d::texture_create_shared(TextureID p_original_texture, const TextureView &p_view) {
	DEKO3D_TODO();
	return TextureID();
}

RDD::TextureID RenderingDeviceDriverDeko3d::texture_create_shared_from_slice(TextureID p_original_texture, const TextureView &p_view, TextureSliceType p_slice_type, uint32_t p_layer, uint32_t p_layers, uint32_t p_mipmap, uint32_t p_mipmaps) {
	DEKO3D_TODO();
	return TextureID();
}

void RenderingDeviceDriverDeko3d::texture_free(TextureID p_texture) {}

uint64_t RenderingDeviceDriverDeko3d::texture_get_allocation_size(TextureID p_texture) {
	return 0;
}

void RenderingDeviceDriverDeko3d::texture_get_copyable_layout(TextureID p_texture, const TextureSubresource &p_subresource, TextureCopyableLayout *r_layout) {
	if (r_layout) {
		*r_layout = TextureCopyableLayout();
	}
}

Vector<uint8_t> RenderingDeviceDriverDeko3d::texture_get_data(TextureID p_texture, uint32_t p_layer) {
	DEKO3D_TODO();
	return Vector<uint8_t>();
}

BitField<RDD::TextureUsageBits> RenderingDeviceDriverDeko3d::texture_get_usages_supported_by_format(DataFormat p_format, bool p_cpu_readable) {
	return {};
}

bool RenderingDeviceDriverDeko3d::texture_can_make_shared_with_format(TextureID p_texture, DataFormat p_format, bool &r_raw_reinterpretation) {
	r_raw_reinterpretation = false;
	return false;
}

/*****************/
/**** SAMPLER ****/
/*****************/

RDD::SamplerID RenderingDeviceDriverDeko3d::sampler_create(const SamplerState &p_state) {
	DEKO3D_TODO();
	return SamplerID();
}

void RenderingDeviceDriverDeko3d::sampler_free(SamplerID p_sampler) {}

bool RenderingDeviceDriverDeko3d::sampler_is_format_supported_for_filter(DataFormat p_format, SamplerFilter p_filter) {
	return false;
}

/**********************/
/**** VERTEX ARRAY ****/
/**********************/

RDD::VertexFormatID RenderingDeviceDriverDeko3d::vertex_format_create(Span<VertexAttribute> p_vertex_attribs, const VertexAttributeBindingsMap &p_vertex_bindings) {
	DEKO3D_TODO();
	return VertexFormatID();
}

void RenderingDeviceDriverDeko3d::vertex_format_free(VertexFormatID p_vertex_format) {}

/******************/
/**** BARRIERS ****/
/******************/

void RenderingDeviceDriverDeko3d::command_pipeline_barrier(CommandBufferID p_cmd_buffer, BitField<PipelineStageBits> p_src_stages, BitField<PipelineStageBits> p_dst_stages, VectorView<MemoryAccessBarrier> p_memory_barriers, VectorView<BufferBarrier> p_buffer_barriers, VectorView<TextureBarrier> p_texture_barriers, VectorView<AccelerationStructureBarrier> p_acceleration_structure_barriers) {}

/****************/
/**** FENCES ****/
/****************/

RDD::FenceID RenderingDeviceDriverDeko3d::fence_create() {
	FenceInfo *fi = memnew(FenceInfo);
	// DkFence is a plain value type; zero-initialized is a valid "never signaled"
	// state until a queue signals it.
	return FenceID(fi);
}

Error RenderingDeviceDriverDeko3d::fence_wait(FenceID p_fence) {
	FenceInfo *fi = (FenceInfo *)p_fence.id;
	ERR_FAIL_NULL_V(fi, ERR_INVALID_PARAMETER);
	// -1 == wait indefinitely.
	dkFenceWait(&fi->fence, -1);
	return OK;
}

void RenderingDeviceDriverDeko3d::fence_free(FenceID p_fence) {
	FenceInfo *fi = (FenceInfo *)p_fence.id;
	if (fi) {
		memdelete(fi);
	}
}

/********************/
/**** SEMAPHORES ****/
/********************/

RDD::SemaphoreID RenderingDeviceDriverDeko3d::semaphore_create() {
	SemaphoreInfo *si = memnew(SemaphoreInfo);
	return SemaphoreID(si);
}

void RenderingDeviceDriverDeko3d::semaphore_free(SemaphoreID p_semaphore) {
	SemaphoreInfo *si = (SemaphoreInfo *)p_semaphore.id;
	if (si) {
		memdelete(si);
	}
}

/*************************/
/**** COMMAND BUFFERS ****/
/*************************/

RDD::CommandQueueFamilyID RenderingDeviceDriverDeko3d::command_queue_family_get(BitField<CommandQueueFamilyBits> p_cmd_queue_family_bits, RenderingContextDriver::SurfaceID p_surface) {
	// deko3d exposes a single general queue capable of graphics, compute, transfer
	// and presentation, so any request (with or without a surface) maps to family
	// #1. The id just needs to be non-zero.
	return CommandQueueFamilyID(1);
}

RDD::CommandQueueID RenderingDeviceDriverDeko3d::command_queue_create(CommandQueueFamilyID p_cmd_queue_family, bool p_identify_as_main_queue) {
	QueueInfo *qi = memnew(QueueInfo);
	qi->queue = dk::QueueMaker{ device }.setFlags(DkQueueFlags_Graphics | DkQueueFlags_MediumPrio).create();
	if (!qi->queue) {
		ERR_PRINT("deko3d: failed to create a command queue.");
		memdelete(qi);
		return CommandQueueID();
	}
	return CommandQueueID(qi);
}

Error RenderingDeviceDriverDeko3d::command_queue_execute_and_present(CommandQueueID p_cmd_queue, VectorView<SemaphoreID> p_wait_semaphores, VectorView<CommandBufferID> p_cmd_buffers, VectorView<SemaphoreID> p_cmd_semaphores, FenceID p_cmd_fence, VectorView<SwapChainID> p_swap_chains) {
	QueueInfo *qi = (QueueInfo *)p_cmd_queue.id;
	ERR_FAIL_NULL_V(qi, ERR_INVALID_PARAMETER);

	// Submit any recorded command lists.
	for (uint32_t i = 0; i < p_cmd_buffers.size(); i++) {
		CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffers[i].id;
		if (cbi && cbi->list) {
			qi->queue.submitCommands(cbi->list);
		}
	}

	// Signal the completion fence so the CPU can wait on this submission.
	if (p_cmd_fence) {
		FenceInfo *fi = (FenceInfo *)p_cmd_fence.id;
		if (fi) {
			qi->queue.signalFence(fi->fence, true);
		}
	}

	qi->queue.flush();

	// Present the previously acquired image on each swap chain.
	for (uint32_t i = 0; i < p_swap_chains.size(); i++) {
		SwapChainInfo *sc = (SwapChainInfo *)p_swap_chains[i].id;
		if (sc && sc->valid && sc->acquired_slot >= 0) {
			qi->queue.presentImage(sc->swapchain, sc->acquired_slot);
			sc->acquired_slot = -1;
		}
	}

	return OK;
}

void RenderingDeviceDriverDeko3d::command_queue_free(CommandQueueID p_cmd_queue) {
	QueueInfo *qi = (QueueInfo *)p_cmd_queue.id;
	if (!qi) {
		return;
	}
	if (qi->queue) {
		qi->queue.waitIdle();
		qi->queue.destroy();
	}
	memdelete(qi);
}

RDD::CommandPoolID RenderingDeviceDriverDeko3d::command_pool_create(CommandQueueFamilyID p_cmd_queue_family, CommandBufferType p_cmd_buffer_type) {
	CommandPoolInfo *pool = memnew(CommandPoolInfo);
	pool->size = COMMAND_POOL_MEM_SIZE;
	pool->mem = dk::MemBlockMaker{ device, pool->size }
						.setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached)
						.create();
	if (!pool->mem) {
		ERR_PRINT("deko3d: command pool memory allocation failed.");
		memdelete(pool);
		return CommandPoolID();
	}
	pool->cmdbuf = dk::CmdBufMaker{ device }.create();
	if (!pool->cmdbuf) {
		ERR_PRINT("deko3d: command buffer object creation failed.");
		pool->mem.destroy();
		memdelete(pool);
		return CommandPoolID();
	}
	pool->cmdbuf.addMemory(pool->mem, 0, pool->size);
	return CommandPoolID(pool);
}

bool RenderingDeviceDriverDeko3d::command_pool_reset(CommandPoolID p_cmd_pool) {
	CommandPoolInfo *pool = (CommandPoolInfo *)p_cmd_pool.id;
	ERR_FAIL_NULL_V(pool, false);
	pool->cmdbuf.clear();
	pool->cmdbuf.addMemory(pool->mem, 0, pool->size);
	return true;
}

void RenderingDeviceDriverDeko3d::command_pool_free(CommandPoolID p_cmd_pool) {
	CommandPoolInfo *pool = (CommandPoolInfo *)p_cmd_pool.id;
	if (!pool) {
		return;
	}
	if (pool->cmdbuf) {
		pool->cmdbuf.destroy();
	}
	if (pool->mem) {
		pool->mem.destroy();
	}
	memdelete(pool);
}

RDD::CommandBufferID RenderingDeviceDriverDeko3d::command_buffer_create(CommandPoolID p_cmd_pool) {
	CommandPoolInfo *pool = (CommandPoolInfo *)p_cmd_pool.id;
	ERR_FAIL_NULL_V(pool, CommandBufferID());
	CommandBufferInfo *cbi = memnew(CommandBufferInfo);
	cbi->pool = pool;
	return CommandBufferID(cbi);
}

bool RenderingDeviceDriverDeko3d::command_buffer_begin(CommandBufferID p_cmd_buffer) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	ERR_FAIL_NULL_V(cbi, false);
	ERR_FAIL_NULL_V(cbi->pool, false);
	// Reset the pool's recorder for a fresh frame of recording. NOTE: this simple
	// model assumes one command buffer is recorded per pool at a time, which holds
	// for RenderingDevice's per-frame usage but must be revisited for parallel
	// secondary buffers.
	cbi->pool->cmdbuf.clear();
	cbi->pool->cmdbuf.addMemory(cbi->pool->mem, 0, cbi->pool->size);
	cbi->list = 0;
	return true;
}

bool RenderingDeviceDriverDeko3d::command_buffer_begin_secondary(CommandBufferID p_cmd_buffer, RenderPassID p_render_pass, uint32_t p_subpass, FramebufferID p_framebuffer) {
	// Secondary command buffers are not modeled yet.
	return command_buffer_begin(p_cmd_buffer);
}

void RenderingDeviceDriverDeko3d::command_buffer_end(CommandBufferID p_cmd_buffer) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
	// Finish recording and capture the command list for submission.
	cbi->list = cbi->pool->cmdbuf.finishList();
}

void RenderingDeviceDriverDeko3d::command_buffer_execute_secondary(CommandBufferID p_cmd_buffer, VectorView<CommandBufferID> p_secondary_cmd_buffers) {}

/********************/
/**** SWAP CHAIN ****/
/********************/

RDD::SwapChainID RenderingDeviceDriverDeko3d::swap_chain_create(RenderingContextDriver::SurfaceID p_surface) {
	SwapChainInfo *sc = memnew(SwapChainInfo);
	sc->surface = p_surface;
	// The actual dk::Swapchain is built on the first resize (RD contract: the
	// swap chain isn't usable until resized at least once).
	return SwapChainID(sc);
}

Error RenderingDeviceDriverDeko3d::swap_chain_resize(CommandQueueID p_cmd_queue, SwapChainID p_swap_chain, uint32_t p_desired_framebuffer_count) {
	SwapChainInfo *sc = (SwapChainInfo *)p_swap_chain.id;
	ERR_FAIL_NULL_V(sc, ERR_INVALID_PARAMETER);

	RenderingContextDriverDeko3d::Surface *surface = (RenderingContextDriverDeko3d::Surface *)sc->surface;
	ERR_FAIL_NULL_V(surface, ERR_INVALID_PARAMETER);
	ERR_FAIL_NULL_V(surface->nwindow, ERR_INVALID_PARAMETER);

	// Tear down any previous swap chain before rebuilding.
	if (sc->valid) {
		sc->swapchain.destroy();
		sc->images.clear();
		if (sc->image_mem) {
			sc->image_mem.destroy();
		}
		sc->valid = false;
	}

	const uint32_t width = surface->width;
	const uint32_t height = surface->height;
	ERR_FAIL_COND_V(width == 0 || height == 0, ERR_INVALID_PARAMETER);

	// Color render-target layout matching what the compositor presents.
	dk::ImageLayout layout;
	dk::ImageLayoutMaker{ device }
			.setFlags(DkImageFlags_UsageRender | DkImageFlags_UsagePresent | DkImageFlags_HwCompression)
			.setFormat(DkImageFormat_RGBA8_Unorm)
			.setDimensions(width, height)
			.initialize(layout);

	const uint64_t image_size = layout.getSize();
	const uint32_t image_align = layout.getAlignment();
	const uint64_t aligned_image_size = (image_size + image_align - 1) & ~uint64_t(image_align - 1);

	sc->image_mem = dk::MemBlockMaker{ device, (uint32_t)(aligned_image_size * SWAP_CHAIN_IMAGE_COUNT) }
							.setFlags(DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image)
							.create();
	ERR_FAIL_COND_V_MSG(!sc->image_mem, ERR_CANT_CREATE, "deko3d: swap chain image memory allocation failed.");

	sc->images.resize(SWAP_CHAIN_IMAGE_COUNT);
	DkImage const *image_ptrs[SWAP_CHAIN_IMAGE_COUNT];
	for (uint32_t i = 0; i < SWAP_CHAIN_IMAGE_COUNT; i++) {
		sc->images[i].initialize(layout, sc->image_mem, i * aligned_image_size);
		image_ptrs[i] = &sc->images[i];
	}

	sc->swapchain = dk::SwapchainMaker{ device, surface->nwindow, image_ptrs, SWAP_CHAIN_IMAGE_COUNT }.create();
	ERR_FAIL_COND_V_MSG(!sc->swapchain, ERR_CANT_CREATE, "deko3d: dkSwapchainCreate failed.");

	sc->width = width;
	sc->height = height;
	sc->acquired_slot = -1;
	sc->valid = true;
	return OK;
}

RDD::FramebufferID RenderingDeviceDriverDeko3d::swap_chain_acquire_framebuffer(CommandQueueID p_cmd_queue, SwapChainID p_swap_chain, bool &r_resize_required) {
	r_resize_required = false;
	SwapChainInfo *sc = (SwapChainInfo *)p_swap_chain.id;
	ERR_FAIL_NULL_V(sc, FramebufferID());
	if (!sc->valid) {
		r_resize_required = true;
		return FramebufferID();
	}

	QueueInfo *qi = (QueueInfo *)p_cmd_queue.id;
	ERR_FAIL_NULL_V(qi, FramebufferID());

	// deko3d's acquireImage returns the image slot directly.
	int slot = qi->queue.acquireImage(sc->swapchain);
	if (slot < 0) {
		r_resize_required = true;
		return FramebufferID();
	}
	sc->acquired_slot = slot;
	// Encode the slot (+1 so it's never a null id). A real backend would return a
	// proper Framebuffer object wrapping images[slot]; framebuffer_create() is
	// still stubbed, so nothing draws into this yet.
	return FramebufferID(uint64_t(slot + 1));
}

RDD::RenderPassID RenderingDeviceDriverDeko3d::swap_chain_get_render_pass(SwapChainID p_swap_chain) {
	// No real render pass object yet (render_pass_create is stubbed). Returning 0
	// is acceptable during bring-up because rendering stops earlier, at shader
	// creation.
	return RenderPassID();
}

RDD::DataFormat RenderingDeviceDriverDeko3d::swap_chain_get_format(SwapChainID p_swap_chain) {
	// Matches the framebuffer format the compositor prefers on Switch.
	return DATA_FORMAT_R8G8B8A8_UNORM;
}

RDD::ColorSpace RenderingDeviceDriverDeko3d::swap_chain_get_color_space(SwapChainID p_swap_chain) {
	return COLOR_SPACE_REC709_NONLINEAR_SRGB;
}

bool RenderingDeviceDriverDeko3d::swap_chain_get_hdr_output_supported(SwapChainID p_swap_chain) {
	return false;
}

void RenderingDeviceDriverDeko3d::swap_chain_free(SwapChainID p_swap_chain) {
	SwapChainInfo *sc = (SwapChainInfo *)p_swap_chain.id;
	if (!sc) {
		return;
	}
	if (sc->valid) {
		sc->swapchain.destroy();
		if (sc->image_mem) {
			sc->image_mem.destroy();
		}
	}
	memdelete(sc);
}

/*********************/
/**** FRAMEBUFFER ****/
/*********************/

RDD::FramebufferID RenderingDeviceDriverDeko3d::framebuffer_create(RenderPassID p_render_pass, VectorView<TextureID> p_attachments, uint32_t p_width, uint32_t p_height) {
	DEKO3D_TODO();
	return FramebufferID();
}

void RenderingDeviceDriverDeko3d::framebuffer_free(FramebufferID p_framebuffer) {}

/****************/
/**** SHADER ****/
/****************/

RDD::ShaderID RenderingDeviceDriverDeko3d::shader_create_from_container(const Ref<RenderingShaderContainer> &p_shader_container, const Vector<ImmutableSampler> &p_immutable_samplers) {
	DEKO3D_TODO();
	return ShaderID();
}

void RenderingDeviceDriverDeko3d::shader_free(ShaderID p_shader) {}

void RenderingDeviceDriverDeko3d::shader_destroy_modules(ShaderID p_shader) {}

/*********************/
/**** UNIFORM SET ****/
/*********************/

RDD::UniformSetID RenderingDeviceDriverDeko3d::uniform_set_create(VectorView<BoundUniform> p_uniforms, ShaderID p_shader, uint32_t p_set_index, int p_linear_pool_index) {
	DEKO3D_TODO();
	return UniformSetID();
}

void RenderingDeviceDriverDeko3d::uniform_set_free(UniformSetID p_uniform_set) {}

uint32_t RenderingDeviceDriverDeko3d::uniform_sets_get_dynamic_offsets(VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count) const {
	return 0;
}

void RenderingDeviceDriverDeko3d::command_uniform_set_prepare_for_use(CommandBufferID p_cmd_buffer, UniformSetID p_uniform_set, ShaderID p_shader, uint32_t p_set_index) {}

/******************/
/**** TRANSFER ****/
/******************/

void RenderingDeviceDriverDeko3d::command_clear_buffer(CommandBufferID p_cmd_buffer, BufferID p_buffer, uint64_t p_offset, uint64_t p_size) {}
void RenderingDeviceDriverDeko3d::command_copy_buffer(CommandBufferID p_cmd_buffer, BufferID p_src_buffer, BufferID p_dst_buffer, VectorView<BufferCopyRegion> p_regions) {}
void RenderingDeviceDriverDeko3d::command_copy_texture(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, VectorView<TextureCopyRegion> p_regions) {}
void RenderingDeviceDriverDeko3d::command_resolve_texture(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, uint32_t p_src_layer, uint32_t p_src_mipmap, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, uint32_t p_dst_layer, uint32_t p_dst_mipmap) {}
void RenderingDeviceDriverDeko3d::command_clear_color_texture(CommandBufferID p_cmd_buffer, TextureID p_texture, TextureLayout p_texture_layout, const Color &p_color, const TextureSubresourceRange &p_subresources) {}
void RenderingDeviceDriverDeko3d::command_clear_depth_stencil_texture(CommandBufferID p_cmd_buffer, TextureID p_texture, TextureLayout p_texture_layout, float p_depth, uint8_t p_stencil, const TextureSubresourceRange &p_subresources) {}
void RenderingDeviceDriverDeko3d::command_copy_buffer_to_texture(CommandBufferID p_cmd_buffer, BufferID p_src_buffer, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, VectorView<BufferTextureCopyRegion> p_regions) {}
void RenderingDeviceDriverDeko3d::command_copy_texture_to_buffer(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, BufferID p_dst_buffer, VectorView<BufferTextureCopyRegion> p_regions) {}

/******************/
/**** PIPELINE ****/
/******************/

void RenderingDeviceDriverDeko3d::pipeline_free(PipelineID p_pipeline) {}
void RenderingDeviceDriverDeko3d::command_bind_push_constants(CommandBufferID p_cmd_buffer, ShaderID p_shader, uint32_t p_first_index, VectorView<uint32_t> p_data) {}

bool RenderingDeviceDriverDeko3d::pipeline_cache_create(const Vector<uint8_t> &p_data) {
	return false;
}

void RenderingDeviceDriverDeko3d::pipeline_cache_free() {}

size_t RenderingDeviceDriverDeko3d::pipeline_cache_query_size() {
	return 0;
}

Vector<uint8_t> RenderingDeviceDriverDeko3d::pipeline_cache_serialize() {
	return Vector<uint8_t>();
}

/*******************/
/**** RENDERING ****/
/*******************/

RDD::RenderPassID RenderingDeviceDriverDeko3d::render_pass_create(VectorView<Attachment> p_attachments, VectorView<Subpass> p_subpasses, VectorView<SubpassDependency> p_subpass_dependencies, uint32_t p_view_count, AttachmentReference p_fragment_density_map_attachment) {
	DEKO3D_TODO();
	return RenderPassID();
}

void RenderingDeviceDriverDeko3d::render_pass_free(RenderPassID p_render_pass) {}

void RenderingDeviceDriverDeko3d::command_begin_render_pass(CommandBufferID p_cmd_buffer, RenderPassID p_render_pass, FramebufferID p_framebuffer, CommandBufferType p_cmd_buffer_type, const Rect2i &p_rect, VectorView<RenderPassClearValue> p_clear_values) {}
void RenderingDeviceDriverDeko3d::command_end_render_pass(CommandBufferID p_cmd_buffer) {}
void RenderingDeviceDriverDeko3d::command_next_render_subpass(CommandBufferID p_cmd_buffer, CommandBufferType p_cmd_buffer_type) {}
void RenderingDeviceDriverDeko3d::command_render_set_viewport(CommandBufferID p_cmd_buffer, VectorView<Rect2i> p_viewports) {}
void RenderingDeviceDriverDeko3d::command_render_set_scissor(CommandBufferID p_cmd_buffer, VectorView<Rect2i> p_scissors) {}
void RenderingDeviceDriverDeko3d::command_render_clear_attachments(CommandBufferID p_cmd_buffer, VectorView<AttachmentClear> p_attachment_clears, VectorView<Rect2i> p_rects) {}
void RenderingDeviceDriverDeko3d::command_bind_render_pipeline(CommandBufferID p_cmd_buffer, PipelineID p_pipeline) {}
void RenderingDeviceDriverDeko3d::command_bind_render_uniform_sets(CommandBufferID p_cmd_buffer, VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count, uint32_t p_dynamic_offsets) {}
void RenderingDeviceDriverDeko3d::command_render_draw(CommandBufferID p_cmd_buffer, uint32_t p_vertex_count, uint32_t p_instance_count, uint32_t p_base_vertex, uint32_t p_first_instance) {}
void RenderingDeviceDriverDeko3d::command_render_draw_indexed(CommandBufferID p_cmd_buffer, uint32_t p_index_count, uint32_t p_instance_count, uint32_t p_first_index, int32_t p_vertex_offset, uint32_t p_first_instance) {}
void RenderingDeviceDriverDeko3d::command_render_draw_indexed_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, uint32_t p_draw_count, uint32_t p_stride) {}
void RenderingDeviceDriverDeko3d::command_render_draw_indexed_indirect_count(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, BufferID p_count_buffer, uint64_t p_count_buffer_offset, uint32_t p_max_draw_count, uint32_t p_stride) {}
void RenderingDeviceDriverDeko3d::command_render_draw_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, uint32_t p_draw_count, uint32_t p_stride) {}
void RenderingDeviceDriverDeko3d::command_render_draw_indirect_count(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, BufferID p_count_buffer, uint64_t p_count_buffer_offset, uint32_t p_max_draw_count, uint32_t p_stride) {}
void RenderingDeviceDriverDeko3d::command_render_bind_vertex_buffers(CommandBufferID p_cmd_buffer, uint32_t p_binding_count, const BufferID *p_buffers, const uint64_t *p_offsets, uint64_t p_dynamic_offsets) {}
void RenderingDeviceDriverDeko3d::command_render_bind_index_buffer(CommandBufferID p_cmd_buffer, BufferID p_buffer, IndexBufferFormat p_format, uint64_t p_offset) {}
void RenderingDeviceDriverDeko3d::command_render_set_blend_constants(CommandBufferID p_cmd_buffer, const Color &p_constants) {}
void RenderingDeviceDriverDeko3d::command_render_set_line_width(CommandBufferID p_cmd_buffer, float p_width) {}

RDD::PipelineID RenderingDeviceDriverDeko3d::render_pipeline_create(ShaderID p_shader, VertexFormatID p_vertex_format, RenderPrimitive p_render_primitive, PipelineRasterizationState p_rasterization_state, PipelineMultisampleState p_multisample_state, PipelineDepthStencilState p_depth_stencil_state, PipelineColorBlendState p_blend_state, VectorView<int32_t> p_color_attachments, BitField<PipelineDynamicStateFlags> p_dynamic_state, RenderPassID p_render_pass, uint32_t p_render_subpass, VectorView<PipelineSpecializationConstant> p_specialization_constants) {
	DEKO3D_TODO();
	return PipelineID();
}

/*****************/
/**** COMPUTE ****/
/*****************/

void RenderingDeviceDriverDeko3d::command_bind_compute_pipeline(CommandBufferID p_cmd_buffer, PipelineID p_pipeline) {}
void RenderingDeviceDriverDeko3d::command_bind_compute_uniform_sets(CommandBufferID p_cmd_buffer, VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count, uint32_t p_dynamic_offsets) {}
void RenderingDeviceDriverDeko3d::command_compute_dispatch(CommandBufferID p_cmd_buffer, uint32_t p_x_groups, uint32_t p_y_groups, uint32_t p_z_groups) {}
void RenderingDeviceDriverDeko3d::command_compute_dispatch_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset) {}

RDD::PipelineID RenderingDeviceDriverDeko3d::compute_pipeline_create(ShaderID p_shader, VectorView<PipelineSpecializationConstant> p_specialization_constants) {
	DEKO3D_TODO();
	return PipelineID();
}

/********************/
/**** RAYTRACING ****/
/********************/
// The Tegra X1 has no ray-tracing hardware; these will remain unimplemented.

RDD::AccelerationStructureID RenderingDeviceDriverDeko3d::blas_create(VectorView<AccelerationStructureGeometry> p_geometries, BitField<AccelerationStructureFlagBits> p_flags) {
	DEKO3D_TODO();
	return AccelerationStructureID();
}

RDD::AccelerationStructureID RenderingDeviceDriverDeko3d::tlas_create(uint32_t p_max_instance_count, BitField<AccelerationStructureFlagBits> p_flags) {
	DEKO3D_TODO();
	return AccelerationStructureID();
}

void RenderingDeviceDriverDeko3d::acceleration_structure_instance_write(uint8_t *r_driver_instance, const AccelerationStructureInstance &p_instance) {}

void RenderingDeviceDriverDeko3d::acceleration_structure_free(AccelerationStructureID p_acceleration_structure) {}

uint32_t RenderingDeviceDriverDeko3d::acceleration_structure_get_scratch_size_bytes(AccelerationStructureID p_acceleration_structure) {
	return 0;
}

RDD::RaytracingPipelineID RenderingDeviceDriverDeko3d::raytracing_pipeline_create(VectorView<PipelineShader> p_shaders, VectorView<uint32_t> p_raygen_shader_indices, VectorView<uint32_t> p_miss_shader_indices, VectorView<HitGroup> p_hit_groups, uint32_t p_max_trace_recursion_depth, ShaderID p_layout_defining_shader) {
	DEKO3D_TODO();
	return RaytracingPipelineID();
}

void RenderingDeviceDriverDeko3d::raytracing_pipeline_free(RaytracingPipelineID p_pipeline) {}

bool RenderingDeviceDriverDeko3d::raytracing_pipeline_get_shader_group_handles(RaytracingPipelineID p_pipeline, uint32_t p_group_index_offset, VectorView<uint32_t> p_group_indices, uint8_t *r_data, uint32_t p_data_stride_bytes) {
	return false;
}

void RenderingDeviceDriverDeko3d::command_build_blas(CommandBufferID p_cmd_buffer, AccelerationStructureID p_acceleration_structure, BufferID p_scratch_buffer) {}
void RenderingDeviceDriverDeko3d::command_build_tlas(CommandBufferID p_cmd_buffer, AccelerationStructureID p_acceleration_structure, BufferID p_scratch_buffer, BufferID p_instance_buffer, uint32_t p_instance_offset, uint32_t p_instance_count) {}
void RenderingDeviceDriverDeko3d::command_bind_raytracing_pipeline(CommandBufferID p_cmd_buffer, RaytracingPipelineID p_pipeline) {}
void RenderingDeviceDriverDeko3d::command_bind_raytracing_uniform_set(CommandBufferID p_cmd_buffer, UniformSetID p_uniform_set, ShaderID p_shader, uint32_t p_set_index) {}
void RenderingDeviceDriverDeko3d::command_trace_rays(CommandBufferID p_cmd_buffer, const ShaderBindingTable &p_raygen_sbt, const ShaderBindingTable &p_miss_sbt, const ShaderBindingTable &p_hit_sbt, uint32_t p_width, uint32_t p_height, uint32_t p_depth) {}

/*****************/
/**** QUERIES ****/
/*****************/

RDD::QueryPoolID RenderingDeviceDriverDeko3d::timestamp_query_pool_create(uint32_t p_query_count) {
	DEKO3D_TODO();
	return QueryPoolID();
}

void RenderingDeviceDriverDeko3d::timestamp_query_pool_free(QueryPoolID p_pool_id) {}
void RenderingDeviceDriverDeko3d::timestamp_query_pool_get_results(QueryPoolID p_pool_id, uint32_t p_query_count, uint64_t *r_results) {}

uint64_t RenderingDeviceDriverDeko3d::timestamp_query_result_to_time(uint64_t p_result) {
	return p_result;
}

void RenderingDeviceDriverDeko3d::command_timestamp_query_pool_reset(CommandBufferID p_cmd_buffer, QueryPoolID p_pool_id, uint32_t p_query_count) {}
void RenderingDeviceDriverDeko3d::command_timestamp_write(CommandBufferID p_cmd_buffer, QueryPoolID p_pool_id, uint32_t p_index) {}

/****************/
/**** LABELS ****/
/****************/

void RenderingDeviceDriverDeko3d::command_begin_label(CommandBufferID p_cmd_buffer, const char *p_label_name, const Color &p_color) {}
void RenderingDeviceDriverDeko3d::command_end_label(CommandBufferID p_cmd_buffer) {}

/****************/
/**** DEBUG *****/
/****************/

void RenderingDeviceDriverDeko3d::command_insert_breadcrumb(CommandBufferID p_cmd_buffer, uint32_t p_data) {}

/********************/
/**** SUBMISSION ****/
/********************/

void RenderingDeviceDriverDeko3d::begin_segment(uint32_t p_frame_index, uint32_t p_frames_drawn) {}
void RenderingDeviceDriverDeko3d::end_segment() {}

/**************/
/**** MISC ****/
/**************/

void RenderingDeviceDriverDeko3d::set_object_name(ObjectType p_type, ID p_driver_id, const String &p_name) {}

uint64_t RenderingDeviceDriverDeko3d::get_resource_native_handle(DriverResource p_type, ID p_driver_id) {
	return p_driver_id.id;
}

uint64_t RenderingDeviceDriverDeko3d::get_total_memory_used() {
	return 0;
}

uint64_t RenderingDeviceDriverDeko3d::get_lazily_memory_used() {
	return 0;
}

uint64_t RenderingDeviceDriverDeko3d::limit_get(Limit p_limit) {
	// A real backend must report the GM20B's true limits here. Zeroed for now.
	return 0;
}

bool RenderingDeviceDriverDeko3d::has_feature(Features p_feature) {
	return false;
}

const RDD::MultiviewCapabilities &RenderingDeviceDriverDeko3d::get_multiview_capabilities() {
	return multiview_capabilities;
}

const RDD::FragmentShadingRateCapabilities &RenderingDeviceDriverDeko3d::get_fragment_shading_rate_capabilities() {
	return fsr_capabilities;
}

const RDD::FragmentDensityMapCapabilities &RenderingDeviceDriverDeko3d::get_fragment_density_map_capabilities() {
	return fdm_capabilities;
}

String RenderingDeviceDriverDeko3d::get_api_name() const {
	return "deko3d";
}

String RenderingDeviceDriverDeko3d::get_api_version() const {
	return "0.0 (scaffold)";
}

String RenderingDeviceDriverDeko3d::get_pipeline_cache_uuid() const {
	return "deko3d-scaffold";
}

const RDD::Capabilities &RenderingDeviceDriverDeko3d::get_capabilities() const {
	return capabilities;
}

const RenderingShaderContainerFormat &RenderingDeviceDriverDeko3d::get_shader_container_format() const {
	return shader_container_format;
}

#endif // DEKO3D_ENABLED
