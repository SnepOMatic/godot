/**************************************************************************/
/*  deko3d_context.cpp                                                    */
/**************************************************************************/

#ifdef DEKO3D_ENABLED

#include "deko3d_context.h"

#include "deko3d_uam.h"

#include "core/print_string.h"
#include "core/variant.h"

// libnx via the platform wrapper: plain <switch.h> clashes with Godot's Mutex/Thread.
#include "switch_wrapper.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

Deko3dContext *Deko3dContext::singleton = nullptr;

static const char *DEKO3D_ERROR_LOG = "sdmc:/godot/deko3d_errors.txt";
static const char *DEKO3D_SHADER_CACHE_DIR = "sdmc:/godot/shadercache";
// Bump when the GLSL rewriting or uam changes, to invalidate cached binaries.
static const char *DEKO3D_SHADER_CACHE_SALT = "godot3-deko3d-2"; // 2: uam fragment min-2-stall rule.

static void _deko3d_debug_cb(void *p_userdata, const char *p_context, DkResult p_result, const char *p_message) {
	FILE *f = fopen(DEKO3D_ERROR_LOG, "a");
	if (f) {
		fprintf(f, "deko3d error: context=%s result=%d msg=%s\n", p_context ? p_context : "", (int)p_result, p_message ? p_message : "");
		fclose(f);
	}
	fprintf(stderr, "deko3d error: context=%s result=%d msg=%s\n", p_context ? p_context : "", (int)p_result, p_message ? p_message : "");
}

static uint32_t _align_up(uint32_t p_value, uint32_t p_align) {
	return (p_value + p_align - 1) & ~(p_align - 1);
}

static uint32_t _memblock_flags(Deko3dMemKind p_kind) {
	switch (p_kind) {
		case DEKO3D_MEM_IMAGE:
			return DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
		case DEKO3D_MEM_CODE:
			return DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached | DkMemBlockFlags_Code;
		case DEKO3D_MEM_BUFFER:
		default:
			return DkMemBlockFlags_CpuUncached | DkMemBlockFlags_GpuCached;
	}
}

/* ---------------------------------------------------------------------- */
/* Memory                                                                 */
/* ---------------------------------------------------------------------- */

bool Deko3dContext::_pool_alloc(Pool &p_pool, uint32_t p_size, uint32_t p_align, uint32_t &r_offset) {
	for (uint32_t i = 0; i < p_pool.free_ranges.size(); i++) {
		FreeRange r = p_pool.free_ranges[i];
		const uint32_t aligned = _align_up(r.offset, p_align);
		if (aligned + p_size > r.offset + r.size) {
			continue;
		}
		const uint32_t end = r.offset + r.size;
		const uint32_t tail = end - (aligned + p_size);
		const uint32_t head = aligned - r.offset;
		if (head > 0) {
			p_pool.free_ranges[i].size = head;
			if (tail > 0) {
				FreeRange t = { aligned + p_size, tail };
				p_pool.free_ranges.insert(i + 1, t);
			}
		} else if (tail > 0) {
			p_pool.free_ranges[i].offset = aligned + p_size;
			p_pool.free_ranges[i].size = tail;
		} else {
			p_pool.free_ranges.remove(i);
		}
		r_offset = aligned;
		return true;
	}
	return false;
}

void Deko3dContext::_pool_free(Pool &p_pool, uint32_t p_offset, uint32_t p_size) {
	uint32_t i = 0;
	while (i < p_pool.free_ranges.size() && p_pool.free_ranges[i].offset < p_offset) {
		i++;
	}
	FreeRange r = { p_offset, p_size };
	p_pool.free_ranges.insert(i, r);
	// Coalesce with the next and the previous range.
	if (i + 1 < p_pool.free_ranges.size() && p_pool.free_ranges[i].offset + p_pool.free_ranges[i].size == p_pool.free_ranges[i + 1].offset) {
		p_pool.free_ranges[i].size += p_pool.free_ranges[i + 1].size;
		p_pool.free_ranges.remove(i + 1);
	}
	if (i > 0 && p_pool.free_ranges[i - 1].offset + p_pool.free_ranges[i - 1].size == p_pool.free_ranges[i].offset) {
		p_pool.free_ranges[i - 1].size += p_pool.free_ranges[i].size;
		p_pool.free_ranges.remove(i);
	}
}

