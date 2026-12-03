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

#include "core/io/dir_access.h"
#include "core/io/file_access.h"
#include "core/math/math_funcs.h"
#include "core/os/os.h"
#include "core/string/print_string.h"
#include "core/templates/hash_set.h"
#ifdef DEKO3D_RUNTIME_SHADER_COMPILE
#include "deko3d_uam.h"
#endif

#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static LocalVector<const void *> g_diag_dump_textures; // 1024x1024 ETC2 RGB uploads (TextureInfo *).
static LocalVector<const void *> g_diag_dump_rts; // Colour render targets (TextureInfo *).
static LocalVector<const void *> g_diag_dump_storage; // Storage images, e.g. the sky radiance octmap (TextureInfo *).
static bool _diag_dump_enabled();

static bool _deko3d_is_srgb(RenderingDeviceCommons::DataFormat p_format);
static RenderingDeviceCommons::DataFormat _deko3d_srgb_family(RenderingDeviceCommons::DataFormat p_format);
static void _deko3d_log_spec(const String &p_shader_name, VectorView<RenderingDeviceCommons::PipelineSpecializationConstant> p_consts);

// ---- GPU address registry (see header) ----
namespace {
struct Deko3dAllocRecord {
	uint64_t addr = 0;
	uint64_t size = 0;
	uint64_t freed_at = UINT64_MAX;
	char what[112] = {};
};
Mutex g_alloc_records_mutex;
HashMap<uint64_t, Deko3dAllocRecord> g_alloc_records_live;
#if defined(DEKO3D_TRACK_ALLOCS) || defined(DEBUG_ENABLED)
constexpr uint32_t ALLOC_FREED_RING = 65536; // ~9 MB; games churn tens of thousands of buffers.
#else
constexpr uint32_t ALLOC_FREED_RING = 16; // Registry unused in normal release builds.
#endif
Deko3dAllocRecord g_alloc_records_freed[ALLOC_FREED_RING];
uint32_t g_alloc_records_freed_next = 0;
} // namespace

uint64_t g_deko3d_present_now = 0; // For fault reports: how long ago something was freed.
static DkQueue g_deko3d_exit_queue = nullptr; // deko3d_wait_idle_for_exit()

void deko3d_record_alloc(uint64_t p_addr, uint64_t p_size, const char *p_what) {
	MutexLock lock(g_alloc_records_mutex);
	Deko3dAllocRecord r;
	r.addr = p_addr;
	r.size = p_size;
	strncpy(r.what, p_what ? p_what : "?", sizeof(r.what) - 1);
	g_alloc_records_live[p_addr] = r;
}

void deko3d_record_free(uint64_t p_addr, uint64_t p_present) {
	MutexLock lock(g_alloc_records_mutex);
	Deko3dAllocRecord *r = g_alloc_records_live.getptr(p_addr);
	if (!r) {
		return;
	}
	Deko3dAllocRecord fr = *r;
	fr.freed_at = p_present;
	g_alloc_records_freed[g_alloc_records_freed_next++ % ALLOC_FREED_RING] = fr;
	g_alloc_records_live.erase(p_addr);
}

void deko3d_describe_gpu_address(uint64_t p_addr, FILE *p_file) {
	if (!p_file) {
		return;
	}
	int found = 0;
	const Deko3dAllocRecord *nearest = nullptr;
	fprintf(p_file, "  (now at present %llu; %u frees recorded)\n", (unsigned long long)g_deko3d_present_now, g_alloc_records_freed_next);
	for (const KeyValue<uint64_t, Deko3dAllocRecord> &kv : g_alloc_records_live) {
		const Deko3dAllocRecord &r = kv.value;
		if (p_addr >= r.addr && p_addr < r.addr + r.size) {
			fprintf(p_file, "  -> LIVE allocation: %s [0x%llx +0x%llx] offset 0x%llx\n", r.what, (unsigned long long)r.addr, (unsigned long long)r.size, (unsigned long long)(p_addr - r.addr));
			found++;
		} else if (r.addr <= p_addr && (!nearest || r.addr > nearest->addr)) {
			nearest = &r;
		}
	}
	// Freed ring, newest first.
	for (uint32_t k = 1; k <= ALLOC_FREED_RING && found < 12; k++) {
		const Deko3dAllocRecord &r = g_alloc_records_freed[(g_alloc_records_freed_next - k) % ALLOC_FREED_RING];
		if (r.size && p_addr >= r.addr && p_addr < r.addr + r.size) {
			fprintf(p_file, "  -> FREED allocation (released at present %llu): %s [0x%llx +0x%llx] offset 0x%llx\n", (unsigned long long)r.freed_at, r.what, (unsigned long long)r.addr, (unsigned long long)r.size, (unsigned long long)(p_addr - r.addr));
			found++;
		}
	}
	if (!found) {
		fprintf(p_file, "  -> no known allocation contains this address");
		if (nearest) {
			fprintf(p_file, "; nearest live below: %s [0x%llx +0x%llx]", nearest->what, (unsigned long long)nearest->addr, (unsigned long long)nearest->size);
		}
		uint64_t lo = UINT64_MAX, hi = 0;
		for (const KeyValue<uint64_t, Deko3dAllocRecord> &kv : g_alloc_records_live) {
			lo = MIN(lo, kv.value.addr);
			hi = MAX(hi, kv.value.addr + kv.value.size);
		}
		fprintf(p_file, "; %d live records spanning [0x%llx, 0x%llx)\n", (int)g_alloc_records_live.size(), (unsigned long long)(lo == UINT64_MAX ? 0 : lo), (unsigned long long)hi);
	}
}

static DkImageSwizzle _deko3d_swizzle(RenderingDeviceCommons::TextureSwizzle p_swz, DkImageSwizzle p_identity) {
	using RDC = RenderingDeviceCommons;
	switch (p_swz) {
		case RDC::TEXTURE_SWIZZLE_ZERO:
			return DkImageSwizzle_Zero;
		case RDC::TEXTURE_SWIZZLE_ONE:
			return DkImageSwizzle_One;
		case RDC::TEXTURE_SWIZZLE_R:
			return DkImageSwizzle_Red;
		case RDC::TEXTURE_SWIZZLE_G:
			return DkImageSwizzle_Green;
		case RDC::TEXTURE_SWIZZLE_B:
			return DkImageSwizzle_Blue;
		case RDC::TEXTURE_SWIZZLE_A:
			return DkImageSwizzle_Alpha;
		default: // IDENTITY
			return p_identity;
	}
}

// Diagnosis switches (--switch-env=NAME=1), read once.
static bool _deko3d_diag_env(const char *p_name) {
	const char *v = getenv(p_name);
	const bool on = v && atoi(v) != 0;
	if (on) {
		print_line(vformat("deko3d: diagnosis switch %s is on.", p_name));
	}
	return on;
}
// DEKO3D_NO_SWIZZLE: ignore Godot's per-texture channel swizzles (identity).
static bool _deko3d_no_swizzle() {
	static const bool s_on = _deko3d_diag_env("DEKO3D_NO_SWIZZLE");
	return s_on;
}
// DEKO3D_NO_SRGB_VIEW: sample sRGB views as plain UNORM (colours too bright,
// but shows whether the sRGB reinterpretation is what breaks them).
static bool _deko3d_no_srgb_view() {
	static const bool s_on = _deko3d_diag_env("DEKO3D_NO_SRGB_VIEW");
	return s_on;
}

#define DEKO3D_APPLY_VIEW_SWIZZLE(m_ti, m_view) \
	do { \
		const bool m_nosw = _deko3d_no_swizzle(); \
		(m_ti)->swizzle[0] = m_nosw ? DkImageSwizzle_Red : _deko3d_swizzle((m_view).swizzle_r, DkImageSwizzle_Red); \
		(m_ti)->swizzle[1] = m_nosw ? DkImageSwizzle_Green : _deko3d_swizzle((m_view).swizzle_g, DkImageSwizzle_Green); \
		(m_ti)->swizzle[2] = m_nosw ? DkImageSwizzle_Blue : _deko3d_swizzle((m_view).swizzle_b, DkImageSwizzle_Blue); \
		(m_ti)->swizzle[3] = m_nosw ? DkImageSwizzle_Alpha : _deko3d_swizzle((m_view).swizzle_a, DkImageSwizzle_Alpha); \
		(m_ti)->godot_swizzle[0] = (int)(m_view).swizzle_r; \
		(m_ti)->godot_swizzle[1] = (int)(m_view).swizzle_g; \
		(m_ti)->godot_swizzle[2] = (int)(m_view).swizzle_b; \
		(m_ti)->godot_swizzle[3] = (int)(m_view).swizzle_a; \
	} while (0)
static bool _deko3d_is_block_compressed(RenderingDeviceCommons::DataFormat p_format) {
	using RDC = RenderingDeviceCommons;
	return (p_format >= RDC::DATA_FORMAT_BC1_RGB_UNORM_BLOCK && p_format <= RDC::DATA_FORMAT_ASTC_12x12_SRGB_BLOCK) ||
			(p_format >= RDC::DATA_FORMAT_ASTC_4x4_SFLOAT_BLOCK && p_format <= RDC::DATA_FORMAT_ASTC_12x12_SFLOAT_BLOCK);
}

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
	status_overlay.finish();
	// By now RenderingDevice has drained the queue; release any still-deferred memory.
	_process_deferred_destroys(true);
	for (dk::MemBlock &m : spec_arenas) {
		m.destroy();
	}
	spec_arenas.clear();
	for (int k = 0; k < GPU_ALLOC_KIND_MAX; k++) {
		for (GpuPool *pool : gpu_pools[k]) {
			pool->block.destroy();
			memdelete(pool);
		}
		gpu_pools[k].clear();
	}
}

/*****************/
/**** GENERIC ****/
/*****************/

// TEMP isolation switch, read once from user args: '++ deko3d-skip=N'
// bit 0 (1) = skip offscreen indexed draws (cube), bit 1 (2) = skip offscreen
// non-indexed draws (tonemap). 0/absent = draw everything.
int RenderingDeviceDriverDeko3d::_dbg_skip_mask() {
	if (dbg_skip_mask < 0) {
		dbg_skip_mask = 0;
		for (const String &a : OS::get_singleton()->get_cmdline_user_args()) {
			if (a.begins_with("deko3d-skip=")) {
				dbg_skip_mask = a.get_slicec('=', 1).to_int();
			}
			if (a.begins_with("deko3d-overlay=")) {
				const String wh = a.get_slicec('=', 1);
				dbg_overlay_w = wh.get_slicec('x', 0).to_int();
				dbg_overlay_h = wh.get_slicec('x', 1).to_int();
				DK_DIAG_LOG(vformat("deko3d: TEST overlay of %dx%d render targets enabled", dbg_overlay_w, dbg_overlay_h));
			}
		}
		DK_DIAG_LOG(vformat("deko3d: TEST skip mask = %d", dbg_skip_mask));
	}
	return dbg_skip_mask;
}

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

	Error derr = _init_descriptor_pools();
	ERR_FAIL_COND_V_MSG(derr != OK, derr, "deko3d: failed to allocate texture descriptor pools.");

	print_verbose("deko3d: RenderingDeviceDriver initialized (queue/command/swapchain/descriptor plumbing).");
	return OK;
}

// Allocates the global image- and sampler-descriptor pools. Each is a plain
// CPU-writable / GPU-cached memblock holding a flat array of descriptors; slots
// are handed out per uniform set and reclaimed on free.
Error RenderingDeviceDriverDeko3d::_init_descriptor_pools() {
	// Maxwell's texture-header / sampler pools have a bounded maximum-index field;
	// binding a set of 8192 tripped a GPU method error ([b197:559]=0x1fff). 4096
	// stays comfortably inside the limit and is plenty for these scenes.
	image_descriptor_capacity = 4096;
	sampler_descriptor_capacity = 4096;

	const uint64_t image_bytes = (uint64_t)image_descriptor_capacity * sizeof(DkImageDescriptor);
	const uint64_t sampler_bytes = (uint64_t)sampler_descriptor_capacity * sizeof(DkSamplerDescriptor);
	const uint64_t image_aligned = (image_bytes + DK_MEMBLOCK_ALIGNMENT - 1) & ~uint64_t(DK_MEMBLOCK_ALIGNMENT - 1);
	const uint64_t sampler_aligned = (sampler_bytes + DK_MEMBLOCK_ALIGNMENT - 1) & ~uint64_t(DK_MEMBLOCK_ALIGNMENT - 1);

	image_descriptor_mem = dk::MemBlockMaker{ device, (uint32_t)image_aligned }
								   .setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached)
								   .create();
	ERR_FAIL_COND_V(!image_descriptor_mem, ERR_CANT_CREATE);
	sampler_descriptor_mem = dk::MemBlockMaker{ device, (uint32_t)sampler_aligned }
									 .setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached)
									 .create();
	ERR_FAIL_COND_V(!sampler_descriptor_mem, ERR_CANT_CREATE);

	image_descriptor_cpu = (uint8_t *)image_descriptor_mem.getCpuAddr();
	sampler_descriptor_cpu = (uint8_t *)sampler_descriptor_mem.getCpuAddr();
	DK_RECORD_ALLOC(image_descriptor_mem.getGpuAddr(), image_descriptor_mem.getSize(), "image descriptor pool");
	DK_RECORD_ALLOC(sampler_descriptor_mem.getGpuAddr(), sampler_descriptor_mem.getSize(), "sampler descriptor pool");

	// Scratch ring for push-constant data (bound as an SSBO; see header).
	// One region per frame in flight (see begin_segment): a frame never overwrites
	// push constants a previous, still-executing frame is reading.
	push_constant_mem = dk::MemBlockMaker{ device, (uint32_t)(PUSH_CONSTANT_RING_SIZE * MAX(frame_count, 1u)) }
								.setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached)
								.create();
	ERR_FAIL_COND_V(!push_constant_mem, ERR_CANT_CREATE);
	push_constant_cpu = (uint8_t *)push_constant_mem.getCpuAddr();
	push_constant_offset = 0;
	push_constant_region = 0;
	DK_RECORD_ALLOC(push_constant_mem.getGpuAddr(), PUSH_CONSTANT_RING_SIZE * MAX(frame_count, 1u), "push-constant ring");

	// Vertex-ID buffer [0,1,2,...]: feeds the Location input the baker rewrites
	// gl_VertexIndex into (deko3d/uam doesn't provide the builtin). Read as a
	// stride-4 uint attribute, so element N == N; for indexed draws the fetch uses
	// the index, giving the index value -- exactly what gl_VertexIndex means.
	const uint64_t vid_bytes = (uint64_t)VERTEX_ID_COUNT * sizeof(uint32_t);
	const uint64_t vid_aligned = (vid_bytes + DK_MEMBLOCK_ALIGNMENT - 1) & ~uint64_t(DK_MEMBLOCK_ALIGNMENT - 1);
	vertex_id_mem = dk::MemBlockMaker{ device, (uint32_t)vid_aligned }
							.setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached)
							.create();
	ERR_FAIL_COND_V(!vertex_id_mem, ERR_CANT_CREATE);
	DK_RECORD_ALLOC(vertex_id_mem.getGpuAddr(), vertex_id_mem.getSize(), "vertex-ID buffer");
	{
		uint32_t *v = (uint32_t *)vertex_id_mem.getCpuAddr();
		if (v) {
			for (uint32_t k = 0; k < VERTEX_ID_COUNT; k++) {
				v[k] = k;
			}
			// TEMP: prove the ID buffer holds [0,1,2,...] (a zero buffer would make
			// the vertex-ID attribute constant -> degenerate blit -> corner).
			DK_DIAG_LOG(vformat("deko3d: vertex_id_mem [%d %d %d %d %d %d %d %d]",
					(int)v[0], (int)v[1], (int)v[2], (int)v[3], (int)v[4], (int)v[5], (int)v[6], (int)v[7]));
		} else {
			DK_DIAG_LOG("deko3d: vertex_id_mem getCpuAddr() == NULL -- fill skipped, buffer is zero!");
		}
	}
	return OK;
}

// Simple slot allocator: reuse a freed slot if any, otherwise take the next
// never-used index. Returns UINT32_MAX when the pool is exhausted.
uint32_t RenderingDeviceDriverDeko3d::_descriptor_alloc(LocalVector<uint32_t> &p_free, uint32_t &r_high_water, uint32_t p_capacity) {
	if (!p_free.is_empty()) {
		const uint32_t slot = p_free[p_free.size() - 1];
		p_free.remove_at(p_free.size() - 1);
		return slot;
	}
	if (r_high_water < p_capacity) {
		return r_high_water++;
	}
	return UINT32_MAX;
}

void RenderingDeviceDriverDeko3d::_descriptor_release(LocalVector<uint32_t> &p_free, uint32_t p_slot) {
	if (p_slot != UINT32_MAX) {
		p_free.push_back(p_slot);
	}
}

/*****************/
/**** BUFFERS ****/
/*****************/

RDD::BufferID RenderingDeviceDriverDeko3d::buffer_create(uint64_t p_size, BitField<BufferUsageBits> p_usage, MemoryAllocationType p_allocation_type, uint64_t p_frames_drawn) {
	// Pool ranges are 256-byte granular (also the UBO binding alignment); never zero.
	const uint64_t aligned = MAX((p_size + 255) & ~uint64_t(255), (uint64_t)256);

	// Sub-allocated from pooled CPU-visible (uncached) + GPU-cached memory, so both
	// staging (mapped) and device buffers work through one path (see _gpu_alloc).
	const bool dynamic = p_usage.has_flag(BUFFER_USAGE_DYNAMIC_PERSISTENT_BIT);
	const uint64_t alloc_size = dynamic ? aligned * MAX(frame_count, 1u) : aligned;
	GpuAlloc mem = _gpu_alloc(GPU_ALLOC_BUFFER, alloc_size, 256);
	if (!mem) {
		ERR_PRINT(vformat("deko3d: buffer memory allocation failed (%d bytes).", (int64_t)aligned));
		return BufferID();
	}

	_dbg_mem_account((int64_t)aligned, "buffer");
	DK_RECORD_ALLOC(mem.getGpuAddr(), alloc_size, vformat("buffer %d B usage 0x%x%s", (int64_t)aligned, (int64_t)p_usage, dynamic ? " (dynamic)" : "").utf8().get_data());
	BufferInfo *bi = memnew(BufferInfo);
	bi->mem = mem;
	bi->size = aligned;
	bi->dynamic = dynamic;
	bi->frame_idx = 0;
	bi->cpu_addr = (uint8_t *)mem.getCpuAddr();
	if (dbg_mem_logs < 400) {
		dbg_mem_logs++;
		DK_DIAG_LOG(vformat("deko3d: MEM buffer_create addr=%d size=%d usage=%d", (int64_t)mem.getGpuAddr(), (int64_t)aligned, (int64_t)p_usage));
	}
	DK_LIVE_ADD(bi);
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
		if (dbg_mem_logs < 400) {
			dbg_mem_logs++;
			DK_DIAG_LOG(vformat("deko3d: MEM buffer_free addr=%d size=%d (deferred, present=%d)", (int64_t)bi->mem.getGpuAddr(), (int64_t)bi->size, (int64_t)present_counter));
		}
		_defer_destroy(bi->mem);
	}
	DK_LIVE_REMOVE(bi);
	memdelete(bi);
}

// GPU memory must not be unmapped while in-flight command lists may still read it
// (doing so is a GPU page fault that kills the queue). Freed memory blocks are queued
// and only destroyed once DEFERRED_DESTROY_PRESENTS more frames have been presented.
uint32_t RenderingDeviceDriverDeko3d::_gpu_kind_flags(GpuAllocKind p_kind) {
	switch (p_kind) {
		case GPU_ALLOC_IMAGE:
			return DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
		case GPU_ALLOC_CODE:
			return DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code;
		default:
			return DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
	}
}

// Carves p_size bytes (aligned to p_align on the absolute GPU address) out of a pooled
// memblock of the given kind, creating a new pool block when none has room. Requests
// above GPU_POOL_DEDICATED_THRESHOLD get their own memblock.
RenderingDeviceDriverDeko3d::GpuAlloc RenderingDeviceDriverDeko3d::_gpu_alloc(GpuAllocKind p_kind, uint64_t p_size, uint64_t p_align) {
	MutexLock lock(gpu_alloc_mutex);
	GpuAlloc a;
	a.kind = p_kind;
	const uint64_t align = MAX(p_align, (uint64_t)256);
	const uint64_t size = (MAX(p_size, (uint64_t)1) + 255) & ~uint64_t(255);
	const uint32_t flags = _gpu_kind_flags(p_kind);
	// deko3d forbids shader code in the last DK_SHADER_CODE_UNUSABLE_SIZE bytes of a block.
	const uint64_t tail_reserve = (p_kind == GPU_ALLOC_CODE) ? DK_SHADER_CODE_UNUSABLE_SIZE : 0;

	if (size + align > GPU_POOL_DEDICATED_THRESHOLD) {
		const uint64_t bsize = (size + tail_reserve + DK_MEMBLOCK_ALIGNMENT - 1) & ~uint64_t(DK_MEMBLOCK_ALIGNMENT - 1);
		a.block = dk::MemBlockMaker{ device, (uint32_t)bsize }.setFlags(flags).create();
		if (!a.block) {
			return GpuAlloc();
		}
		a.offset = 0;
		a.size = bsize;
		a.pool = -1;
		return a;
	}

	LocalVector<GpuPool *> &pools = gpu_pools[p_kind];
	for (int pass = 0; pass < 2; pass++) {
		for (uint32_t pi = 0; pi < pools.size(); pi++) {
			GpuPool *pool = pools[pi];
			const uint64_t base = pool->block.getGpuAddr();
			for (uint32_t ri = 0; ri < pool->free_ranges.size(); ri++) {
				const GpuFreeRange r = pool->free_ranges[ri];
				const uint64_t start = (((base + r.offset) + align - 1) & ~(align - 1)) - base;
				const uint64_t end = r.offset + r.size;
				if (start + size > end) {
					continue;
				}
				pool->free_ranges.remove_at(ri);
				uint32_t ins = ri;
				if (start > r.offset) {
					GpuFreeRange pre;
					pre.offset = r.offset;
					pre.size = start - r.offset;
					pool->free_ranges.insert(ins++, pre);
				}
				if (start + size < end) {
					GpuFreeRange post;
					post.offset = start + size;
					post.size = end - (start + size);
					pool->free_ranges.insert(ins, post);
				}
				a.block = pool->block;
				a.offset = start;
				a.size = size;
				a.pool = (int32_t)pi;
				return a;
			}
		}
		if (pass == 0) {
			GpuPool *np = memnew(GpuPool);
			np->size = GPU_POOL_SIZE;
			np->block = dk::MemBlockMaker{ device, (uint32_t)GPU_POOL_SIZE }.setFlags(flags).create();
			if (!np->block) {
				memdelete(np);
				return GpuAlloc();
			}
			GpuFreeRange all;
			all.offset = 0;
			all.size = GPU_POOL_SIZE - tail_reserve;
			np->free_ranges.push_back(all);
			pools.push_back(np);
			DK_RECORD_ALLOC(np->block.getGpuAddr(), GPU_POOL_SIZE, vformat("POOL block (%s #%d)", p_kind == GPU_ALLOC_IMAGE ? "image" : (p_kind == GPU_ALLOC_CODE ? "code" : "buffer"), (int)pools.size()).utf8().get_data());
			print_verbose(vformat("deko3d: new %s memory pool #%d (%d MB)", p_kind == GPU_ALLOC_IMAGE ? "image" : (p_kind == GPU_ALLOC_CODE ? "code" : "buffer"), (int)pools.size(), (int)(GPU_POOL_SIZE >> 20)));
		}
	}
	return GpuAlloc();
}

void RenderingDeviceDriverDeko3d::_gpu_release(GpuAlloc &p_alloc) {
	if (!p_alloc) {
		return;
	}
	MutexLock lock(gpu_alloc_mutex);
	if (p_alloc.pool < 0) {
		p_alloc.block.destroy();
	} else {
		GpuPool *pool = gpu_pools[p_alloc.kind][p_alloc.pool];
		LocalVector<GpuFreeRange> &fr = pool->free_ranges;
		uint32_t i = 0;
		while (i < fr.size() && fr[i].offset < p_alloc.offset) {
			i++;
		}
		GpuFreeRange r;
		r.offset = p_alloc.offset;
		r.size = p_alloc.size;
		fr.insert(i, r);
		if (i + 1 < fr.size() && fr[i].offset + fr[i].size == fr[i + 1].offset) {
			fr[i].size += fr[i + 1].size;
			fr.remove_at(i + 1);
		}
		if (i > 0 && fr[i - 1].offset + fr[i - 1].size == fr[i].offset) {
			fr[i - 1].size += fr[i].size;
			fr.remove_at(i);
		}
	}
	p_alloc = GpuAlloc();
}

void RenderingDeviceDriverDeko3d::_defer_destroy(GpuAlloc &p_mem) {
	DeferredMem d;
	d.mem = p_mem;
	d.present_index = present_counter;
	deferred_mem.push_back(d);
	p_mem = GpuAlloc(); // Ownership moved to the deferred queue.
}

// TEMP memory accounting: running total of live driver memblock bytes, logged each
// time it crosses another 32 MB, together with the C heap's state (deko3d carves
// memblocks out of the same heap as everything else).
void RenderingDeviceDriverDeko3d::_dbg_mem_account(int64_t p_delta, const char *p_what) {
	dbg_mem_total += p_delta;
	(void)p_what;
#ifdef DEKO3D_DIAG
	// Only when a new high-water mark is reached: mallinfo() walks the whole heap
	// and a total oscillating across a 32 MB boundary used to call it per frame.
	const int64_t step = 32ll << 20;
	if (dbg_mem_total / step > dbg_mem_logged_step) {
		dbg_mem_logged_step = dbg_mem_total / step;
		struct mallinfo mi = mallinfo();
		DK_DIAG_LOG(vformat("deko3d: MEMTOTAL %d MB (last: %s %d KB) heap_used=%d MB heap_free=%d MB", dbg_mem_total >> 20, p_what, p_delta / 1024,
				(int64_t)mi.uordblks >> 20, (int64_t)mi.fordblks >> 20));
	}
#endif
}

void RenderingDeviceDriverDeko3d::_process_deferred_destroys(bool p_all) {
	uint32_t w = 0;
	for (uint32_t i = 0; i < deferred_mem.size(); i++) {
		DeferredMem &d = deferred_mem[i];
		if (p_all || present_counter >= d.present_index + DEFERRED_DESTROY_PRESENTS) {
			if (dbg_mem_logs < 400) {
				dbg_mem_logs++;
				DK_DIAG_LOG(vformat("deko3d: MEM destroy addr=%d (present=%d)", (int64_t)d.mem.getGpuAddr(), (int64_t)present_counter));
			}
			_dbg_mem_account(-(int64_t)d.mem.getSize(), "free");
			DK_RECORD_FREE(d.mem.getGpuAddr(), present_counter);
			_gpu_release(d.mem);
		} else {
			deferred_mem[w++] = d;
		}
	}
	deferred_mem.resize(w);

	w = 0;
	for (uint32_t i = 0; i < deferred_slots.size(); i++) {
		DeferredSlot &d = deferred_slots[i];
		if (p_all || present_counter >= d.present_index + DEFERRED_DESTROY_PRESENTS) {
			_descriptor_release(d.is_image ? image_descriptor_free : sampler_descriptor_free, d.slot);
		} else {
			deferred_slots[w++] = d;
		}
	}
	deferred_slots.resize(w);
}

void RenderingDeviceDriverDeko3d::_live_add(const void *p_obj) {
	MutexLock lock(dbg_live_mutex);
	dbg_live_objs[p_obj] = 1;
}

void RenderingDeviceDriverDeko3d::_live_remove(const void *p_obj) {
	MutexLock lock(dbg_live_mutex);
	dbg_live_objs.erase(p_obj);
}

bool RenderingDeviceDriverDeko3d::_live_has(const void *p_obj) {
	if (!p_obj) {
		return false;
	}
	MutexLock lock(dbg_live_mutex);
	return dbg_live_objs.has(p_obj);
}

bool RenderingDeviceDriverDeko3d::_live_report(const void *p_obj, const char *p_what, const String &p_ctx) {
	static int s_stale_logs = 0;
	if (p_obj && s_stale_logs < 40) {
		s_stale_logs++;
		DK_DIAG_LOG(vformat("deko3d: STALE %s %d used after free (%s) present=%d", p_what, (int64_t)p_obj, p_ctx, (int64_t)present_counter));
	}
	return false;
}

void RenderingDeviceDriverDeko3d::_defer_slot_release(bool p_is_image, uint32_t p_slot) {
	DeferredSlot d;
	d.slot = p_slot;
	d.is_image = p_is_image;
	d.present_index = present_counter;
	deferred_slots.push_back(d);
}

// A slice view's mip/layer range (and type) onto a DkImageView built from its image.
#define DEKO3D_APPLY_VIEW_RANGE(m_view, m_tex)                                     \
	do {                                                                           \
		if ((m_tex)->view_type != DkImageType_None) {                              \
			(m_view).type = (m_tex)->view_type;                                    \
		}                                                                          \
		(m_view).mipLevelOffset = (uint8_t)(m_tex)->view_base_mip;                 \
		(m_view).mipLevelCount = (uint8_t)(m_tex)->view_mip_count;                 \
		(m_view).layerOffset = (uint16_t)(m_tex)->view_base_layer;                 \
		(m_view).layerCount = (uint16_t)(m_tex)->view_layer_count;                 \
	} while (0)

// Lazily gives a texture its image descriptor (one per TextureInfo).
uint32_t RenderingDeviceDriverDeko3d::_texture_image_slot(TextureInfo *p_tex) {
	if (p_tex->image_slot == UINT32_MAX) {
		const uint32_t slot = _descriptor_alloc(image_descriptor_free, image_descriptor_high_water, image_descriptor_capacity);
		if (slot == UINT32_MAX) {
			WARN_PRINT_ONCE("deko3d: image descriptor pool exhausted; some textures will not bind.");
			return UINT32_MAX;
		}
		dk::ImageView view{ p_tex->image };
		view.setSwizzle(p_tex->swizzle[0], p_tex->swizzle[1], p_tex->swizzle[2], p_tex->swizzle[3]);
		DEKO3D_APPLY_VIEW_RANGE(view, p_tex);
		((dk::ImageDescriptor *)image_descriptor_cpu)[slot].initialize(view);
		p_tex->image_slot = slot;
	}
	return p_tex->image_slot;
}

