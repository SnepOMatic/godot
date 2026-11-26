/**************************************************************************/
/*  deko3d_context.h                                                      */
/**************************************************************************/
/* Shared deko3d plumbing for the Godot 3 rasterizer: device/queue,       */
/* pooled GPU memory, descriptor pools, per-frame command buffers + data  */
/* ring, swapchain, synchronous uploads and on-device shader compilation. */
/**************************************************************************/

#ifndef DEKO3D_CONTEXT_H
#define DEKO3D_CONTEXT_H

#ifdef DEKO3D_ENABLED

#include "core/error_list.h"
#include "core/local_vector.h"
#include "core/ustring.h"

#include <deko3d.hpp>

// deko3d 0.5.0 (upper-left origin): clip-space +Y lands on framebuffer row 0,
// which is the top of the screen. If the whole picture ever comes out upside
// down on hardware, flip this one constant.
#define DEKO3D_NDC_POS_Y_IS_ROW0 1

enum Deko3dMemKind {
	DEKO3D_MEM_IMAGE, // GPU-only image memory.
	DEKO3D_MEM_BUFFER, // CPU-visible (uncached) + GPU-cached: staging, vertex data.
	DEKO3D_MEM_CODE, // Shader code.
	DEKO3D_MEM_KIND_MAX,
};

struct Deko3dAlloc {
	DkMemBlock block = nullptr;
	uint32_t offset = 0;
	uint32_t size = 0;
	int32_t pool = -1; // -1 = dedicated block.
	Deko3dMemKind kind = DEKO3D_MEM_BUFFER;

	DkGpuAddr gpu_addr() const { return block ? dkMemBlockGetGpuAddr(block) + offset : DK_GPU_ADDR_INVALID; }
	uint8_t *cpu_addr() const {
		uint8_t *base = block ? (uint8_t *)dkMemBlockGetCpuAddr(block) : nullptr;
		return base ? base + offset : nullptr;
	}
	bool is_valid() const { return block != nullptr; }
};

class Deko3dContext {
public:
	static constexpr uint32_t FRAMES = 2;
	static constexpr uint32_t SWAP_IMAGES = 2;
	static constexpr uint32_t CMD_MEM_SIZE = 4 * 1024 * 1024;
	static constexpr uint32_t RING_SIZE = 8 * 1024 * 1024;
	static constexpr uint32_t MAX_IMAGE_DESCRIPTORS = 8192;
	static constexpr uint32_t MAX_SAMPLER_DESCRIPTORS = 32;
	static constexpr uint32_t POOL_SIZE = 16 * 1024 * 1024;
	static constexpr uint32_t DEDICATED_THRESHOLD = 4 * 1024 * 1024;

	// Sampler descriptor slots, indexed by these bits.
	enum {
		SAMPLER_FILTER = 1,
		SAMPLER_REPEAT = 2,
		SAMPLER_MIPMAPS = 4,
		SAMPLER_MIRROR = 8,
		SAMPLER_COUNT = 16,
	};

private:
	struct FreeRange {
		uint32_t offset;
		uint32_t size;
	};
	struct Pool {
		DkMemBlock block = nullptr;
		Deko3dMemKind kind;
		LocalVector<FreeRange> free_ranges; // Sorted by offset.
	};
	struct Deferred {
		uint64_t frame;
		Deko3dAlloc alloc;
		uint32_t image_slot = UINT32_MAX;
	};

	dk::Device device;
	dk::Queue queue;

	LocalVector<Pool> pools;
	LocalVector<Deferred> deferred;

	Deko3dAlloc image_descriptors;
	Deko3dAlloc sampler_descriptors;
	LocalVector<uint32_t> free_image_slots;
	uint32_t image_slot_high_water = 0;
	bool descriptors_dirty = true;

	struct Frame {
		Deko3dAlloc cmd_mem;
		dk::CmdBuf cmdbuf;
		dk::Fence fence;
		bool fence_pending = false;
		Deko3dAlloc ring;
		uint32_t ring_offset = 0;
	};
	Frame frames[FRAMES];
	uint32_t frame_index = 0;
	uint64_t frame_serial = 0;
	bool in_frame = false;