Deko3dAlloc Deko3dContext::alloc(Deko3dMemKind p_kind, uint32_t p_size, uint32_t p_align) {
	Deko3dAlloc a;
	a.kind = p_kind;
	if (p_size == 0) {
		p_size = 1;
	}
	if (p_align == 0) {
		p_align = 1;
	}

	if (p_size > DEDICATED_THRESHOLD) {
		uint32_t block_size = p_size;
		if (p_kind == DEKO3D_MEM_CODE) {
			block_size += DK_SHADER_CODE_UNUSABLE_SIZE;
		}
		block_size = _align_up(block_size, DK_MEMBLOCK_ALIGNMENT);
		DkMemBlockMaker mk;
		dkMemBlockMakerDefaults(&mk, device, block_size);
		mk.flags = _memblock_flags(p_kind);
		a.block = dkMemBlockCreate(&mk);
		ERR_FAIL_COND_V_MSG(!a.block, Deko3dAlloc(), vformat("deko3d: dedicated %d-byte memory block allocation failed.", (int)block_size));
		a.offset = 0;
		a.size = p_size;
		a.pool = -1;
		return a;
	}

	for (uint32_t i = 0; i < pools.size(); i++) {
		if (pools[i].kind != p_kind) {
			continue;
		}
		uint32_t ofs;
		if (_pool_alloc(pools[i], p_size, p_align, ofs)) {
			a.block = pools[i].block;
			a.offset = ofs;
			a.size = p_size;
			a.pool = (int32_t)i;
			return a;
		}
	}

	// New pool.
	Pool p;
	p.kind = p_kind;
	DkMemBlockMaker mk;
	dkMemBlockMakerDefaults(&mk, device, POOL_SIZE);
	mk.flags = _memblock_flags(p_kind);
	p.block = dkMemBlockCreate(&mk);
	ERR_FAIL_COND_V_MSG(!p.block, Deko3dAlloc(), "deko3d: memory pool allocation failed.");
	FreeRange all = { 0, POOL_SIZE - (p_kind == DEKO3D_MEM_CODE ? (uint32_t)DK_SHADER_CODE_UNUSABLE_SIZE : 0u) };
	p.free_ranges.push_back(all);
	pools.push_back(p);
	print_verbose(vformat("deko3d: new memory pool #%d (kind %d, %d MB)", (int)pools.size() - 1, (int)p_kind, (int)(POOL_SIZE >> 20)));

	Pool &np = pools[pools.size() - 1];
	uint32_t ofs;
	ERR_FAIL_COND_V(!_pool_alloc(np, p_size, p_align, ofs), Deko3dAlloc());
	a.block = np.block;
	a.offset = ofs;
	a.size = p_size;
	a.pool = (int32_t)pools.size() - 1;
	return a;
}

void Deko3dContext::_release_now(Deko3dAlloc &p_alloc) {
	if (!p_alloc.block) {
		return;
	}
	if (p_alloc.pool < 0) {
		dkMemBlockDestroy(p_alloc.block);
	} else {
		_pool_free(pools[p_alloc.pool], p_alloc.offset, p_alloc.size);
	}
	p_alloc = Deko3dAlloc();
}

void Deko3dContext::free_deferred(Deko3dAlloc &r_alloc) {
	if (!r_alloc.block) {
		return;
	}
	Deferred d;
	d.frame = frame_serial;
	d.alloc = r_alloc;
	deferred.push_back(d);
	r_alloc = Deko3dAlloc();
}

void Deko3dContext::_process_deferred(bool p_all) {
	uint32_t w = 0;
	for (uint32_t i = 0; i < deferred.size(); i++) {
		Deferred &d = deferred[i];
		if (p_all || frame_serial >= d.frame + FRAMES) {
			if (d.alloc.block) {
				_release_now(d.alloc);
			}
			if (d.image_slot != UINT32_MAX) {
				free_image_slots.push_back(d.image_slot);
			}
		} else {
			deferred[w++] = d;
		}
	}
	deferred.resize(w);
}

/* ---------------------------------------------------------------------- */
/* Descriptors                                                            */
/* ---------------------------------------------------------------------- */