// Lazily gives a texture its load/store (storage image) descriptor: a separate slot
// from the sampled one, built with usesLoadStore, and no swizzle (imageStore writes
// the real channels). UINT32_MAX if the image can't be used for load/store (e.g.
// sRGB views) or the pool is full.
uint32_t RenderingDeviceDriverDeko3d::_texture_storage_slot(TextureInfo *p_tex) {
	if (p_tex->storage_slot == UINT32_MAX) {
		if (!(p_tex->dk_flags & DkImageFlags_UsageLoadStore)) {
			WARN_PRINT_ONCE("deko3d: a storage image was bound that wasn't created for load/store; imageStore to it is ignored.");
			return UINT32_MAX;
		}
		const uint32_t slot = _descriptor_alloc(image_descriptor_free, image_descriptor_high_water, image_descriptor_capacity);
		if (slot == UINT32_MAX) {
			WARN_PRINT_ONCE("deko3d: image descriptor pool exhausted; some storage images will not bind.");
			return UINT32_MAX;
		}
		dk::ImageView view{ p_tex->image };
		DEKO3D_APPLY_VIEW_RANGE(view, p_tex);
		// A storage view addresses one mip: Godot binds per-mip slice views for that.
		view.mipLevelCount = 1;
		((dk::ImageDescriptor *)image_descriptor_cpu)[slot].initialize(view, true);
		p_tex->storage_slot = slot;
	}
	return p_tex->storage_slot;
}

// Lazily gives a sampler its sampler descriptor (one per SamplerInfo).
uint32_t RenderingDeviceDriverDeko3d::_sampler_slot(SamplerInfo *p_smp) {
	if (p_smp->sampler_slot == UINT32_MAX) {
		const uint32_t slot = _descriptor_alloc(sampler_descriptor_free, sampler_descriptor_high_water, sampler_descriptor_capacity);
		if (slot == UINT32_MAX) {
			WARN_PRINT_ONCE("deko3d: sampler descriptor pool exhausted; some textures will not bind.");
			return UINT32_MAX;
		}
		((dk::SamplerDescriptor *)sampler_descriptor_cpu)[slot].initialize(p_smp->sampler);
		p_smp->sampler_slot = slot;
	}
	return p_smp->sampler_slot;
}

const RenderingDeviceDriver::BoundUniform *RenderingDeviceDriverDeko3d::_find_bound_uniform(UniformSetInfo *const *p_sets, uint32_t p_set, uint32_t p_binding) {
	if (p_set >= MAX_BOUND_SETS || p_sets[p_set] == nullptr) {
		return nullptr;
	}
	for (const RenderingDeviceDriver::BoundUniform &u : p_sets[p_set]->uniforms) {
		if (u.binding == p_binding) {
			return &u;
		}
	}
	return nullptr;
}

// Binds every sampled texture of the bound shader, using the baker's per-stage texture
// table: each entry names the GL binding and where its image and sampler live among
// the currently bound uniform sets. Missing pieces fall back to the default texture /
// default sampler, so a shader never samples a stale handle.
void RenderingDeviceDriverDeko3d::_resolve_textures(CommandBufferInfo *p_cbi, ShaderInfo *p_shader, UniformSetInfo *const *p_sets) {
	if (p_shader == nullptr) {
		return;
	}
	prof_tex_resolves++;
	DkCmdBuf cmd = p_cbi->pool->cmdbuf;
	for (uint32_t st_i = 0; st_i < p_shader->stage_kinds.size() && st_i < p_shader->tex_tables.size(); st_i++) {
		DkStage stage;
		switch (p_shader->stage_kinds[st_i]) {
			case SHADER_STAGE_VERTEX:
				stage = DkStage_Vertex;
				break;
			case SHADER_STAGE_FRAGMENT:
				stage = DkStage_Fragment;
				break;
			case SHADER_STAGE_COMPUTE:
				stage = DkStage_Compute;
				break;
			default:
				continue;
		}
		for (const TexEntry &e : p_shader->tex_tables[st_i]) {
			const BoundUniform *img_u = _find_bound_uniform(p_sets, e.image_set, e.image_binding);
			const BoundUniform *smp_u = (e.sampler_set < MAX_BOUND_SETS) ? _find_bound_uniform(p_sets, e.sampler_set, e.sampler_binding) : nullptr;
			for (uint32_t k = 0; k < e.count && e.binding + k < TEXTURE_BINDING_COUNT; k++) {
				TextureInfo *ti = nullptr;
				SamplerInfo *sp = nullptr;
				if (img_u) {
					if (img_u->type == UNIFORM_TYPE_SAMPLER_WITH_TEXTURE) {
						// Interleaved [sampler, texture] per array element.
						if (2 * k + 1 < img_u->ids.size()) {
							sp = (SamplerInfo *)img_u->ids[2 * k].id;
							ti = (TextureInfo *)img_u->ids[2 * k + 1].id;
						}
					} else if (k < img_u->ids.size()) {
						ti = (TextureInfo *)img_u->ids[k].id;
					}
				}
				if (smp_u && smp_u->type == UNIFORM_TYPE_SAMPLER && !smp_u->ids.is_empty()) {
					sp = (SamplerInfo *)smp_u->ids[MIN(k, smp_u->ids.size() - 1)].id;
				}
#ifdef DEKO3D_DIAG
				static int s_res_logs = 0;
				static int s_tonemap_logs = 0;
				const bool is_tonemap = p_shader->name.contains("Tonemap");
				if (s_res_logs < 80 || (is_tonemap && s_tonemap_logs++ < 60)) {
					s_res_logs++;
					DK_DIAG_LOG(String(p_shader->name) + " " + vformat("deko3d: TEXBIND stage=%d gl=%d img(%d,%d) smp(%d,%d) -> tex=%s fmt=%d %dx%d addr=%d swz=%d,%d,%d,%d smp=%s",
							(int)stage, (int)(e.binding + k), (int)e.image_set, (int)e.image_binding, (int)(int32_t)e.sampler_set, (int)e.sampler_binding,
							ti ? "yes" : "DEFAULT", ti ? (int)ti->godot_format : -1, ti ? (int)ti->width : 0, ti ? (int)ti->height : 0,
							(ti && ti->mem) ? (int64_t)ti->mem.getGpuAddr() : -1,
							ti ? ti->godot_swizzle[0] : -1, ti ? ti->godot_swizzle[1] : -1, ti ? ti->godot_swizzle[2] : -1, ti ? ti->godot_swizzle[3] : -1,
							sp ? "yes" : "default"));
				}
#endif
				DkResHandle h = default_texture_handle;
				if (ti && !DK_LIVE_OK(ti, "texture", vformat("%s stage=%d gl=%d set=%d binding=%d", p_shader->name, (int)stage, (int)(e.binding + k), (int)e.image_set, (int)e.image_binding))) {
					ti = nullptr;
				}
				if (sp && !DK_LIVE_OK(sp, "sampler", p_shader->name)) {
					sp = nullptr;
				}
				if (ti) {
					const uint32_t is = _texture_image_slot(ti);
					const uint32_t ss = sp ? _sampler_slot(sp) : default_sampler_slot;
					if (is != UINT32_MAX && ss != UINT32_MAX) {
						h = dkMakeTextureHandle(is, ss);
					}
				}
				dkCmdBufBindTextures(cmd, stage, e.binding + k, &h, 1);
			}
		}
	}
	// Slots written this recording must be visible to the GPU texture-header cache.
	dkCmdBufBarrier(cmd, DkBarrier_None, DkInvalidateFlags_Descriptors);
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
	BufferInfo *bi = (BufferInfo *)p_buffer.id;
	ERR_FAIL_NULL_V(bi, nullptr);
	// Rotate to the next frame's copy, so the CPU never overwrites data an in-flight
	// frame is still reading (previously one shared copy: 2D rect batches blinked).
	if (!bi->dynamic) {
		return bi->cpu_addr;
	}
	bi->frame_idx = (bi->frame_idx + 1u) % MAX(frame_count, 1u);
	return bi->cpu_addr + (uint64_t)bi->frame_idx * bi->size;
}

uint64_t RenderingDeviceDriverDeko3d::buffer_get_dynamic_offsets(Span<BufferID> p_buffers) {
	// 2 bits per dynamic buffer (frame_count <= 4), same encoding as Vulkan; decoded in
	// command_render_bind_vertex_buffers.
	uint64_t mask = 0u;
	uint64_t shift = 0u;
	for (const BufferID &buf : p_buffers) {
		const BufferInfo *bi = (const BufferInfo *)buf.id;
		if (!bi || !bi->dynamic) {
			continue;
		}
		mask |= (uint64_t)bi->frame_idx << shift;
		shift += 2u;
	}
	return mask;
}

uint64_t RenderingDeviceDriverDeko3d::buffer_get_device_address(BufferID p_buffer) {
	DEKO3D_TODO();
	return 0;
}

/*****************/
/**** TEXTURE ****/
/*****************/

// Maps a Godot DataFormat to a deko3d image format. Covers the formats Godot's
// renderers actually use on this platform; unmapped formats fall back to RGBA8
// with a one-time warning. r_is_depth is set for depth/stencil formats.
// TODO(deko3d): format names verified against deko3d 0.x headers; a few of the
// rarer ones may need adjustment on the real toolchain.
static DkImageFormat _deko3d_image_format(RenderingDeviceCommons::DataFormat p_format, bool &r_is_depth, bool *r_mapped = nullptr, bool p_quiet = false) {
	if (r_mapped) {
		*r_mapped = true;
	}
	using RDC = RenderingDeviceCommons;
	r_is_depth = false;
	switch (p_format) {
		case RDC::DATA_FORMAT_R8_UNORM:
			return DkImageFormat_R8_Unorm;
		case RDC::DATA_FORMAT_R8_UINT:
			return DkImageFormat_R8_Uint;
		case RDC::DATA_FORMAT_R8G8_UNORM:
			return DkImageFormat_RG8_Unorm;
		case RDC::DATA_FORMAT_R8G8B8A8_UNORM:
			return DkImageFormat_RGBA8_Unorm;
		case RDC::DATA_FORMAT_R8G8B8A8_SRGB:
			return DkImageFormat_RGBA8_Unorm_sRGB;
		case RDC::DATA_FORMAT_B8G8R8A8_UNORM:
			return DkImageFormat_BGRA8_Unorm;
		case RDC::DATA_FORMAT_R16_SFLOAT:
			return DkImageFormat_R16_Float;
		case RDC::DATA_FORMAT_R16G16_SFLOAT:
			return DkImageFormat_RG16_Float;
		case RDC::DATA_FORMAT_R16G16B16A16_SFLOAT:
			return DkImageFormat_RGBA16_Float;
		case RDC::DATA_FORMAT_R32_SFLOAT:
			return DkImageFormat_R32_Float;
		case RDC::DATA_FORMAT_R32_UINT:
			return DkImageFormat_R32_Uint;
		case RDC::DATA_FORMAT_R32G32B32A32_SFLOAT:
			return DkImageFormat_RGBA32_Float;
		case RDC::DATA_FORMAT_A2B10G10R10_UNORM_PACK32:
			return DkImageFormat_RGB10A2_Unorm;
		case RDC::DATA_FORMAT_A2B10G10R10_UINT_PACK32:
			return DkImageFormat_RGB10A2_Uint;
		case RDC::DATA_FORMAT_B10G11R11_UFLOAT_PACK32:
			return DkImageFormat_RG11B10_Float;
		// Remaining common uncompressed color formats Maxwell supports natively.
		case RDC::DATA_FORMAT_R8_SNORM:
			return DkImageFormat_R8_Snorm;
		case RDC::DATA_FORMAT_R8_SINT:
			return DkImageFormat_R8_Sint;
		case RDC::DATA_FORMAT_R8G8_SNORM:
			return DkImageFormat_RG8_Snorm;
		case RDC::DATA_FORMAT_R8G8_UINT:
			return DkImageFormat_RG8_Uint;
		case RDC::DATA_FORMAT_R8G8_SINT:
			return DkImageFormat_RG8_Sint;
		case RDC::DATA_FORMAT_R8G8B8A8_SNORM:
			return DkImageFormat_RGBA8_Snorm;
		case RDC::DATA_FORMAT_R8G8B8A8_UINT:
			return DkImageFormat_RGBA8_Uint;
		case RDC::DATA_FORMAT_R8G8B8A8_SINT:
			return DkImageFormat_RGBA8_Sint;
		case RDC::DATA_FORMAT_B8G8R8A8_SRGB:
			return DkImageFormat_BGRA8_Unorm_sRGB;
		case RDC::DATA_FORMAT_R16_UNORM:
			return DkImageFormat_R16_Unorm;
		case RDC::DATA_FORMAT_R16_SNORM:
			return DkImageFormat_R16_Snorm;
		case RDC::DATA_FORMAT_R16_UINT:
			return DkImageFormat_R16_Uint;
		case RDC::DATA_FORMAT_R16_SINT:
			return DkImageFormat_R16_Sint;
		case RDC::DATA_FORMAT_R16G16_UNORM:
			return DkImageFormat_RG16_Unorm;
		case RDC::DATA_FORMAT_R16G16_SNORM:
			return DkImageFormat_RG16_Snorm;
		case RDC::DATA_FORMAT_R16G16_UINT:
			return DkImageFormat_RG16_Uint;
		case RDC::DATA_FORMAT_R16G16_SINT:
			return DkImageFormat_RG16_Sint;
		case RDC::DATA_FORMAT_R16G16B16A16_UNORM:
			return DkImageFormat_RGBA16_Unorm;
		case RDC::DATA_FORMAT_R16G16B16A16_SNORM:
			return DkImageFormat_RGBA16_Snorm;
		case RDC::DATA_FORMAT_R16G16B16A16_UINT:
			return DkImageFormat_RGBA16_Uint;
		case RDC::DATA_FORMAT_R16G16B16A16_SINT:
			return DkImageFormat_RGBA16_Sint;
		case RDC::DATA_FORMAT_R32_SINT:
			return DkImageFormat_R32_Sint;
		case RDC::DATA_FORMAT_R32G32_SFLOAT:
			return DkImageFormat_RG32_Float;
		case RDC::DATA_FORMAT_R32G32_UINT:
			return DkImageFormat_RG32_Uint;
		case RDC::DATA_FORMAT_R32G32_SINT:
			return DkImageFormat_RG32_Sint;
		case RDC::DATA_FORMAT_R32G32B32A32_UINT:
			return DkImageFormat_RGBA32_Uint;
		case RDC::DATA_FORMAT_R32G32B32A32_SINT:
			return DkImageFormat_RGBA32_Sint;
		// Depth / stencil.
		case RDC::DATA_FORMAT_D16_UNORM:
			r_is_depth = true;
			return DkImageFormat_Z16;
		case RDC::DATA_FORMAT_D24_UNORM_S8_UINT:
			r_is_depth = true;
			return DkImageFormat_Z24S8;
		case RDC::DATA_FORMAT_D32_SFLOAT:
			r_is_depth = true;
			return DkImageFormat_ZF32;
		case RDC::DATA_FORMAT_D32_SFLOAT_S8_UINT:
			r_is_depth = true;
			return DkImageFormat_ZF32_X24S8;
		// Block-compressed (desktop). Godot on Switch prefers these or ASTC.
		// BC1 RGB and RGBA differ in how a block's "3-colour mode" 4th index
		// decodes: opaque black (RGB) vs transparent (RGBA). Godot's DXT1 is
		// BC1_RGB; decoding it as RGBA punched holes in alpha-tested materials.
		case RDC::DATA_FORMAT_BC1_RGB_UNORM_BLOCK:
			return DkImageFormat_RGB_BC1;
		case RDC::DATA_FORMAT_BC1_RGBA_UNORM_BLOCK:
			return DkImageFormat_RGBA_BC1;
		case RDC::DATA_FORMAT_BC1_RGB_SRGB_BLOCK:
			return DkImageFormat_RGB_BC1_sRGB;
		case RDC::DATA_FORMAT_BC1_RGBA_SRGB_BLOCK:
			return DkImageFormat_RGBA_BC1_sRGB;
		case RDC::DATA_FORMAT_BC2_UNORM_BLOCK:
			return DkImageFormat_RGBA_BC2;
		case RDC::DATA_FORMAT_BC2_SRGB_BLOCK:
			return DkImageFormat_RGBA_BC2_sRGB;
		case RDC::DATA_FORMAT_BC3_UNORM_BLOCK:
			return DkImageFormat_RGBA_BC3;
		case RDC::DATA_FORMAT_BC3_SRGB_BLOCK:
			return DkImageFormat_RGBA_BC3_sRGB;
		case RDC::DATA_FORMAT_BC4_UNORM_BLOCK:
			return DkImageFormat_R_BC4_Unorm;
		case RDC::DATA_FORMAT_BC4_SNORM_BLOCK:
			return DkImageFormat_R_BC4_Snorm;
		case RDC::DATA_FORMAT_BC5_UNORM_BLOCK:
			return DkImageFormat_RG_BC5_Unorm;
		case RDC::DATA_FORMAT_BC5_SNORM_BLOCK:
			return DkImageFormat_RG_BC5_Snorm;
		case RDC::DATA_FORMAT_BC6H_UFLOAT_BLOCK:
			return DkImageFormat_RGBA_BC6H_UF16_Float;
		case RDC::DATA_FORMAT_BC6H_SFLOAT_BLOCK:
			return DkImageFormat_RGBA_BC6H_SF16_Float;
		// BC6H (HDR block compression) omitted for now — exact deko3d enum name
		// differs across headers and it's rarely used; falls through to default.
		case RDC::DATA_FORMAT_BC7_UNORM_BLOCK:
			return DkImageFormat_RGBA_BC7_Unorm;
		case RDC::DATA_FORMAT_BC7_SRGB_BLOCK:
			return DkImageFormat_RGBA_BC7_Unorm_sRGB;
		// ASTC 4x4 (the common ASTC block Godot's importer targets).
		case RDC::DATA_FORMAT_ASTC_4x4_UNORM_BLOCK:
			return DkImageFormat_RGBA_ASTC_4x4;
		case RDC::DATA_FORMAT_ASTC_4x4_SRGB_BLOCK:
			return DkImageFormat_RGBA_ASTC_4x4_sRGB;
		// ETC2 / EAC (Tegra X1 supports these natively; Godot's mobile importer
		// commonly targets ETC2 for the Switch/Android class of hardware).
		// TODO(deko3d): enum spellings follow the deko3d header convention; verify
		// on the toolchain (a few may be RGB_PTA_* for punch-through alpha).
		case RDC::DATA_FORMAT_ETC2_R8G8B8_UNORM_BLOCK:
			return DkImageFormat_RGB_ETC2;
		case RDC::DATA_FORMAT_ETC2_R8G8B8_SRGB_BLOCK:
			return DkImageFormat_RGB_ETC2_sRGB;
		case RDC::DATA_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK:
			return DkImageFormat_RGB_PTA_ETC2;
		case RDC::DATA_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK:
			return DkImageFormat_RGB_PTA_ETC2_sRGB;
		case RDC::DATA_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK:
			return DkImageFormat_RGBA_ETC2;
		case RDC::DATA_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK:
			return DkImageFormat_RGBA_ETC2_sRGB;
		case RDC::DATA_FORMAT_EAC_R11_UNORM_BLOCK:
			return DkImageFormat_R_ETC2_Unorm;
		case RDC::DATA_FORMAT_EAC_R11_SNORM_BLOCK:
			return DkImageFormat_R_ETC2_Snorm;
		case RDC::DATA_FORMAT_EAC_R11G11_UNORM_BLOCK:
			return DkImageFormat_RG_ETC2_Unorm;
		case RDC::DATA_FORMAT_EAC_R11G11_SNORM_BLOCK:
			return DkImageFormat_RG_ETC2_Snorm;
		default:
			if (r_mapped) {
				*r_mapped = false;
			}
			if (!p_quiet) {
				// Report EVERY distinct unmapped format (ERR_PRINT_ONCE hid all but the first).
				static HashSet<int> s_unmapped;
				if (!s_unmapped.has((int)p_format)) {
					s_unmapped.insert((int)p_format);
					ERR_PRINT(vformat("deko3d: unmapped DataFormat %d, falling back to RGBA8_Unorm.", (int)p_format));
				}
			}
			return DkImageFormat_RGBA8_Unorm;
	}
}

static DkImageType _deko3d_image_type(RenderingDeviceCommons::TextureType p_type) {
	using RDC = RenderingDeviceCommons;
	switch (p_type) {
		case RDC::TEXTURE_TYPE_1D:
			return DkImageType_1D;
		case RDC::TEXTURE_TYPE_1D_ARRAY:
			return DkImageType_1DArray;
		case RDC::TEXTURE_TYPE_2D:
			return DkImageType_2D;
		case RDC::TEXTURE_TYPE_2D_ARRAY:
			return DkImageType_2DArray;
		case RDC::TEXTURE_TYPE_3D:
			return DkImageType_3D;
		case RDC::TEXTURE_TYPE_CUBE:
			return DkImageType_Cubemap;
		case RDC::TEXTURE_TYPE_CUBE_ARRAY:
			return DkImageType_CubemapArray;
		default:
			return DkImageType_2D;
	}
}