	Deko3dAlloc swap_mem;
	dk::Image swap_images[SWAP_IMAGES];
	dk::Swapchain swapchain;
	int swap_slot = -1;
	uint32_t width = 1280;
	uint32_t height = 720;

	Deko3dAlloc upload_cmd_mem;
	dk::CmdBuf upload_cmdbuf;
	dk::Fence upload_fence;
	// Batched uploads: copies (and mip blits) are recorded into upload_cmdbuf and
	// submitted together, instead of one submit + queue-idle wait per mip level.
	bool upload_open = false;
	uint32_t upload_bytes = 0;
	uint32_t upload_ops = 0;
	LocalVector<Deko3dAlloc> upload_staging;
	void _upload_begin();

	bool _pool_alloc(Pool &p_pool, uint32_t p_size, uint32_t p_align, uint32_t &r_offset);
	void _pool_free(Pool &p_pool, uint32_t p_offset, uint32_t p_size);
	void _release_now(Deko3dAlloc &p_alloc);
	void _process_deferred(bool p_all);

	static Deko3dContext *singleton;

public:
	static Deko3dContext *get_singleton() { return singleton; }

	Error initialize(uint32_t p_width, uint32_t p_height);
	void finalize();

	dk::Device &get_device() { return device; }
	uint32_t get_width() const { return width; }
	uint32_t get_height() const { return height; }

	// --- Memory ---
	Deko3dAlloc alloc(Deko3dMemKind p_kind, uint32_t p_size, uint32_t p_align);
	// Released once the GPU can no longer be using it (FRAMES frames later).
	void free_deferred(Deko3dAlloc &r_alloc);

	// --- Descriptors ---
	uint32_t image_slot_alloc();
	void image_slot_free_deferred(uint32_t p_slot);
	void write_image_descriptor(uint32_t p_slot, const dk::ImageView &p_view);
	uint32_t sampler_slot(uint32_t p_sampler_bits) const { return p_sampler_bits & (SAMPLER_COUNT - 1); }
	// Makes CPU-written descriptors visible to the GPU (call before drawing).
	void flush_descriptors();

	// --- Frames ---
	void begin_frame();
	void end_frame(bool p_present);
	bool is_in_frame() const { return in_frame; }
	dk::CmdBuf &cmd() { return frames[frame_index].cmdbuf; }
	// Per-frame transient memory (vertices, uniforms). Returns the GPU address.
	DkGpuAddr ring_alloc(uint32_t p_size, uint32_t p_align, void **r_cpu);

	// --- Swapchain ---
	// Acquires (once per frame) and returns the image to render the final output into.
	dk::Image &acquire_screen();

	// --- Uploads (batched) ---
	// Records a copy into the upload batch. Data is copied to staging right away,
	// so the caller's buffer can go. The batch is submitted (before any frame
	// that could use the texture) by flush_uploads().
	void upload_image(dk::Image &p_image, uint32_t p_mip, uint32_t p_x, uint32_t p_y, uint32_t p_w, uint32_t p_h, const uint8_t *p_rgba8, uint32_t p_row_bytes);
	// Fills mips 1..p_levels-1 from mip 0 on the GPU (2D engine, linear filter).
	// The image needs DkImageFlags_Usage2DEngine.
	void generate_mipmaps(dk::Image &p_image, uint32_t p_width, uint32_t p_height, uint32_t p_levels);
	// Submits pending uploads and waits for them (frees the staging memory).
	void flush_uploads();

	// --- Load-time stats (printed by end_frame when significant) ---
	uint64_t stat_texture_usec = 0;
	uint32_t stat_textures = 0;
	uint64_t stat_texture_bytes = 0;
	uint64_t stat_compile_usec = 0;
	uint32_t stat_compiles = 0;
	uint32_t stat_cache_loads = 0;
	uint64_t stat_cache_usec = 0;
	void _report_stats(bool p_force);

	// --- Shaders ---
	// Compiles GLSL on device with uam (results cached on the SD card) and loads it.
	bool compile_shader(DkStage p_stage, const String &p_glsl, dk::Shader &r_shader, Deko3dAlloc &r_code, String *r_log = nullptr);

	Deko3dContext();
	~Deko3dContext();
};

#endif // DEKO3D_ENABLED

#endif // DEKO3D_CONTEXT_H