uint32_t Deko3dContext::image_slot_alloc() {
	if (!free_image_slots.empty()) {
		uint32_t s = free_image_slots[free_image_slots.size() - 1];
		free_image_slots.resize(free_image_slots.size() - 1);
		return s;
	}
	ERR_FAIL_COND_V_MSG(image_slot_high_water >= MAX_IMAGE_DESCRIPTORS, 0, "deko3d: out of image descriptors.");
	return image_slot_high_water++;
}

void Deko3dContext::image_slot_free_deferred(uint32_t p_slot) {
	Deferred d;
	d.frame = frame_serial;
	d.image_slot = p_slot;
	deferred.push_back(d);
}

void Deko3dContext::write_image_descriptor(uint32_t p_slot, const dk::ImageView &p_view) {
	ERR_FAIL_UNSIGNED_INDEX(p_slot, MAX_IMAGE_DESCRIPTORS);
	dk::ImageDescriptor *descs = (dk::ImageDescriptor *)image_descriptors.cpu_addr();
	descs[p_slot].initialize(p_view);
	descriptors_dirty = true;
}

void Deko3dContext::flush_descriptors() {
	if (descriptors_dirty && in_frame) {
		dkCmdBufBarrier(cmd(), DkBarrier_None, DkInvalidateFlags_Descriptors);
		descriptors_dirty = false;
	}
}

/* ---------------------------------------------------------------------- */
/* Frames                                                                 */
/* ---------------------------------------------------------------------- */

void Deko3dContext::begin_frame() {
	ERR_FAIL_COND(in_frame);
	frame_index = (frame_index + 1) % FRAMES;
	frame_serial++;
	Frame &f = frames[frame_index];
	if (f.fence_pending) {
		f.fence.wait();
		f.fence_pending = false;
	}
	_process_deferred(false);

	f.cmdbuf.clear();
	f.cmdbuf.addMemory(f.cmd_mem.block, f.cmd_mem.offset, f.cmd_mem.size);
	f.ring_offset = 0;

	dkCmdBufBindImageDescriptorSet(f.cmdbuf, image_descriptors.gpu_addr(), MAX_IMAGE_DESCRIPTORS);
	dkCmdBufBindSamplerDescriptorSet(f.cmdbuf, sampler_descriptors.gpu_addr(), MAX_SAMPLER_DESCRIPTORS);
	// This frame's ring reuses the GPU addresses of the frame FRAMES ago, and
	// replaced buffers (skeletons, meshes) reuse freed pool memory. The CPU writes
	// them uncached, but the GPU may still hold the old contents in its caches —
	// notably the shader data/uniform (constbuf) cache, which only
	// DkInvalidateFlags_Shader clears. Without this, draws intermittently read a
	// previous frame's transforms/materials/bones: stray flat polygons, objects
	// vanishing for a frame, scrambled skinned meshes.
	dkCmdBufBarrier(f.cmdbuf, DkBarrier_None, DkInvalidateFlags_Shader | DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors | DkInvalidateFlags_L2Cache);
	in_frame = true;
	descriptors_dirty = true;
	swap_slot = -1;
}

void Deko3dContext::end_frame(bool p_present) {
	ERR_FAIL_COND(!in_frame);
	Frame &f = frames[frame_index];
	if (p_present && swap_slot < 0) {
		// Nothing was drawn to the screen this frame: present a black image.
		dk::Image &img = acquire_screen();
		dk::ImageView view{ img };
		f.cmdbuf.bindRenderTargets({ &view });
		f.cmdbuf.setScissors(0, { { 0, 0, width, height } });
		f.cmdbuf.clearColor(0, DkColorMask_RGBA, 0.0f, 0.0f, 0.0f, 1.0f);
	}
	DkCmdList list = f.cmdbuf.finishList();
	flush_uploads(); // Textures this frame samples must be on the GPU first.
	queue.submitCommands(list);
	queue.signalFence(f.fence);
	f.fence_pending = true;
	if (p_present && swap_slot >= 0) {
		queue.presentImage(swapchain, swap_slot);
	}
	queue.flush();
	swap_slot = -1;
	in_frame = false;
	_report_stats(false);
}