RDD::TextureID RenderingDeviceDriverDeko3d::texture_create(const TextureFormat &p_format, const TextureView &p_view) {
	TextureInfo *ti = memnew(TextureInfo);
	ti->godot_format = p_format.format;
	ti->dk_format = _deko3d_image_format(p_format.format, ti->is_depth);
	ti->width = p_format.width;
	ti->height = p_format.height;
	ti->depth = p_format.depth;
	ti->layers = p_format.array_layers;
	ti->mipmaps = p_format.mipmaps;

	uint32_t flags = 0;
	if (p_format.usage_bits & (TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) {
		// Usage2DEngine: render targets are also sources/dests of dkCmdBufCopyImage
		// (texture copies, and the TEMP LDR->swapchain test copy).
		flags |= DkImageFlags_UsageRender | DkImageFlags_Usage2DEngine;
	}
	if (p_format.usage_bits & (TEXTURE_USAGE_STORAGE_BIT | TEXTURE_USAGE_STORAGE_ATOMIC_BIT)) {
		flags |= DkImageFlags_UsageLoadStore;
	}
	// Images that are copy sources/destinations (uploads, texture copies) go through
	// deko3d's 2D engine for some copies; flag them so their layout is compatible.
	// The 2D engine can't handle block-compressed or depth formats.
	if ((p_format.usage_bits & (TEXTURE_USAGE_CAN_UPDATE_BIT | TEXTURE_USAGE_CAN_COPY_TO_BIT | TEXTURE_USAGE_CAN_COPY_FROM_BIT)) &&
			!ti->is_depth && !_deko3d_is_block_compressed(p_format.format) && p_format.texture_type != TEXTURE_TYPE_3D) {
		// (3D images: deko3d rejects Usage2DEngine for them.)
		flags |= DkImageFlags_Usage2DEngine;
	}
	// Maxwell framebuffer compression for render targets (DEKO3D_HWCOMP=1: depth
	// only, =2: depth + color). Saves memory bandwidth in heavy passes; the
	// image gets a compressed memory kind and big-page alignment (see deko3d's
	// pickImageMemoryKind). Off by default until verified per game.
	if ((flags & DkImageFlags_UsageRender) && !(flags & DkImageFlags_UsageLoadStore)) { // (no compression for shader image stores)
		static int hwcomp = -1;
		if (hwcomp < 0) {
			const char *e = getenv("DEKO3D_HWCOMP");
			hwcomp = e ? atoi(e) : 0;
		}
		if (hwcomp >= (ti->is_depth ? 1 : 2)) {
			flags |= DkImageFlags_HwCompression;
		}
	}
	ti->dk_flags = flags;
	ti->dk_type = _deko3d_image_type(p_format.texture_type);

	dk::ImageLayoutMaker maker{ device };
	maker.setType(ti->dk_type);
	maker.setFlags(flags);
	maker.setFormat(ti->dk_format);
	maker.setDimensions(p_format.width, p_format.height, (p_format.texture_type == TEXTURE_TYPE_3D) ? p_format.depth : p_format.array_layers);
	maker.setMipLevels(p_format.mipmaps);
	maker.initialize(ti->layout);

	const uint64_t size = ti->layout.getSize();
	const uint64_t aligned = size;
	ti->mem = _gpu_alloc(GPU_ALLOC_IMAGE, size, ti->layout.getAlignment());
	if (!ti->mem) {
		ERR_PRINT(vformat("deko3d: texture memory allocation failed (%d bytes).", (int64_t)size));
		memdelete(ti);
		return TextureID();
	}
	ti->image.initialize(ti->layout, ti->mem.block, (uint32_t)ti->mem.offset);
	_dbg_mem_account((int64_t)aligned, "texture");
	DK_RECORD_ALLOC(ti->mem.getGpuAddr(), ti->mem.getSize(), vformat("texture %dx%dx%d fmt %d usage 0x%x mips %d", (int)p_format.width, (int)p_format.height, (int)MAX(p_format.depth, p_format.array_layers), (int)p_format.format, (int64_t)p_format.usage_bits, (int)p_format.mipmaps).utf8().get_data());
	DEKO3D_APPLY_VIEW_SWIZZLE(ti, p_view);
	// TEMP: map render-target topology. usage bits (Godot TextureUsageBits):
	// 1=SAMPLING, 2=COLOR_ATTACHMENT, 4=DEPTH_STENCIL, 8=STORAGE, ...
	static int s_tc = 0;
	if (s_tc < 300) {
		s_tc++;
		DK_DIAG_LOG(vformat("deko3d: texture_create addr=%d %dx%d fmt=%d usage=%d", ti->mem ? (int64_t)ti->mem.getGpuAddr() : -1, (int)ti->width, (int)ti->height, (int)ti->godot_format, (int)p_format.usage_bits));
	}
	if (_diag_dump_enabled() && (p_format.usage_bits & TEXTURE_USAGE_COLOR_ATTACHMENT_BIT) && g_diag_dump_rts.size() < 16) {
		g_diag_dump_rts.push_back(ti);
	}
	// Storage images are only dumped on request (DEKO3D_DUMP_STORAGE=1): their
	// per-mip readback was added for the sky-radiance investigation and is the
	// prime suspect for a deko3d abort (2359-0001) at dump time in one run.
	static const bool s_dump_storage = getenv("DEKO3D_DUMP_STORAGE") && atoi(getenv("DEKO3D_DUMP_STORAGE")) != 0;
	if (s_dump_storage && _diag_dump_enabled() && (p_format.usage_bits & TEXTURE_USAGE_STORAGE_BIT) && (ti->dk_type == DkImageType_2D || ti->dk_type == DkImageType_2DArray) && g_diag_dump_storage.size() < 12) {
		g_diag_dump_storage.push_back(ti);
	}
	DK_LIVE_ADD(ti);
	return TextureID(ti);
}

RDD::TextureID RenderingDeviceDriverDeko3d::texture_create_from_extension(uint64_t p_native_texture, TextureType p_type, DataFormat p_format, uint32_t p_array_layers, bool p_depth_stencil, uint32_t p_mipmaps) {
	DEKO3D_TODO();
	return TextureID();
}

RDD::TextureID RenderingDeviceDriverDeko3d::texture_create_shared(TextureID p_original_texture, const TextureView &p_view) {
	TextureInfo *orig = (TextureInfo *)p_original_texture.id;
	ERR_FAIL_NULL_V(orig, TextureID());

	TextureInfo *ti = memnew(TextureInfo);
	*ti = *orig; // Alias the original's memory + metadata.
	ti->owns_memory = false; // The original owns the storage.
	ti->image_slot = UINT32_MAX; // Views get their own image descriptor.
	ti->storage_slot = UINT32_MAX;
	DEKO3D_APPLY_VIEW_SWIZZLE(ti, p_view);

	// If the view reinterprets the format (e.g. sRGB alias), rebuild the image
	// over the same memory with the new format; otherwise reuse as-is.
	if (p_view.format != DATA_FORMAT_MAX && p_view.format != orig->godot_format && !(_deko3d_no_srgb_view() && _deko3d_srgb_family(p_view.format) == orig->godot_format)) {
		bool is_depth = false;
		ti->dk_format = _deko3d_image_format(p_view.format, is_depth);
		ti->godot_format = p_view.format;
		ti->is_depth = is_depth;
		// sRGB formats can't carry UsageLoadStore; such views are sample-only
		// (texture_can_make_shared_with_format verified the layout is unchanged).
		if (_deko3d_is_srgb(p_view.format)) {
			ti->dk_flags &= ~DkImageFlags_UsageLoadStore;
		}
		dk::ImageLayoutMaker maker{ device };
		maker.setType(orig->dk_type);
		maker.setFlags(ti->dk_flags);
		maker.setFormat(ti->dk_format);
		maker.setDimensions(orig->width, orig->height, (orig->dk_type == DkImageType_3D) ? orig->depth : orig->layers);
		maker.setMipLevels(orig->mipmaps);
		maker.initialize(ti->layout);
		ti->image.initialize(ti->layout, orig->mem.block, (uint32_t)orig->mem.offset);
	}
	DK_LIVE_ADD(ti);
	return TextureID(ti);
}

RDD::TextureID RenderingDeviceDriverDeko3d::texture_create_shared_from_slice(TextureID p_original_texture, const TextureView &p_view, TextureSliceType p_slice_type, uint32_t p_layer, uint32_t p_layers, uint32_t p_mipmap, uint32_t p_mipmaps) {
	// A view over a sub-range of the original: same memory (and format handling)
	// as texture_create_shared, restricted to the requested mips/layers. Godot
	// renders into single mips through these (e.g. the screen texture's blurred
	// mip chain) and samples them; without the range both hit mip 0 / layer 0,
	// which piled scaled-down copies of the screen into it.
	const TextureID id = texture_create_shared(p_original_texture, p_view);
	TextureInfo *ti = (TextureInfo *)id.id;
	ERR_FAIL_NULL_V(ti, TextureID());
	const TextureInfo *orig = (const TextureInfo *)p_original_texture.id;

	ti->view_base_mip = orig->view_base_mip + p_mipmap;
	ti->view_mip_count = p_mipmaps;
	ti->view_base_layer = orig->view_base_layer + p_layer;
	switch (p_slice_type) {
		case TEXTURE_SLICE_2D:
			ti->view_type = DkImageType_2D;
			ti->view_layer_count = 1;
			break;
		case TEXTURE_SLICE_CUBEMAP:
			ti->view_type = DkImageType_Cubemap;
			ti->view_layer_count = 6;
			break;
		case TEXTURE_SLICE_3D:
			ti->view_type = DkImageType_3D;
			ti->view_layer_count = 0; // 3D: whole depth of the selected mip.
			ti->view_base_layer = 0;
			break;
		case TEXTURE_SLICE_2D_ARRAY:
			ti->view_type = DkImageType_2DArray;
			ti->view_layer_count = p_layers;
			break;
		default:
			ti->view_layer_count = p_layers;
			break;
	}
	return id;
}

void RenderingDeviceDriverDeko3d::texture_free(TextureID p_texture) {
	TextureInfo *ti = (TextureInfo *)p_texture.id;
	if (!ti) {
		return;
	}
	{
		const int64_t k = g_diag_dump_textures.find(ti);
		if (k >= 0) {
			g_diag_dump_textures.remove_at(k);
		}
		const int64_t sto = g_diag_dump_storage.find(ti);
		if (sto >= 0) {
			g_diag_dump_storage.remove_at(sto);
		}
		const int64_t r = g_diag_dump_rts.find(ti);
		if (r >= 0) {
			g_diag_dump_rts.remove_at(r);
		}
	}
	if (ti->image_slot != UINT32_MAX) {
		_defer_slot_release(true, ti->image_slot);
	}
	if (ti->storage_slot != UINT32_MAX) {
		_defer_slot_release(true, ti->storage_slot);
	}
	if (ti->owns_memory && ti->mem) {
		static int s_tf = 0;
		if (s_tf < 40) {
			s_tf++;
			DK_DIAG_LOG(vformat("deko3d: texture_free addr=%d %dx%d fmt=%d (deferred, present=%d)", (int64_t)ti->mem.getGpuAddr(), (int)ti->width, (int)ti->height, (int)ti->godot_format, (int64_t)present_counter));
		}
		_defer_destroy(ti->mem);
	}
	DK_LIVE_REMOVE(ti);
	memdelete(ti);
}

uint64_t RenderingDeviceDriverDeko3d::texture_get_allocation_size(TextureID p_texture) {
	TextureInfo *ti = (TextureInfo *)p_texture.id;
	return ti ? ti->layout.getSize() : 0;
}

void RenderingDeviceDriverDeko3d::texture_get_copyable_layout(TextureID p_texture, const TextureSubresource &p_subresource, TextureCopyableLayout *r_layout) {
	if (!r_layout) {
		return;
	}
	*r_layout = TextureCopyableLayout();
	TextureInfo *ti = (TextureInfo *)p_texture.id;
	ERR_FAIL_NULL(ti);
	// Tightly packed linear layout of one mip/layer (what dkCmdBufCopyImageToBuffer /
	// CopyBufferToImage produce/consume with rowLength = row_pitch).
	const uint32_t w = MAX(1u, ti->width >> p_subresource.mipmap);
	const uint32_t h = MAX(1u, ti->height >> p_subresource.mipmap);
	const uint32_t d = (ti->dk_type == DkImageType_3D) ? MAX(1u, ti->depth >> p_subresource.mipmap) : 1u;
	uint32_t block_w = 1, block_h = 1;
	get_compressed_image_format_block_dimensions(ti->godot_format, block_w, block_h);
	r_layout->row_pitch = get_image_format_required_size(ti->godot_format, w, MIN(h, block_h), 1, 1);
	r_layout->size = get_image_format_required_size(ti->godot_format, w, h, d, 1);
}

Vector<uint8_t> RenderingDeviceDriverDeko3d::texture_get_data(TextureID p_texture, uint32_t p_layer) {
	DEKO3D_TODO();
	return Vector<uint8_t>();
}

BitField<RDD::TextureUsageBits> RenderingDeviceDriverDeko3d::texture_get_usages_supported_by_format(DataFormat p_format, bool p_cpu_readable) {
	bool is_depth = false;
	bool mapped = true;
	_deko3d_image_format(p_format, is_depth, &mapped, /*p_quiet=*/true);
	// Diagnosis (--switch-env=DEKO3D_NO_ETC2=1): report ETC2/EAC as unsupported
	// so Godot decompresses those textures on load, to tell a sampling problem
	// with them apart from everything else.
	static const bool s_no_etc2 = getenv("DEKO3D_NO_ETC2") && atoi(getenv("DEKO3D_NO_ETC2")) != 0;
	if (s_no_etc2 && p_format >= DATA_FORMAT_ETC2_R8G8B8_UNORM_BLOCK && p_format <= DATA_FORMAT_EAC_R11G11_SNORM_BLOCK) {
		mapped = false;
		static bool s_logged = false;
		if (!s_logged) {
			s_logged = true;
			print_line("deko3d: DEKO3D_NO_ETC2 set: ETC2/EAC textures are decompressed on load.");
		}
	}
	if (!mapped) {
		// Not representable on deko3d yet: report no support so RenderingDevice
		// converts the data to a supported format (e.g. RGB8 -> RGBA8) instead of
		// handing us bytes we'd misinterpret as RGBA8.
		return BitField<TextureUsageBits>();
	}

	// Report the usages the Maxwell/deko3d image pipeline supports for this
	// format class. Reporting real support here (instead of {}) is what lets
	// RenderingDevice create textures at all.
	BitField<TextureUsageBits> usage;
	usage.set_flag(TEXTURE_USAGE_SAMPLING_BIT);
	usage.set_flag(TEXTURE_USAGE_CAN_COPY_FROM_BIT);
	usage.set_flag(TEXTURE_USAGE_CAN_COPY_TO_BIT);
	usage.set_flag(TEXTURE_USAGE_CAN_UPDATE_BIT);
	if (p_cpu_readable) {
		usage.set_flag(TEXTURE_USAGE_CPU_READ_BIT);
	}

	// All block-compressed formats (BC, ETC2, EAC, ASTC) are contiguous in the
	// enum, from the first BC1 block to the last EAC block.
	const bool is_compressed = p_format >= DATA_FORMAT_BC1_RGB_UNORM_BLOCK && p_format <= DATA_FORMAT_EAC_R11G11_SNORM_BLOCK;
	if (is_depth) {
		usage.set_flag(TEXTURE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
	} else if (!is_compressed) {
		// Renderable/storable only for uncompressed color formats.
		usage.set_flag(TEXTURE_USAGE_COLOR_ATTACHMENT_BIT);
		usage.set_flag(TEXTURE_USAGE_STORAGE_BIT);
		usage.set_flag(TEXTURE_USAGE_INPUT_ATTACHMENT_BIT);
	}
	return usage;
}

// Maps a format to the "family" of its UNORM/sRGB pair (same memory layout), or
// returns the format itself if it has no such pair.
static RenderingDeviceCommons::DataFormat _deko3d_srgb_family(RenderingDeviceCommons::DataFormat p_format) {
	using RDC = RenderingDeviceCommons;
	switch (p_format) {
		case RDC::DATA_FORMAT_R8G8B8A8_SRGB:
			return RDC::DATA_FORMAT_R8G8B8A8_UNORM;
		case RDC::DATA_FORMAT_B8G8R8A8_SRGB:
			return RDC::DATA_FORMAT_B8G8R8A8_UNORM;
		case RDC::DATA_FORMAT_BC1_RGBA_SRGB_BLOCK:
			return RDC::DATA_FORMAT_BC1_RGBA_UNORM_BLOCK;
		case RDC::DATA_FORMAT_BC1_RGB_SRGB_BLOCK:
			return RDC::DATA_FORMAT_BC1_RGB_UNORM_BLOCK;
		case RDC::DATA_FORMAT_BC2_SRGB_BLOCK:
			return RDC::DATA_FORMAT_BC2_UNORM_BLOCK;
		case RDC::DATA_FORMAT_BC3_SRGB_BLOCK:
			return RDC::DATA_FORMAT_BC3_UNORM_BLOCK;
		case RDC::DATA_FORMAT_BC7_SRGB_BLOCK:
			return RDC::DATA_FORMAT_BC7_UNORM_BLOCK;
		case RDC::DATA_FORMAT_ASTC_4x4_SRGB_BLOCK:
			return RDC::DATA_FORMAT_ASTC_4x4_UNORM_BLOCK;
		case RDC::DATA_FORMAT_ETC2_R8G8B8_SRGB_BLOCK:
			return RDC::DATA_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;
		case RDC::DATA_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK:
			return RDC::DATA_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK;
		case RDC::DATA_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK:
			return RDC::DATA_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;
		default:
			return p_format;
	}
}

static bool _deko3d_is_srgb(RenderingDeviceCommons::DataFormat p_format) {
	return _deko3d_srgb_family(p_format) != p_format;
}

// Size of the layout an image would get with the given format/flags (same type,
// dimensions and mips as p_tex). Used to check that a reinterpreting view matches.
static uint64_t _deko3d_layout_size(dk::Device p_device, DkImageType p_type, uint32_t p_width, uint32_t p_height, uint32_t p_depth_or_layers, uint32_t p_mipmaps, DkImageFormat p_format, uint32_t p_flags) {
	dk::ImageLayout layout;
	dk::ImageLayoutMaker maker{ p_device };
	maker.setType(p_type);
	maker.setFlags(p_flags);
	maker.setFormat(p_format);
	maker.setDimensions(p_width, p_height, p_depth_or_layers);
	maker.setMipLevels(p_mipmaps);
	maker.initialize(layout);
	return layout.getSize();
}

bool RenderingDeviceDriverDeko3d::texture_can_make_shared_with_format(TextureID p_texture, DataFormat p_format, bool &r_raw_reinterpretation) {
	r_raw_reinterpretation = false;
	const TextureInfo *ti = (const TextureInfo *)p_texture.id;
	if (!ti) {
		return false;
	}
	// texture_create_shared rebuilds the image over the SAME memory in the new format.
	// That's valid when the layout is identical: the same format, or a UNORM/sRGB pair
	// (Godot's albedo textures are RGBA8 sampled through an sRGB view). Returning false
	// made Godot keep a separate sRGB copy refreshed by its fallback copy path, which
	// produced wrong colors (blue channel lost) for every material texture.
	if (_deko3d_srgb_family(ti->godot_format) != _deko3d_srgb_family(p_format)) {
		return false;
	}
	if (p_format != ti->godot_format && (ti->dk_flags & DkImageFlags_UsageLoadStore) && _deko3d_is_srgb(p_format)) {
		// sRGB formats can't carry UsageLoadStore, so the view is built without it
		// (it is only sampled). That's only valid if dropping the flag leaves the
		// memory layout unchanged; otherwise let Godot use its fallback copy.
		const uint32_t dl = (ti->dk_type == DkImageType_3D) ? ti->depth : ti->layers;
		return _deko3d_layout_size(device, ti->dk_type, ti->width, ti->height, dl, ti->mipmaps, ti->dk_format, ti->dk_flags & ~DkImageFlags_UsageLoadStore) == ti->layout.getSize();
	}
	return true;
}

/*****************/
/**** SAMPLER ****/
/*****************/

static DkWrapMode _deko3d_wrap(RenderingDeviceCommons::SamplerRepeatMode p_mode) {
	using RDC = RenderingDeviceCommons;
	switch (p_mode) {
		case RDC::SAMPLER_REPEAT_MODE_REPEAT:
			return DkWrapMode_Repeat;
		case RDC::SAMPLER_REPEAT_MODE_MIRRORED_REPEAT:
			return DkWrapMode_MirroredRepeat;
		case RDC::SAMPLER_REPEAT_MODE_CLAMP_TO_BORDER:
			return DkWrapMode_ClampToBorder;
		case RDC::SAMPLER_REPEAT_MODE_MIRROR_CLAMP_TO_EDGE:
			return DkWrapMode_MirrorClampToEdge;
		case RDC::SAMPLER_REPEAT_MODE_CLAMP_TO_EDGE:
		default:
			return DkWrapMode_ClampToEdge;
	}
}

static DkCompareOp _deko3d_compare_op(RenderingDeviceCommons::CompareOperator p_op) {
	using RDC = RenderingDeviceCommons;
	switch (p_op) {
		case RDC::COMPARE_OP_NEVER:
			return DkCompareOp_Never;
		case RDC::COMPARE_OP_LESS:
			return DkCompareOp_Less;
		case RDC::COMPARE_OP_EQUAL:
			return DkCompareOp_Equal;
		case RDC::COMPARE_OP_LESS_OR_EQUAL:
			return DkCompareOp_Lequal;
		case RDC::COMPARE_OP_GREATER:
			return DkCompareOp_Greater;
		case RDC::COMPARE_OP_NOT_EQUAL:
			return DkCompareOp_NotEqual;
		case RDC::COMPARE_OP_GREATER_OR_EQUAL:
			return DkCompareOp_Gequal;
		case RDC::COMPARE_OP_ALWAYS:
		default:
			return DkCompareOp_Always;
	}
}

RDD::SamplerID RenderingDeviceDriverDeko3d::sampler_create(const SamplerState &p_state) {
	SamplerInfo *si = memnew(SamplerInfo);
	dk::Sampler &s = si->sampler;

	const DkFilter min_f = p_state.min_filter == SAMPLER_FILTER_LINEAR ? DkFilter_Linear : DkFilter_Nearest;
	const DkFilter mag_f = p_state.mag_filter == SAMPLER_FILTER_LINEAR ? DkFilter_Linear : DkFilter_Nearest;
	const DkMipFilter mip_f = p_state.mip_filter == SAMPLER_FILTER_LINEAR ? DkMipFilter_Linear : DkMipFilter_Nearest;

	s.setFilter(min_f, mag_f, mip_f);
	s.setWrapMode(_deko3d_wrap(p_state.repeat_u), _deko3d_wrap(p_state.repeat_v), _deko3d_wrap(p_state.repeat_w));
	// Diagnosis (--switch-env=DEKO3D_MIP0=1): sample only the top mip level, to
	// tell bad mip-level contents apart from other texture problems.
	static const bool s_mip0 = getenv("DEKO3D_MIP0") && atoi(getenv("DEKO3D_MIP0")) != 0;
	if (s_mip0) {
		static bool s_logged = false;
		if (!s_logged) {
			s_logged = true;
			print_line("deko3d: DEKO3D_MIP0 set: textures sample mip level 0 only.");
		}
		s.setFilter(min_f, mag_f, DkMipFilter_None);
		s.setLodClamp(0.0f, 0.0f);
	} else {
		s.setLodClamp(p_state.min_lod, p_state.max_lod);
	}
	s.setLodBias(p_state.lod_bias);
	if (p_state.use_anisotropy) {
		// DEKO3D_MAX_ANISO=<n>: cap anisotropic filtering (1 = off), to measure /
		// limit its cost on large oblique surfaces.
		static int max_aniso = -1;
		if (max_aniso < 0) {
			const char *e = getenv("DEKO3D_MAX_ANISO");
			max_aniso = e ? MAX(1, atoi(e)) : 0;
		}
		const float a = max_aniso > 0 ? MIN(p_state.anisotropy_max, (float)max_aniso) : p_state.anisotropy_max;
		if (a > 1.0f) {
			s.setMaxAnisotropy(a);
		}
		static int s_logged = 0;
		if (s_logged < 3) {
			s_logged++;
			print_line(vformat("deko3d: sampler anisotropy %.0f (requested %.0f)", a, p_state.anisotropy_max));
		}
	}
	if (p_state.enable_compare) {
		s.setDepthCompare(true, _deko3d_compare_op(p_state.compare_op));
	}
	DK_LIVE_ADD(si);
	return SamplerID(si);
}

void RenderingDeviceDriverDeko3d::sampler_free(SamplerID p_sampler) {
	SamplerInfo *si = (SamplerInfo *)p_sampler.id;
	if (si) {
		if (si->sampler_slot != UINT32_MAX) {
			_defer_slot_release(false, si->sampler_slot);
		}
		DK_LIVE_REMOVE(si);
		memdelete(si);
	}
}

bool RenderingDeviceDriverDeko3d::sampler_is_format_supported_for_filter(DataFormat p_format, SamplerFilter p_filter) {
	// Maxwell can filter the color formats Godot uses; be permissive for bring-up.
	return true;
}

/**********************/
/**** VERTEX ARRAY ****/
/**********************/

// Maps a Godot vertex-attribute DataFormat to deko3d's (size, type) pair.
static void _deko3d_vtx_format(RenderingDeviceCommons::DataFormat p_format, DkVtxAttribSize &r_size, DkVtxAttribType &r_type) {
	using RDC = RenderingDeviceCommons;
	switch (p_format) {
		case RDC::DATA_FORMAT_R32_SFLOAT:
			r_size = DkVtxAttribSize_1x32;
			r_type = DkVtxAttribType_Float;
			return;
		case RDC::DATA_FORMAT_R32G32_SFLOAT:
			r_size = DkVtxAttribSize_2x32;
			r_type = DkVtxAttribType_Float;
			return;
		case RDC::DATA_FORMAT_R32G32B32_SFLOAT:
			r_size = DkVtxAttribSize_3x32;
			r_type = DkVtxAttribType_Float;
			return;
		case RDC::DATA_FORMAT_R32G32B32A32_SFLOAT:
			r_size = DkVtxAttribSize_4x32;
			r_type = DkVtxAttribType_Float;
			return;
		case RDC::DATA_FORMAT_R16G16_SFLOAT:
			r_size = DkVtxAttribSize_2x16;
			r_type = DkVtxAttribType_Float;
			return;
		case RDC::DATA_FORMAT_R16G16B16A16_SFLOAT:
			r_size = DkVtxAttribSize_4x16;
			r_type = DkVtxAttribType_Float;
			return;
		// Compressed mesh attributes. Godot 4's mesh vertex compression (on by
		// default) stores positions as R16G16B16A16_UNORM, octahedral normals/
		// tangents and UVs as R16G16_(U/S)NORM, etc. Reading these as 4x32 float
		// (the old fallback) garbles all geometry, so map them explicitly.
		case RDC::DATA_FORMAT_R16G16B16A16_UNORM:
			r_size = DkVtxAttribSize_4x16;
			r_type = DkVtxAttribType_Unorm;
			return;
		case RDC::DATA_FORMAT_R16G16B16A16_SNORM:
			r_size = DkVtxAttribSize_4x16;
			r_type = DkVtxAttribType_Snorm;
			return;
		case RDC::DATA_FORMAT_R16G16B16A16_UINT:
			r_size = DkVtxAttribSize_4x16;
			r_type = DkVtxAttribType_Uint;
			return;
		case RDC::DATA_FORMAT_R16G16_UNORM:
			r_size = DkVtxAttribSize_2x16;
			r_type = DkVtxAttribType_Unorm;
			return;
		case RDC::DATA_FORMAT_R16G16_SNORM:
			r_size = DkVtxAttribSize_2x16;
			r_type = DkVtxAttribType_Snorm;
			return;
		case RDC::DATA_FORMAT_R16_UNORM:
			r_size = DkVtxAttribSize_1x16;
			r_type = DkVtxAttribType_Unorm;
			return;
		case RDC::DATA_FORMAT_R8G8B8A8_UNORM:
			r_size = DkVtxAttribSize_4x8;
			r_type = DkVtxAttribType_Unorm;
			return;
		case RDC::DATA_FORMAT_R8G8B8A8_SNORM:
			r_size = DkVtxAttribSize_4x8;
			r_type = DkVtxAttribType_Snorm;
			return;
		case RDC::DATA_FORMAT_R8G8B8A8_UINT:
			r_size = DkVtxAttribSize_4x8;
			r_type = DkVtxAttribType_Uint;
			return;
		case RDC::DATA_FORMAT_R8G8_UNORM:
			r_size = DkVtxAttribSize_2x8;
			r_type = DkVtxAttribType_Unorm;
			return;
		case RDC::DATA_FORMAT_R32_UINT:
			r_size = DkVtxAttribSize_1x32;
			r_type = DkVtxAttribType_Uint;
			return;
		case RDC::DATA_FORMAT_R32G32_UINT:
			r_size = DkVtxAttribSize_2x32;
			r_type = DkVtxAttribType_Uint;
			return;
		case RDC::DATA_FORMAT_R32G32B32A32_UINT:
			r_size = DkVtxAttribSize_4x32;
			r_type = DkVtxAttribType_Uint;
			return;
		case RDC::DATA_FORMAT_R32G32B32A32_SINT:
			r_size = DkVtxAttribSize_4x32;
			r_type = DkVtxAttribType_Sint;
			return;
		case RDC::DATA_FORMAT_A2B10G10R10_UNORM_PACK32:
			r_size = DkVtxAttribSize_10_10_10_2;
			r_type = DkVtxAttribType_Unorm;
			return;
		default:
			// Not _ONCE: surface every distinct gap (vertex formats are created at
			// load time, not per frame, so this doesn't spam).
			ERR_PRINT(vformat("deko3d: unmapped vertex attribute format %d, using 4x32 float.", (int)p_format));
			r_size = DkVtxAttribSize_4x32;
			r_type = DkVtxAttribType_Float;
			return;
	}
}

RDD::VertexFormatID RenderingDeviceDriverDeko3d::vertex_format_create(Span<VertexAttribute> p_vertex_attribs, const VertexAttributeBindingsMap &p_vertex_bindings) {
	VertexFormatInfo *vf = memnew(VertexFormatInfo);

	uint32_t max_binding = 0;
	for (uint32_t i = 0; i < p_vertex_attribs.size(); i++) {
		const VertexAttribute &va = p_vertex_attribs[i];
		DkVtxAttribState state = {};
		state.bufferId = va.binding;
		state.isFixed = 0;
		state.offset = va.offset;
		DkVtxAttribSize size;
		DkVtxAttribType type;
		_deko3d_vtx_format(va.format, size, type);
		state.size = size;
		state.type = type;
		state.isBgra = 0;
		// deko3d indexes attributes by shader location. Godot uses FIXED locations
		// (0=vertex, 1=normal, 2=tangent, 3=color, 4=uv, ...), so a mesh that lacks
		// one (e.g. a compressed mesh with no separate tangent) leaves a GAP. LocalVector
		// does NOT initialize new elements of trivial types, so gaps held garbage that
		// the GPU rejected ("GPU method error [b197:45a]" = SET_VERTEX_ATTRIBUTE_A[2]).
		// Fill every new slot with a valid "fixed" attribute (constant zero, no buffer).
		while (vf->attribs.size() <= va.location) {
			DkVtxAttribState gap = {};
			gap.bufferId = 0;
			gap.isFixed = 1;
			gap.offset = 0;
			gap.size = DkVtxAttribSize_1x32;
			gap.type = DkVtxAttribType_Float;
			gap.isBgra = 0;
			vf->attribs.push_back(gap);
		}
		vf->attribs[va.location] = state;

		// Buffer state (stride + per-instance divisor) per binding. Zero-fill gaps
		// for the same reason as above.
		max_binding = MAX(max_binding, va.binding);
		while (vf->buffers.size() <= va.binding) {
			DkVtxBufferState gap = {};
			vf->buffers.push_back(gap);
		}
		DkVtxBufferState bstate = {};
		bstate.stride = va.stride;
		bstate.divisor = (va.frequency == VERTEX_FREQUENCY_INSTANCE) ? 1 : 0;
		vf->buffers[va.binding] = bstate;
	}

	return VertexFormatID(vf);
}

void RenderingDeviceDriverDeko3d::vertex_format_free(VertexFormatID p_vertex_format) {
	VertexFormatInfo *vf = (VertexFormatInfo *)p_vertex_format.id;
	if (vf) {
		memdelete(vf);
	}
}

/******************/
/**** BARRIERS ****/
/******************/

void RenderingDeviceDriverDeko3d::command_pipeline_barrier(CommandBufferID p_cmd_buffer, BitField<PipelineStageBits> p_src_stages, BitField<PipelineStageBits> p_dst_stages, VectorView<MemoryAccessBarrier> p_memory_barriers, VectorView<BufferBarrier> p_buffer_barriers, VectorView<TextureBarrier> p_texture_barriers, VectorView<AccelerationStructureBarrier> p_acceleration_structure_barriers) {
	// Godot orders work inside one command buffer with these (e.g. "copy new uniform
	// data into a buffer, then draw with it"). As a no-op, draws could read buffers
	// before their update copies landed. Conservative full barrier + cache
	// invalidation; can be narrowed using the stage/access masks later.
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	if (!cbi || !cbi->pool) {
		return;
	}
	prof_barriers++;
	dkCmdBufBarrier(cbi->pool->cmdbuf, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
}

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
	const uint64_t t0 = OS::get_singleton()->get_ticks_usec();
	dkFenceWait(&fi->fence, -1);
	prof_fence_wait_us += OS::get_singleton()->get_ticks_usec() - t0;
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
	// Must advertise Compute, not just Graphics: the mobile renderer issues compute
	// dispatches (sorting, particles, etc.). Without Compute, deko3d's ComputeQueue
	// state is never allocated and it null-derefs binding a compute shader at
	// submit. (Copies/transfers run on this queue without a separate flag.)
	// ALL Godot queues (main, transfer, ...) share ONE deko3d queue. Separate deko3d
	// queues are independent GPU channels, and Godot orders work between its queues
	// with semaphores; with a single queue, submission order IS execution order, and
	// Godot always submits transfer-worker uploads (buffer/texture data) before the
	// frame that uses them. Separate queues let the frame read uniform buffers before
	// their upload copy had run (garbage material data).
	if (!shared_queue) {
		// The queue's own command memory (deko3d default: the 64 KiB minimum) holds
		// what it generates while executing our command lists, e.g. one job per
		// compute dispatch. A frame with many dispatches (Disc Golf City after a
		// throw) ran it out inside submitCommands -> ComputeQueue::dispatch ->
		// requestCmdMem -> abort 2359-0003. 4 MiB, flushed every 512 KiB.
		shared_queue = dk::QueueMaker{ device }
							   .setFlags(DkQueueFlags_Graphics | DkQueueFlags_Compute | DkQueueFlags_MediumPrio)
							   .setCommandMemorySize(4u << 20)
							   .setFlushThreshold(512u << 10)
							   .setMaxConcurrentComputeJobs(256)
							   .create();
		if (!shared_queue) {
			ERR_PRINT("deko3d: failed to create the command queue.");
			memdelete(qi);
			return CommandQueueID();
		}
	}
	shared_queue_refs++;
	qi->queue = shared_queue;
	g_deko3d_exit_queue = shared_queue;
	return CommandQueueID(qi);
}

// HOME -> Close fast exit (platform/switch/os_switch.cpp): let the GPU finish
// what was submitted before the process is torn down.
extern "C" void deko3d_wait_idle_for_exit(void) {
	if (g_deko3d_exit_queue) {
		dkQueueWaitIdle(g_deko3d_exit_queue);
	}
}

// ---- Diagnosis: GPU readback to the SD card (DEKO3D_DUMP_FRAME) ----
// DEKO3D_DUMP_SECONDS=<s>: the same dump, at the first present <s> seconds
// after startup (frame counts vary too much with loading screens).
static int _diag_dump_seconds() {
	static int s_sec = -2;
	if (s_sec == -2) {
		const char *v = getenv("DEKO3D_DUMP_SECONDS");
		s_sec = v ? atoi(v) : -1;
		if (s_sec > 0) {
			print_line(vformat("deko3d: DEKO3D_DUMP_SECONDS set: dumping a frame %d s after startup to sdmc:/godot/dump/.", s_sec));
		}
	}
	return s_sec;
}
static int _diag_dump_frame_index();
static bool _diag_dump_enabled() {
	return _diag_dump_frame_index() > 0 || _diag_dump_seconds() > 0;
}
static bool _diag_dump_now(uint64_t p_present) {
	static bool s_done = false;
	if (s_done) {
		return false;
	}
	const bool by_frame = _diag_dump_frame_index() > 0 && p_present == (uint64_t)_diag_dump_frame_index();
	const bool by_time = _diag_dump_seconds() > 0 && OS::get_singleton()->get_ticks_msec() >= (uint64_t)_diag_dump_seconds() * 1000;
	if (by_frame || by_time) {
		s_done = true;
		return true;
	}
	return false;
}
static int _diag_dump_frame_index() {
	static int s_frame = -2;
	if (s_frame == -2) {
		const char *v = getenv("DEKO3D_DUMP_FRAME");
		s_frame = v ? atoi(v) : -1;
		if (s_frame > 0) {
			print_line(vformat("deko3d: DEKO3D_DUMP_FRAME set: dumping frame %d to sdmc:/godot/dump/.", s_frame));
		}
	}
	return s_frame;
}

void RenderingDeviceDriverDeko3d::_diag_readback(dk::Queue &p_queue, const dk::Image &p_image, uint32_t p_mip, uint32_t p_width, uint32_t p_height, uint32_t p_bytes, const char *p_path) {
	const uint32_t buf_size = (p_bytes + 0xFFF) & ~0xFFFu;
	dk::MemBlock buf = dk::MemBlockMaker{ device, buf_size }.setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached).create();
	dk::MemBlock cmd_mem = dk::MemBlockMaker{ device, 0x10000 }.setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached).create();
	if (!buf || !cmd_mem) {
		print_line(vformat("deko3d: dump: allocation failed for %s", p_path));
		if (buf) {
			buf.destroy();
		}
		if (cmd_mem) {
			cmd_mem.destroy();
		}
		return;
	}
	dk::CmdBuf cmd = dk::CmdBufMaker{ device }.create();
	cmd.addMemory(cmd_mem, 0, 0x10000);
	dk::ImageView view{ p_image };
	view.setMipLevels(p_mip);
	DkImageRect rect = { 0, 0, 0, p_width, p_height, 1 };
	DkCopyBuf dst = { buf.getGpuAddr(), 0, 0 };
	dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
	dkCmdBufCopyImageToBuffer(cmd, &view, &rect, &dst, 0);
	dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_L2Cache);
	p_queue.submitCommands(cmd.finishList());
	p_queue.waitIdle();
	FILE *f = fopen(p_path, "wb");
	if (f) {
		fwrite(buf.getCpuAddr(), 1, p_bytes, f);
		fclose(f);
	}
	print_line(vformat("deko3d: dump: wrote %s (%dx%d mip %d, %d bytes)", p_path, (int)p_width, (int)p_height, (int)p_mip, (int)p_bytes));
	cmd.destroy();
	cmd_mem.destroy();
	buf.destroy();
}