DkGpuAddr Deko3dContext::ring_alloc(uint32_t p_size, uint32_t p_align, void **r_cpu) {
	Frame &f = frames[frame_index];
	const uint32_t ofs = _align_up(f.ring_offset, MAX(p_align, 4u));
	ERR_FAIL_COND_V_MSG(ofs + p_size > f.ring.size, DK_GPU_ADDR_INVALID, "deko3d: per-frame data ring exhausted.");
	f.ring_offset = ofs + p_size;
	if (r_cpu) {
		*r_cpu = f.ring.cpu_addr() + ofs;
	}
	return f.ring.gpu_addr() + ofs;
}

dk::Image &Deko3dContext::acquire_screen() {
	if (swap_slot < 0) {
		swap_slot = queue.acquireImage(swapchain);
	}
	return swap_images[swap_slot];
}

/* ---------------------------------------------------------------------- */
/* Uploads                                                                */
/* ---------------------------------------------------------------------- */

void Deko3dContext::_upload_begin() {
	if (upload_open) {
		return;
	}
	upload_cmdbuf.clear();
	upload_cmdbuf.addMemory(upload_cmd_mem.block, upload_cmd_mem.offset, upload_cmd_mem.size);
	upload_open = true;
	upload_bytes = 0;
	upload_ops = 0;
}

void Deko3dContext::upload_image(dk::Image &p_image, uint32_t p_mip, uint32_t p_x, uint32_t p_y, uint32_t p_w, uint32_t p_h, const uint8_t *p_rgba8, uint32_t p_row_bytes) {
	const uint32_t tight = p_w * 4;
	// Keep a batch's staging (and command memory) bounded.
	if (upload_open && (upload_bytes + tight * p_h > 32 * 1024 * 1024 || upload_ops >= 256)) {
		flush_uploads();
	}
	Deko3dAlloc staging = alloc(DEKO3D_MEM_BUFFER, tight * p_h, 256);
	ERR_FAIL_COND(!staging.is_valid());
	uint8_t *dst = staging.cpu_addr();
	if (p_row_bytes == tight) {
		memcpy(dst, p_rgba8, (size_t)tight * p_h);
	} else {
		for (uint32_t y = 0; y < p_h; y++) {
			memcpy(dst + y * tight, p_rgba8 + y * p_row_bytes, tight);
		}
	}

	_upload_begin();
	dk::ImageView view{ p_image };
	view.setMipLevels(p_mip);
	DkCopyBuf src = {};
	src.addr = staging.gpu_addr();
	src.rowLength = 0; // Tightly packed.
	src.imageHeight = 0;
	DkImageRect rect = { p_x, p_y, 0, p_w, p_h, 1 };
	dkCmdBufCopyBufferToImage(upload_cmdbuf, &src, &view, &rect, 0);
	upload_staging.push_back(staging);
	upload_bytes += tight * p_h;
	upload_ops++;
}