void RenderingDeviceDriverDeko3d::_diag_dump_frame(dk::Queue &p_queue, SwapChainInfo *p_sc) {
	mkdir("sdmc:/godot/dump", 0777);
	p_queue.waitIdle(); // The frame's own commands first.
	char path[128];
	snprintf(path, sizeof path, "sdmc:/godot/dump/frame_%dx%d.rgba", (int)p_sc->width, (int)p_sc->height);
	_diag_readback(p_queue, p_sc->images[p_sc->acquired_slot], 0, p_sc->width, p_sc->height, p_sc->width * p_sc->height * 4, path);
	// Colour render targets (the 3D buffer before tonemapping, glow, ...): raw texels.
	for (uint32_t i = 0; i < g_diag_dump_rts.size(); i++) {
		const TextureInfo *ti = (const TextureInfo *)g_diag_dump_rts[i];
		if (ti->width < 320 || ti->height < 180 || ti->dk_type != DkImageType_2D) {
			continue;
		}
		const uint32_t bytes = get_image_format_required_size(ti->godot_format, ti->width, ti->height, 1, 1);
		snprintf(path, sizeof path, "sdmc:/godot/dump/rt%d_%dx%d_fmt%d.bin", (int)i, (int)ti->width, (int)ti->height, (int)ti->godot_format);
		_diag_readback(p_queue, ti->image, 0, ti->width, ti->height, bytes, path);
	}
	// Storage images (sky radiance octmap, ...): every mip, raw texels.
	for (uint32_t i = 0; i < g_diag_dump_storage.size(); i++) {
		const TextureInfo *ti = (const TextureInfo *)g_diag_dump_storage[i];
		for (uint32_t m = 0; m < MAX(ti->mipmaps, 1u) && m < 10; m++) {
			const uint32_t w = MAX(ti->width >> m, 1u), h = MAX(ti->height >> m, 1u);
			const uint32_t bytes = get_image_format_required_size(ti->godot_format, w, h, 1, 1);
			snprintf(path, sizeof path, "sdmc:/godot/dump/storage%d_%dx%d_fmt%d_mip%d.bin", (int)i, (int)w, (int)h, (int)ti->godot_format, (int)m);
			_diag_readback(p_queue, ti->image, m, w, h, bytes, path);
		}
	}
	for (uint32_t i = 0; i < g_diag_dump_textures.size(); i++) {
		const TextureInfo *ti = (const TextureInfo *)g_diag_dump_textures[i];
		snprintf(path, sizeof path, "sdmc:/godot/dump/tex%d_etc2rgb_1024_mip0.bin", (int)i);
		_diag_readback(p_queue, ti->image, 0, ti->width, ti->height, (ti->width / 4) * (ti->height / 4) * 8, path);
		snprintf(path, sizeof path, "sdmc:/godot/dump/tex%d_etc2rgb_1024_mip2.bin", (int)i);
		_diag_readback(p_queue, ti->image, 2, ti->width / 4, ti->height / 4, (ti->width / 16) * (ti->height / 16) * 8, path);
	}
}

// DEKO3D_PROFILE=1: every 60 presents, print where the frame time went. All
// times are per-frame averages in ms of CPU time on the calling thread(s):
//   frame   present-to-present
//   gpuwait blocked in fence_wait (Godot waiting for the GPU to finish a frame)
//   acquire blocked acquiring the next swapchain image (vsync / display queue)
//   record  recording driver commands (render graph replay into deko3d)
//   submit  command_queue_execute_and_present
//   other   the rest: game logic, scene culling, render-graph building, ...
// plus per-frame counts of draws, passes, dispatches, barriers, binds.
uint32_t switch_clocks_get_gpu_mhz(); // platform/switch/godot_switch.cpp

bool RenderingDeviceDriverDeko3d::_prof_enabled() {
	static int enabled = -1;
	if (enabled < 0) {
		const char *e = getenv("DEKO3D_PROFILE");
		enabled = (e && atoi(e) != 0) ? 1 : 0;
	}
	return enabled != 0;
}

void RenderingDeviceDriverDeko3d::_prof_gpu_begin(CommandBufferInfo *p_cbi) {
	p_cbi->prof_gpu_slot = -1;
	if (!_prof_enabled()) {
		return;
	}
	if (!prof_gpu_mem) {
		prof_gpu_mem = dk::MemBlockMaker{ device, (uint32_t)((PROF_GPU_SLOTS * 2 * 16 + 0xFFF) & ~0xFFFu) }
							   .setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached)
							   .create();
		if (!prof_gpu_mem) {
			return;
		}
		memset(prof_gpu_mem.getCpuAddr(), 0, prof_gpu_mem.getSize());
	}
	const uint32_t slot = prof_gpu_next++ % PROF_GPU_SLOTS;
	uint64_t *ts = (uint64_t *)prof_gpu_mem.getCpuAddr() + slot * 4; // [value, time] x 2
	if (ts[1] && ts[3] > ts[1]) {
		prof_gpu_ticks += ts[3] - ts[1];
		prof_gpu_buffers++;
	}
	ts[1] = ts[3] = 0;
	dkCmdBufReportCounter(p_cbi->pool->cmdbuf, DkCounter_Timestamp, prof_gpu_mem.getGpuAddr() + (uint64_t)slot * 32);
	p_cbi->prof_gpu_slot = (int32_t)slot;
}

void RenderingDeviceDriverDeko3d::_prof_gpu_end(CommandBufferInfo *p_cbi) {
	if (p_cbi->prof_gpu_slot < 0 || !prof_gpu_mem) {
		return;
	}
	// Wait for this buffer's work before the end timestamp (one barrier per
	// command buffer; the timestamp alone doesn't wait for earlier draws).
	dkCmdBufBarrier(p_cbi->pool->cmdbuf, DkBarrier_Full, 0);
	dkCmdBufReportCounter(p_cbi->pool->cmdbuf, DkCounter_Timestamp, prof_gpu_mem.getGpuAddr() + (uint64_t)p_cbi->prof_gpu_slot * 32 + 16);
	p_cbi->prof_gpu_slot = -1;
}

void RenderingDeviceDriverDeko3d::_prof_present() {
	if (!_prof_enabled()) {
		return;
	}
	static uint32_t last_draws = 0, last_skipped = 0, last_disp = 0;
	const uint64_t now = OS::get_singleton()->get_ticks_usec();
	if (prof_period_start_us == 0) {
		prof_period_start_us = now;
		prof_frames = 0;
		prof_fence_wait_us = prof_acquire_us = prof_submit_us = prof_record_us = 0;
		prof_barriers = prof_set_binds = prof_tex_resolves = prof_pipeline_binds = prof_passes = 0;
		prof_gpu_ticks = 0;
		prof_gpu_buffers = 0;
		last_draws = dbg_sum_draws;
		last_skipped = dbg_sum_draws_skipped;
		last_disp = dbg_sum_dispatches;
		return;
	}
	prof_frames++;
	if (prof_frames < 60) {
		return;
	}
	const double n = (double)prof_frames;
	const double frame = (now - prof_period_start_us) / 1000.0 / n;
	const double wait = prof_fence_wait_us / 1000.0 / n;
	const double acq = prof_acquire_us / 1000.0 / n;
	const double rec = prof_record_us / 1000.0 / n;
	const double sub = prof_submit_us / 1000.0 / n;
	// GPU busy time: harvested slots lag a little behind, so average per buffer
	// and scale by this period's buffers per frame.
	const double gpu_ms = prof_gpu_buffers ? (double)prof_gpu_ticks * 625.0 / 384.0 / 1.0e6 / (double)prof_gpu_buffers * ((double)prof_gpu_buffers / n) : 0.0;
	print_line(vformat("deko3d PROF: GPU busy %.1f ms/frame | %d MHz | frame %.1f ms (%.1f fps) | gpuwait %.1f acquire %.1f record %.1f submit %.1f other %.1f | per frame: draws %d (skipped %d) passes %d dispatches %d barriers %d set_binds %d tex_resolves %d pipeline_binds %d",
			gpu_ms, (int)switch_clocks_get_gpu_mhz(), frame, 1000.0 / frame, wait, acq, rec, sub, frame - wait - acq - rec - sub,
			(int)((dbg_sum_draws - last_draws) / prof_frames), (int)((dbg_sum_draws_skipped - last_skipped) / prof_frames),
			(int)(prof_passes / prof_frames), (int)((dbg_sum_dispatches - last_disp) / prof_frames),
			(int)(prof_barriers / prof_frames), (int)(prof_set_binds / prof_frames), (int)(prof_tex_resolves / prof_frames), (int)(prof_pipeline_binds / prof_frames)));
	prof_period_start_us = 0; // Restart the period on the next present.
	prof_capture_next = true; // GPU-time the passes of the next frame.
	_prof_present();
}

void RenderingDeviceDriverDeko3d::_prof_timestamp(DkCmdBuf p_cmd, uint32_t p_index) {
	if (!prof_ts_mem) {
		prof_ts_mem = dk::MemBlockMaker{ device, (uint32_t)(((PROF_MAX_PASSES * 2 + PROF_MAX_DRAWS * 2) * 16 + 0xFFF) & ~0xFFFu) }
								.setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached)
								.create();
		if (!prof_ts_mem) {
			prof_capturing = false;
			return;
		}
	}
	dkCmdBufReportCounter(p_cmd, DkCounter_Timestamp, prof_ts_mem.getGpuAddr() + (uint64_t)p_index * 16);
}

// Capture frame only: fence each draw with full barriers and timestamps, so its own
// GPU time can be read back (draws then don't overlap, so the sum exceeds the pass).
void RenderingDeviceDriverDeko3d::_prof_draw_begin(CommandBufferInfo *p_cbi) {
	if (!prof_capturing || !prof_capture_draws || prof_draw_list.size() >= PROF_MAX_DRAWS) {
		return;
	}
	DkCmdBuf cmd = p_cbi->pool->cmdbuf;
	dkCmdBufBarrier(cmd, DkBarrier_Full, 0);
	_prof_timestamp(cmd, PROF_MAX_PASSES * 2 + prof_draw_list.size() * 2);
}

void RenderingDeviceDriverDeko3d::_prof_draw_end(CommandBufferInfo *p_cbi, uint32_t p_count, uint32_t p_instances, bool p_indexed) {
	if (!prof_capturing || !prof_capture_draws || prof_draw_list.size() >= PROF_MAX_DRAWS) {
		return;
	}
	DkCmdBuf cmd = p_cbi->pool->cmdbuf;
	dkCmdBufBarrier(cmd, DkBarrier_Full, 0);
	_prof_timestamp(cmd, PROF_MAX_PASSES * 2 + prof_draw_list.size() * 2 + 1);
	ProfDraw d;
	// Name + GLSL hash (matches the DEKO3D_BAKE_DUMP spec_* file names).
	d.shader = p_cbi->gfx_shader ? p_cbi->gfx_shader->name + " glsl=" + String::num_uint64(p_cbi->gfx_shader->spec_glsl_hash & 0xffffffffu, 16) : String("?");
	d.count = p_count;
	d.instances = p_instances;
	d.indexed = p_indexed;
	d.pass = prof_pass_list.is_empty() ? 0 : prof_pass_list.size() - 1;
	prof_draw_list.push_back(d);
}

// Called after the timed frame was submitted: waits for it, then prints each render
// pass's GPU time (the GPU timer ticks at 19.2 MHz * 32 / ... -> ns = ticks * 625 / 384).
void RenderingDeviceDriverDeko3d::_prof_gpu_report(dk::Queue &p_queue) {
	prof_capturing = false;
	if (!prof_ts_mem || prof_pass_list.is_empty()) {
		return;
	}
	p_queue.waitIdle();
	const uint64_t *ts = (const uint64_t *)prof_ts_mem.getCpuAddr();
	auto ticks_ms = [](uint64_t t) { return (double)t * 625.0 / 384.0 / 1.0e6; };
	double total = 0.0;
	String lines;
	const uint64_t first = ts[1];
	for (uint32_t i = 0; i < prof_pass_list.size(); i++) {
		const ProfPass &pp = prof_pass_list[i];
		const uint64_t b = ts[(i * 2) * 2 + 1], e = ts[(i * 2 + 1) * 2 + 1];
		const double ms = e > b ? ticks_ms(e - b) : 0.0;
		total += ms;
		lines += vformat("\n  pass %2d @%6.2f ms: %4dx%-4d colors=%d fmt0=%d depth=%d%s draws=%4d  GPU %6.2f ms  %s",
				(int)i, b > first ? ticks_ms(b - first) : 0.0, pp.w, pp.h, pp.colors, pp.fmt0, (int)pp.depth, pp.swapchain ? " SWAPCHAIN" : "", (int)pp.draws, ms, pp.label);
	}
	const uint64_t last_end = ts[((prof_pass_list.size() - 1) * 2 + 1) * 2 + 1];
	print_line(vformat("deko3d PROF GPU: %d passes, %.2f ms inside passes, %.2f ms first-begin to last-end:%s",
			(int)prof_pass_list.size(), total, last_end > first ? ticks_ms(last_end - first) : 0.0, lines));
	prof_pass_list.clear();

	// The slowest draws (serialized timing, see _prof_draw_begin).
	if (!prof_draw_list.is_empty()) {
		const uint64_t *dts = ts + PROF_MAX_PASSES * 2 * 2;
		LocalVector<uint32_t> order;
		LocalVector<double> ms;
		double sum = 0.0;
		for (uint32_t i = 0; i < prof_draw_list.size(); i++) {
			const uint64_t b = dts[(i * 2) * 2 + 1], e = dts[(i * 2 + 1) * 2 + 1];
			ms.push_back(e > b ? ticks_ms(e - b) : 0.0);
			sum += ms[i];
			uint32_t at = order.size();
			while (at > 0 && ms[order[at - 1]] < ms[i]) {
				at--;
			}
			order.insert(at, i);
		}
		String top;
		for (uint32_t k = 0; k < order.size() && k < 25; k++) {
			const ProfDraw &d = prof_draw_list[order[k]];
			top += vformat("\n  #%3d pass %2d %6.2f ms  %s %s=%d inst=%d", (int)order[k], (int)d.pass, ms[order[k]], d.shader, d.indexed ? "indices" : "vertices", (int)d.count, (int)d.instances);
		}
		print_line(vformat("deko3d PROF DRAWS: %d draws, %.2f ms serialized; slowest:%s", (int)prof_draw_list.size(), sum, top));
		prof_draw_list.clear();
	}
}

Error RenderingDeviceDriverDeko3d::command_queue_execute_and_present(CommandQueueID p_cmd_queue, VectorView<SemaphoreID> p_wait_semaphores, VectorView<CommandBufferID> p_cmd_buffers, VectorView<SemaphoreID> p_cmd_semaphores, FenceID p_cmd_fence, VectorView<SwapChainID> p_swap_chains) {
	QueueInfo *qi = (QueueInfo *)p_cmd_queue.id;
	ERR_FAIL_NULL_V(qi, ERR_INVALID_PARAMETER);
	MutexLock queue_lock(status_overlay.queue_mutex);
	const uint64_t submit_t0 = OS::get_singleton()->get_ticks_usec();

	// Submit any recorded command lists.
	for (uint32_t i = 0; i < p_cmd_buffers.size(); i++) {
		CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffers[i].id;
		if (dbg_cb_events < 80) {
			dbg_cb_events++;
			DK_DIAG_LOG(vformat("deko3d: CB submit cb=%d pool=%d list=%d swapchains=%d", (int64_t)cbi, cbi ? (int64_t)cbi->pool : 0, cbi ? (int64_t)cbi->list : 0, (int)p_swap_chains.size()));
		}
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
			if (_diag_dump_enabled() && _diag_dump_now(present_counter)) {
				_diag_dump_frame(qi->queue, sc);
			}
			status_overlay.decorate_frame(sc->acquired_slot); // "Compiling shaders" badge.
			qi->queue.presentImage(sc->swapchain, sc->acquired_slot);
			status_overlay.note_present(sc->acquired_slot);
			sc->acquired_slot = -1;
		}
	}
	prof_submit_us += OS::get_singleton()->get_ticks_usec() - submit_t0;
	if (p_swap_chains.size() > 0 && prof_capturing) {
		_prof_gpu_report(qi->queue);
	}
	if (p_swap_chains.size() > 0) {
		present_counter++;
		g_deko3d_present_now = present_counter;
		_process_deferred_destroys(false);
		_prof_present();
#ifdef DEKO3D_DIAG
		if (present_counter % DBG_SUMMARY_PERIOD == 0) {
			String sizes;
			for (const KeyValue<uint64_t, uint32_t> &kv : dbg_sum_pass_sizes) {
				sizes += vformat(" %dx%d:%d", (int)(kv.key >> 32), (int)(kv.key & 0xffffffffu), (int)kv.value);
			}
			DK_DIAG_LOG(vformat("deko3d: FRAMESUM present=%d (last %d frames) passes=%d swapchain_passes=%d draws=%d draws_SKIPPED=%d dispatches=%d dispatches_SKIPPED=%d sizes:%s",
					(int64_t)present_counter, (int)DBG_SUMMARY_PERIOD, dbg_sum_passes, dbg_sum_swapchain_passes, dbg_sum_draws, dbg_sum_draws_skipped, dbg_sum_dispatches, dbg_sum_dispatches_skipped, sizes));
			dbg_sum_passes = dbg_sum_swapchain_passes = dbg_sum_draws = dbg_sum_draws_skipped = dbg_sum_dispatches = dbg_sum_dispatches_skipped = 0;
			dbg_sum_pass_sizes.clear();
		}
#endif
	}

	return OK;
}

void RenderingDeviceDriverDeko3d::command_queue_free(CommandQueueID p_cmd_queue) {
	QueueInfo *qi = (QueueInfo *)p_cmd_queue.id;
	if (!qi) {
		return;
	}
	MutexLock queue_lock(status_overlay.queue_mutex);
	status_overlay.clear_target();
	if (qi->queue) {
		qi->queue.waitIdle();
	}
	if (shared_queue_refs > 0 && --shared_queue_refs == 0 && shared_queue) {
		shared_queue.destroy();
		shared_queue = dk::Queue();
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
	pool->device = device;
	pool->cmdbuf = dk::CmdBufMaker{ device }.setUserData(pool).setCbAddMem(_cmdbuf_add_mem).create();
	if (!pool->cmdbuf) {
		ERR_PRINT("deko3d: command buffer object creation failed.");
		pool->mem.destroy();
		memdelete(pool);
		return CommandPoolID();
	}
	pool->cmdbuf.addMemory(pool->mem, 0, pool->size);
	_dbg_mem_account((int64_t)pool->size, "cmd_recorder");
	DK_RECORD_ALLOC(pool->mem.getGpuAddr(), pool->size, "command recorder memory");
	if (dbg_mem_logs < 400) {
		dbg_mem_logs++;
		DK_DIAG_LOG(vformat("deko3d: MEM cmd_recorder addr=%d size=%d", (int64_t)pool->mem.getGpuAddr(), (int64_t)pool->size));
	}
	return CommandPoolID(pool);
}

// deko3d asks for more command memory when a recording outgrows what it has.
// Hand out the recorder's spare blocks first, then allocate (1 MiB, or more for
// a bigger request). Only reset/begin give them back, when the GPU is done with
// the previous recording.
void RenderingDeviceDriverDeko3d::_cmdbuf_add_mem(void *p_user_data, DkCmdBuf p_cmdbuf, size_t p_min_size) {
	CommandPoolInfo *pool = (CommandPoolInfo *)p_user_data;
	const uint32_t want = (uint32_t)MAX((size_t)COMMAND_POOL_MEM_SIZE, (p_min_size + 0xFFF) & ~(size_t)0xFFF);
	while (pool->extra_used < pool->extra_mem.size() && pool->extra_mem[pool->extra_used].getSize() < want) {
		pool->extra_used++; // Too small for this request; keep it for later recordings.
	}
	if (pool->extra_used == pool->extra_mem.size()) {
		dk::MemBlock mem = dk::MemBlockMaker{ pool->device, want }
								   .setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached)
								   .create();
		if (!mem) {
			ERR_PRINT(vformat("deko3d: out of memory for commands (%d more bytes).", (int64_t)want));
			return; // deko3d reports the overflow.
		}
		pool->extra_mem.push_back(mem);
		DK_RECORD_ALLOC(mem.getGpuAddr(), mem.getSize(), "command recorder extra memory");
		static int s_grow_logs = 0;
		if (s_grow_logs < 20) {
			s_grow_logs++;
			print_line(vformat("deko3d: command buffer grew by %d KiB (%d extra blocks).", (int64_t)(want / 1024), (int64_t)pool->extra_mem.size()));
		}
	}
	dk::MemBlock &mem = pool->extra_mem[pool->extra_used++];
	dkCmdBufAddMemory(p_cmdbuf, mem, 0, mem.getSize());
}

void RenderingDeviceDriverDeko3d::_cmdbuf_restart(CommandPoolInfo *p_pool) {
	p_pool->cmdbuf.clear();
	p_pool->cmdbuf.addMemory(p_pool->mem, 0, p_pool->size);
	p_pool->extra_used = 0;
}

bool RenderingDeviceDriverDeko3d::command_pool_reset(CommandPoolID p_cmd_pool) {
	CommandPoolInfo *pool = (CommandPoolInfo *)p_cmd_pool.id;
	ERR_FAIL_NULL_V(pool, false);
	_cmdbuf_restart(pool);
	return true;
}

void RenderingDeviceDriverDeko3d::command_pool_free(CommandPoolID p_cmd_pool) {
	CommandPoolInfo *pool = (CommandPoolInfo *)p_cmd_pool.id;
	if (!pool) {
		return;
	}
	for (CommandPoolInfo *rec : pool->buffer_recorders) {
		command_pool_free(CommandPoolID(rec));
	}
	pool->buffer_recorders.clear();
	if (pool->cmdbuf) {
		pool->cmdbuf.destroy();
	}
	if (pool->mem) {
		DK_RECORD_FREE(pool->mem.getGpuAddr(), present_counter);
		pool->mem.destroy();
	}
	for (dk::MemBlock &mem : pool->extra_mem) {
		DK_RECORD_FREE(mem.getGpuAddr(), present_counter);
		mem.destroy();
	}
	memdelete(pool);
}

RDD::CommandBufferID RenderingDeviceDriverDeko3d::command_buffer_create(CommandPoolID p_cmd_pool) {
	CommandPoolInfo *pool = (CommandPoolInfo *)p_cmd_pool.id;
	ERR_FAIL_NULL_V(pool, CommandBufferID());
	// Give this command buffer a PRIVATE deko3d recorder + memory block. Godot
	// records multiple command buffers from one pool per frame (scene, then the
	// present/blit); sharing the pool's single recorder made command_buffer_begin of
	// the second buffer clear and overwrite the first one's commands, so the scene
	// passes never executed. cbi->pool points at the private recorder, so every
	// cbi->pool->cmdbuf call site records into this buffer's own memory.
	CommandPoolInfo *rec = (CommandPoolInfo *)command_pool_create(CommandQueueFamilyID(), COMMAND_BUFFER_TYPE_PRIMARY).id;
	ERR_FAIL_NULL_V(rec, CommandBufferID());
	pool->buffer_recorders.push_back(rec);
	CommandBufferInfo *cbi = memnew(CommandBufferInfo);
	cbi->pool = rec;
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
	_cmdbuf_restart(cbi->pool);
	prof_cb_begin_us = OS::get_singleton()->get_ticks_usec();
	_prof_gpu_begin(cbi);
	if (prof_capture_next) {
		prof_capture_next = false;
		// DEKO3D_PROFILE=1: per-60-frame CPU/GPU summary only.
		// DEKO3D_PROFILE=2: also GPU-time each render pass of one frame per period
		//   (two timestamps per pass; passes already end in a full barrier).
		// DEKO3D_PROFILE=3: also fence and time every draw of that frame (a full
		//   barrier around each draw; crashed busy 3D frames, Disc Golf City).
		static int capture = -1;
		if (capture < 0) {
			const char *e = getenv("DEKO3D_PROFILE");
			capture = e ? atoi(e) : 0;
		}
		prof_capturing = capture >= 2;
		prof_capture_draws = capture >= 3;
		prof_pass_list.clear();
		prof_draw_list.clear();
	}
	cbi->list = 0;
	cbi->vtx_bound_mask = 0;
	cbi->vtx_needed_mask = 0;
	cbi->idx_bound = false;
	cbi->gfx_shader = nullptr;
	cbi->cmp_shader = nullptr;
	for (uint32_t k = 0; k < MAX_BOUND_SETS; k++) {
		cbi->gfx_sets[k] = nullptr;
		cbi->cmp_sets[k] = nullptr;
	}
	cbi->gfx_tex_dirty = true;
	cbi->gfx_sets_checked = false;
	cbi->cmp_tex_dirty = true;
	cbi->cmp_sets_checked = false;
	if (dbg_cb_events < 80) {
		dbg_cb_events++;
		DK_DIAG_LOG(vformat("deko3d: CB begin cb=%d pool=%d", (int64_t)cbi, (int64_t)cbi->pool));
	}

	// Bind the global image/sampler descriptor sets for this recording, then
	// invalidate the descriptor cache so draws see slots written since the last
	// bind (uniform sets populate their slots at creation time).
	if (image_descriptor_mem && sampler_descriptor_mem) {
		DkCmdBuf cmd = cbi->pool->cmdbuf;
		dkCmdBufBindImageDescriptorSet(cmd, image_descriptor_mem.getGpuAddr(), image_descriptor_capacity);
		dkCmdBufBindSamplerDescriptorSet(cmd, sampler_descriptor_mem.getGpuAddr(), sampler_descriptor_capacity);
		// Order this list after everything previously submitted on the (shared) queue,
		// and invalidate caches so earlier lists' copies/uploads/renders are visible.
		// DkInvalidateFlags_Shader: the shader code/data/uniform (constbuf) cache. The
		// CPU rewrites per-frame data in place (dynamic persistent buffers, the
		// push-constant ring, reused pool memory) and lazily uploads new shader code
		// into memory a freed or not-yet-run shader occupied; without this the GPU
		// can keep serving the old contents from that cache. Seen as colour channels
		// lost (Disc Golf City's missing red, blue/cyan/green tints) and black objects,
		// varying from run to run and hidden by anything that slowed shaders down.
		// (Same fix as the Godot 3 port's deko3d_context.cpp.)
		dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Shader | DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors | DkInvalidateFlags_L2Cache);
		_bind_default_textures(cmd);
	}
	return true;
}

// deko3d's bound texture handles persist on the queue ACROSS command lists. A draw
// that samples a slot its own uniform sets never bound would read whatever handle a
// previous list left there -- e.g. a since-freed texture, which page-faults the GPU.
// Reset every texture slot of every stage to a valid default (white) texture at the
// start of each command buffer, mirroring Godot's own "unbound = white" default.
void RenderingDeviceDriverDeko3d::_bind_default_textures(DkCmdBuf p_cmd) {
	if (default_texture == nullptr) {
		TextureFormat tf;
		tf.format = DATA_FORMAT_R8G8B8A8_UNORM;
		tf.width = 4;
		tf.height = 4;
		tf.depth = 1;
		tf.array_layers = 1;
		tf.mipmaps = 1;
		tf.texture_type = TEXTURE_TYPE_2D;
		tf.usage_bits = TEXTURE_USAGE_COLOR_ATTACHMENT_BIT | TEXTURE_USAGE_SAMPLING_BIT;
		default_texture = (TextureInfo *)texture_create(tf, TextureView()).id;
		ERR_FAIL_NULL(default_texture);
		const uint32_t image_slot = _descriptor_alloc(image_descriptor_free, image_descriptor_high_water, image_descriptor_capacity);
		const uint32_t sampler_slot = _descriptor_alloc(sampler_descriptor_free, sampler_descriptor_high_water, sampler_descriptor_capacity);
		ERR_FAIL_COND(image_slot == UINT32_MAX || sampler_slot == UINT32_MAX);
		dk::ImageView view{ default_texture->image };
		((dk::ImageDescriptor *)image_descriptor_cpu)[image_slot].initialize(view);
		dk::Sampler sampler;
		((dk::SamplerDescriptor *)sampler_descriptor_cpu)[sampler_slot].initialize(sampler);
		default_texture_handle = dkMakeTextureHandle(image_slot, sampler_slot);
		default_sampler_slot = sampler_slot;

		// Fill it white once (it lives in GPU-only image memory, so clear it as a
		// render target). Later passes rebind their own render targets.
		DkImageView rt;
		dkImageViewDefaults(&rt, &default_texture->image);
		const DkImageView *rtp = &rt;
		dkCmdBufBindRenderTargets(p_cmd, &rtp, 1, nullptr);
		DkScissor s = { 0, 0, 4, 4 };
		dkCmdBufSetScissors(p_cmd, 0, &s, 1);
		const float white[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
		dkCmdBufClearColor(p_cmd, 0, DkColorMask_RGBA, white);
		dkCmdBufBarrier(p_cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors | DkInvalidateFlags_L2Cache);
	}
	DkResHandle handles[TEXTURE_BINDING_COUNT];
	for (uint32_t i = 0; i < TEXTURE_BINDING_COUNT; i++) {
		handles[i] = default_texture_handle;
	}
	const DkStage stages[] = { DkStage_Vertex, DkStage_Fragment, DkStage_Compute };
	for (DkStage st : stages) {
		dkCmdBufBindTextures(p_cmd, st, 0, handles, TEXTURE_BINDING_COUNT);
	}
}

bool RenderingDeviceDriverDeko3d::command_buffer_begin_secondary(CommandBufferID p_cmd_buffer, RenderPassID p_render_pass, uint32_t p_subpass, FramebufferID p_framebuffer) {
	// Secondary command buffers are not modeled yet.
	return command_buffer_begin(p_cmd_buffer);
}

void RenderingDeviceDriverDeko3d::command_buffer_end(CommandBufferID p_cmd_buffer) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
	_prof_gpu_end(cbi);
	// Finish recording and capture the command list for submission.
	cbi->list = cbi->pool->cmdbuf.finishList();
	if (prof_cb_begin_us) {
		prof_record_us += OS::get_singleton()->get_ticks_usec() - prof_cb_begin_us;
		prof_cb_begin_us = 0;
	}
	if (dbg_cb_events < 80) {
		dbg_cb_events++;
		DK_DIAG_LOG(vformat("deko3d: CB end cb=%d pool=%d list=%d", (int64_t)cbi, (int64_t)cbi->pool, (int64_t)cbi->list));
	}
}

void RenderingDeviceDriverDeko3d::command_buffer_execute_secondary(CommandBufferID p_cmd_buffer, VectorView<CommandBufferID> p_secondary_cmd_buffers) { DEKO3D_TODO(); }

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

	MutexLock queue_lock(status_overlay.queue_mutex);
	status_overlay.clear_target();

	// Tear down any previous swap chain before rebuilding.
	if (sc->valid) {
		sc->swapchain.destroy();
		sc->images.clear();
		for (FramebufferInfo *fb : sc->framebuffers) {
			memdelete(fb);
		}
		for (TextureInfo *ti : sc->image_textures) {
			DK_LIVE_REMOVE(ti);
			memdelete(ti);
		}
		sc->framebuffers.clear();
		sc->image_textures.clear();
		if (sc->render_pass) {
			memdelete(sc->render_pass);
			sc->render_pass = nullptr;
		}
		if (sc->image_mem) {
			sc->image_mem.destroy();
		}
		sc->valid = false;
	}

	const uint32_t width = surface->width;
	const uint32_t height = surface->height;
	ERR_FAIL_COND_V(width == 0 || height == 0, ERR_INVALID_PARAMETER);

	// Color render-target layout matching what the compositor presents.
	// NOTE: no DkImageFlags_HwCompression here. The Switch display controller
	// scans out the raw image bytes; a GPU-compressed present image is read
	// without decompression and shows up as tiled/strided garbage crammed into a
	// corner. Present images must be uncompressed.
	dk::ImageLayout layout;
	dk::ImageLayoutMaker{ device }
			.setFlags(DkImageFlags_UsageRender | DkImageFlags_UsagePresent | DkImageFlags_Usage2DEngine)
			.setFormat(DkImageFormat_RGBA8_Unorm)
			.setDimensions(width, height)
			.initialize(layout);

	const uint64_t image_size = layout.getSize();
	uint32_t image_align = layout.getAlignment();
	// Keep each image slot a multiple of DK_MEMBLOCK_ALIGNMENT so the total
	// block size stays 4 KiB-aligned (deko3d requirement).
	if (image_align < DK_MEMBLOCK_ALIGNMENT) {
		image_align = DK_MEMBLOCK_ALIGNMENT;
	}
	const uint64_t aligned_image_size = (image_size + image_align - 1) & ~uint64_t(image_align - 1);

	// ZeroFillInit: start black. Until the first frame is presented (e.g. while a
	// game's shaders compile on device on its first run, which can take a minute)
	// the screen otherwise shows whatever the memory last held, as colored noise.
	sc->image_mem = dk::MemBlockMaker{ device, (uint32_t)(aligned_image_size * SWAP_CHAIN_IMAGE_COUNT) }
							.setFlags(DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image | DkMemBlockFlags_ZeroFillInit)
							.create();
	if (sc->image_mem) {
		DK_RECORD_ALLOC(sc->image_mem.getGpuAddr(), sc->image_mem.getSize(), "swapchain images");
	}
	ERR_FAIL_COND_V_MSG(!sc->image_mem, ERR_CANT_CREATE, "deko3d: swap chain image memory allocation failed.");

	sc->images.resize(SWAP_CHAIN_IMAGE_COUNT);
	DkImage const *image_ptrs[SWAP_CHAIN_IMAGE_COUNT];
	for (uint32_t i = 0; i < SWAP_CHAIN_IMAGE_COUNT; i++) {
		sc->images[i].initialize(layout, sc->image_mem, i * aligned_image_size);
		image_ptrs[i] = &sc->images[i];
	}

	sc->swapchain = dk::SwapchainMaker{ device, surface->nwindow, image_ptrs, SWAP_CHAIN_IMAGE_COUNT }.create();
	ERR_FAIL_COND_V_MSG(!sc->swapchain, ERR_CANT_CREATE, "deko3d: dkSwapchainCreate failed.");

	// Expose each swapchain image as a real framebuffer + a shared single-color
	// render pass, so the compositor's final composite/blit lands on the image
	// that gets presented (previously acquire returned a fake id and nothing was
	// actually drawn into the presented image).
	sc->render_pass = memnew(RenderPassInfo);
	sc->render_pass->attachments.resize(1);
	{
		Attachment &att = sc->render_pass->attachments[0];
		att.format = DATA_FORMAT_R8G8B8A8_UNORM;
		att.samples = TEXTURE_SAMPLES_1;
		att.load_op = ATTACHMENT_LOAD_OP_DONT_CARE; // Full-screen composite overwrites it.
		att.store_op = ATTACHMENT_STORE_OP_STORE;
	}
	sc->render_pass->color_attachments.push_back(0);
	sc->render_pass->depth_attachment = -1;

	sc->image_textures.resize(SWAP_CHAIN_IMAGE_COUNT);
	sc->framebuffers.resize(SWAP_CHAIN_IMAGE_COUNT);
	for (uint32_t i = 0; i < SWAP_CHAIN_IMAGE_COUNT; i++) {
		TextureInfo *ti = memnew(TextureInfo);
		ti->image = sc->images[i];
		ti->layout = layout;
		ti->dk_format = DkImageFormat_RGBA8_Unorm;
		ti->godot_format = DATA_FORMAT_R8G8B8A8_UNORM;
		ti->width = width;
		ti->height = height;
		ti->owns_memory = false; // Memory belongs to the swapchain image block.
		sc->image_textures[i] = ti;
		DK_LIVE_ADD(ti);

		FramebufferInfo *fb = memnew(FramebufferInfo);
		fb->width = width;
		fb->height = height;
		fb->is_swapchain = true;
		fb->attachments.push_back(TextureID(ti));
		sc->framebuffers[i] = fb;
	}
	print_verbose(vformat("deko3d: swap chain built %dx%d, %d image(s).", width, height, SWAP_CHAIN_IMAGE_COUNT));

	sc->width = width;
	sc->height = height;
	sc->acquired_slot = -1;
	sc->valid = true;

	// Loading screen right away (the engine presents nothing until its shaders
	// are ready), and the target for the compile badge.
	QueueInfo *qi = (QueueInfo *)p_cmd_queue.id;
	if (qi) {
		status_overlay.init(device);
		const DkImage *imgs[SWAP_CHAIN_IMAGE_COUNT];
		for (uint32_t i = 0; i < SWAP_CHAIN_IMAGE_COUNT; i++) {
			imgs[i] = (const DkImage *)&sc->images[i];
		}
		status_overlay.set_target(qi->queue, sc->swapchain, imgs, SWAP_CHAIN_IMAGE_COUNT, width, height, &sc->acquired_slot);
		status_overlay.present_boot();
	}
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
	MutexLock queue_lock(status_overlay.queue_mutex);
	const uint64_t acq_t0 = OS::get_singleton()->get_ticks_usec();
	int slot = qi->queue.acquireImage(sc->swapchain);
	prof_acquire_us += OS::get_singleton()->get_ticks_usec() - acq_t0;
	if (slot < 0) {
		r_resize_required = true;
		return FramebufferID();
	}
	sc->acquired_slot = slot;
	if (slot >= (int)sc->framebuffers.size()) {
		return FramebufferID();
	}
	// Return the real framebuffer wrapping images[slot] so the compositor draws
	// its final composite into the image that will be presented.
	return FramebufferID(sc->framebuffers[slot]);
}

RDD::RenderPassID RenderingDeviceDriverDeko3d::swap_chain_get_render_pass(SwapChainID p_swap_chain) {
	SwapChainInfo *sc = (SwapChainInfo *)p_swap_chain.id;
	ERR_FAIL_NULL_V(sc, RenderPassID());
	return RenderPassID(sc->render_pass);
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
	{
		MutexLock queue_lock(status_overlay.queue_mutex);
		status_overlay.clear_target();
	}
	if (sc->valid) {
		sc->swapchain.destroy();
		for (FramebufferInfo *fb : sc->framebuffers) {
			memdelete(fb);
		}
		for (TextureInfo *ti : sc->image_textures) {
			DK_LIVE_REMOVE(ti);
			memdelete(ti);
		}
		if (sc->render_pass) {
			memdelete(sc->render_pass);
		}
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
	FramebufferInfo *fb = memnew(FramebufferInfo);
	fb->width = p_width;
	fb->height = p_height;
	fb->attachments.resize(p_attachments.size());
	for (uint32_t i = 0; i < p_attachments.size(); i++) {
		fb->attachments[i] = p_attachments[i];
	}
	return FramebufferID(fb);
}

void RenderingDeviceDriverDeko3d::framebuffer_free(FramebufferID p_framebuffer) {
	FramebufferInfo *fb = (FramebufferInfo *)p_framebuffer.id;
	if (fb) {
		memdelete(fb);
	}
}

/****************/
/**** SHADER ****/
/****************/

// DKSH is deko3d's compiled-shader container (produced offline by uam). Layout:
// [control section (control_size bytes, starts with this header)] [code section].
namespace {
struct Deko3dDkshHeader {
	uint32_t magic; // 'DKSH'
	uint32_t header_size;
	uint32_t control_size; // Includes the header; stays in CPU memory.
	uint32_t code_size; // Copied into a GPU "code" memory block.
	uint32_t programs_offset;
	uint32_t num_programs;
};
constexpr uint32_t DKSH_MAGIC = 0x48534b44; // 'DKSH', little-endian.
} // namespace

bool RenderingDeviceDriverDeko3d::_load_dksh(const uint8_t *p_data, uint64_t p_size, dk::Shader &r_shader, GpuAlloc &r_code_block) {
	ERR_FAIL_COND_V(p_size < sizeof(Deko3dDkshHeader), false);
	const Deko3dDkshHeader *hdr = (const Deko3dDkshHeader *)p_data;
	if (hdr->magic != DKSH_MAGIC) {
		// Not a baked DKSH blob. This is the "shaders were not baked with uam"
		// case: deko3d cannot compile at runtime, so we fail with a clear signal.
		ERR_PRINT_ONCE("deko3d: shader is not a DKSH module (neither baked nor compiled on device by uam).");
		return false;
	}
	ERR_FAIL_COND_V(p_size < uint64_t(hdr->control_size) + hdr->code_size, false);

	// The code section lives in a GPU "code" memory block. deko3d forbids the
	// shader code from occupying the last DK_SHADER_CODE_UNUSABLE_SIZE bytes of
	// the block, so over-allocate by that padding (then align to the memblock
	// granularity).
	r_code_block = _gpu_alloc(GPU_ALLOC_CODE, hdr->code_size, DK_SHADER_CODE_ALIGNMENT);
	if (r_code_block) {
		DK_RECORD_ALLOC(r_code_block.getGpuAddr(), r_code_block.getSize(), vformat("shader code %d B", (int)hdr->code_size).utf8().get_data());
	}
	ERR_FAIL_COND_V_MSG(!r_code_block, false, "deko3d: shader code memory allocation failed.");
	memcpy(r_code_block.getCpuAddr(), p_data + hdr->control_size, hdr->code_size);

	// The control section is consumed by dkShaderInitialize (it copies out what it
	// needs), so a temporary CPU copy is sufficient.
	void *control = memalloc(hdr->control_size);
	memcpy(control, p_data, hdr->control_size);

	dk::ShaderMaker maker{ r_code_block.block, (uint32_t)r_code_block.offset };
	maker.control = control;
	dkShaderInitialize(&r_shader, &maker);

	memfree(control);
	return true;
}

RDD::ShaderID RenderingDeviceDriverDeko3d::shader_create_from_container(const Ref<RenderingShaderContainer> &p_shader_container, const Vector<ImmutableSampler> &p_immutable_samplers) {
	ERR_FAIL_COND_V(p_shader_container.is_null(), ShaderID());

	ShaderInfo *si = memnew(ShaderInfo);
	si->reflection = p_shader_container->get_shader_reflection();
	si->name = String(p_shader_container->shader_name.get_data());
	_build_flat_binding_map(si);

	const Vector<RenderingShaderContainer::Shader> &container_shaders = p_shader_container->shaders;
	for (int i = 0; i < container_shaders.size(); i++) {
		const RenderingShaderContainer::Shader &cs = container_shaders[i];

		// Decompress the stage's stored code (the baked DKSH blob).
		Vector<uint8_t> dksh;
		dksh.resize(cs.code_decompressed_size);
		bool ok = p_shader_container->decompress_code(
				cs.code_compressed_bytes.ptr(), cs.code_compressed_bytes.size(), cs.code_compression_flags,
				dksh.ptrw(), cs.code_decompressed_size);
		if (!ok) {
			ERR_PRINT(vformat("deko3d: failed to decompress shader stage %d.", i));
			shader_free(ShaderID(si));
			return ShaderID();
		}

		// Strip the baker's specializable-GLSL trailer (outermost, see SPEC_GLSL_MAGIC):
		// [GLSL bytes, padded to 4][u32 length][MAGIC].
		int64_t dksh_size = dksh.size();
		CharString spec_glsl;
		if (dksh_size >= 8 && *(const uint32_t *)(dksh.ptr() + dksh_size - 4) == SPEC_GLSL_MAGIC) {
			const uint32_t len = *(const uint32_t *)(dksh.ptr() + dksh_size - 8);
			const int64_t padded = ((int64_t)len + 3) & ~int64_t(3);
			if (padded + 8 <= dksh_size) {
				const char *src = (const char *)(dksh.ptr() + dksh_size - 8 - padded);
				spec_glsl = String::utf8(src, (int)len).utf8();
				dksh_size -= padded + 8;
				// constant_id -> GLSL type, from `const <type> <name> = SPIRV_CROSS_CONSTANT_ID_<N>;`.
				const char *p = spec_glsl.get_data();
				while ((p = strstr(p, "= SPIRV_CROSS_CONSTANT_ID_")) != nullptr) {
					const char *line = p;
					while (line > spec_glsl.get_data() && line[-1] != '\n') {
						line--;
					}
					const uint32_t id = (uint32_t)atoi(p + strlen("= SPIRV_CROSS_CONSTANT_ID_"));
					if (strncmp(line, "const ", 6) == 0) {
						const char *t = line + 6;
						const char *te = strchr(t, ' ');
						if (te && te < p) {
							si->spec_types[id] = String::utf8(t, te - t);
						}
					}
					p += 26;
				}
				si->spec_glsl_hash = hash_murmur3_buffer(spec_glsl.get_data(), len, si->spec_glsl_hash ? (uint32_t)si->spec_glsl_hash : HASH_MURMUR3_SEED) | ((uint64_t)len << 32);
			}
		}

		// Strip the baker's sampled-texture table trailer (see TEX_TABLE_MAGIC).
		LocalVector<TexEntry> tex_table;
		if (dksh_size >= 12) {
			// v2: [entries][count][vertex_id_location][MAGIC_V2]; v1: [entries][count][MAGIC].
			const uint32_t *last = (const uint32_t *)(dksh.ptr() + dksh_size - 4);
			const bool v2 = *last == TEX_TABLE_MAGIC_V2;
			const bool v1 = *last == TEX_TABLE_MAGIC;
			if (v2 || v1) {
				const uint32_t n = v2 ? last[-2] : last[-1];
				if (v2 && cs.shader_stage == SHADER_STAGE_VERTEX) {
					si->vertex_id_location = last[-1];
				}
				const int64_t trailer = ((int64_t)n * 6 + (v2 ? 3 : 2)) * (int64_t)sizeof(uint32_t);
				if (trailer <= dksh_size) {
					const uint32_t *e = (const uint32_t *)(dksh.ptr() + dksh_size - trailer);
					for (uint32_t k = 0; k < n; k++) {
						TexEntry te;
						te.binding = e[k * 6 + 0];
						te.count = e[k * 6 + 1];
						te.image_set = e[k * 6 + 2];
						te.image_binding = e[k * 6 + 3];
						te.sampler_set = e[k * 6 + 4];
						te.sampler_binding = e[k * 6 + 5];
						tex_table.push_back(te);
					}
					dksh_size -= trailer;
				}
			}
		}

		dk::Shader stage_shader;
		GpuAlloc code_block;
		if (!_load_dksh(dksh.ptr(), (uint64_t)dksh_size, stage_shader, code_block)) {
			shader_free(ShaderID(si));
			return ShaderID();
		}

		si->stages.push_back(stage_shader);
		si->code_blocks.push_back(code_block);
		si->stage_kinds.push_back(cs.shader_stage);
		si->tex_tables.push_back(std::move(tex_table));
		si->spec_glsl.push_back(spec_glsl);
	}

	si->valid = true;
	return ShaderID(si);
}

void RenderingDeviceDriverDeko3d::shader_free(ShaderID p_shader) {
	ShaderInfo *si = (ShaderInfo *)p_shader.id;
	if (!si) {
		return;
	}
	// Deferred like other GPU memory: in-flight command lists may still run this code.
	for (GpuAlloc &b : si->code_blocks) {
		if (b) {
			_defer_destroy(b);
		}
	}
	for (KeyValue<String, ShaderInfo::SpecVariant *> &kv : si->spec_variants) {
		for (GpuAlloc &b : kv.value->code_blocks) {
			if (b) {
				_defer_destroy(b);
			}
		}
		memdelete(kv.value);
	}
	memdelete(si);
}

void RenderingDeviceDriverDeko3d::shader_destroy_modules(ShaderID p_shader) {
	// Frees the GPU code blocks but keeps the ShaderInfo/reflection alive, matching
	// how RenderingDevice reuses a shader's layout after its modules are gone.
	ShaderInfo *si = (ShaderInfo *)p_shader.id;
	if (!si) {
		return;
	}
	// Deferred like other GPU memory: in-flight command lists may still run this code.
	for (GpuAlloc &b : si->code_blocks) {
		if (b) {
			_defer_destroy(b);
		}
	}
	si->code_blocks.clear();
	si->stages.clear();
	si->stage_kinds.clear();
	si->valid = false;
}

/*********************/
/**** UNIFORM SET ****/
/*********************/

// Shared flat-binding scheme -- MUST stay identical to the baker's derivation in
// rendering_shader_container_deko3d_baker.cpp (_deko3d_bkey/_deko3d_binding_space).
static uint64_t _deko3d_bkey(uint32_t p_set, uint32_t p_binding) {
	return ((uint64_t)p_set << 20) | (uint64_t)p_binding;
}

static int _deko3d_binding_space(RenderingDeviceCommons::UniformType p_type) {
	switch (p_type) {
		// The *_DYNAMIC variants (Godot 4.5+ per-frame buffers: scene data, directional
		// lights, instance data, ...) MUST share their base type's space; leaving them
		// out kept their raw per-set binding, colliding with other sets' buffers.
		case RenderingDeviceCommons::UNIFORM_TYPE_UNIFORM_BUFFER:
		case RenderingDeviceCommons::UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC:
			return 0;
		case RenderingDeviceCommons::UNIFORM_TYPE_STORAGE_BUFFER:
		case RenderingDeviceCommons::UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC:
			return 1;
		case RenderingDeviceCommons::UNIFORM_TYPE_IMAGE:
			return 2;
		case RenderingDeviceCommons::UNIFORM_TYPE_SAMPLER:
		case RenderingDeviceCommons::UNIFORM_TYPE_TEXTURE:
		case RenderingDeviceCommons::UNIFORM_TYPE_SAMPLER_WITH_TEXTURE:
		// Input attachments are sampled as textures under GL/uam (see baker). Must
		// match the baker's _deko3d_binding_space.
		case RenderingDeviceCommons::UNIFORM_TYPE_INPUT_ATTACHMENT:
			return 3;
		default:
			return -1;
	}
}

void RenderingDeviceDriverDeko3d::_build_flat_binding_map(ShaderInfo *p_shader) {
	p_shader->flat_binding.clear();
	for (int space = 0; space < 4; space++) {
		uint32_t counter = 0;
		for (uint32_t set_idx = 0; set_idx < (uint32_t)p_shader->reflection.uniform_sets.size(); set_idx++) {
			const Vector<ShaderUniform> &set = p_shader->reflection.uniform_sets[set_idx];
			for (int j = 0; j < set.size(); j++) {
				if (_deko3d_binding_space(set[j].type) == space) {
					// Space 0 (UBOs) reserves PUSH_CONSTANT_UBO_BINDING and space 1
					// (SSBOs) reserves PUSH_CONSTANT_SSBO_BINDING for push-constant
					// data; skip them so real buffers never collide (matches baker).
					while (space == 0 && (counter == PUSH_CONSTANT_UBO_BINDING || counter == SPEC_CONSTANT_UBO_BINDING)) {
						counter++;
					}
					if (space == 1 && counter == PUSH_CONSTANT_SSBO_BINDING) {
						counter++;
					}
					p_shader->flat_binding[_deko3d_bkey(set_idx, set[j].binding)] = counter++;
				}
			}
		}
	}
}

uint32_t RenderingDeviceDriverDeko3d::_flat_binding(const ShaderInfo *p_shader, uint32_t p_set, uint32_t p_binding) {
	if (p_shader != nullptr) {
		const uint32_t *f = p_shader->flat_binding.getptr(_deko3d_bkey(p_set, p_binding));
		if (f != nullptr) {
			return *f;
		}
	}
	return p_binding;
}

RDD::UniformSetID RenderingDeviceDriverDeko3d::uniform_set_create(VectorView<BoundUniform> p_uniforms, ShaderID p_shader, uint32_t p_set_index, int p_linear_pool_index) {
	UniformSetInfo *us = memnew(UniformSetInfo);
	us->set_index = p_set_index;
	us->uniforms.resize(p_uniforms.size());
	for (uint32_t i = 0; i < p_uniforms.size(); i++) {
		us->uniforms[i] = p_uniforms[i];
	}

	// Sampled textures are NOT resolved here: a shader's texture+sampler pairs can span
	// several uniform sets (e.g. material texture in set 3, sampler in set 1), so they
	// are resolved at draw time from the baked per-stage texture table (see
	// _resolve_textures).
	return UniformSetID(us);
}

void RenderingDeviceDriverDeko3d::uniform_set_free(UniformSetID p_uniform_set) {
	UniformSetInfo *us = (UniformSetInfo *)p_uniform_set.id;
	if (!us) {
		return;
	}
	for (const TextureBinding &tb : us->texture_bindings) {
		_descriptor_release(image_descriptor_free, tb.image_slot);
		_descriptor_release(sampler_descriptor_free, tb.sampler_slot);
	}
	memdelete(us);
}

// Binds UBO/SSBO resources of a uniform set. Texture/image descriptors are the
// separate next chunk.
// NOTE: binding indices come straight from Godot's BoundUniform.binding. This
// must match the GLSL `layout(binding=...)` the shader bake produced; the bake's
// current linear per-type reassignment still needs to be reconciled with this
// (the known bake<->runtime binding-scheme item), which is on-hardware iteration.
void RenderingDeviceDriverDeko3d::_bind_uniform_set_buffers(CommandBufferInfo *p_cbi, const ShaderInfo *p_shader, const UniformSetInfo *p_set, const DkStage *p_stages, uint32_t p_stage_count, uint32_t p_dynamic_offsets, uint32_t &r_dynamic_shift) {
	DkCmdBuf cmd = p_cbi->pool->cmdbuf;
	for (const BoundUniform &u : p_set->uniforms) {
		const bool is_ubo = u.type == UNIFORM_TYPE_UNIFORM_BUFFER || u.type == UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC;
		const bool is_ssbo = u.type == UNIFORM_TYPE_STORAGE_BUFFER || u.type == UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC;
		if (u.type == UNIFORM_TYPE_IMAGE) {
			// Storage images (imageLoad/imageStore). These were never bound before, so
			// every compute shader writing an image (the sky radiance octmap filters,
			// ...) wrote through whatever handle a slot happened to hold: the radiance
			// map stayed empty and sky ambient came out black/blue (Disc Golf City's
			// unlit van and buildings). Binding numbers use the baker's flat image space.
			const uint32_t flat = _flat_binding(p_shader, p_set->set_index, u.binding);
			bool new_slot = false;
			for (uint32_t k = 0; k < u.ids.size(); k++) {
				TextureInfo *ti = (TextureInfo *)u.ids[k].id;
				if (!ti || !DK_LIVE_OK(ti, "storage image", vformat("%s set=%d binding=%d", p_shader ? p_shader->name : String("?"), (int)p_set->set_index, (int)u.binding))) {
					continue;
				}
				const bool had = ti->storage_slot != UINT32_MAX;
				const uint32_t slot = _texture_storage_slot(ti);
				if (slot == UINT32_MAX) {
					continue;
				}
				new_slot |= !had;
				const DkResHandle h = dkMakeImageHandle(slot);
				for (uint32_t s = 0; s < p_stage_count; s++) {
					dkCmdBufBindImages(cmd, p_stages[s], flat + k, &h, 1);
				}
			}
			if (new_slot) {
				// The new descriptor was just written on the CPU.
				dkCmdBufBarrier(cmd, DkBarrier_None, DkInvalidateFlags_Descriptors);
			}
			continue;
		}
		if (!is_ubo && !is_ssbo) {
			continue; // Textures/samplers: resolved at draw time (_resolve_textures).
		}
		const bool is_dynamic = u.type == UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC || u.type == UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC;
		uint32_t frame_idx = 0;
		if (is_dynamic) {
			// 4 bits per dynamic uniform (see uniform_sets_get_dynamic_offsets).
			frame_idx = (p_dynamic_offsets >> r_dynamic_shift) & 0xFu;
			r_dynamic_shift += 4u;
		}
		if (u.ids.is_empty()) {
			continue;
		}
		BufferInfo *b = (BufferInfo *)u.ids[0].id;
		if (!b || !DK_LIVE_OK(b, "uniform buffer", vformat("%s set=%d binding=%d", p_shader ? p_shader->name : String("?"), (int)p_set->set_index, (int)u.binding)) || !b->mem) {
			continue;
		}
		const uint32_t flat = _flat_binding(p_shader, p_set->set_index, u.binding);
		const DkGpuAddr addr = b->mem.getGpuAddr() + (b->dynamic ? (uint64_t)frame_idx * b->size : 0);
		for (uint32_t s = 0; s < p_stage_count; s++) {
			if (is_ubo) {
				dkCmdBufBindUniformBuffer(cmd, p_stages[s], flat, addr, (uint32_t)MIN(b->size, (uint64_t)0x10000));
			} else {
				dkCmdBufBindStorageBuffer(cmd, p_stages[s], flat, addr, (uint32_t)b->size);
			}
		}
	}
}

uint32_t RenderingDeviceDriverDeko3d::uniform_sets_get_dynamic_offsets(VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count) const {
	// 4 bits per dynamic uniform, in set then uniform order (same as Vulkan); decoded
	// in _bind_uniform_set_buffers.
	uint32_t mask = 0u;
	uint32_t shift = 0u;
	for (uint32_t i = 0; i < p_set_count && i < p_uniform_sets.size(); i++) {
		const UniformSetInfo *us = (const UniformSetInfo *)p_uniform_sets[i].id;
		if (!us) {
			continue;
		}
		for (const BoundUniform &u : us->uniforms) {
			if (u.type != UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC && u.type != UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC) {
				continue;
			}
			const BufferInfo *b = u.ids.is_empty() ? nullptr : (const BufferInfo *)u.ids[0].id;
			if (b) {
				mask |= b->frame_idx << shift;
			}
			shift += 4u;
		}
	}
	return mask;
}

void RenderingDeviceDriverDeko3d::command_uniform_set_prepare_for_use(CommandBufferID p_cmd_buffer, UniformSetID p_uniform_set, ShaderID p_shader, uint32_t p_set_index) {}

/******************/
/**** TRANSFER ****/
/******************/

void RenderingDeviceDriverDeko3d::command_clear_buffer(CommandBufferID p_cmd_buffer, BufferID p_buffer, uint64_t p_offset, uint64_t p_size) { DEKO3D_TODO(); }
void RenderingDeviceDriverDeko3d::command_copy_buffer(CommandBufferID p_cmd_buffer, BufferID p_src_buffer, BufferID p_dst_buffer, VectorView<BufferCopyRegion> p_regions) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
	BufferInfo *sb = (BufferInfo *)p_src_buffer.id;
	BufferInfo *db = (BufferInfo *)p_dst_buffer.id;
	if (!sb || !db || !sb->mem || !db->mem) {
		return;
	}
	// Godot uploads index/vertex/uniform/storage buffer data via a CPU-visible
	// staging buffer + this GPU copy. It was a no-op, so every GPU buffer stayed
	// zero (empty indices -> gl_VertexIndex 0, zero UBO matrices, etc.).
	DkCmdBuf cmd = cbi->pool->cmdbuf;
	const DkGpuAddr src_base = sb->mem.getGpuAddr();
	const DkGpuAddr dst_base = db->mem.getGpuAddr();
	for (uint32_t i = 0; i < p_regions.size(); i++) {
		const BufferCopyRegion &r = p_regions[i];
		dkCmdBufCopyBuffer(cmd, src_base + r.src_offset, dst_base + r.dst_offset, (uint32_t)r.size);
	}
}
void RenderingDeviceDriverDeko3d::command_copy_texture(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, VectorView<TextureCopyRegion> p_regions) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
	TextureInfo *st = (TextureInfo *)p_src_texture.id;
	TextureInfo *dt = (TextureInfo *)p_dst_texture.id;
	if (!st || !dt) {
		return;
	}
	{
		static int s_ct = 0;
		if (s_ct < 8) {
			s_ct++;
			DK_DIAG_LOG(vformat("deko3d: copy_texture src=%d dst=%d", st->mem ? (int64_t)st->mem.getGpuAddr() : -1, dt->mem ? (int64_t)dt->mem.getGpuAddr() : -1));
		}
	}
	DkCmdBuf cmd = cbi->pool->cmdbuf;
	// Image-to-image copy (e.g. the mobile renderer moving the tonemapped scene into
	// the viewport texture the compositor samples). Was a no-op, which left that
	// destination uninitialized -> striped/garbage composite for 3D scenes.
	// Mip level is selected by the view; z carries the array layer / 3D slice.
	for (uint32_t i = 0; i < p_regions.size(); i++) {
		const TextureCopyRegion &r = p_regions[i];

		dk::ImageView src_view{ st->image };
		src_view.setMipLevels(st->view_base_mip + r.src_subresources.mipmap);
		DkImageRect src_rect;
		src_rect.x = (uint32_t)r.src_offset.x;
		src_rect.y = (uint32_t)r.src_offset.y;
		src_rect.z = (uint32_t)r.src_offset.z + st->view_base_layer + r.src_subresources.base_layer;
		src_rect.width = (uint32_t)MAX(1, r.size.x);
		src_rect.height = (uint32_t)MAX(1, r.size.y);
		src_rect.depth = (uint32_t)MAX(1, r.size.z);

		dk::ImageView dst_view{ dt->image };
		dst_view.setMipLevels(dt->view_base_mip + r.dst_subresources.mipmap);
		DkImageRect dst_rect;
		dst_rect.x = (uint32_t)r.dst_offset.x;
		dst_rect.y = (uint32_t)r.dst_offset.y;
		dst_rect.z = (uint32_t)r.dst_offset.z + dt->view_base_layer + r.dst_subresources.base_layer;
		dst_rect.width = (uint32_t)MAX(1, r.size.x);
		dst_rect.height = (uint32_t)MAX(1, r.size.y);
		dst_rect.depth = (uint32_t)MAX(1, r.size.z);

		dkCmdBufCopyImage(cmd, &src_view, &src_rect, &dst_view, &dst_rect, 0);
	}
}
void RenderingDeviceDriverDeko3d::command_resolve_texture(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, uint32_t p_src_layer, uint32_t p_src_mipmap, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, uint32_t p_dst_layer, uint32_t p_dst_mipmap) {
	// deko3d textures are created single-sample (sample counts are ignored), so an
	// MSAA "resolve" is a plain same-size copy.
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
	TextureInfo *st = (TextureInfo *)p_src_texture.id;
	TextureInfo *dt = (TextureInfo *)p_dst_texture.id;
	if (!st || !dt) {
		return;
	}
	_copy_whole_image(cbi->pool->cmdbuf, st, dt, p_src_layer, p_src_mipmap, p_dst_layer, p_dst_mipmap);
}