void Deko3dContext::generate_mipmaps(dk::Image &p_image, uint32_t p_width, uint32_t p_height, uint32_t p_levels) {
	if (p_levels < 2) {
		return;
	}
	if (upload_open && upload_ops + p_levels >= 256) {
		flush_uploads();
	}
	_upload_begin();
	for (uint32_t level = 1; level < p_levels; level++) {
		// Previous level's copy/blit must land before it is read.
		dkCmdBufBarrier(upload_cmdbuf, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
		dk::ImageView sv{ p_image };
		sv.setMipLevels(level - 1);
		dk::ImageView dv{ p_image };
		dv.setMipLevels(level);
		DkImageRect sr = { 0, 0, 0, MAX(1u, p_width >> (level - 1)), MAX(1u, p_height >> (level - 1)), 1 };
		DkImageRect dr = { 0, 0, 0, MAX(1u, p_width >> level), MAX(1u, p_height >> level), 1 };
		dkCmdBufBlitImage(upload_cmdbuf, &sv, &sr, &dv, &dr, DkBlitFlag_FilterLinear, 0);
		upload_ops++;
	}
}

void Deko3dContext::flush_uploads() {
	if (!upload_open) {
		return;
	}
	upload_open = false;
	const uint64_t t0 = armGetSystemTick();
	dkCmdBufBarrier(upload_cmdbuf, DkBarrier_Full, DkInvalidateFlags_Image | DkInvalidateFlags_L2Cache);
	queue.submitCommands(upload_cmdbuf.finishList());
	queue.signalFence(upload_fence);
	queue.flush();
	upload_fence.wait();
	for (uint32_t i = 0; i < upload_staging.size(); i++) {
		_release_now(upload_staging[i]);
	}
	upload_staging.clear();
	stat_texture_usec += armTicksToNs(armGetSystemTick() - t0) / 1000; // GPU copy time.
}

// modules/webp/image_loader_webp.cpp (weak: the webp module may be disabled).
extern uint64_t switch_webp_decode_usec __attribute__((weak));
extern uint32_t switch_webp_decodes __attribute__((weak));
extern uint64_t switch_webp_decode_bytes __attribute__((weak));

void Deko3dContext::_report_stats(bool p_force) {
	const uint64_t webp_usec = &switch_webp_decode_usec ? switch_webp_decode_usec : 0;
	const uint64_t total = stat_texture_usec + stat_compile_usec + stat_cache_usec + webp_usec;
	if (total == 0 || (!p_force && total < 250000)) {
		return;
	}
	print_line(vformat("deko3d: %d textures (%d MB) uploaded in %d ms; %d shaders compiled in %d ms",
			(int)stat_textures, (int)(stat_texture_bytes >> 20), (int)(stat_texture_usec / 1000), (int)stat_compiles, (int)(stat_compile_usec / 1000)));
	print_line(vformat("deko3d: %d shaders loaded from the SD cache in %d ms", (int)stat_cache_loads, (int)(stat_cache_usec / 1000)));
	if (&switch_webp_decode_usec && switch_webp_decodes) {
		// CPU time the resource loader spent decoding WebP textures (before upload).
		print_line(vformat("deko3d: %d WebP images decoded (%d MB) in %d ms", (int)switch_webp_decodes, (int)(switch_webp_decode_bytes >> 20), (int)(switch_webp_decode_usec / 1000)));
		switch_webp_decode_usec = 0;
		switch_webp_decodes = 0;
		switch_webp_decode_bytes = 0;
	}
	stat_texture_usec = stat_compile_usec = stat_cache_usec = 0;
	stat_textures = stat_compiles = stat_cache_loads = 0;
	stat_texture_bytes = 0;
}

/* ---------------------------------------------------------------------- */
/* Shaders                                                                */
/* ---------------------------------------------------------------------- */

namespace {
struct DkshHeader {
	uint32_t magic, header_sz, control_sz, code_sz, programs_off, num_programs;
};

bool read_file(const String &p_path, LocalVector<uint8_t> &r_data) {
	FILE *f = fopen(p_path.utf8().get_data(), "rb");
	if (!f) {
		return false;
	}
	fseek(f, 0, SEEK_END);
	long sz = ftell(f);
	fseek(f, 0, SEEK_SET);
	if (sz <= 0) {
		fclose(f);
		return false;
	}
	r_data.resize(sz);
	bool ok = fread(r_data.ptr(), 1, sz, f) == (size_t)sz;
	fclose(f);
	return ok;
}

void write_file(const String &p_path, const uint8_t *p_data, size_t p_size) {
	const String tmp = p_path + ".tmp";
	FILE *f = fopen(tmp.utf8().get_data(), "wb");
	if (!f) {
		return;
	}
	bool ok = fwrite(p_data, 1, p_size, f) == p_size;
	fclose(f);
	if (ok) {
		rename(tmp.utf8().get_data(), p_path.utf8().get_data());
	} else {
		remove(tmp.utf8().get_data());
	}
}
} // namespace

bool Deko3dContext::compile_shader(DkStage p_stage, const String &p_glsl, dk::Shader &r_shader, Deko3dAlloc &r_code, String *r_log) {
	Deko3dUamStage uam_stage;
	switch (p_stage) {
		case DkStage_Vertex:
			uam_stage = DEKO3D_UAM_VERTEX;
			break;
		case DkStage_Fragment:
			uam_stage = DEKO3D_UAM_FRAGMENT;
			break;
		case DkStage_Compute:
			uam_stage = DEKO3D_UAM_COMPUTE;
			break;
		default:
			ERR_FAIL_V_MSG(false, "deko3d: unsupported shader stage.");
	}

	const CharString src = p_glsl.utf8();
	const String key = (String(DEKO3D_SHADER_CACHE_SALT) + itos((int)uam_stage) + "\n" + p_glsl).sha1_text();
	const String path = String(DEKO3D_SHADER_CACHE_DIR) + "/" + key + ".dksh";

	LocalVector<uint8_t> blob;
	const uint64_t tc0 = armGetSystemTick();
	if (read_file(path, blob)) {
		stat_cache_loads++;
		stat_cache_usec += armTicksToNs(armGetSystemTick() - tc0) / 1000;
	} else {
		const uint64_t t0 = armGetSystemTick();
		Deko3dUamResult res = deko3d_uam_compile(uam_stage, src.get_data());
		const double ms = (double)armTicksToNs(armGetSystemTick() - t0) / 1e6;
		if (r_log) {
			*r_log = String::utf8(res.log ? res.log : "");
		}
		if (!res.ok) {
			ERR_PRINT(vformat("deko3d: shader compilation failed:\n%s", String::utf8(res.log ? res.log : "")));
			deko3d_uam_free(res);
			return false;
		}
		print_verbose(vformat("deko3d: compiled %s shader (%d bytes) in %.2f ms", uam_stage == DEKO3D_UAM_VERTEX ? "vertex" : "fragment", (int)res.dksh_size, ms));
		blob.resize(res.dksh_size);
		memcpy(blob.ptr(), res.dksh, res.dksh_size);
		deko3d_uam_free(res);
		mkdir("sdmc:/godot", 0777);
		mkdir(DEKO3D_SHADER_CACHE_DIR, 0777);
		write_file(path, blob.ptr(), blob.size());
		stat_compiles++;
		stat_compile_usec += armTicksToNs(armGetSystemTick() - t0) / 1000;
	}

	ERR_FAIL_COND_V(blob.size() < sizeof(DkshHeader), false);
	const DkshHeader *hdr = (const DkshHeader *)blob.ptr();
	ERR_FAIL_COND_V_MSG(hdr->magic != 0x48534b44, false, "deko3d: bad DKSH blob (stale cache file?).");
	ERR_FAIL_COND_V(blob.size() < hdr->control_sz + hdr->code_sz, false);

	r_code = alloc(DEKO3D_MEM_CODE, hdr->code_sz, DK_SHADER_CODE_ALIGNMENT);
	ERR_FAIL_COND_V(!r_code.is_valid(), false);
	memcpy(r_code.cpu_addr(), blob.ptr() + hdr->control_sz, hdr->code_sz);

	dk::ShaderMaker maker{ r_code.block, r_code.offset };
	maker.control = blob.ptr(); // Only read during initialize.
	dkShaderInitialize(&r_shader, &maker);
	if (in_frame) {
		// The code may land in memory a freed shader used; drop stale code
		// before the draws that follow use it.
		dkCmdBufBarrier(cmd(), DkBarrier_None, DkInvalidateFlags_Shader);
	}
	return true;
}

/* ---------------------------------------------------------------------- */
/* Lifetime                                                               */
/* ---------------------------------------------------------------------- */

Error Deko3dContext::initialize(uint32_t p_width, uint32_t p_height) {
	width = p_width;
	height = p_height;

	device = dk::DeviceMaker{}.setCbDebug(_deko3d_debug_cb).create();
	ERR_FAIL_COND_V(!device, ERR_CANT_CREATE);
	queue = dk::QueueMaker{ device }.setFlags(DkQueueFlags_Graphics).create();
	ERR_FAIL_COND_V(!queue, ERR_CANT_CREATE);

	// Descriptor pools.
	image_descriptors = alloc(DEKO3D_MEM_BUFFER, MAX_IMAGE_DESCRIPTORS * sizeof(dk::ImageDescriptor), DK_IMAGE_DESCRIPTOR_ALIGNMENT);
	sampler_descriptors = alloc(DEKO3D_MEM_BUFFER, MAX_SAMPLER_DESCRIPTORS * sizeof(dk::SamplerDescriptor), DK_SAMPLER_DESCRIPTOR_ALIGNMENT);
	ERR_FAIL_COND_V(!image_descriptors.is_valid() || !sampler_descriptors.is_valid(), ERR_CANT_CREATE);
	memset(image_descriptors.cpu_addr(), 0, image_descriptors.size);

	dk::SamplerDescriptor *sd = (dk::SamplerDescriptor *)sampler_descriptors.cpu_addr();
	for (uint32_t bits = 0; bits < SAMPLER_COUNT; bits++) {
		const bool filter = bits & SAMPLER_FILTER;
		dk::Sampler s;
		DkMipFilter mip = DkMipFilter_None;
		if (bits & SAMPLER_MIPMAPS) {
			mip = filter ? DkMipFilter_Linear : DkMipFilter_Nearest;
		}
		s.setFilter(filter ? DkFilter_Linear : DkFilter_Nearest, filter ? DkFilter_Linear : DkFilter_Nearest, mip);
		DkWrapMode wrap = DkWrapMode_ClampToEdge;
		if (bits & SAMPLER_MIRROR) {
			wrap = DkWrapMode_MirroredRepeat;
		} else if (bits & SAMPLER_REPEAT) {
			wrap = DkWrapMode_Repeat;
		}
		s.setWrapMode(wrap, wrap, wrap);
		sd[bits].initialize(s);
	}

	// Per-frame command memory + data ring.
	for (uint32_t i = 0; i < FRAMES; i++) {
		frames[i].cmd_mem = alloc(DEKO3D_MEM_BUFFER, CMD_MEM_SIZE, DK_CMDMEM_ALIGNMENT);
		frames[i].ring = alloc(DEKO3D_MEM_BUFFER, RING_SIZE, 256);
		ERR_FAIL_COND_V(!frames[i].cmd_mem.is_valid() || !frames[i].ring.is_valid(), ERR_CANT_CREATE);
		frames[i].cmdbuf = dk::CmdBufMaker{ device }.create();
	}
	upload_cmd_mem = alloc(DEKO3D_MEM_BUFFER, 64 * 1024, DK_CMDMEM_ALIGNMENT);
	upload_cmdbuf = dk::CmdBufMaker{ device }.create();
	upload_fence = dk::Fence{};

	// Swapchain. Present images must not be GPU-compressed (the display reads raw bytes).
	dk::ImageLayout layout;
	dk::ImageLayoutMaker{ device }
			.setFlags(DkImageFlags_UsageRender | DkImageFlags_UsagePresent | DkImageFlags_Usage2DEngine)
			.setFormat(DkImageFormat_RGBA8_Unorm)
			.setDimensions(width, height)
			.initialize(layout);
	uint32_t img_align = MAX((uint32_t)layout.getAlignment(), (uint32_t)DK_MEMBLOCK_ALIGNMENT);
	const uint32_t img_size = _align_up((uint32_t)layout.getSize(), img_align);
	{
		DkMemBlockMaker mk;
		dkMemBlockMakerDefaults(&mk, device, img_size * SWAP_IMAGES);
		mk.flags = DkMemBlockFlags_GpuCached | DkMemBlockFlags_Image;
		swap_mem.block = dkMemBlockCreate(&mk);
		swap_mem.size = img_size * SWAP_IMAGES;
		ERR_FAIL_COND_V(!swap_mem.block, ERR_CANT_CREATE);
	}
	DkImage const *ptrs[SWAP_IMAGES];
	for (uint32_t i = 0; i < SWAP_IMAGES; i++) {
		swap_images[i].initialize(layout, swap_mem.block, i * img_size);
		ptrs[i] = &swap_images[i];
	}
	swapchain = dk::SwapchainMaker{ device, nwindowGetDefault(), ptrs, SWAP_IMAGES }.create();
	ERR_FAIL_COND_V(!swapchain, ERR_CANT_CREATE);

	print_line(vformat("deko3d: rasterizer device ready (%dx%d).", (int)width, (int)height));
	return OK;
}

void Deko3dContext::finalize() {
	if (!device) {
		return;
	}
	flush_uploads();
	queue.waitIdle();
	_process_deferred(true);
	swapchain.destroy();
	if (swap_mem.block) {
		dkMemBlockDestroy(swap_mem.block);
		swap_mem = Deko3dAlloc();
	}
	upload_cmdbuf.destroy();
	for (uint32_t i = 0; i < FRAMES; i++) {
		frames[i].cmdbuf.destroy();
	}
	for (uint32_t i = 0; i < pools.size(); i++) {
		dkMemBlockDestroy(pools[i].block);
	}
	pools.clear();
	queue.destroy();
	device.destroy();
}

Deko3dContext::Deko3dContext() {
	singleton = this;
}

Deko3dContext::~Deko3dContext() {
	finalize();
	if (singleton == this) {
		singleton = nullptr;
	}
}

#endif // DEKO3D_ENABLED