void RenderingDeviceDriverDeko3d::_copy_whole_image(DkCmdBuf p_cmd, TextureInfo *p_src, TextureInfo *p_dst, uint32_t p_src_layer, uint32_t p_src_mip, uint32_t p_dst_layer, uint32_t p_dst_mip) {
	// View-relative indices -> image indices (slice views).
	p_src_mip += p_src->view_base_mip;
	p_src_layer += p_src->view_base_layer;
	p_dst_mip += p_dst->view_base_mip;
	p_dst_layer += p_dst->view_base_layer;
	const uint32_t w = MIN(MAX(1u, p_src->width >> p_src_mip), MAX(1u, p_dst->width >> p_dst_mip));
	const uint32_t h = MIN(MAX(1u, p_src->height >> p_src_mip), MAX(1u, p_dst->height >> p_dst_mip));
	dk::ImageView src_view{ p_src->image };
	src_view.setMipLevels(p_src_mip);
	dk::ImageView dst_view{ p_dst->image };
	dst_view.setMipLevels(p_dst_mip);
	DkImageRect src_rect = { 0, 0, p_src_layer, w, h, 1 };
	DkImageRect dst_rect = { 0, 0, p_dst_layer, w, h, 1 };
	// Make the source's render writes visible before the copy reads them.
	dkCmdBufBarrier(p_cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
	dkCmdBufCopyImage(p_cmd, &src_view, &src_rect, &dst_view, &dst_rect, 0);
	static int s_rs = 0;
	if (s_rs < 6) {
		s_rs++;
		DK_DIAG_LOG(vformat("deko3d: resolve(copy) %dx%d src=%d dst=%d", w, h, p_src->mem ? (int64_t)p_src->mem.getGpuAddr() : -1, p_dst->mem ? (int64_t)p_dst->mem.getGpuAddr() : -1));
	}
}

// Perform the current subpass's MSAA color resolves (as copies; see SubpassData).
void RenderingDeviceDriverDeko3d::_resolve_subpass(CommandBufferInfo *p_cbi) {
	RenderPassInfo *rp = p_cbi->cur_rp;
	FramebufferInfo *fb = p_cbi->cur_fb;
	if (!rp || !fb || p_cbi->cur_subpass >= rp->subpasses.size()) {
		return;
	}
	const SubpassData &sd = rp->subpasses[p_cbi->cur_subpass];
	for (uint32_t i = 0; i < sd.resolve_pairs_src.size(); i++) {
		const uint32_t s = sd.resolve_pairs_src[i];
		const uint32_t d = sd.resolve_pairs_dst[i];
		if (s >= fb->attachments.size() || d >= fb->attachments.size()) {
			continue;
		}
		TextureInfo *st = (TextureInfo *)fb->attachments[s].id;
		TextureInfo *dt = (TextureInfo *)fb->attachments[d].id;
		if (st && dt && st != dt) {
			_copy_whole_image(p_cbi->pool->cmdbuf, st, dt, 0, 0, 0, 0);
		}
	}
}
void RenderingDeviceDriverDeko3d::command_clear_color_texture(CommandBufferID p_cmd_buffer, TextureID p_texture, TextureLayout p_texture_layout, const Color &p_color, const TextureSubresourceRange &p_subresources) {
	// TEMP: log the target addr to see if the composite source is cleared here
	// (this is currently a no-op stub, which would leave it uninitialized).
	TextureInfo *ti = (TextureInfo *)p_texture.id;
	static int s_cc = 0;
	if (s_cc < 8) {
		s_cc++;
		DK_DIAG_LOG(vformat("deko3d: clear_color_texture tex=%d (NO-OP stub)", ti && ti->mem ? (int64_t)ti->mem.getGpuAddr() : -1));
	}
}
void RenderingDeviceDriverDeko3d::command_clear_depth_stencil_texture(CommandBufferID p_cmd_buffer, TextureID p_texture, TextureLayout p_texture_layout, float p_depth, uint8_t p_stencil, const TextureSubresourceRange &p_subresources) { DEKO3D_TODO(); }
void RenderingDeviceDriverDeko3d::command_copy_buffer_to_texture(CommandBufferID p_cmd_buffer, BufferID p_src_buffer, TextureID p_dst_texture, TextureLayout p_dst_texture_layout, VectorView<BufferTextureCopyRegion> p_regions) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
	BufferInfo *sb = (BufferInfo *)p_src_buffer.id;
	TextureInfo *ti = (TextureInfo *)p_dst_texture.id;
	if (!sb || !ti || !DK_LIVE_OK(sb, "upload src buffer", "") || !DK_LIVE_OK(ti, "upload dst texture", "") || !sb->mem) {
		return;
	}
	{
		static int s_b2t = 0;
		if (s_b2t < 8) {
			s_b2t++;
			DK_DIAG_LOG(vformat("deko3d: copy_buffer_to_texture dst=%d %dx%d fmt=%d", ti->mem ? (int64_t)ti->mem.getGpuAddr() : -1, (int)ti->width, (int)ti->height, (int)ti->godot_format));
		}
	}
	DkCmdBuf cmd = cbi->pool->cmdbuf;
	// TODO(deko3d): DkCopyBuf / DkImageRect field names and the mip/layer view
	// setters follow the deko3d header convention; verify on the toolchain.
	for (uint32_t i = 0; i < p_regions.size(); i++) {
		const BufferTextureCopyRegion &r = p_regions[i];

		// View selects the destination mip level; the rect selects the sub-region
		// (z carries the array layer for 2D arrays / depth slice for 3D).
		dk::ImageView view{ ti->image };
		view.setMipLevels(ti->view_base_mip + r.texture_subresource.mipmap);

		DkCopyBuf src;
		src.addr = sb->mem.getGpuAddr() + r.buffer_offset;
		// Godot may pad rows (row_pitch, in bytes); honour it rather than assuming
		// tightly packed data. 0 = tightly packed.
		src.rowLength = (uint32_t)r.row_pitch;
		src.imageHeight = 0;

		// TEMP: dump the first texels Godot hands us (the staging buffer is
		// CPU-written, so this view is reliable) for larger uploads.
		static int s_up = 0;
		if (s_up < 12 && r.texture_region_size.x >= 64 && sb->cpu_addr) {
			s_up++;
			const uint8_t *px = sb->cpu_addr + r.buffer_offset;
			DK_DIAG_LOG(vformat("deko3d: UPLOAD %dx%d fmt=%d mip=%d pitch=%d first texels: %02x %02x %02x %02x | %02x %02x %02x %02x", (int)r.texture_region_size.x, (int)r.texture_region_size.y,
					(int)ti->godot_format, (int)r.texture_subresource.mipmap, (int64_t)r.row_pitch,
					px[0], px[1], px[2], px[3], px[4], px[5], px[6], px[7]));
		}

		if (_diag_dump_enabled() && r.texture_subresource.mipmap == 0 && ti->owns_memory && ti->godot_format == DATA_FORMAT_ETC2_R8G8B8_UNORM_BLOCK &&
				ti->width == 1024 && ti->height == 1024 && ti->mipmaps >= 3 && g_diag_dump_textures.size() < 4 && g_diag_dump_textures.find(ti) < 0) {
			g_diag_dump_textures.push_back(ti);
		}

		DkImageRect rect;
		rect.x = (uint32_t)r.texture_offset.x;
		rect.y = (uint32_t)r.texture_offset.y;
		rect.z = (uint32_t)(r.texture_offset.z) + ti->view_base_layer + r.texture_subresource.layer;
		rect.width = (uint32_t)MAX(1, r.texture_region_size.x);
		rect.height = (uint32_t)MAX(1, r.texture_region_size.y);
		rect.depth = (uint32_t)MAX(1, r.texture_region_size.z);

		dkCmdBufCopyBufferToImage(cmd, &src, &view, &rect, 0);
	}
}
void RenderingDeviceDriverDeko3d::command_copy_texture_to_buffer(CommandBufferID p_cmd_buffer, TextureID p_src_texture, TextureLayout p_src_texture_layout, BufferID p_dst_buffer, VectorView<BufferTextureCopyRegion> p_regions) {
	// Readback (texture_get_data, Viewport::get_texture().get_image(), ...). Mirrors
	// command_copy_buffer_to_texture. Was a stub, so e.g. MoAT's text boards (rendered
	// once in a SubViewport, then baked into an ImageTexture) came back blank.
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
	TextureInfo *ti = (TextureInfo *)p_src_texture.id;
	BufferInfo *db = (BufferInfo *)p_dst_buffer.id;
	if (!ti || !db || !DK_LIVE_OK(ti, "readback src texture", "") || !DK_LIVE_OK(db, "readback dst buffer", "") || !db->mem) {
		return;
	}
	DkCmdBuf cmd = cbi->pool->cmdbuf;
	// The source may have just been rendered to: flush it to memory first.
	dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
	for (uint32_t i = 0; i < p_regions.size(); i++) {
		const BufferTextureCopyRegion &r = p_regions[i];
		dk::ImageView view{ ti->image };
		view.setMipLevels(ti->view_base_mip + r.texture_subresource.mipmap);

		DkCopyBuf dst;
		dst.addr = db->mem.getGpuAddr() + r.buffer_offset;
		dst.rowLength = (uint32_t)r.row_pitch;
		dst.imageHeight = 0;

		DkImageRect rect;
		rect.x = (uint32_t)r.texture_offset.x;
		rect.y = (uint32_t)r.texture_offset.y;
		rect.z = (uint32_t)(r.texture_offset.z) + ti->view_base_layer + r.texture_subresource.layer;
		rect.width = (uint32_t)MAX(1, r.texture_region_size.x);
		rect.height = (uint32_t)MAX(1, r.texture_region_size.y);
		rect.depth = (uint32_t)MAX(1, r.texture_region_size.z);

		dkCmdBufCopyImageToBuffer(cmd, &view, &rect, &dst, 0);
	}
	// Make the written bytes visible to the CPU map / later GPU reads.
	dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_L2Cache);
	static int s_rb = 0;
	if (s_rb < 8) {
		s_rb++;
		DK_DIAG_LOG(vformat("deko3d: readback %dx%d fmt=%d regions=%d pitch=%d", (int)ti->width, (int)ti->height, (int)ti->godot_format, (int)p_regions.size(), p_regions.size() ? (int64_t)p_regions[0].row_pitch : 0));
	}
}

/******************/
/**** PIPELINE ****/
/******************/

// Maps Godot's render primitive to deko3d's. Adjacency/patch topologies aren't
// modeled yet.
static DkPrimitive _deko3d_primitive(RenderingDeviceCommons::RenderPrimitive p_primitive) {
	switch (p_primitive) {
		case RenderingDeviceCommons::RENDER_PRIMITIVE_POINTS:
			return DkPrimitive_Points;
		case RenderingDeviceCommons::RENDER_PRIMITIVE_LINES:
			return DkPrimitive_Lines;
		case RenderingDeviceCommons::RENDER_PRIMITIVE_LINESTRIPS:
			return DkPrimitive_LineStrip;
		case RenderingDeviceCommons::RENDER_PRIMITIVE_TRIANGLES:
			return DkPrimitive_Triangles;
		case RenderingDeviceCommons::RENDER_PRIMITIVE_TRIANGLE_STRIPS:
			return DkPrimitive_TriangleStrip;
		default:
			return DkPrimitive_Triangles;
	}
}

void RenderingDeviceDriverDeko3d::pipeline_free(PipelineID p_pipeline) {
	PipelineInfo *pi = (PipelineInfo *)p_pipeline.id;
	if (pi) {
		// The ShaderInfo is owned separately (shader_free); the pipeline only
		// references it.
		memdelete(pi);
	}
}

void RenderingDeviceDriverDeko3d::command_bind_push_constants(CommandBufferID p_cmd_buffer, ShaderID p_shader, uint32_t p_first_index, VectorView<uint32_t> p_data) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
	ShaderInfo *si = (ShaderInfo *)p_shader.id;
	if (!si || !push_constant_mem || push_constant_cpu == nullptr || p_data.size() == 0) {
		return;
	}
	const uint64_t bytes = (uint64_t)p_data.size() * sizeof(uint32_t);

	// Sub-allocate from the per-frame ring (256-byte aligned for buffer binding).
	const uint64_t align = 256;
	const uint64_t region_base = (uint64_t)push_constant_region * PUSH_CONSTANT_RING_SIZE;
	uint64_t off = (push_constant_offset + align - 1) & ~(align - 1);
	if (off + bytes > region_base + PUSH_CONSTANT_RING_SIZE) {
		WARN_PRINT_ONCE("deko3d: push-constant region for this frame is full; wrapping (may flicker).");
		off = region_base;
	}
	memcpy(push_constant_cpu + off, p_data.ptr(), (size_t)bytes);
	push_constant_offset = off + bytes;

	static int s_pc_logs = 0;
	if (s_pc_logs < 24) {
		s_pc_logs++;
		const float *f = (const float *)p_data.ptr();
		const int nf = (int)p_data.size();
		// For the 80-byte tonemap Params, exposure is float index 10 and
		// output_max_value is index 16; dump enough to see them.
		DK_DIAG_LOG(vformat("deko3d: push_const bytes=%d f0=%f f1=%f f2=%f f3=%f | f10(exp)=%f f11(white)=%f f12=%f f13=%f f14=%f f15=%f f16(omv)=%f", (int)bytes,
				nf > 0 ? f[0] : 0.0, nf > 1 ? f[1] : 0.0, nf > 2 ? f[2] : 0.0, nf > 3 ? f[3] : 0.0,
				nf > 10 ? f[10] : 0.0, nf > 11 ? f[11] : 0.0, nf > 12 ? f[12] : 0.0, nf > 13 ? f[13] : 0.0,
				nf > 14 ? f[14] : 0.0, nf > 15 ? f[15] : 0.0, nf > 16 ? f[16] : 0.0));
	}

	const DkGpuAddr addr = push_constant_mem.getGpuAddr() + off;
	DkCmdBuf cmd = cbi->pool->cmdbuf;
	// Bind the push-constant data at BOTH reserved slots for every stage the shader
	// uses: a UBO at PUSH_CONSTANT_UBO_BINDING (std140-bakeable blocks) and an SSBO
	// at PUSH_CONSTANT_SSBO_BINDING (std430 blocks the bake couldn't express as a
	// UBO). Each shader declares only one of them; binding the other is harmless, so
	// we avoid needing a per-shader UBO-vs-SSBO flag.
	for (ShaderStage sk : si->stage_kinds) {
		DkStage st = DkStage_Vertex;
		switch (sk) {
			case SHADER_STAGE_VERTEX:
				st = DkStage_Vertex;
				break;
			case SHADER_STAGE_FRAGMENT:
				st = DkStage_Fragment;
				break;
			case SHADER_STAGE_COMPUTE:
				st = DkStage_Compute;
				break;
			case SHADER_STAGE_TESSELATION_CONTROL:
				st = DkStage_TessCtrl;
				break;
			case SHADER_STAGE_TESSELATION_EVALUATION:
				st = DkStage_TessEval;
				break;
			default:
				continue;
		}
		dkCmdBufBindUniformBuffer(cmd, st, PUSH_CONSTANT_UBO_BINDING, addr, (uint32_t)bytes);
		dkCmdBufBindStorageBuffer(cmd, st, PUSH_CONSTANT_SSBO_BINDING, addr, (uint32_t)bytes);
	}
}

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
	RenderPassInfo *rp = memnew(RenderPassInfo);
	rp->attachments.resize(p_attachments.size());
	for (uint32_t i = 0; i < p_attachments.size(); i++) {
		rp->attachments[i] = p_attachments[i];
	}

	// TEMP: dump the subpass structure. Godot mobile uses a multi-subpass pass where
	// a later subpass tonemaps the HDR (input attachment) into the LDR output; our
	// single-subpass handling drops it. This confirms the layout and shows which
	// attachment the tonemap subpass writes.
	{
		static int s_rpc = 0;
		if (s_rpc < 8) {
			s_rpc++;
			String s;
			for (uint32_t i = 0; i < p_subpasses.size(); i++) {
				String cols;
				for (const AttachmentReference &cr : p_subpasses[i].color_references) {
					cols += vformat("%d,", (int)cr.attachment);
				}
				String ins;
				for (const AttachmentReference &ir : p_subpasses[i].input_references) {
					ins += vformat("%d,", (int)ir.attachment);
				}
				s += vformat(" [sp%d col={%s} in={%s} ds=%d]", (int)i, cols, ins, (int)p_subpasses[i].depth_stencil_reference.attachment);
			}
			DK_DIAG_LOG(vformat("deko3d: render_pass_create atts=%d subpasses=%d%s", (int)p_attachments.size(), (int)p_subpasses.size(), s));
		}
	}

	// Store every subpass. Godot mobile uses a 2nd subpass to tonemap the HDR (read
	// as an input attachment) into the LDR output; command_next_render_subpass
	// replays these to rebind targets + input textures.
	rp->subpasses.resize(p_subpasses.size());
	for (uint32_t s = 0; s < p_subpasses.size(); s++) {
		const Subpass &sp = p_subpasses[s];
		SubpassData &sd = rp->subpasses[s];
		for (const AttachmentReference &ref : sp.color_references) {
			if (ref.attachment != AttachmentReference::UNUSED) {
				sd.color_attachments.push_back(ref.attachment);
			}
		}
		for (const AttachmentReference &ref : sp.input_references) {
			if (ref.attachment != AttachmentReference::UNUSED) {
				sd.input_attachments.push_back(ref.attachment);
			}
		}
		sd.depth_attachment = (sp.depth_stencil_reference.attachment != AttachmentReference::UNUSED) ? (int32_t)sp.depth_stencil_reference.attachment : -1;
		// MSAA color resolves: resolve_references[k] pairs with color_references[k].
		for (uint32_t k = 0; k < sp.resolve_references.size() && k < sp.color_references.size(); k++) {
			const uint32_t src = sp.color_references[k].attachment;
			const uint32_t dst = sp.resolve_references[k].attachment;
			if (src != AttachmentReference::UNUSED && dst != AttachmentReference::UNUSED) {
				sd.resolve_pairs_src.push_back(src);
				sd.resolve_pairs_dst.push_back(dst);
			}
		}
		// Depth resolve is not supported (depth can't go through the 2D engine); warn once.
		if (sp.depth_resolve_reference.attachment != AttachmentReference::UNUSED) {
			static bool s_warned = false;
			if (!s_warned) {
				s_warned = true;
				WARN_PRINT("deko3d: MSAA depth resolve requested but not implemented; resolved depth will be stale.");
			}
		}
	}
	// Subpass 0's color/depth kept for the existing begin-pass path.
	if (!rp->subpasses.is_empty()) {
		rp->color_attachments = rp->subpasses[0].color_attachments;
		rp->depth_attachment = rp->subpasses[0].depth_attachment;
	}
	return RenderPassID(rp);
}

void RenderingDeviceDriverDeko3d::render_pass_free(RenderPassID p_render_pass) {
	RenderPassInfo *rp = (RenderPassInfo *)p_render_pass.id;
	if (rp) {
		memdelete(rp);
	}
}

void RenderingDeviceDriverDeko3d::command_begin_render_pass(CommandBufferID p_cmd_buffer, RenderPassID p_render_pass, FramebufferID p_framebuffer, CommandBufferType p_cmd_buffer_type, const Rect2i &p_rect, VectorView<RenderPassClearValue> p_clear_values) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	RenderPassInfo *rp = (RenderPassInfo *)p_render_pass.id;
	FramebufferInfo *fb = (FramebufferInfo *)p_framebuffer.id;
	// TEMP: log EVERY begin-render-pass attempt (before the null-checks below) so we
	// can see the tonemap/post-process pass even if it bails here. attach0 is the
	// framebuffer's first attachment GPU addr (the tonemap should target the LDR
	// viewport texture 21531066368).
	{
		static int s_bp_all = 0;
		if (s_bp_all < 30) {
			s_bp_all++;
			int64_t a0 = -1;
			int natt = -1;
			if (fb) {
				natt = (int)fb->attachments.size();
				if (!fb->attachments.is_empty()) {
					TextureInfo *ti0 = (TextureInfo *)fb->attachments[0].id;
					a0 = (ti0 && ti0->mem) ? (int64_t)ti0->mem.getGpuAddr() : -1;
				}
			}
			DK_DIAG_LOG(vformat("deko3d: begin_render_pass ATTEMPT rp=%d fb=%d natt=%d attach0=%d", rp ? 1 : 0, fb ? 1 : 0, natt, a0));
		}
	}
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
	ERR_FAIL_NULL(rp);
	ERR_FAIL_NULL(fb);
	DkCmdBuf cmd = cbi->pool->cmdbuf;
	cbi->current_fb_is_swapchain = fb->is_swapchain;
	// Remember state for multi-subpass transitions (command_next_render_subpass).
	cbi->cur_rp = rp;
	cbi->cur_fb = fb;
	cbi->cur_subpass = 0;
	cbi->cur_render_area = p_rect;
	prof_passes++;
	if (prof_capturing && prof_pass_list.size() < PROF_MAX_PASSES) {
		ProfPass pp;
		pp.w = p_rect.size.x;
		pp.h = p_rect.size.y;
		pp.colors = (int)rp->color_attachments.size();
		pp.depth = rp->depth_attachment >= 0 && rp->depth_attachment < (int32_t)fb->attachments.size();
		pp.swapchain = fb->is_swapchain;
		if (!rp->color_attachments.is_empty() && rp->color_attachments[0] < (uint32_t)fb->attachments.size()) {
			const TextureInfo *ti0 = (const TextureInfo *)fb->attachments[rp->color_attachments[0]].id;
			pp.fmt0 = ti0 ? (int)ti0->godot_format : -1;
		}
		pp.draws_start = dbg_sum_draws;
		for (uint32_t li = 0; li < prof_label_stack.size(); li++) { // "outer > inner"
			pp.label += (li ? " > " : "") + prof_label_stack[li];
		}
		_prof_timestamp(cmd, prof_pass_list.size() * 2);
		prof_pass_list.push_back(pp);
	}
#ifdef DEKO3D_DIAG
	_dbg_skip_mask(); // Ensures the debug args are parsed.
	if (dbg_overlay_w > 0 && !fb->is_swapchain && !rp->color_attachments.is_empty() && rp->color_attachments[0] < (uint32_t)fb->attachments.size()) {
		TextureInfo *cti = (TextureInfo *)fb->attachments[rp->color_attachments[0]].id;
		if (cti && (int)cti->width == dbg_overlay_w && (int)cti->height == dbg_overlay_h) {
			dbg_overlay_src = cti;
		}
	}
	dbg_sum_passes++;
	if (fb->is_swapchain) {
		dbg_sum_swapchain_passes++;
	}
	{
		const uint64_t key = ((uint64_t)p_rect.size.width << 32) | (uint32_t)p_rect.size.height;
		uint32_t *c = dbg_sum_pass_sizes.getptr(key);
		if (c) {
			(*c)++;
		} else {
			dbg_sum_pass_sizes[key] = 1;
		}
	}
#endif

	// Build image views for the bound color + depth attachments. Use the plain
	// C DkImageView struct (dk::ImageView has no default constructor) filled via
	// dkImageViewDefaults.
	DkImageView color_views[8] = {};
	const DkImageView *color_ptrs[8];
	uint32_t color_count = 0;
	for (uint32_t ci : rp->color_attachments) {
		if (ci >= (uint32_t)fb->attachments.size() || color_count >= 8) {
			continue;
		}
		TextureInfo *ti = (TextureInfo *)fb->attachments[ci].id;
		if (!ti) {
			continue;
		}
		dkImageViewDefaults(&color_views[color_count], &ti->image);
		DEKO3D_APPLY_VIEW_RANGE(color_views[color_count], ti);
		color_ptrs[color_count] = &color_views[color_count];
		color_count++;
	}

	DkImageView depth_view = {};
	const DkImageView *depth_ptr = nullptr;
	if (rp->depth_attachment >= 0 && rp->depth_attachment < (int32_t)fb->attachments.size()) {
		TextureInfo *ti = (TextureInfo *)fb->attachments[rp->depth_attachment].id;
		if (ti) {
			dkImageViewDefaults(&depth_view, &ti->image);
			DEKO3D_APPLY_VIEW_RANGE(depth_view, ti);
			depth_ptr = &depth_view;
		}
	}

	dkCmdBufBindRenderTargets(cmd, color_ptrs, color_count, depth_ptr);

	// Viewport + scissor to the render area. Godot uses Vulkan's Y-down clip space,
	// but deko3d 0.5.0 is Y-up and has no YAxisPointsDown device flag. A
	// negative-height viewport (the usual Vulkan trick) is mishandled by 0.5.0 and
	// degenerates every primitive, so instead we keep a positive-height viewport and
	// flip Y with a viewport swizzle (NegativeY), which 0.5.0 handles correctly.
	DkViewport viewport = { (float)p_rect.position.x, (float)p_rect.position.y, (float)p_rect.size.width, (float)p_rect.size.height, 0.0f, 1.0f };
	DkScissor scissor = { (uint32_t)p_rect.position.x, (uint32_t)p_rect.position.y, (uint32_t)p_rect.size.width, (uint32_t)p_rect.size.height };
	dkCmdBufSetViewports(cmd, 0, &viewport, 1);
	dkCmdBufSetScissors(cmd, 0, &scissor, 1);
	const DkViewportSwizzle y_flip = { DkSwizzle_PositiveX, DkSwizzle_NegativeY, DkSwizzle_PositiveZ, DkSwizzle_PositiveW };
	dkCmdBufSetViewportSwizzles(cmd, 0, &y_flip, 1);

	// Apply CLEAR load ops.
	for (uint32_t k = 0; k < color_count; k++) {
		const uint32_t ci = rp->color_attachments[k];
		if (rp->attachments[ci].load_op == ATTACHMENT_LOAD_OP_CLEAR && ci < p_clear_values.size()) {
			dkCmdBufClearColor(cmd, k, DkColorMask_RGBA, &p_clear_values[ci].color);
		}
	}
	if (rp->depth_attachment >= 0 && (uint32_t)rp->depth_attachment < p_clear_values.size()) {
		const Attachment &da = rp->attachments[rp->depth_attachment];
		if (da.load_op == ATTACHMENT_LOAD_OP_CLEAR) {
			const RenderPassClearValue &cv = p_clear_values[rp->depth_attachment];
			dkCmdBufClearDepthStencil(cmd, true, cv.depth, 0xFF, (uint8_t)cv.stencil);
		}
	}


	// TEMP diagnostic: map each render pass (target formats/sizes + load ops) to
	// find why the 3D scene never reaches the composited output. load_op: 0=LOAD,
	// 1=CLEAR, 2=DONT_CARE. Colors listed as [godot_fmt WxH load].
	static int s_rp_logs = 0;
	if (s_rp_logs < 12) {
		s_rp_logs++;
		String cols;
		for (uint32_t k = 0; k < color_count; k++) {
			const uint32_t ci = rp->color_attachments[k];
			TextureInfo *ti = (TextureInfo *)fb->attachments[ci].id;
			String clr;
			if (rp->attachments[ci].load_op == ATTACHMENT_LOAD_OP_CLEAR && ci < p_clear_values.size()) {
				const Color &c = p_clear_values[ci].color;
				clr = vformat(" clr=(%.2f,%.2f,%.2f,%.2f)", c.r, c.g, c.b, c.a);
			}
			cols += vformat("[%d %dx%d L%d addr=%d%s]", ti ? (int)ti->godot_format : -1, ti ? (int)ti->width : 0, ti ? (int)ti->height : 0, (int)rp->attachments[ci].load_op, ti && ti->mem ? (int64_t)ti->mem.getGpuAddr() : -1, clr);
		}
		int dfmt = -1, dlop = -1;
		if (rp->depth_attachment >= 0 && rp->depth_attachment < (int32_t)fb->attachments.size()) {
			TextureInfo *dti = (TextureInfo *)fb->attachments[rp->depth_attachment].id;
			dfmt = dti ? (int)dti->godot_format : -1;
			dlop = (int)rp->attachments[rp->depth_attachment].load_op;
		}
		DK_DIAG_LOG(vformat("deko3d: begin_pass cb=%d sc=%d area=%dx%d colors=%d %s depth[%d L%d]",
				(int64_t)cbi, (int)fb->is_swapchain, p_rect.size.width, p_rect.size.height, (int)color_count, cols, dfmt, dlop));
	}
}

void RenderingDeviceDriverDeko3d::command_end_render_pass(CommandBufferID p_cmd_buffer) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
	DkCmdBuf cmd = cbi->pool->cmdbuf;
	// Order this pass's color/depth writes before any LATER pass samples the rendered
	// target as a texture. deko3d keeps freshly-rendered color in the tile/L2 cache;
	// without flushing it to memory and invalidating the texture/L2 caches, a
	// subsequent sample of the render target comes back black. Godot's mobile renderer
	// runs the scene, tonemap and composite as SEPARATE render passes that each
	// render-to-texture, so this barrier must fire at the end of EVERY pass (the old
	// barrier lived in command_next_render_subpass, which the separate-pass path never
	// calls, leaving every render-target read stale -> black).
	_resolve_subpass(cbi); // MSAA color resolves (copies) for the last subpass.
	dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors | DkInvalidateFlags_L2Cache);
	if (prof_capturing && !prof_pass_list.is_empty()) {
		ProfPass &pp = prof_pass_list[prof_pass_list.size() - 1];
		pp.draws = dbg_sum_draws - pp.draws_start;
		_prof_timestamp(cmd, (prof_pass_list.size() - 1) * 2 + 1);
	}

#ifdef DEKO3D_DIAG
	// Debug overlay ('++ deko3d-overlay=WxH'): show the chosen offscreen target raw.
	if (dbg_overlay_src && cbi->cur_fb && cbi->cur_fb->is_swapchain && !cbi->cur_fb->attachments.is_empty()) {
		TextureInfo *sc_ti = (TextureInfo *)cbi->cur_fb->attachments[0].id;
		if (sc_ti) {
			dk::ImageView src_view{ dbg_overlay_src->image };
			dk::ImageView dst_view{ sc_ti->image };
			const uint32_t w = MIN(dbg_overlay_src->width, 1280u);
			const uint32_t h = MIN(dbg_overlay_src->height, 720u);
			DkImageRect r = { 0, 0, 0, w, h, 1 };
			dkCmdBufBlitImage(cmd, &src_view, &r, &dst_view, &r, 0, 0);
			dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
		}
	}
#endif
}
void RenderingDeviceDriverDeko3d::command_next_render_subpass(CommandBufferID p_cmd_buffer, CommandBufferType p_cmd_buffer_type) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
	RenderPassInfo *rp = cbi->cur_rp;
	FramebufferInfo *fb = cbi->cur_fb;
	if (!rp || !fb) {
		return;
	}
	DkCmdBuf cmd = cbi->pool->cmdbuf;

	// Order the previous subpass's color writes before this subpass reads them as a
	// texture (deko3d has no tile-local input attachments, so the tonemap samples the
	// HDR as a normal texture). This requires the color to actually reach memory and
	// the texture/L2 caches to be invalidated -- DkBarrier_Fragments + image-cache
	// invalidate alone leaves the data in the tile/L2 cache and the read comes back
	// black. Use a full barrier and invalidate the image, descriptor and L2 caches.
	_resolve_subpass(cbi); // MSAA color resolves for the subpass that just ended.
	dkCmdBufBarrier(cmd, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors | DkInvalidateFlags_L2Cache);

	cbi->cur_subpass++;
	if (cbi->cur_subpass >= rp->subpasses.size()) {
		return;
	}
	const SubpassData &sd = rp->subpasses[cbi->cur_subpass];

	// Bind this subpass's color + depth render targets (e.g. the tonemap subpass
	// switches the target to the LDR output attachment). The input attachment (the
	// HDR) is delivered to the shader as a sampled texture via the uniform set.
	DkImageView color_views[8] = {};
	const DkImageView *color_ptrs[8];
	uint32_t color_count = 0;
	for (uint32_t ci : sd.color_attachments) {
		if (ci >= (uint32_t)fb->attachments.size() || color_count >= 8) {
			continue;
		}
		TextureInfo *ti = (TextureInfo *)fb->attachments[ci].id;
		if (!ti) {
			continue;
		}
		dkImageViewDefaults(&color_views[color_count], &ti->image);
		DEKO3D_APPLY_VIEW_RANGE(color_views[color_count], ti);
		color_ptrs[color_count] = &color_views[color_count];
		color_count++;
	}
	DkImageView depth_view = {};
	const DkImageView *depth_ptr = nullptr;
	if (sd.depth_attachment >= 0 && sd.depth_attachment < (int32_t)fb->attachments.size()) {
		TextureInfo *ti = (TextureInfo *)fb->attachments[sd.depth_attachment].id;
		if (ti) {
			dkImageViewDefaults(&depth_view, &ti->image);
			DEKO3D_APPLY_VIEW_RANGE(depth_view, ti);
			depth_ptr = &depth_view;
		}
	}
	dkCmdBufBindRenderTargets(cmd, color_ptrs, color_count, depth_ptr);

	const Rect2i &r = cbi->cur_render_area;
	DkViewport viewport = { (float)r.position.x, (float)r.position.y, (float)r.size.width, (float)r.size.height, 0.0f, 1.0f };
	DkScissor scissor = { (uint32_t)r.position.x, (uint32_t)r.position.y, (uint32_t)r.size.width, (uint32_t)r.size.height };
	dkCmdBufSetViewports(cmd, 0, &viewport, 1);
	dkCmdBufSetScissors(cmd, 0, &scissor, 1);
	const DkViewportSwizzle y_flip = { DkSwizzle_PositiveX, DkSwizzle_NegativeY, DkSwizzle_PositiveZ, DkSwizzle_PositiveW };
	dkCmdBufSetViewportSwizzles(cmd, 0, &y_flip, 1);

	static int s_sp_logs = 0;
	if (s_sp_logs < 12) {
		s_sp_logs++;
		int64_t a0 = -1;
		if (!sd.color_attachments.is_empty() && sd.color_attachments[0] < (uint32_t)fb->attachments.size()) {
			TextureInfo *ti0 = (TextureInfo *)fb->attachments[sd.color_attachments[0]].id;
			a0 = (ti0 && ti0->mem) ? (int64_t)ti0->mem.getGpuAddr() : -1;
		}
		DK_DIAG_LOG(vformat("deko3d: next_subpass -> %d colors=%d color0_addr=%d inputs=%d", (int)cbi->cur_subpass, (int)color_count, a0, (int)sd.input_attachments.size()));
	}
}
void RenderingDeviceDriverDeko3d::command_render_set_viewport(CommandBufferID p_cmd_buffer, VectorView<Rect2i> p_viewports) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
	if (p_viewports.size() == 0) {
		return;
	}
	LocalVector<DkViewport> viewports;
	viewports.resize(p_viewports.size());
	for (uint32_t i = 0; i < p_viewports.size(); i++) {
		const Rect2i &r = p_viewports[i];
		// Positive height + NegativeY swizzle below (see command_begin_render_pass).
		viewports[i] = { (float)r.position.x, (float)r.position.y, (float)r.size.width, (float)r.size.height, 0.0f, 1.0f };
	}
	// TEMP diagnostic: log the first several viewports the RD sets, to check
	// whether draws are being confined to a tiny region.
	static int s_vp_logs = 0;
	if (s_vp_logs < 12 && p_viewports.size() > 0) {
		s_vp_logs++;
		DK_DIAG_LOG(vformat("deko3d: set_viewport -> pos(%d,%d) size(%d,%d)", p_viewports[0].position.x, p_viewports[0].position.y, p_viewports[0].size.width, p_viewports[0].size.height));
	}
	dkCmdBufSetViewports(cbi->pool->cmdbuf, 0, viewports.ptr(), viewports.size());
	LocalVector<DkViewportSwizzle> swizzles;
	swizzles.resize(p_viewports.size());
	for (uint32_t i = 0; i < p_viewports.size(); i++) {
		swizzles[i] = { DkSwizzle_PositiveX, DkSwizzle_NegativeY, DkSwizzle_PositiveZ, DkSwizzle_PositiveW };
	}
	dkCmdBufSetViewportSwizzles(cbi->pool->cmdbuf, 0, swizzles.ptr(), swizzles.size());
}

void RenderingDeviceDriverDeko3d::command_render_set_scissor(CommandBufferID p_cmd_buffer, VectorView<Rect2i> p_scissors) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
	if (p_scissors.size() == 0) {
		return;
	}
	LocalVector<DkScissor> scissors;
	scissors.resize(p_scissors.size());
	for (uint32_t i = 0; i < p_scissors.size(); i++) {
		const Rect2i &r = p_scissors[i];
		scissors[i] = { (uint32_t)r.position.x, (uint32_t)r.position.y, (uint32_t)r.size.width, (uint32_t)r.size.height };
	}
	static int s_sc_logs = 0;
	if (s_sc_logs < 12 && p_scissors.size() > 0) {
		s_sc_logs++;
		DK_DIAG_LOG(vformat("deko3d: set_scissor -> pos(%d,%d) size(%d,%d)", p_scissors[0].position.x, p_scissors[0].position.y, p_scissors[0].size.width, p_scissors[0].size.height));
	}
	dkCmdBufSetScissors(cbi->pool->cmdbuf, 0, scissors.ptr(), scissors.size());
}
void RenderingDeviceDriverDeko3d::command_render_clear_attachments(CommandBufferID p_cmd_buffer, VectorView<AttachmentClear> p_attachment_clears, VectorView<Rect2i> p_rects) { DEKO3D_TODO(); }
void RenderingDeviceDriverDeko3d::command_bind_render_pipeline(CommandBufferID p_cmd_buffer, PipelineID p_pipeline) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	PipelineInfo *pi = (PipelineInfo *)p_pipeline.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
	ERR_FAIL_NULL(pi);
	ERR_FAIL_NULL(pi->shader);
	prof_pipeline_binds++;

	DkShader const *shader_ptrs[8];
	uint32_t shader_count = 0;
	const LocalVector<dk::Shader> &stages = pi->spec_stages ? *pi->spec_stages : pi->shader->stages;
	for (uint32_t i = 0; i < stages.size() && shader_count < 8; i++) {
		shader_ptrs[shader_count++] = &stages[i];
	}

	// A material/shader that failed to bake has no stages; recording draws for it
	// makes deko3d dereference a null shader at submit. Gate draws on this.
	cbi->render_shader_valid = shader_count > 0;
	if (!cbi->render_shader_valid) {
		return;
	}

	dkCmdBufBindShaders(cbi->pool->cmdbuf, DkStageFlag_GraphicsMask, shader_ptrs, shader_count);
	cbi->gfx_shader = pi->shader;
	cbi->gfx_tex_dirty = true;
	cbi->gfx_sets_checked = false;
	if (pi->spec_addr) {
		// This pipeline's specialization-constant values (see SPEC_CONSTANT_UBO_BINDING).
		dkCmdBufBindUniformBuffer(cbi->pool->cmdbuf, DkStage_Vertex, SPEC_CONSTANT_UBO_BINDING, pi->spec_addr, SPEC_CONSTANT_BLOCK_SIZE);
		dkCmdBufBindUniformBuffer(cbi->pool->cmdbuf, DkStage_Fragment, SPEC_CONSTANT_UBO_BINDING, pi->spec_addr, SPEC_CONSTANT_BLOCK_SIZE);
	}
	dkCmdBufBindRasterizerState(cbi->pool->cmdbuf, &pi->rasterizer);
	dkCmdBufBindColorState(cbi->pool->cmdbuf, &pi->color);
	dkCmdBufBindColorWriteState(cbi->pool->cmdbuf, &pi->color_write);
	if (pi->blend_count > 0) {
		dkCmdBufBindBlendStates(cbi->pool->cmdbuf, 0, pi->blend, pi->blend_count);
	}
	dkCmdBufBindDepthStencilState(cbi->pool->cmdbuf, &pi->depth_stencil);

	// Vertex input layout for this pipeline, plus the synthesized vertex-ID
	// attribute at VERTEX_ID_LOCATION (fed by vertex_id_mem). The baker rewrote
	// gl_VertexIndex into that Location input; shaders that don't use it simply
	// don't read the attribute, so this is harmless for real-geometry pipelines.
	//
	// IMPORTANT: DkVtxAttribState has anonymous padding bits that deko3d does NOT
	// ignore -- leaving them uninitialized causes GPU method errors ([b197:458]).
	// Zero-initialize the whole arrays so every entry (including unused gap
	// locations, which become type=None = disabled) has clean padding.
	DkVtxAttribState attribs[DK_MAX_VERTEX_ATTRIBS] = {};
	DkVtxBufferState bufstates[DK_MAX_VERTEX_BUFFERS] = {};
	uint32_t attrib_count = 0;
	uint32_t bufstate_count = 0;
	const bool bufferless = (pi->vertex_format == nullptr);
	if (!bufferless) {
		for (uint32_t i = 0; i < pi->vertex_format->attribs.size() && i < DK_MAX_VERTEX_ATTRIBS; i++) {
			attribs[i] = pi->vertex_format->attribs[i];
		}
		attrib_count = MIN((uint32_t)pi->vertex_format->attribs.size(), (uint32_t)DK_MAX_VERTEX_ATTRIBS);
		for (uint32_t i = 0; i < pi->vertex_format->buffers.size() && i < DK_MAX_VERTEX_BUFFERS; i++) {
			bufstates[i] = pi->vertex_format->buffers[i];
		}
		bufstate_count = MIN((uint32_t)pi->vertex_format->buffers.size(), (uint32_t)DK_MAX_VERTEX_BUFFERS);
	}
	{
		// The baker rewrote gl_VertexIndex into a Location input (deko3d doesn't
		// provide it), fed by the [0,1,2,...] ID buffer. Bind it for EVERY pipeline:
		// Godot's 2D rect batches have a vertex format (per-instance attributes) AND
		// build the quad from gl_VertexIndex -- binding it only for format-less
		// pipelines collapsed every ColorRect/TextureRect/text quad to a point. It
		// lives at the last location/slot so it never collides with real attributes.
		// Fill any unused locations below it with valid constant-zero attributes.
		const uint32_t vid_loc = pi->shader->vertex_id_location;
		if (vid_loc < DK_MAX_VERTEX_ATTRIBS) {
			for (uint32_t i = attrib_count; i < vid_loc; i++) {
				attribs[i] = {};
				attribs[i].isFixed = 1;
				attribs[i].size = DkVtxAttribSize_1x32;
				attribs[i].type = DkVtxAttribType_Float;
			}
			attribs[vid_loc] = {};
			attribs[vid_loc].bufferId = VERTEX_ID_BUFFER_SLOT;
			attribs[vid_loc].offset = 0;
			attribs[vid_loc].size = DkVtxAttribSize_1x32;
			attribs[vid_loc].type = DkVtxAttribType_Uint;
			attrib_count = MAX(attrib_count, vid_loc + 1);
			bufstates[VERTEX_ID_BUFFER_SLOT].stride = sizeof(uint32_t); // element N -> value N
			bufstates[VERTEX_ID_BUFFER_SLOT].divisor = 0;
			bufstate_count = MAX(bufstate_count, VERTEX_ID_BUFFER_SLOT + 1);
		}
	}

	cbi->vtx_needed_mask = 0;
	if (!bufferless) {
		for (uint32_t i = 0; i < pi->vertex_format->attribs.size() && i < DK_MAX_VERTEX_ATTRIBS; i++) {
			const DkVtxAttribState &a = pi->vertex_format->attribs[i];
			if (!a.isFixed) {
				cbi->vtx_needed_mask |= 1u << a.bufferId;
			}
		}
	}
	dkCmdBufBindVtxAttribState(cbi->pool->cmdbuf, attribs, attrib_count);
	dkCmdBufBindVtxBufferState(cbi->pool->cmdbuf, bufstates, bufstate_count);
	if (vertex_id_mem) {
		dkCmdBufBindVtxBuffer(cbi->pool->cmdbuf, VERTEX_ID_BUFFER_SLOT, vertex_id_mem.getGpuAddr(), (uint32_t)((uint64_t)VERTEX_ID_COUNT * sizeof(uint32_t)));
	}

	// Remembered for the draw command (deko3d takes the primitive at draw time).
	cbi->bound_primitive = pi->primitive;

	static int s_pipe_logs = 0;
	if (s_pipe_logs < 40) {
		s_pipe_logs++;
		DK_DIAG_LOG(vformat("deko3d: bind pipeline stages=%d vtxfmt=%s prim=%d", (int)shader_count,
				(pi->vertex_format && !pi->vertex_format->attribs.is_empty()) ? "yes" : "none", (int)pi->primitive));
	}
}
void RenderingDeviceDriverDeko3d::command_bind_render_uniform_sets(CommandBufferID p_cmd_buffer, VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count, uint32_t p_dynamic_offsets) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
	const DkStage graphics_stages[] = { DkStage_Vertex, DkStage_Fragment };
	const ShaderInfo *si = (const ShaderInfo *)p_shader.id;
	uint32_t dyn_shift = 0;
	prof_set_binds += p_set_count;
	for (uint32_t s = 0; s < p_set_count && s < p_uniform_sets.size(); s++) {
		UniformSetInfo *us = (UniformSetInfo *)p_uniform_sets[s].id;
		if (us) {
			_bind_uniform_set_buffers(cbi, si, us, graphics_stages, 2, p_dynamic_offsets, dyn_shift);
		}
		if (p_first_set_index + s < MAX_BOUND_SETS) {
			cbi->gfx_sets[p_first_set_index + s] = us;
			cbi->gfx_tex_dirty = true;
			cbi->gfx_sets_checked = false;
		}
	}
}
bool RenderingDeviceDriverDeko3d::_draw_resources_ok(CommandBufferInfo *p_cbi, const ShaderInfo *p_shader, UniformSetInfo *const *p_sets, bool p_indexed, bool p_compute, bool &r_sets_checked) {
	if (p_shader == nullptr) {
		return false;
	}
	const char *missing = nullptr;
	int miss_set = -1, miss_binding = -1;
	if (!p_compute) {
		const uint32_t lacking = p_cbi->vtx_needed_mask & ~p_cbi->vtx_bound_mask;
		if (lacking) {
			missing = "vertex buffer";
			miss_binding = __builtin_ctz(lacking);
		} else if (p_indexed && !p_cbi->idx_bound) {
			missing = "index buffer";
		}
	}
	// The set walk below costs ~0.3 us a draw and only changes when a shader or
	// set is bound, so it runs once per binding change (KFS: 10k draws a frame).
	const bool check_sets = !missing && !r_sets_checked;
	for (int s = 0; check_sets && !missing && s < p_shader->reflection.uniform_sets.size(); s++) {
		const Vector<ShaderUniform> &set = p_shader->reflection.uniform_sets[s];
		for (int k = 0; k < set.size(); k++) {
			const ShaderUniform &su = set[k];
			const bool is_buffer = su.type == UNIFORM_TYPE_UNIFORM_BUFFER || su.type == UNIFORM_TYPE_UNIFORM_BUFFER_DYNAMIC ||
					su.type == UNIFORM_TYPE_STORAGE_BUFFER || su.type == UNIFORM_TYPE_STORAGE_BUFFER_DYNAMIC;
			if (!is_buffer) {
				continue; // Missing textures fall back to the default texture (_resolve_textures).
			}
			const UniformSetInfo *us = (s < (int)MAX_BOUND_SETS) ? p_sets[s] : nullptr;
			const BufferInfo *b = nullptr;
			if (us) {
				for (const BoundUniform &u : us->uniforms) {
					if (u.binding == su.binding && !u.ids.is_empty()) {
						b = (const BufferInfo *)u.ids[0].id;
						break;
					}
				}
			}
			if (!b || !b->mem) {
				missing = us ? "buffer in uniform set" : "uniform set";
				miss_set = s;
				miss_binding = su.binding;
				break;
			}
		}
	}
	if (!missing) {
		if (check_sets) {
			r_sets_checked = true;
		}
		return true;
	}
	// Report each (shader, what) once.
	static HashSet<String> s_reported;
	const String key = vformat("%s|%s|%d|%d", p_shader->name, missing, miss_set, miss_binding);
	if (!s_reported.has(key) && s_reported.size() < 64) {
		s_reported.insert(key);
		ERR_PRINT(vformat("deko3d: skipped a %s in '%s': %s missing (set %d, binding %d). Drawing it would read GPU address 0 and fault the GPU.",
				p_compute ? "dispatch" : "draw", p_shader->name, missing, miss_set, miss_binding));
	}
	return false;
}

void RenderingDeviceDriverDeko3d::command_render_draw(CommandBufferID p_cmd_buffer, uint32_t p_vertex_count, uint32_t p_instance_count, uint32_t p_base_vertex, uint32_t p_first_instance) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
#ifdef DEKO3D_DIAG
	if (!cbi->current_fb_is_swapchain && (_dbg_skip_mask() & 2)) {
		return; // Isolation test: '++ deko3d-skip=2' skips offscreen non-indexed draws (tonemap).
	}
#endif
	static int s_draw = 0;
	if (s_draw < 40) {
		s_draw++;
		int64_t a0 = -1;
		if (cbi->cur_fb && !cbi->cur_fb->attachments.is_empty()) {
			TextureInfo *ti0 = (TextureInfo *)cbi->cur_fb->attachments[0].id;
			a0 = (ti0 && ti0->mem) ? (int64_t)ti0->mem.getGpuAddr() : -1;
		}
		DK_DIAG_LOG(vformat("deko3d: draw vtx=%d inst=%d valid=%d sc=%d fb0_addr=%d", (int)p_vertex_count, (int)p_instance_count, (int)cbi->render_shader_valid, (int)cbi->current_fb_is_swapchain, a0));
	}
	if (!cbi->render_shader_valid) {
		dbg_sum_draws_skipped++;
		return;
	}
	if (!_draw_resources_ok(cbi, cbi->gfx_shader, cbi->gfx_sets, false, false, cbi->gfx_sets_checked)) {
		dbg_sum_draws_skipped++;
		return;
	}
	dbg_sum_draws++;
	if (cbi->gfx_tex_dirty) {
		_resolve_textures(cbi, cbi->gfx_shader, cbi->gfx_sets);
		cbi->gfx_tex_dirty = false;
	}
	_prof_draw_begin(cbi);
	dkCmdBufDraw(cbi->pool->cmdbuf, cbi->bound_primitive, p_vertex_count, p_instance_count, p_base_vertex, p_first_instance);
	_prof_draw_end(cbi, p_vertex_count, p_instance_count, false);
}

void RenderingDeviceDriverDeko3d::command_render_draw_indexed(CommandBufferID p_cmd_buffer, uint32_t p_index_count, uint32_t p_instance_count, uint32_t p_first_index, int32_t p_vertex_offset, uint32_t p_first_instance) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
#ifdef DEKO3D_DIAG
	if (!cbi->current_fb_is_swapchain && (_dbg_skip_mask() & 1)) {
		return; // Isolation test: '++ deko3d-skip=1' skips offscreen indexed draws (cube).
	}
#endif
	// TEMP: log EVERY draw (not just swapchain) with the shader-valid flag and target
	// addr, BEFORE the early-return, to see if the cube/tonemap draws are skipped.
	static int s_drawi = 0;
	if (s_drawi < 40) {
		s_drawi++;
		int64_t a0 = -1;
		if (cbi->cur_fb && !cbi->cur_fb->attachments.is_empty()) {
			TextureInfo *ti0 = (TextureInfo *)cbi->cur_fb->attachments[0].id;
			a0 = (ti0 && ti0->mem) ? (int64_t)ti0->mem.getGpuAddr() : -1;
		}
		DK_DIAG_LOG(vformat("deko3d: draw_indexed idx=%d inst=%d valid=%d sc=%d fb0_addr=%d", (int)p_index_count, (int)p_instance_count, (int)cbi->render_shader_valid, (int)cbi->current_fb_is_swapchain, a0));
	}
	if (!cbi->render_shader_valid) {
		dbg_sum_draws_skipped++;
		return;
	}
	if (!_draw_resources_ok(cbi, cbi->gfx_shader, cbi->gfx_sets, true, false, cbi->gfx_sets_checked)) {
		dbg_sum_draws_skipped++;
		return;
	}
	dbg_sum_draws++;
	if (cbi->gfx_tex_dirty) {
		_resolve_textures(cbi, cbi->gfx_shader, cbi->gfx_sets);
		cbi->gfx_tex_dirty = false;
	}
	_prof_draw_begin(cbi);
	dkCmdBufDrawIndexed(cbi->pool->cmdbuf, cbi->bound_primitive, p_index_count, p_instance_count, p_first_index, p_vertex_offset, p_first_instance);
	_prof_draw_end(cbi, p_index_count, p_instance_count, true);
}
void RenderingDeviceDriverDeko3d::command_render_draw_indexed_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, uint32_t p_draw_count, uint32_t p_stride) { DEKO3D_TODO(); }
void RenderingDeviceDriverDeko3d::command_render_draw_indexed_indirect_count(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, BufferID p_count_buffer, uint64_t p_count_buffer_offset, uint32_t p_max_draw_count, uint32_t p_stride) { DEKO3D_TODO(); }
void RenderingDeviceDriverDeko3d::command_render_draw_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, uint32_t p_draw_count, uint32_t p_stride) { DEKO3D_TODO(); }
void RenderingDeviceDriverDeko3d::command_render_draw_indirect_count(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset, BufferID p_count_buffer, uint64_t p_count_buffer_offset, uint32_t p_max_draw_count, uint32_t p_stride) { DEKO3D_TODO(); }
void RenderingDeviceDriverDeko3d::command_render_bind_vertex_buffers(CommandBufferID p_cmd_buffer, uint32_t p_binding_count, const BufferID *p_buffers, const uint64_t *p_offsets, uint64_t p_dynamic_offsets) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
	for (uint32_t i = 0; i < p_binding_count; i++) {
		BufferInfo *b = (BufferInfo *)p_buffers[i].id;
		if (!b || !DK_LIVE_OK(b, "vertex buffer", vformat("slot %d", (int)i)) || !b->mem) {
			continue;
		}
		uint64_t offset = p_offsets[i];
		if (b->dynamic) {
			const uint64_t frame_idx = p_dynamic_offsets & 0x3;
			p_dynamic_offsets >>= 2;
			offset += frame_idx * b->size;
		}
		const uint64_t base = b->dynamic ? (offset - p_offsets[i]) : 0;
		const DkGpuAddr addr = b->mem.getGpuAddr() + offset;
		dkCmdBufBindVtxBuffer(cbi->pool->cmdbuf, i, addr, (uint32_t)(b->size + base - offset));
		cbi->vtx_bound_mask |= 1u << i;
	}
}

void RenderingDeviceDriverDeko3d::command_render_bind_index_buffer(CommandBufferID p_cmd_buffer, BufferID p_buffer, IndexBufferFormat p_format, uint64_t p_offset) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
	BufferInfo *b = (BufferInfo *)p_buffer.id;
	ERR_FAIL_NULL(b);
	if (!DK_LIVE_OK(b, "index buffer", "")) {
		return;
	}
	const DkIdxFormat fmt = (p_format == INDEX_BUFFER_FORMAT_UINT16) ? DkIdxFormat_Uint16 : DkIdxFormat_Uint32;
	// TEMP: dump the first few indices to tell an empty/unbound index buffer apart
	// from a vertex-ID generation problem (gl_VertexIndex = index value here).
	static int s_idx_logs = 0;
	if (s_idx_logs < 12 && b->cpu_addr) {
		s_idx_logs++;
		const uint8_t *base = b->cpu_addr + p_offset;
		if (p_format == INDEX_BUFFER_FORMAT_UINT16) {
			const uint16_t *ix = (const uint16_t *)base;
			DK_DIAG_LOG(vformat("deko3d: idx16 [%d %d %d %d %d %d]", (int)ix[0], (int)ix[1], (int)ix[2], (int)ix[3], (int)ix[4], (int)ix[5]));
		} else {
			const uint32_t *ix = (const uint32_t *)base;
			DK_DIAG_LOG(vformat("deko3d: idx32 [%d %d %d %d %d %d]", (int)ix[0], (int)ix[1], (int)ix[2], (int)ix[3], (int)ix[4], (int)ix[5]));
		}
	}
	cbi->idx_bound = true;
	dkCmdBufBindIdxBuffer(cbi->pool->cmdbuf, fmt, b->mem.getGpuAddr() + p_offset);
}
void RenderingDeviceDriverDeko3d::command_render_set_blend_constants(CommandBufferID p_cmd_buffer, const Color &p_constants) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	if (!cbi || !cbi->pool) {
		return;
	}
	dkCmdBufSetBlendConst(cbi->pool->cmdbuf, p_constants.r, p_constants.g, p_constants.b, p_constants.a);
}
void RenderingDeviceDriverDeko3d::command_render_set_line_width(CommandBufferID p_cmd_buffer, float p_width) { DEKO3D_TODO(); }

static DkBlendFactor _deko3d_blend_factor(RenderingDeviceCommons::BlendFactor p_f) {
	using RDC = RenderingDeviceCommons;
	switch (p_f) {
		case RDC::BLEND_FACTOR_ZERO:
			return DkBlendFactor_Zero;
		case RDC::BLEND_FACTOR_ONE:
			return DkBlendFactor_One;
		case RDC::BLEND_FACTOR_SRC_COLOR:
			return DkBlendFactor_SrcColor;
		case RDC::BLEND_FACTOR_ONE_MINUS_SRC_COLOR:
			return DkBlendFactor_InvSrcColor;
		case RDC::BLEND_FACTOR_DST_COLOR:
			return DkBlendFactor_DstColor;
		case RDC::BLEND_FACTOR_ONE_MINUS_DST_COLOR:
			return DkBlendFactor_InvDstColor;
		case RDC::BLEND_FACTOR_SRC_ALPHA:
			return DkBlendFactor_SrcAlpha;
		case RDC::BLEND_FACTOR_ONE_MINUS_SRC_ALPHA:
			return DkBlendFactor_InvSrcAlpha;
		case RDC::BLEND_FACTOR_DST_ALPHA:
			return DkBlendFactor_DstAlpha;
		case RDC::BLEND_FACTOR_ONE_MINUS_DST_ALPHA:
			return DkBlendFactor_InvDstAlpha;
		case RDC::BLEND_FACTOR_CONSTANT_COLOR:
			return DkBlendFactor_ConstColor;
		case RDC::BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR:
			return DkBlendFactor_InvConstColor;
		case RDC::BLEND_FACTOR_CONSTANT_ALPHA:
			return DkBlendFactor_ConstAlpha;
		case RDC::BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA:
			return DkBlendFactor_InvConstAlpha;
		case RDC::BLEND_FACTOR_SRC_ALPHA_SATURATE:
			return DkBlendFactor_SrcAlphaSaturate;
		case RDC::BLEND_FACTOR_SRC1_COLOR:
			return DkBlendFactor_Src1Color;
		case RDC::BLEND_FACTOR_ONE_MINUS_SRC1_COLOR:
			return DkBlendFactor_InvSrc1Color;
		case RDC::BLEND_FACTOR_SRC1_ALPHA:
			return DkBlendFactor_Src1Alpha;
		case RDC::BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA:
			return DkBlendFactor_InvSrc1Alpha;
		default:
			return DkBlendFactor_One;
	}
}

static DkBlendOp _deko3d_blend_op(RenderingDeviceCommons::BlendOperation p_op) {
	using RDC = RenderingDeviceCommons;
	switch (p_op) {
		case RDC::BLEND_OP_SUBTRACT:
			return DkBlendOp_Sub;
		case RDC::BLEND_OP_REVERSE_SUBTRACT:
			return DkBlendOp_RevSub;
		case RDC::BLEND_OP_MINIMUM:
			return DkBlendOp_Min;
		case RDC::BLEND_OP_MAXIMUM:
			return DkBlendOp_Max;
		default:
			return DkBlendOp_Add;
	}
}

// Per-pipeline specialization. uam has no specialization constants, so the baked
// DKSH reads them from a UBO at run time and keeps every feature's code: ~2x the
// code, 130+ registers and spills in the scene shader, and a ~4x slower GPU frame
// than with the constants compiled in (Disc Golf City: 150 ms -> 50 ms). Here the
// stage GLSL the baker stored is compiled again with this pipeline's values
// #defined in front of SPIR-V Cross's `#ifndef SPIRV_CROSS_CONSTANT_ID_N` defaults.
// Variants are shared by pipelines with equal values and cached on the SD card, so
// each compiles once. Godot creates specialized pipelines on worker threads while
// it draws with the general (ubershader) ones, so the compile time doesn't stall.
// DEKO3D_SPECIALIZE=0 disables it (the UBO path is then used throughout).
#ifdef DEKO3D_RUNTIME_SHADER_COMPILE
static String _deko3d_spec_env_tag() {
	// Compiler switches that change the output must change the cache key too.
	static const char *vars[] = { "DEKO3D_UAM_OPT", "DEKO3D_UAM_SKIP", "DEKO3D_UAM_NO_TEXS", "DEKO3D_UAM_NO_REUSE", "DEKO3D_UAM_SAFE_SCHED",
		"DEKO3D_UAM_MIN6", "DEKO3D_UAM_MIN_N", "DEKO3D_UAM_DIAG_STAGE", "DEKO3D_UAM_FRAG_MIN2", "DEKO3D_UAM_NO_WAR", "DEKO3D_UAM_OLD_SCHED_IDS", "DEKO3D_UAM_SSBO_BOUNDS",
		"DEKO3D_UAM_SSBO_CLAMP", "DEKO3D_UAM_SCHED", "DEKO3D_UAM_NO_INDIRECT_TEMP", "DEKO3D_UAM_IF_THRESHOLD" };
	String tag;
	for (const char *v : vars) {
		const char *e = getenv(v);
		if (e && *e) {
			tag += String(v) + "=" + e + ";";
		}
	}
	return tag;
}

// The constant's value as a GLSL literal of its declared type. Exactly the UBO
// path's semantics (see the baker's _spec_constants_to_ubo / _alloc_spec_block):
// the raw 32-bit word (bools 0/1), converted by the GLSL type -- bool: != 0,
// uint: as is, int: int(), float: uintBitsToFloat().
static String _deko3d_spec_value(const String &p_glsl_type, const RenderingDeviceCommons::PipelineSpecializationConstant &p_c) {
	const uint32_t raw = (p_c.type == RenderingDeviceCommons::PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL) ? (p_c.bool_value ? 1u : 0u) : p_c.int_value;
	if (p_glsl_type == "bool") {
		return raw != 0 ? "true" : "false";
	} else if (p_glsl_type == "uint") {
		return vformat("%du", (int64_t)raw);
	} else if (p_glsl_type == "int") {
		return itos((int32_t)raw);
	} else if (p_glsl_type == "float") {
		float f;
		memcpy(&f, &raw, sizeof f);
		if (!Math::is_finite(f)) {
			return String(); // Leave the default rather than emit inf/nan literals.
		}
		char buf[64];
		snprintf(buf, sizeof buf, "%.9g", (double)f);
		String s = buf;
		if (!s.contains(".") && !s.contains("e")) {
			s += ".0";
		}
		return s;
	}
	return String();
}
#endif

void RenderingDeviceDriverDeko3d::_specialize_pipeline(PipelineInfo *p_pipeline, VectorView<PipelineSpecializationConstant> p_constants) {
#ifdef DEKO3D_RUNTIME_SHADER_COMPILE
	static int enabled = -1;
	if (enabled < 0) {
		const char *e = getenv("DEKO3D_SPECIALIZE");
		enabled = (e && atoi(e) == 0) ? 0 : 1;
	}
	ShaderInfo *si = p_pipeline->shader;
	if (!enabled || !si || si->spec_types.is_empty()) {
		return;
	}
	bool any_glsl = false;
	for (const CharString &g : si->spec_glsl) {
		any_glsl |= g.length() > 0;
	}
	if (!any_glsl) {
		return;
	}

	// The #define block for this pipeline's values (sorted: equal values, equal key).
	LocalVector<uint32_t> order;
	for (uint32_t k = 0; k < p_constants.size(); k++) {
		uint32_t at = order.size();
		while (at > 0 && p_constants[order[at - 1]].constant_id > p_constants[k].constant_id) {
			at--;
		}
		order.insert(at, k);
	}
	String defines;
	for (uint32_t k : order) {
		const PipelineSpecializationConstant &c = p_constants[k];
		const String *type = si->spec_types.getptr(c.constant_id);
		if (!type) {
			continue; // Not used by any stage.
		}
		const String v = _deko3d_spec_value(*type, c);
		if (!v.is_empty()) {
			defines += vformat("#define SPIRV_CROSS_CONSTANT_ID_%d %s\n", (int)c.constant_id, v);
		}
	}

	// Debug aid: DEKO3D_BAKE_DUMP=<dir> also writes each specialized stage's final
	// GLSL (what uam compiles), e.g. to reproduce compiles off-device.
	{
		const String dump_dir = OS::get_singleton()->get_environment("DEKO3D_BAKE_DUMP");
		if (!dump_dir.is_empty()) {
			DirAccess::make_dir_recursive_absolute(dump_dir);
			// Every material is its own shader with the same name: key the file on the
			// GLSL too, or materials with equal spec values overwrite each other.
			const String tag = String::num_uint64(si->spec_glsl_hash & 0xffffffffu, 16) + "_" + (si->name + defines).md5_text().substr(0, 6);
			for (uint32_t s = 0; s < si->spec_glsl.size(); s++) {
				if (si->spec_glsl[s].length() == 0) {
					continue;
				}
				String src = String::utf8(si->spec_glsl[s].get_data());
				const int nl = src.find("\n");
				src = nl >= 0 ? src.substr(0, nl + 1) + defines + src.substr(nl + 1) : defines + src;
				const char *ext = si->stage_kinds[s] == SHADER_STAGE_VERTEX ? "vert" : (si->stage_kinds[s] == SHADER_STAGE_FRAGMENT ? "frag" : "comp");
				Ref<FileAccess> f = FileAccess::open(dump_dir.path_join(vformat("spec_%s_%s.%s", si->name.replace(":", "_v"), tag, ext)), FileAccess::WRITE);
				if (f.is_valid()) {
					f->store_string(src);
				}
			}
		}
	}

	MutexLock lock(si->spec_mutex);
	ShaderInfo::SpecVariant **found = si->spec_variants.getptr(defines);
	if (found) {
		if ((*found)->ok) {
			p_pipeline->spec_stages = &(*found)->stages;
		}
		return;
	}
	ShaderInfo::SpecVariant *var = memnew(ShaderInfo::SpecVariant);
	si->spec_variants[defines] = var;

	const uint64_t t0 = OS::get_singleton()->get_ticks_usec();
	const String key = (si->name + "|" + itos((int64_t)si->spec_glsl_hash) + "|" + defines + "|" + _deko3d_spec_env_tag() + "|spec4").md5_text(); // spec2: SSBO bounds checks; spec3: scheduler etc. by default; spec4: dead uint loops removed.
	const String cache_dir = "sdmc:/switch/godot4/spec";
	const String cache_path = cache_dir.path_join(key + ".dkspec");

	// Cache file: [u32 stage_count] then per stage [u32 size][DKSH bytes] (size 0 =
	// the stage has no spec constants and uses the base module).
	LocalVector<Vector<uint8_t>> blobs;
	bool from_cache = false;
	{
		Ref<FileAccess> f = FileAccess::open(cache_path, FileAccess::READ);
		if (f.is_valid() && f->get_32() == si->stages.size()) {
			from_cache = true;
			for (uint32_t s = 0; s < si->stages.size(); s++) {
				const uint32_t sz = f->get_32();
				Vector<uint8_t> b;
				if (sz) {
					b.resize(sz);
					if (f->get_buffer(b.ptrw(), sz) != sz) {
						from_cache = false;
						break;
					}
				}
				blobs.push_back(b);
			}
		}
	}
	if (!from_cache) {
		blobs.clear();
		for (uint32_t s = 0; s < si->stages.size(); s++) {
			Vector<uint8_t> b;
			const CharString &g = si->spec_glsl[s];
			if (g.length() > 0) {
				// The defines go right after the #version line.
				String src = String::utf8(g.get_data());
				const int nl = src.find("\n");
				src = nl >= 0 ? src.substr(0, nl + 1) + defines + src.substr(nl + 1) : defines + src;
				Deko3dUamStage stage;
				switch (si->stage_kinds[s]) {
					case SHADER_STAGE_VERTEX:
						stage = DEKO3D_UAM_VERTEX;
						break;
					case SHADER_STAGE_FRAGMENT:
						stage = DEKO3D_UAM_FRAGMENT;
						break;
					case SHADER_STAGE_COMPUTE:
						stage = DEKO3D_UAM_COMPUTE;
						break;
					default:
						stage = DEKO3D_UAM_VERTEX;
						break;
				}
				const CharString src8 = src.utf8();
				Deko3dUamResult res = deko3d_uam_compile(stage, src8.get_data());
				if (!res.ok) {
					ERR_PRINT(vformat("deko3d: specialization of '%s' stage %d failed to compile; using the general shader.\n%s", si->name, (int)s, String::utf8(res.log ? res.log : "")));
					deko3d_uam_free(res);
					return; // var->ok stays false: every pipeline with these values uses the base.
				}
				b.resize(res.dksh_size);
				memcpy(b.ptrw(), res.dksh, res.dksh_size);
				deko3d_uam_free(res);
			}
			blobs.push_back(b);
		}
		DirAccess::make_dir_recursive_absolute(cache_dir);
		Ref<FileAccess> f = FileAccess::open(cache_path + ".part", FileAccess::WRITE);
		if (f.is_valid()) {
			f->store_32(blobs.size());
			for (const Vector<uint8_t> &b : blobs) {
				f->store_32(b.size());
				f->store_buffer(b.ptr(), b.size());
			}
			f.unref();
			DirAccess::rename_absolute(cache_path + ".part", cache_path);
		}
	}

	for (uint32_t s = 0; s < si->stages.size(); s++) {
		if (blobs[s].is_empty()) {
			var->stages.push_back(si->stages[s]); // Base module (owned by the shader).
			continue;
		}
		dk::Shader sh;
		GpuAlloc block;
		if (!_load_dksh(blobs[s].ptr(), blobs[s].size(), sh, block)) {
			for (GpuAlloc &b : var->code_blocks) {
				_defer_destroy(b);
			}
			var->code_blocks.clear();
			var->stages.clear();
			return;
		}
		var->stages.push_back(sh);
		var->code_blocks.push_back(block);
	}
	var->ok = true;
	p_pipeline->spec_stages = &var->stages;
	static int s_logs = 0;
	if (s_logs < 200) {
		s_logs++;
		print_line(vformat("deko3d: specialized %s (%d constants) %s in %.1f ms", si->name, (int)p_constants.size(), from_cache ? "from cache" : "compiled", (OS::get_singleton()->get_ticks_usec() - t0) / 1000.0));
	}
#endif
}

RDD::PipelineID RenderingDeviceDriverDeko3d::render_pipeline_create(ShaderID p_shader, VertexFormatID p_vertex_format, RenderPrimitive p_render_primitive, PipelineRasterizationState p_rasterization_state, PipelineMultisampleState p_multisample_state, PipelineDepthStencilState p_depth_stencil_state, PipelineColorBlendState p_blend_state, VectorView<int32_t> p_color_attachments, BitField<PipelineDynamicStateFlags> p_dynamic_state, RenderPassID p_render_pass, uint32_t p_render_subpass, VectorView<PipelineSpecializationConstant> p_specialization_constants) {
	ShaderInfo *si = (ShaderInfo *)p_shader.id;
	ERR_FAIL_NULL_V(si, PipelineID());

	PipelineInfo *pi = memnew(PipelineInfo);
	pi->shader = si;
	pi->is_compute = false;
	pi->primitive = _deko3d_primitive(p_render_primitive);
	pi->vertex_format = (VertexFormatInfo *)p_vertex_format.id;
	pi->spec_addr = _alloc_spec_block(p_specialization_constants);
	_deko3d_log_spec(si->name, p_specialization_constants);
	_specialize_pipeline(pi, p_specialization_constants);

	// Fixed-function state. deko3d has no monolithic PSO, so we translate to its
	// state structs now and replay them at bind time.
	// TODO: this is a partial translation (cull + depth). Blend factors/ops,
	// per-attachment color write masks, multisample, and stencil still need full
	// mapping from p_blend_state / p_depth_stencil_state.
	// deko3d's dk:: state structs default-construct to sane defaults (their ctor
	// calls dk*StateDefaults), so we only set what differs.
	switch (p_rasterization_state.cull_mode) {
		case POLYGON_CULL_FRONT:
			pi->rasterizer.setCullMode(DkFace_Front);
			break;
		case POLYGON_CULL_BACK:
			pi->rasterizer.setCullMode(DkFace_Back);
			break;
		default:
			pi->rasterizer.setCullMode(DkFace_None);
			break;
	}
	// Godot's front-face sense maps directly. (An earlier inversion, added on the
	// assumption that the NegativeY viewport swizzle reverses winding, made the GPU
	// cull FRONT faces: cubes showed their far faces from the inside -- mirrored
	// texture regions and lighting from the wrong side. Verified on hardware against
	// the editor's Mobile-renderer reference.)
	pi->rasterizer.setFrontFace(p_rasterization_state.front_face == POLYGON_FRONT_FACE_CLOCKWISE ? DkFrontFace_CW : DkFrontFace_CCW);

	pi->depth_stencil.setDepthTestEnable(p_depth_stencil_state.enable_depth_test);
	pi->depth_stencil.setDepthWriteEnable(p_depth_stencil_state.enable_depth_write);
	// Honor Godot's depth compare op. Without this deko3d defaults to Less, which
	// rejects all 3D fragments when Godot uses the opposite convention (e.g. reverse-Z
	// GEQUAL), leaving the scene's HDR buffer empty -> striped/garbage composite.
	pi->depth_stencil.setDepthCompareOp(_deko3d_compare_op(p_depth_stencil_state.depth_compare_operator));

	// Blending + per-attachment color write masks. (Previously not translated at all:
	// everything drew opaque, so alpha-blended content such as UI text -- whose
	// visibility is entirely alpha -- never showed.)
	pi->blend_count = MIN((uint32_t)p_blend_state.attachments.size(), 8u);
	for (uint32_t i = 0; i < pi->blend_count; i++) {
		const PipelineColorBlendState::Attachment &att = p_blend_state.attachments[i];
		pi->color.setBlendEnable(i, att.enable_blend);
		pi->blend[i].setColorBlendOp(_deko3d_blend_op(att.color_blend_op));
		pi->blend[i].setSrcColorBlendFactor(_deko3d_blend_factor(att.src_color_blend_factor));
		pi->blend[i].setDstColorBlendFactor(_deko3d_blend_factor(att.dst_color_blend_factor));
		pi->blend[i].setAlphaBlendOp(_deko3d_blend_op(att.alpha_blend_op));
		pi->blend[i].setSrcAlphaBlendFactor(_deko3d_blend_factor(att.src_alpha_blend_factor));
		pi->blend[i].setDstAlphaBlendFactor(_deko3d_blend_factor(att.dst_alpha_blend_factor));
		uint32_t mask = 0;
		mask |= att.write_r ? DkColorMask_R : 0;
		mask |= att.write_g ? DkColorMask_G : 0;
		mask |= att.write_b ? DkColorMask_B : 0;
		mask |= att.write_a ? DkColorMask_A : 0;
		pi->color_write.setMask(i, mask);
	}

	return PipelineID(pi);
}

/*****************/
/**** COMPUTE ****/
/*****************/

void RenderingDeviceDriverDeko3d::command_bind_compute_pipeline(CommandBufferID p_cmd_buffer, PipelineID p_pipeline) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	PipelineInfo *pi = (PipelineInfo *)p_pipeline.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
	ERR_FAIL_NULL(pi);
	ERR_FAIL_NULL(pi->shader);
	prof_pipeline_binds++;

	// Only bind (and later dispatch) if the compute shader actually loaded.
	// Binding zero/invalid shaders records a control command that deko3d
	// dereferences as a null shader at submit (ComputeQueue::bindShader) -> crash.
	cbi->compute_shader_valid = !pi->shader->stages.is_empty();
	if (cbi->compute_shader_valid) {
		DkShader const *shader_ptrs[1] = { pi->spec_stages ? &(*pi->spec_stages)[0] : &pi->shader->stages[0] };
		dkCmdBufBindShaders(cbi->pool->cmdbuf, DkStageFlag_Compute, shader_ptrs, 1);
		cbi->cmp_shader = pi->shader;
		cbi->cmp_tex_dirty = true;
		cbi->cmp_sets_checked = false;
		if (pi->spec_addr) {
			dkCmdBufBindUniformBuffer(cbi->pool->cmdbuf, DkStage_Compute, SPEC_CONSTANT_UBO_BINDING, pi->spec_addr, SPEC_CONSTANT_BLOCK_SIZE);
		}
	}
}
void RenderingDeviceDriverDeko3d::command_bind_compute_uniform_sets(CommandBufferID p_cmd_buffer, VectorView<UniformSetID> p_uniform_sets, ShaderID p_shader, uint32_t p_first_set_index, uint32_t p_set_count, uint32_t p_dynamic_offsets) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
	const DkStage compute_stages[] = { DkStage_Compute };
	const ShaderInfo *si = (const ShaderInfo *)p_shader.id;
	uint32_t dyn_shift = 0;
	prof_set_binds += p_set_count;
	for (uint32_t s = 0; s < p_set_count && s < p_uniform_sets.size(); s++) {
		UniformSetInfo *us = (UniformSetInfo *)p_uniform_sets[s].id;
		if (us) {
			_bind_uniform_set_buffers(cbi, si, us, compute_stages, 1, p_dynamic_offsets, dyn_shift);
		}
		if (p_first_set_index + s < MAX_BOUND_SETS) {
			cbi->cmp_sets[p_first_set_index + s] = us;
			cbi->cmp_tex_dirty = true;
			cbi->cmp_sets_checked = false;
		}
	}
}
void RenderingDeviceDriverDeko3d::command_compute_dispatch(CommandBufferID p_cmd_buffer, uint32_t p_x_groups, uint32_t p_y_groups, uint32_t p_z_groups) {
	CommandBufferInfo *cbi = (CommandBufferInfo *)p_cmd_buffer.id;
	ERR_FAIL_NULL(cbi);
	ERR_FAIL_NULL(cbi->pool);
	if (!cbi->compute_shader_valid) {
		dbg_sum_dispatches_skipped++;
		return; // No usable compute shader bound; skip rather than crash at submit.
	}
	if (!_draw_resources_ok(cbi, cbi->cmp_shader, cbi->cmp_sets, false, true, cbi->cmp_sets_checked)) {
		dbg_sum_dispatches_skipped++;
		return;
	}
	dbg_sum_dispatches++;
	static int s_disp = 0;
	if (s_disp < 12) {
		s_disp++;
		DK_DIAG_LOG(vformat("deko3d: compute_dispatch groups(%d,%d,%d)", (int)p_x_groups, (int)p_y_groups, (int)p_z_groups));
	}
	if (cbi->cmp_tex_dirty) {
		_resolve_textures(cbi, cbi->cmp_shader, cbi->cmp_sets);
		cbi->cmp_tex_dirty = false;
	}
	dkCmdBufDispatchCompute(cbi->pool->cmdbuf, p_x_groups, p_y_groups, p_z_groups);
}
void RenderingDeviceDriverDeko3d::command_compute_dispatch_indirect(CommandBufferID p_cmd_buffer, BufferID p_indirect_buffer, uint64_t p_offset) { DEKO3D_TODO(); }

RDD::PipelineID RenderingDeviceDriverDeko3d::compute_pipeline_create(ShaderID p_shader, VectorView<PipelineSpecializationConstant> p_specialization_constants) {
	ShaderInfo *si = (ShaderInfo *)p_shader.id;
	ERR_FAIL_NULL_V(si, PipelineID());

	PipelineInfo *pi = memnew(PipelineInfo);
	pi->shader = si;
	pi->is_compute = true;
	pi->spec_addr = _alloc_spec_block(p_specialization_constants);
	_specialize_pipeline(pi, p_specialization_constants);
	return PipelineID(pi);
}

// TEMP: log a pipeline's specialization constants (for named shaders of interest).
static void _deko3d_log_spec(const String &p_shader_name, VectorView<RenderingDeviceCommons::PipelineSpecializationConstant> p_consts) {
	static int s_logs = 0;
	if (s_logs >= 30 || !p_shader_name.contains("Tonemap")) {
		return;
	}
	s_logs++;
	String vals;
	for (uint32_t i = 0; i < p_consts.size(); i++) {
		vals += vformat(" %d=%d", (int)p_consts[i].constant_id, (int64_t)p_consts[i].int_value);
	}
	DK_DIAG_LOG(vformat("deko3d: SPEC %s:%s", p_shader_name, vals));
}

// Writes a pipeline's specialization-constant values into an immutable block in the
// spec arena, in the layout the baker's rewritten shaders read (see
// SPEC_CONSTANT_UBO_BINDING). Constants not given keep the shader's default.
DkGpuAddr RenderingDeviceDriverDeko3d::_alloc_spec_block(VectorView<PipelineSpecializationConstant> p_consts) {
	if (spec_arenas.is_empty() || spec_arena_offset + SPEC_CONSTANT_SLOT_SIZE > SPEC_CONSTANT_ARENA_SIZE) {
		dk::MemBlock m = dk::MemBlockMaker{ device, SPEC_CONSTANT_ARENA_SIZE }
								 .setFlags(DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached)
								 .create();
		ERR_FAIL_COND_V_MSG(!m, 0, "deko3d: spec-constant arena allocation failed.");
		spec_arenas.push_back(m);
		DK_RECORD_ALLOC(spec_arenas[spec_arenas.size() - 1].getGpuAddr(), SPEC_CONSTANT_ARENA_SIZE, "spec-constant arena");
		spec_arena_offset = 0;
	}
	dk::MemBlock &m = spec_arenas[spec_arenas.size() - 1];
	uint32_t *data = (uint32_t *)((uint8_t *)m.getCpuAddr() + spec_arena_offset);
	memset(data, 0, SPEC_CONSTANT_BLOCK_SIZE);
	for (uint32_t i = 0; i < p_consts.size(); i++) {
		const PipelineSpecializationConstant &c = p_consts[i];
		if (c.constant_id >= SPEC_CONSTANT_MAX) {
			continue;
		}
		const uint32_t v = (c.type == PIPELINE_SPECIALIZATION_CONSTANT_TYPE_BOOL) ? (c.bool_value ? 1u : 0u) : c.int_value;
		data[c.constant_id >> 5] |= 1u << (c.constant_id & 31); // mask (uvec4 at offset 0)
		data[4 + c.constant_id] = v; // v[N/4][N%4] at offset 16 + 4*N
	}
	const DkGpuAddr addr = m.getGpuAddr() + spec_arena_offset;
	spec_arena_offset += SPEC_CONSTANT_SLOT_SIZE;
	return addr;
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

// Labels only name render passes in the DEKO3D_PROFILE>=2 pass timing.
void RenderingDeviceDriverDeko3d::command_begin_label(CommandBufferID p_cmd_buffer, const char *p_label_name, const Color &p_color) {
	if (_prof_enabled() && prof_label_stack.size() < 32) {
		prof_label_stack.push_back(p_label_name ? String(p_label_name) : String());
	}
}
void RenderingDeviceDriverDeko3d::command_end_label(CommandBufferID p_cmd_buffer) {
	if (!prof_label_stack.is_empty()) {
		prof_label_stack.resize(prof_label_stack.size() - 1);
	}
}

/****************/
/**** DEBUG *****/
/****************/

void RenderingDeviceDriverDeko3d::command_insert_breadcrumb(CommandBufferID p_cmd_buffer, uint32_t p_data) {}

/********************/
/**** SUBMISSION ****/
/********************/

void RenderingDeviceDriverDeko3d::begin_segment(uint32_t p_frame_index, uint32_t p_frames_drawn) {
	// Each frame in flight owns one region of the push-constant ring. Godot only starts
	// frame p_frame_index after that frame's previous submission has completed, so
	// reusing its region here can't race the GPU (a single shared ring made frames
	// overwrite push constants -- e.g. instance indices -- still in use: flicker and
	// out-of-range GPU reads).
	push_constant_region = p_frame_index % MAX(frame_count, 1u);
	push_constant_offset = (uint64_t)push_constant_region * PUSH_CONSTANT_RING_SIZE;
}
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
	// Tegra X1 (GM20B, Maxwell 2nd gen) limits. Values chosen from the Maxwell
	// GL/Vulkan feature set; a few are generous-but-safe where RD only uses the
	// value for validation. Returning real numbers here (instead of 0) clears the
	// "exceeds device maximum" cascade for textures, descriptor sets and push
	// constants.
	switch (p_limit) {
		case LIMIT_MAX_BOUND_UNIFORM_SETS:
			return 8;
		case LIMIT_MAX_FRAMEBUFFER_COLOR_ATTACHMENTS:
			return 8;
		case LIMIT_MAX_TEXTURES_PER_UNIFORM_SET:
		case LIMIT_MAX_SAMPLERS_PER_UNIFORM_SET:
		case LIMIT_MAX_UNIFORM_BUFFERS_PER_UNIFORM_SET:
			return 16384;
		case LIMIT_MAX_STORAGE_BUFFERS_PER_UNIFORM_SET:
		case LIMIT_MAX_STORAGE_IMAGES_PER_UNIFORM_SET:
			return 8192;
		case LIMIT_MAX_DRAW_INDEXED_INDEX:
			return 0xFFFFFFFF;
		case LIMIT_MAX_FRAMEBUFFER_HEIGHT:
		case LIMIT_MAX_FRAMEBUFFER_WIDTH:
		case LIMIT_MAX_TEXTURE_SIZE_1D:
		case LIMIT_MAX_TEXTURE_SIZE_2D:
		case LIMIT_MAX_TEXTURE_SIZE_CUBE:
		case LIMIT_MAX_VIEWPORT_DIMENSIONS_X:
		case LIMIT_MAX_VIEWPORT_DIMENSIONS_Y:
			return 16384;
		case LIMIT_MAX_TEXTURE_SIZE_3D:
			return 2048;
		case LIMIT_MAX_TEXTURE_ARRAY_LAYERS:
			return 2048;
		case LIMIT_MAX_TEXTURES_PER_SHADER_STAGE:
		case LIMIT_MAX_SAMPLERS_PER_SHADER_STAGE:
		case LIMIT_MAX_UNIFORM_BUFFERS_PER_SHADER_STAGE:
			return 16384;
		case LIMIT_MAX_STORAGE_BUFFERS_PER_SHADER_STAGE:
		case LIMIT_MAX_STORAGE_IMAGES_PER_SHADER_STAGE:
			return 8192;
		case LIMIT_MAX_PUSH_CONSTANT_SIZE:
			return 256;
		case LIMIT_MAX_SHADER_VARYINGS:
			// Maxwell: 128 vertex output components = 32 vec4 varyings (same as the
			// Tegra Vulkan driver). Was 0, which made Godot's shader compiler reject
			// any material with custom varyings (triplanar, water, ...).
			return 32;
		case LIMIT_MAX_UNIFORM_BUFFER_SIZE:
			return 65536;
		case LIMIT_MAX_VERTEX_INPUT_ATTRIBUTE_OFFSET:
			return 2047;
		case LIMIT_MAX_VERTEX_INPUT_ATTRIBUTES:
			return 32;
		case LIMIT_MAX_VERTEX_INPUT_BINDINGS:
			return 16;
		case LIMIT_MAX_VERTEX_INPUT_BINDING_STRIDE:
			return 2048;
		case LIMIT_MIN_UNIFORM_BUFFER_OFFSET_ALIGNMENT:
			return 256;
		case LIMIT_MAX_COMPUTE_SHARED_MEMORY_SIZE:
			return 49152; // 48 KiB.
		case LIMIT_MAX_COMPUTE_WORKGROUP_COUNT_X:
		case LIMIT_MAX_COMPUTE_WORKGROUP_COUNT_Y:
		case LIMIT_MAX_COMPUTE_WORKGROUP_COUNT_Z:
			return 65535;
		case LIMIT_MAX_COMPUTE_WORKGROUP_INVOCATIONS:
			return 1024;
		case LIMIT_MAX_COMPUTE_WORKGROUP_SIZE_X:
		case LIMIT_MAX_COMPUTE_WORKGROUP_SIZE_Y:
			return 1024;
		case LIMIT_MAX_COMPUTE_WORKGROUP_SIZE_Z:
			return 64;
		case LIMIT_SUBGROUP_SIZE:
		case LIMIT_SUBGROUP_MIN_SIZE:
		case LIMIT_SUBGROUP_MAX_SIZE:
			return 32; // NVIDIA warp size.
		case LIMIT_SUBGROUP_IN_SHADERS:
		case LIMIT_SUBGROUP_OPERATIONS:
			return 0; // No subgroup ops advertised yet.
		default:
			return 0;
	}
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
