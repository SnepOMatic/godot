/**************************************************************************/
/*  rasterizer_storage_deko3d_mesh.cpp                                    */
/**************************************************************************/
/* Stage 3a: 3D geometry storage for the deko3d rasterizer - meshes,      */
/* multimeshes, immediate geometry, skeletons, and render target depth.   */
/* Ported from drivers/gles3/rasterizer_storage_gles3.cpp: same data      */
/* layouts (so VisualServer's vertex arrays are used as-is) and the same  */
/* attribute locations as the GLES3 scene shader.                         */
/**************************************************************************/

#ifdef DEKO3D_ENABLED

#include "rasterizer_storage_deko3d.h"

#include "core/project_settings.h"
#include "servers/visual/visual_server_globals.h"
#include "servers/visual/visual_server_canvas.h"

#include <string.h>

void RasterizerStorageDeko3d::Mesh::update_multimeshes() {
	SelfList<MultiMesh> *mm = multimeshes.first();
	while (mm) {
		mm->self()->instance_change_notify(false, true);
		mm = mm->next();
	}
}

DkPrimitive RasterizerStorageDeko3d::dk_primitive(VS::PrimitiveType p_primitive) {
	switch (p_primitive) {
		case VS::PRIMITIVE_POINTS:
			return DkPrimitive_Points;
		case VS::PRIMITIVE_LINES:
			return DkPrimitive_Lines;
		case VS::PRIMITIVE_LINE_STRIP:
			return DkPrimitive_LineStrip;
		case VS::PRIMITIVE_LINE_LOOP:
			return DkPrimitive_LineLoop;
		case VS::PRIMITIVE_TRIANGLES:
			return DkPrimitive_Triangles;
		case VS::PRIMITIVE_TRIANGLE_STRIP:
			return DkPrimitive_TriangleStrip;
		case VS::PRIMITIVE_TRIANGLE_FAN:
			return DkPrimitive_TriangleFan;
		default:
			return DkPrimitive_Triangles;
	}
}

PoolVector<uint8_t> RasterizerStorageDeko3d::_read_alloc(const Deko3dAlloc &p_alloc, int p_size) {
	PoolVector<uint8_t> ret;
	if (p_size <= 0 || !p_alloc.is_valid()) {
		return ret;
	}
	ret.resize(p_size);
	PoolVector<uint8_t>::Write w = ret.write();
	memcpy(w.ptr(), p_alloc.cpu_addr(), p_size);
	return ret;
}

void RasterizerStorageDeko3d::_replace_buffer(Deko3dAlloc &r_alloc, const void *p_data, uint32_t p_size) {
	if (r_alloc.is_valid()) {
		ctx->free_deferred(r_alloc);
		r_alloc = Deko3dAlloc();
	}
	if (p_size == 0) {
		return;
	}
	r_alloc = ctx->alloc(DEKO3D_MEM_BUFFER, p_size, 256);
	ERR_FAIL_COND_MSG(!r_alloc.is_valid(), vformat("deko3d: %d-byte buffer allocation failed.", (int)p_size));
	memcpy(r_alloc.cpu_addr(), p_data, p_size);
}

/* ---------------------------------------------------------------------- */
/* Mesh                                                                   */
/* ---------------------------------------------------------------------- */

RID RasterizerStorageDeko3d::mesh_create() {
	Mesh *mesh = memnew(Mesh);
	return mesh_owner_dk.make_rid(mesh);
}

void RasterizerStorageDeko3d::mesh_add_surface(RID p_mesh, uint32_t p_format, VS::PrimitiveType p_primitive, const PoolVector<uint8_t> &p_array, int p_vertex_count, const PoolVector<uint8_t> &p_index_array, int p_index_count, const AABB &p_aabb, const Vector<PoolVector<uint8_t>> &p_blend_shapes, const Vector<AABB> &p_bone_aabbs) {
	PoolVector<uint8_t> array = p_array;

	Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND(!mesh);
	ERR_FAIL_COND(!(p_format & VS::ARRAY_FORMAT_VERTEX));
	{
		uint32_t bones_weight = VS::ARRAY_FORMAT_BONES | VS::ARRAY_FORMAT_WEIGHTS;
		ERR_FAIL_COND_MSG((p_format & bones_weight) && (p_format & bones_weight) != bones_weight, "Array must have both bones and weights in format or none.");
	}

	// Must match VisualServer::mesh_surface_make_offsets_from_format(), which
	// built `p_array` with the same setting.
	const bool use_split_stream = GLOBAL_GET("rendering/misc/mesh_storage/split_stream") && !(p_format & VS::ARRAY_FLAG_USE_DYNAMIC_UPDATE);

	Surface::Attrib attribs[VS::ARRAY_MAX - 1];
	int positions_stride = 0;
	int attributes_stride = 0;

	for (int i = 0; i < VS::ARRAY_MAX - 1; i++) {
		Surface::Attrib &a = attribs[i];
		a.location = i;
		if (!(p_format & (1 << i))) {
			continue;
		}
		a.enabled = true;
		a.stream = (use_split_stream && i != VS::ARRAY_VERTEX) ? 1 : 0;
		a.offset = 0; // Set below once the position size is known.

		switch (i) {
			case VS::ARRAY_VERTEX: {
				if (p_format & VS::ARRAY_FLAG_USE_2D_VERTICES) {
					if (p_format & VS::ARRAY_COMPRESS_VERTEX) {
						a.size = DkVtxAttribSize_2x16;
						positions_stride += 4;
					} else {
						a.size = DkVtxAttribSize_2x32;
						positions_stride += 8;
					}
				} else if (p_format & VS::ARRAY_COMPRESS_VERTEX) {
					a.size = DkVtxAttribSize_4x16; // xyz + padding (half floats).
					positions_stride += 8;
				} else {
					a.size = DkVtxAttribSize_3x32;
					positions_stride += 12;
				}
				a.dk_type = DkVtxAttribType_Float;
			} break;
			case VS::ARRAY_NORMAL: {
				if (p_format & VS::ARRAY_FLAG_USE_OCTAHEDRAL_COMPRESSION) {
					// Octahedral normal (+ tangent) packed into the tangent location,
					// like GLES3 (the scene shader unpacks it).
					a.location = VS::ARRAY_TANGENT;
					a.size = DkVtxAttribSize_2x16;
					a.dk_type = DkVtxAttribType_Snorm;
					attributes_stride += 4;
				} else if (p_format & VS::ARRAY_COMPRESS_NORMAL) {
					a.size = DkVtxAttribSize_4x8; // xyz + pad byte.
					a.dk_type = DkVtxAttribType_Snorm;
					attributes_stride += 4;
				} else {
					a.size = DkVtxAttribSize_3x32;
					a.dk_type = DkVtxAttribType_Float;
					attributes_stride += 12;
				}
			} break;
			case VS::ARRAY_TANGENT: {
				if (p_format & VS::ARRAY_FLAG_USE_OCTAHEDRAL_COMPRESSION) {
					a.enabled = false;
					if ((p_format & VS::ARRAY_COMPRESS_TANGENT) && (p_format & VS::ARRAY_COMPRESS_NORMAL)) {
						// Normal and tangent are oct16 each: one 4x8 attribute.
						attribs[VS::ARRAY_NORMAL].size = DkVtxAttribSize_4x8;
						attribs[VS::ARRAY_NORMAL].dk_type = DkVtxAttribType_Snorm;
					} else {
						// oct32 each: one 4x16 attribute.
						attribs[VS::ARRAY_NORMAL].size = DkVtxAttribSize_4x16;
						attribs[VS::ARRAY_NORMAL].dk_type = DkVtxAttribType_Snorm;
						attributes_stride += 4;
					}
				} else if (p_format & VS::ARRAY_COMPRESS_TANGENT) {
					a.size = DkVtxAttribSize_4x8;
					a.dk_type = DkVtxAttribType_Snorm;
					attributes_stride += 4;
				} else {
					a.size = DkVtxAttribSize_4x32;
					a.dk_type = DkVtxAttribType_Float;
					attributes_stride += 16;
				}
			} break;
			case VS::ARRAY_COLOR: {
				if (p_format & VS::ARRAY_COMPRESS_COLOR) {
					a.size = DkVtxAttribSize_4x8;
					a.dk_type = DkVtxAttribType_Unorm;
					attributes_stride += 4;
				} else {
					a.size = DkVtxAttribSize_4x32;
					a.dk_type = DkVtxAttribType_Float;
					attributes_stride += 16;
				}
			} break;
			case VS::ARRAY_TEX_UV:
			case VS::ARRAY_TEX_UV2: {
				const uint32_t compress = i == VS::ARRAY_TEX_UV ? VS::ARRAY_COMPRESS_TEX_UV : VS::ARRAY_COMPRESS_TEX_UV2;
				a.dk_type = DkVtxAttribType_Float;
				if (p_format & compress) {
					a.size = DkVtxAttribSize_2x16;
					attributes_stride += 4;
				} else {
					a.size = DkVtxAttribSize_2x32;
					attributes_stride += 8;
				}
			} break;
			case VS::ARRAY_BONES: {
				a.integer = true;
				a.dk_type = DkVtxAttribType_Uint;
				if (p_format & VS::ARRAY_FLAG_USE_16_BIT_BONES) {
					a.size = DkVtxAttribSize_4x16;
					attributes_stride += 8;
				} else {
					a.size = DkVtxAttribSize_4x8;
					attributes_stride += 4;
				}
			} break;
			case VS::ARRAY_WEIGHTS: {
				if (p_format & VS::ARRAY_COMPRESS_WEIGHTS) {
					a.size = DkVtxAttribSize_4x16;
					a.dk_type = DkVtxAttribType_Unorm;
					attributes_stride += 8;
				} else {
					a.size = DkVtxAttribSize_4x32;
					a.dk_type = DkVtxAttribType_Float;
					attributes_stride += 16;
				}
			} break;
		}
	}

	// Non-position offsets, as GLES3 computes them: position size (interleaved) or 0
	// (start of the second stream, split) + the sizes of the attributes before it.
	{
		int running = 0;
		for (int i = VS::ARRAY_NORMAL; i < VS::ARRAY_MAX - 1; i++) {
			if (!(p_format & (1 << i))) {
				continue;
			}
			Surface::Attrib &a = attribs[i];
			a.offset = (use_split_stream ? 0 : positions_stride) + running;
			int sz = 0;
			switch (i) {
				case VS::ARRAY_NORMAL:
					if (p_format & VS::ARRAY_FLAG_USE_OCTAHEDRAL_COMPRESSION) {
						sz = 4;
					} else {
						sz = (p_format & VS::ARRAY_COMPRESS_NORMAL) ? 4 : 12;
					}
					break;
				case VS::ARRAY_TANGENT:
					if (p_format & VS::ARRAY_FLAG_USE_OCTAHEDRAL_COMPRESSION) {
						sz = ((p_format & VS::ARRAY_COMPRESS_TANGENT) && (p_format & VS::ARRAY_COMPRESS_NORMAL)) ? 0 : 4;
					} else {
						sz = (p_format & VS::ARRAY_COMPRESS_TANGENT) ? 4 : 16;
					}
					break;
				case VS::ARRAY_COLOR:
					sz = (p_format & VS::ARRAY_COMPRESS_COLOR) ? 4 : 16;
					break;
				case VS::ARRAY_TEX_UV:
					sz = (p_format & VS::ARRAY_COMPRESS_TEX_UV) ? 4 : 8;
					break;
				case VS::ARRAY_TEX_UV2:
					sz = (p_format & VS::ARRAY_COMPRESS_TEX_UV2) ? 4 : 8;
					break;
				case VS::ARRAY_BONES:
					sz = (p_format & VS::ARRAY_FLAG_USE_16_BIT_BONES) ? 8 : 4;
					break;
				case VS::ARRAY_WEIGHTS:
					sz = (p_format & VS::ARRAY_COMPRESS_WEIGHTS) ? 8 : 16;
					break;
			}
			running += sz;
		}
	}

	const int stride = positions_stride + attributes_stride;
	const int array_size = stride * p_vertex_count;

	if (array.size() != array_size && array.size() + p_vertex_count * 2 == array_size) {
		// Old 3-half compressed-vertex format: insert the 4th half (as GLES3 does).
		array = PoolVector<uint8_t>();
		array.resize(p_array.size() + p_vertex_count * 2);
		PoolVector<uint8_t>::Write w = array.write();
		PoolVector<uint8_t>::Read r = p_array.read();
		uint16_t *w16 = (uint16_t *)w.ptr();
		const uint16_t *r16 = (const uint16_t *)r.ptr();
		uint16_t one = Math::make_half_float(1);
		for (int i = 0; i < p_vertex_count; i++) {
			*w16++ = *r16++;
			*w16++ = *r16++;
			*w16++ = *r16++;
			*w16++ = one;
			for (int j = 0; j < (stride / 2) - 4; j++) {
				*w16++ = *r16++;
			}
		}
	}
	ERR_FAIL_COND(array.size() != array_size);

	const bool index32 = p_vertex_count >= (1 << 16);
	int index_array_size = 0;
	if (p_format & VS::ARRAY_FORMAT_INDEX) {
		index_array_size = (index32 ? 4 : 2) * p_index_count;
	}
	ERR_FAIL_COND(p_index_array.size() != index_array_size);
	ERR_FAIL_COND(p_blend_shapes.size() != mesh->blend_shape_count);
	for (int i = 0; i < p_blend_shapes.size(); i++) {
		ERR_FAIL_COND(p_blend_shapes[i].size() != array_size);
	}

	Surface *surface = memnew(Surface);
	surface->array_len = p_vertex_count;
	surface->index_array_len = p_index_count;
	surface->array_byte_size = array_size;
	surface->index_array_byte_size = index_array_size;
	surface->primitive = p_primitive;
	surface->mesh = mesh;
	surface->format = p_format;
	surface->skeleton_bone_aabb = p_bone_aabbs;
	surface->skeleton_bone_used.resize(p_bone_aabbs.size());
	surface->aabb = p_aabb;
	surface->max_bone = p_bone_aabbs.size();
	for (int i = 0; i < surface->skeleton_bone_used.size(); i++) {
		const AABB &b = surface->skeleton_bone_aabb[i];
		surface->skeleton_bone_used.write[i] = !(b.size.x < 0 || b.size.y < 0 || b.size.z < 0);
	}
	for (int i = 0; i < VS::ARRAY_MAX - 1; i++) {
		surface->attribs[i] = attribs[i];
	}
	if (use_split_stream) {
		surface->stream_count = 2;
		surface->stream_offset[0] = 0;
		surface->stream_stride[0] = positions_stride;
		surface->stream_offset[1] = positions_stride * p_vertex_count;
		surface->stream_stride[1] = attributes_stride;
		if (attributes_stride == 0) {
			surface->stream_count = 1;
		}
	} else {
		surface->stream_count = 1;
		surface->stream_offset[0] = 0;
		surface->stream_stride[0] = stride;
	}

	{
		PoolVector<uint8_t>::Read vr = array.read();
		_replace_buffer(surface->vertex_mem, vr.ptr(), array_size);
	}
	if (index_array_size) {
		PoolVector<uint8_t>::Read ir = p_index_array.read();
		_replace_buffer(surface->index_mem, ir.ptr(), index_array_size);
		surface->index_format = index32 ? DkIdxFormat_Uint32 : DkIdxFormat_Uint16;
	}
	for (int i = 0; i < p_blend_shapes.size(); i++) {
		Deko3dAlloc bs;
		PoolVector<uint8_t>::Read br = p_blend_shapes[i].read();
		_replace_buffer(bs, br.ptr(), array_size);
		surface->blend_shapes.push_back(bs);
	}

	if (!surface->vertex_mem.is_valid() || (index_array_size && !surface->index_mem.is_valid())) {
		_surface_free(surface);
		ERR_FAIL_MSG("deko3d: out of GPU memory for a mesh surface.");
	}

	geometry_info.vertex_mem += array_size * (1 + p_blend_shapes.size()) + index_array_size;
	geometry_info.surfaces++;

	mesh->surfaces.push_back(surface);
	mesh->instance_change_notify(true, true);
}

void RasterizerStorageDeko3d::_surface_free(Surface *p_surface) {
	ctx->free_deferred(p_surface->vertex_mem);
	ctx->free_deferred(p_surface->index_mem);
	for (int i = 0; i < p_surface->blend_shapes.size(); i++) {
		ctx->free_deferred(p_surface->blend_shapes.write[i]);
	}
	memdelete(p_surface);
}

void RasterizerStorageDeko3d::mesh_set_blend_shape_count(RID p_mesh, int p_amount) {
	Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND(!mesh);
	ERR_FAIL_COND(mesh->surfaces.size() != 0);
	ERR_FAIL_COND(p_amount < 0);
	mesh->blend_shape_count = p_amount;
	mesh->instance_change_notify(true, false);
}

int RasterizerStorageDeko3d::mesh_get_blend_shape_count(RID p_mesh) const {
	const Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND_V(!mesh, 0);
	return mesh->blend_shape_count;
}

void RasterizerStorageDeko3d::mesh_set_blend_shape_mode(RID p_mesh, VS::BlendShapeMode p_mode) {
	Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND(!mesh);
	mesh->blend_shape_mode = p_mode;
}

VS::BlendShapeMode RasterizerStorageDeko3d::mesh_get_blend_shape_mode(RID p_mesh) const {
	const Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND_V(!mesh, VS::BLEND_SHAPE_MODE_NORMALIZED);
	return mesh->blend_shape_mode;
}

void RasterizerStorageDeko3d::mesh_set_blend_shape_values(RID p_mesh, PoolVector<float> p_values) {
	Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND(!mesh);
	mesh->blend_shape_values = p_values;
}

PoolVector<float> RasterizerStorageDeko3d::mesh_get_blend_shape_values(RID p_mesh) const {
	const Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND_V(!mesh, PoolVector<float>());
	return mesh->blend_shape_values;
}

void RasterizerStorageDeko3d::mesh_surface_update_region(RID p_mesh, int p_surface, int p_offset, const PoolVector<uint8_t> &p_data) {
	Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND(!mesh);
	ERR_FAIL_INDEX(p_surface, mesh->surfaces.size());
	Surface *s = mesh->surfaces[p_surface];
	const int total_size = p_data.size();
	ERR_FAIL_COND(p_offset < 0 || p_offset + total_size > s->array_byte_size);
	if (total_size == 0) {
		return;
	}

	// The current buffer may still be read by frames in flight: build a new one
	// (old contents + the update) and retire the old one deferred.
	Deko3dAlloc fresh = ctx->alloc(DEKO3D_MEM_BUFFER, s->array_byte_size, 256);
	ERR_FAIL_COND_MSG(!fresh.is_valid(), "deko3d: out of GPU memory updating a mesh surface.");
	memcpy(fresh.cpu_addr(), s->vertex_mem.cpu_addr(), s->array_byte_size);
	PoolVector<uint8_t>::Read r = p_data.read();
	memcpy(fresh.cpu_addr() + p_offset, r.ptr(), total_size);
	ctx->free_deferred(s->vertex_mem);
	s->vertex_mem = fresh;
}

void RasterizerStorageDeko3d::mesh_surface_set_material(RID p_mesh, int p_surface, RID p_material) {
	Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND(!mesh);
	ERR_FAIL_INDEX(p_surface, mesh->surfaces.size());
	if (mesh->surfaces[p_surface]->material == p_material) {
		return;
	}
	mesh->surfaces[p_surface]->material = p_material;
	mesh->instance_change_notify(false, true);
	mesh->update_multimeshes();
}

RID RasterizerStorageDeko3d::mesh_surface_get_material(RID p_mesh, int p_surface) const {
	const Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND_V(!mesh, RID());
	ERR_FAIL_INDEX_V(p_surface, mesh->surfaces.size(), RID());
	return mesh->surfaces[p_surface]->material;
}

int RasterizerStorageDeko3d::mesh_surface_get_array_len(RID p_mesh, int p_surface) const {
	const Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND_V(!mesh, 0);
	ERR_FAIL_INDEX_V(p_surface, mesh->surfaces.size(), 0);
	return mesh->surfaces[p_surface]->array_len;
}

int RasterizerStorageDeko3d::mesh_surface_get_array_index_len(RID p_mesh, int p_surface) const {
	const Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND_V(!mesh, 0);
	ERR_FAIL_INDEX_V(p_surface, mesh->surfaces.size(), 0);
	return mesh->surfaces[p_surface]->index_array_len;
}

PoolVector<uint8_t> RasterizerStorageDeko3d::mesh_surface_get_array(RID p_mesh, int p_surface) const {
	const Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND_V(!mesh, PoolVector<uint8_t>());
	ERR_FAIL_INDEX_V(p_surface, mesh->surfaces.size(), PoolVector<uint8_t>());
	const Surface *s = mesh->surfaces[p_surface];
	return _read_alloc(s->vertex_mem, s->array_byte_size);
}

PoolVector<uint8_t> RasterizerStorageDeko3d::mesh_surface_get_index_array(RID p_mesh, int p_surface) const {
	const Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND_V(!mesh, PoolVector<uint8_t>());
	ERR_FAIL_INDEX_V(p_surface, mesh->surfaces.size(), PoolVector<uint8_t>());
	const Surface *s = mesh->surfaces[p_surface];
	return _read_alloc(s->index_mem, s->index_array_byte_size);
}

uint32_t RasterizerStorageDeko3d::mesh_surface_get_format(RID p_mesh, int p_surface) const {
	const Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND_V(!mesh, 0);
	ERR_FAIL_INDEX_V(p_surface, mesh->surfaces.size(), 0);
	return mesh->surfaces[p_surface]->format;
}

VS::PrimitiveType RasterizerStorageDeko3d::mesh_surface_get_primitive_type(RID p_mesh, int p_surface) const {
	const Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND_V(!mesh, VS::PRIMITIVE_MAX);
	ERR_FAIL_INDEX_V(p_surface, mesh->surfaces.size(), VS::PRIMITIVE_MAX);
	return mesh->surfaces[p_surface]->primitive;
}

AABB RasterizerStorageDeko3d::mesh_surface_get_aabb(RID p_mesh, int p_surface) const {
	const Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND_V(!mesh, AABB());
	ERR_FAIL_INDEX_V(p_surface, mesh->surfaces.size(), AABB());
	return mesh->surfaces[p_surface]->aabb;
}

Vector<PoolVector<uint8_t>> RasterizerStorageDeko3d::mesh_surface_get_blend_shapes(RID p_mesh, int p_surface) const {
	const Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND_V(!mesh, Vector<PoolVector<uint8_t>>());
	ERR_FAIL_INDEX_V(p_surface, mesh->surfaces.size(), Vector<PoolVector<uint8_t>>());
	const Surface *s = mesh->surfaces[p_surface];
	Vector<PoolVector<uint8_t>> bsarr;
	for (int i = 0; i < s->blend_shapes.size(); i++) {
		bsarr.push_back(_read_alloc(s->blend_shapes[i], s->array_byte_size));
	}
	return bsarr;
}

Vector<AABB> RasterizerStorageDeko3d::mesh_surface_get_skeleton_aabb(RID p_mesh, int p_surface) const {
	const Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND_V(!mesh, Vector<AABB>());
	ERR_FAIL_INDEX_V(p_surface, mesh->surfaces.size(), Vector<AABB>());
	return mesh->surfaces[p_surface]->skeleton_bone_aabb;
}

void RasterizerStorageDeko3d::mesh_remove_surface(RID p_mesh, int p_surface) {
	Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND(!mesh);
	ERR_FAIL_INDEX(p_surface, mesh->surfaces.size());
	Surface *s = mesh->surfaces[p_surface];
	geometry_info.vertex_mem -= s->array_byte_size * (1 + s->blend_shapes.size()) + s->index_array_byte_size;
	geometry_info.surfaces--;
	_surface_free(s);
	mesh->surfaces.remove(p_surface);
	mesh->instance_change_notify(true, true);
}

int RasterizerStorageDeko3d::mesh_get_surface_count(RID p_mesh) const {
	const Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND_V(!mesh, 0);
	return mesh->surfaces.size();
}

void RasterizerStorageDeko3d::mesh_set_custom_aabb(RID p_mesh, const AABB &p_aabb) {
	Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND(!mesh);
	mesh->custom_aabb = p_aabb;
	mesh->instance_change_notify(true, false);
}

AABB RasterizerStorageDeko3d::mesh_get_custom_aabb(RID p_mesh) const {
	const Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND_V(!mesh, AABB());
	return mesh->custom_aabb;
}

AABB RasterizerStorageDeko3d::mesh_get_aabb(RID p_mesh, RID p_skeleton) const {
	Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND_V(!mesh, AABB());

	if (mesh->custom_aabb != AABB()) {
		return mesh->custom_aabb;
	}

	Skeleton *sk = p_skeleton.is_valid() ? skeleton_owner_dk.getornull(p_skeleton) : nullptr;
	AABB aabb;

	for (int i = 0; i < mesh->surfaces.size(); i++) {
		const Surface *s = mesh->surfaces[i];
		AABB laabb;
		if (sk && sk->size != 0 && (s->format & VS::ARRAY_FORMAT_BONES) && s->skeleton_bone_aabb.size()) {
			const int bs = s->skeleton_bone_aabb.size();
			const AABB *skbones = s->skeleton_bone_aabb.ptr();
			const bool *skused = s->skeleton_bone_used.ptr();
			ERR_CONTINUE(bs > sk->size);
			const float *texture = sk->skel_texture.ptr();
			bool first = true;
			for (int j = 0; j < bs; j++) {
				if (!skused[j]) {
					continue;
				}
				Transform mtx;
				if (sk->use_2d) {
					int base_ofs = ((j / 256) * 256) * 2 * 4 + (j % 256) * 4;
					mtx.basis[0].x = texture[base_ofs + 0];
					mtx.basis[0].y = texture[base_ofs + 1];
					mtx.origin.x = texture[base_ofs + 3];
					base_ofs += 256 * 4;
					mtx.basis[1].x = texture[base_ofs + 0];
					mtx.basis[1].y = texture[base_ofs + 1];
					mtx.origin.y = texture[base_ofs + 3];
				} else {
					int base_ofs = ((j / 256) * 256) * 3 * 4 + (j % 256) * 4;
					for (int r = 0; r < 3; r++) {
						mtx.basis[r].x = texture[base_ofs + 0];
						mtx.basis[r].y = texture[base_ofs + 1];
						mtx.basis[r].z = texture[base_ofs + 2];
						mtx.origin[r] = texture[base_ofs + 3];
						base_ofs += 256 * 4;
					}
				}
				AABB baabb = mtx.xform(skbones[j]);
				if (first) {
					laabb = baabb;
					first = false;
				} else {
					laabb.merge_with(baabb);
				}
			}
		} else {
			laabb = s->aabb;
		}

		if (i == 0) {
			aabb = laabb;
		} else {
			aabb.merge_with(laabb);
		}
	}
	return aabb;
}

void RasterizerStorageDeko3d::mesh_clear(RID p_mesh) {
	Mesh *mesh = mesh_owner_dk.getornull(p_mesh);
	ERR_FAIL_COND(!mesh);
	while (mesh->surfaces.size()) {
		mesh_remove_surface(p_mesh, 0);
	}
}

/* ---------------------------------------------------------------------- */
/* MultiMesh                                                              */
/* ---------------------------------------------------------------------- */

#define MM_MARK_DIRTY(mm, data, aabb)                         \
	do {                                                      \
		if (data) {                                           \
			(mm)->dirty_data = true;                          \
		}                                                     \
		if (aabb) {                                           \
			(mm)->dirty_aabb = true;                          \
		}                                                     \
		if (!(mm)->update_list.in_list()) {                   \
			multimesh_update_list.add(&(mm)->update_list);    \
		}                                                     \
	} while (0)

RID RasterizerStorageDeko3d::_multimesh_create() {
	MultiMesh *multimesh = memnew(MultiMesh);
	return multimesh_owner_dk.make_rid(multimesh);
}

void RasterizerStorageDeko3d::_multimesh_allocate(RID p_multimesh, int p_instances, VS::MultimeshTransformFormat p_transform_format, VS::MultimeshColorFormat p_color_format, VS::MultimeshCustomDataFormat p_data_format) {
	MultiMesh *mm = multimesh_owner_dk.getornull(p_multimesh);
	ERR_FAIL_COND(!mm);

	if (mm->size == p_instances && mm->transform_format == p_transform_format && mm->color_format == p_color_format && mm->custom_data_format == p_data_format) {
		return;
	}

	if (mm->buffer.is_valid()) {
		ctx->free_deferred(mm->buffer);
		mm->buffer = Deko3dAlloc();
	}
	mm->data.resize(0);

	mm->size = p_instances;
	mm->transform_format = p_transform_format;
	mm->color_format = p_color_format;
	mm->custom_data_format = p_data_format;

	if (mm->size) {
		mm->xform_floats = p_transform_format == VS::MULTIMESH_TRANSFORM_2D ? 8 : 12;
		mm->color_floats = p_color_format == VS::MULTIMESH_COLOR_8BIT ? 1 : (p_color_format == VS::MULTIMESH_COLOR_FLOAT ? 4 : 0);
		mm->custom_data_floats = p_data_format == VS::MULTIMESH_CUSTOM_DATA_8BIT ? 1 : (p_data_format == VS::MULTIMESH_CUSTOM_DATA_FLOAT ? 4 : 0);

		const int format_floats = mm->stride_floats();
		mm->data.resize(format_floats * p_instances);
		float *dataptr = mm->data.ptrw();

		for (int i = 0; i < p_instances * format_floats; i += format_floats) {
			// Identity transform rows.
			for (int j = 0; j < mm->xform_floats; j++) {
				dataptr[i + j] = 0.0;
			}
			dataptr[i + 0] = 1.0;
			dataptr[i + 5] = 1.0;
			if (mm->xform_floats == 12) {
				dataptr[i + 10] = 1.0;
			}
			int ofs = i + mm->xform_floats;
			if (p_color_format == VS::MULTIMESH_COLOR_8BIT) {
				uint32_t white = 0xFFFFFFFF;
				memcpy(&dataptr[ofs], &white, 4);
				ofs += 1;
			} else if (p_color_format == VS::MULTIMESH_COLOR_FLOAT) {
				for (int j = 0; j < 4; j++) {
					dataptr[ofs + j] = 1.0;
				}
				ofs += 4;
			}
			if (p_data_format == VS::MULTIMESH_CUSTOM_DATA_8BIT) {
				uint32_t zero = 0;
				memcpy(&dataptr[ofs], &zero, 4);
			} else if (p_data_format == VS::MULTIMESH_CUSTOM_DATA_FLOAT) {
				for (int j = 0; j < 4; j++) {
					dataptr[ofs + j] = 0.0;
				}
			}
		}
	}

	MM_MARK_DIRTY(mm, true, true);
}

int RasterizerStorageDeko3d::_multimesh_get_instance_count(RID p_multimesh) const {
	MultiMesh *mm = multimesh_owner_dk.getornull(p_multimesh);
	ERR_FAIL_COND_V(!mm, 0);
	return mm->size;
}

void RasterizerStorageDeko3d::_multimesh_set_mesh(RID p_multimesh, RID p_mesh) {
	MultiMesh *mm = multimesh_owner_dk.getornull(p_multimesh);
	ERR_FAIL_COND(!mm);
	if (mm->mesh.is_valid()) {
		Mesh *mesh = mesh_owner_dk.getornull(mm->mesh);
		if (mesh) {
			mesh->multimeshes.remove(&mm->mesh_list);
		}
	}
	mm->mesh = p_mesh;
	if (mm->mesh.is_valid()) {
		Mesh *mesh = mesh_owner_dk.getornull(mm->mesh);
		if (mesh) {
			mesh->multimeshes.add(&mm->mesh_list);
		}
	}
	MM_MARK_DIRTY(mm, false, true);
}

void RasterizerStorageDeko3d::_multimesh_instance_set_transform(RID p_multimesh, int p_index, const Transform &p_transform) {
	MultiMesh *mm = multimesh_owner_dk.getornull(p_multimesh);
	ERR_FAIL_COND(!mm);
	ERR_FAIL_INDEX(p_index, mm->size);
	ERR_FAIL_COND(mm->transform_format == VS::MULTIMESH_TRANSFORM_2D);

	float *d = &mm->data.write[mm->stride_floats() * p_index];
	for (int r = 0; r < 3; r++) {
		d[r * 4 + 0] = p_transform.basis.elements[r][0];
		d[r * 4 + 1] = p_transform.basis.elements[r][1];
		d[r * 4 + 2] = p_transform.basis.elements[r][2];
		d[r * 4 + 3] = p_transform.origin[r];
	}
	MM_MARK_DIRTY(mm, true, true);
}

void RasterizerStorageDeko3d::_multimesh_instance_set_transform_2d(RID p_multimesh, int p_index, const Transform2D &p_transform) {
	MultiMesh *mm = multimesh_owner_dk.getornull(p_multimesh);
	ERR_FAIL_COND(!mm);
	ERR_FAIL_INDEX(p_index, mm->size);
	ERR_FAIL_COND(mm->transform_format == VS::MULTIMESH_TRANSFORM_3D);

	float *d = &mm->data.write[mm->stride_floats() * p_index];
	d[0] = p_transform.elements[0][0];
	d[1] = p_transform.elements[1][0];
	d[2] = 0;
	d[3] = p_transform.elements[2][0];
	d[4] = p_transform.elements[0][1];
	d[5] = p_transform.elements[1][1];
	d[6] = 0;
	d[7] = p_transform.elements[2][1];
	MM_MARK_DIRTY(mm, true, true);
}

static void _mm_write_color(float *p_dst, bool p_8bit, const Color &p_color) {
	if (p_8bit) {
		uint8_t *d8 = (uint8_t *)p_dst;
		d8[0] = CLAMP(p_color.r * 255.0, 0, 255);
		d8[1] = CLAMP(p_color.g * 255.0, 0, 255);
		d8[2] = CLAMP(p_color.b * 255.0, 0, 255);
		d8[3] = CLAMP(p_color.a * 255.0, 0, 255);
	} else {
		p_dst[0] = p_color.r;
		p_dst[1] = p_color.g;
		p_dst[2] = p_color.b;
		p_dst[3] = p_color.a;
	}
}

static Color _mm_read_color(const float *p_src, bool p_8bit) {
	if (p_8bit) {
		uint32_t u;
		memcpy(&u, p_src, 4);
		return Color::hex(BSWAP32(u));
	}
	return Color(p_src[0], p_src[1], p_src[2], p_src[3]);
}

void RasterizerStorageDeko3d::_multimesh_instance_set_color(RID p_multimesh, int p_index, const Color &p_color) {
	MultiMesh *mm = multimesh_owner_dk.getornull(p_multimesh);
	ERR_FAIL_COND(!mm);
	ERR_FAIL_INDEX(p_index, mm->size);
	ERR_FAIL_COND(mm->color_format == VS::MULTIMESH_COLOR_NONE);
	ERR_FAIL_INDEX(mm->color_format, VS::MULTIMESH_COLOR_MAX);
	float *d = &mm->data.write[mm->stride_floats() * p_index + mm->xform_floats];
	_mm_write_color(d, mm->color_format == VS::MULTIMESH_COLOR_8BIT, p_color);
	MM_MARK_DIRTY(mm, true, true);
}

void RasterizerStorageDeko3d::_multimesh_instance_set_custom_data(RID p_multimesh, int p_index, const Color &p_custom_data) {
	MultiMesh *mm = multimesh_owner_dk.getornull(p_multimesh);
	ERR_FAIL_COND(!mm);
	ERR_FAIL_INDEX(p_index, mm->size);
	ERR_FAIL_COND(mm->custom_data_format == VS::MULTIMESH_CUSTOM_DATA_NONE);
	ERR_FAIL_INDEX(mm->custom_data_format, VS::MULTIMESH_CUSTOM_DATA_MAX);
	float *d = &mm->data.write[mm->stride_floats() * p_index + mm->xform_floats + mm->color_floats];
	_mm_write_color(d, mm->custom_data_format == VS::MULTIMESH_CUSTOM_DATA_8BIT, p_custom_data);
	MM_MARK_DIRTY(mm, true, true);
}

RID RasterizerStorageDeko3d::_multimesh_get_mesh(RID p_multimesh) const {
	MultiMesh *mm = multimesh_owner_dk.getornull(p_multimesh);
	ERR_FAIL_COND_V(!mm, RID());
	return mm->mesh;
}

Transform RasterizerStorageDeko3d::_multimesh_instance_get_transform(RID p_multimesh, int p_index) const {
	MultiMesh *mm = multimesh_owner_dk.getornull(p_multimesh);
	ERR_FAIL_COND_V(!mm, Transform());
	ERR_FAIL_INDEX_V(p_index, mm->size, Transform());
	ERR_FAIL_COND_V(mm->transform_format == VS::MULTIMESH_TRANSFORM_2D, Transform());
	const float *d = &mm->data[mm->stride_floats() * p_index];
	Transform xform;
	for (int r = 0; r < 3; r++) {
		xform.basis.elements[r][0] = d[r * 4 + 0];
		xform.basis.elements[r][1] = d[r * 4 + 1];
		xform.basis.elements[r][2] = d[r * 4 + 2];
		xform.origin[r] = d[r * 4 + 3];
	}
	return xform;
}

Transform2D RasterizerStorageDeko3d::_multimesh_instance_get_transform_2d(RID p_multimesh, int p_index) const {
	MultiMesh *mm = multimesh_owner_dk.getornull(p_multimesh);
	ERR_FAIL_COND_V(!mm, Transform2D());
	ERR_FAIL_INDEX_V(p_index, mm->size, Transform2D());
	ERR_FAIL_COND_V(mm->transform_format == VS::MULTIMESH_TRANSFORM_3D, Transform2D());
	const float *d = &mm->data[mm->stride_floats() * p_index];
	Transform2D xform;
	xform.elements[0][0] = d[0];
	xform.elements[1][0] = d[1];
	xform.elements[2][0] = d[3];
	xform.elements[0][1] = d[4];
	xform.elements[1][1] = d[5];
	xform.elements[2][1] = d[7];
	return xform;
}

Color RasterizerStorageDeko3d::_multimesh_instance_get_color(RID p_multimesh, int p_index) const {
	MultiMesh *mm = multimesh_owner_dk.getornull(p_multimesh);
	ERR_FAIL_COND_V(!mm, Color());
	ERR_FAIL_INDEX_V(p_index, mm->size, Color());
	ERR_FAIL_COND_V(mm->color_format == VS::MULTIMESH_COLOR_NONE, Color());
	ERR_FAIL_INDEX_V(mm->color_format, VS::MULTIMESH_COLOR_MAX, Color());
	const float *d = &mm->data[mm->stride_floats() * p_index + mm->xform_floats];
	return _mm_read_color(d, mm->color_format == VS::MULTIMESH_COLOR_8BIT);
}

Color RasterizerStorageDeko3d::_multimesh_instance_get_custom_data(RID p_multimesh, int p_index) const {
	MultiMesh *mm = multimesh_owner_dk.getornull(p_multimesh);
	ERR_FAIL_COND_V(!mm, Color());
	ERR_FAIL_INDEX_V(p_index, mm->size, Color());
	ERR_FAIL_COND_V(mm->custom_data_format == VS::MULTIMESH_CUSTOM_DATA_NONE, Color());
	ERR_FAIL_INDEX_V(mm->custom_data_format, VS::MULTIMESH_CUSTOM_DATA_MAX, Color());
	const float *d = &mm->data[mm->stride_floats() * p_index + mm->xform_floats + mm->color_floats];
	return _mm_read_color(d, mm->custom_data_format == VS::MULTIMESH_CUSTOM_DATA_8BIT);
}

void RasterizerStorageDeko3d::_multimesh_set_as_bulk_array(RID p_multimesh, const PoolVector<float> &p_array) {
	MultiMesh *mm = multimesh_owner_dk.getornull(p_multimesh);
	ERR_FAIL_COND(!mm);
	ERR_FAIL_COND(!mm->data.ptr());
	const int dsize = mm->data.size();
	ERR_FAIL_COND(dsize != p_array.size());
	PoolVector<float>::Read r = p_array.read();
	memcpy(mm->data.ptrw(), r.ptr(), dsize * sizeof(float));
	MM_MARK_DIRTY(mm, true, true);
}

void RasterizerStorageDeko3d::_multimesh_set_visible_instances(RID p_multimesh, int p_visible) {
	MultiMesh *mm = multimesh_owner_dk.getornull(p_multimesh);
	ERR_FAIL_COND(!mm);
	mm->visible_instances = p_visible;
}

int RasterizerStorageDeko3d::_multimesh_get_visible_instances(RID p_multimesh) const {
	MultiMesh *mm = multimesh_owner_dk.getornull(p_multimesh);
	ERR_FAIL_COND_V(!mm, -1);
	return mm->visible_instances;
}

AABB RasterizerStorageDeko3d::_multimesh_get_aabb(RID p_multimesh) const {
	MultiMesh *mm = multimesh_owner_dk.getornull(p_multimesh);
	ERR_FAIL_COND_V(!mm, AABB());
	const_cast<RasterizerStorageDeko3d *>(this)->update_dirty_multimeshes(); // Pending AABBs.
	return mm->aabb;
}

RasterizerStorage::MMInterpolator *RasterizerStorageDeko3d::_multimesh_get_interpolator(RID p_multimesh) const {
	MultiMesh *mm = multimesh_owner_dk.getornull(p_multimesh);
	ERR_FAIL_COND_V_MSG(!mm, nullptr, "Multimesh not found: " + itos(p_multimesh.get_id()));
	return &mm->interpolator;
}

void RasterizerStorageDeko3d::multimesh_attach_canvas_item(RID p_multimesh, RID p_canvas_item, bool p_attach) {
	MultiMesh *mm = multimesh_owner_dk.getornull(p_multimesh);
	ERR_FAIL_NULL(mm);
	ERR_FAIL_COND(!p_canvas_item.is_valid());
	int64_t found = mm->linked_canvas_items.find(p_canvas_item);
	if (p_attach) {
		if (found == -1) {
			mm->linked_canvas_items.push_back(p_canvas_item);
		}
	} else if (found != -1) {
		mm->linked_canvas_items.remove_unordered(found);
	}
}

void RasterizerStorageDeko3d::update_dirty_multimeshes() {
	while (multimesh_update_list.first()) {
		MultiMesh *mm = multimesh_update_list.first()->self();

		if (mm->size && mm->dirty_data) {
			_replace_buffer(mm->buffer, mm->data.ptr(), mm->data.size() * sizeof(float));
		}

		if (mm->size && mm->dirty_aabb) {
			AABB mesh_aabb;
			if (mm->mesh.is_valid()) {
				mesh_aabb = mesh_get_aabb(mm->mesh, RID());
			} else {
				mesh_aabb.size += Vector3(0.001, 0.001, 0.001);
			}

			const int stride = mm->stride_floats();
			const int count = mm->data.size();
			const float *data = mm->data.ptr();
			AABB aabb;
			for (int i = 0; i < count; i += stride) {
				const float *d = &data[i];
				Transform xform;
				if (mm->transform_format == VS::MULTIMESH_TRANSFORM_2D) {
					xform.basis[0][0] = d[0];
					xform.basis[0][1] = d[1];
					xform.origin[0] = d[3];
					xform.basis[1][0] = d[4];
					xform.basis[1][1] = d[5];
					xform.origin[1] = d[7];
				} else {
					for (int r = 0; r < 3; r++) {
						xform.basis.elements[r][0] = d[r * 4 + 0];
						xform.basis.elements[r][1] = d[r * 4 + 1];
						xform.basis.elements[r][2] = d[r * 4 + 2];
						xform.origin[r] = d[r * 4 + 3];
					}
				}
				AABB laabb = xform.xform(mesh_aabb);
				if (i == 0) {
					aabb = laabb;
				} else {
					aabb.merge_with(laabb);
				}
			}
			mm->aabb = aabb;

			// Linked canvas items (MultiMeshInstance2D) cache bounds for culling.
			for (uint32_t n = 0; n < mm->linked_canvas_items.size(); n++) {
				VSG::canvas->_canvas_item_invalidate_local_bound(mm->linked_canvas_items[n]);
			}
		}
		mm->dirty_aabb = false;
		mm->dirty_data = false;
		mm->instance_change_notify(true, false);
		multimesh_update_list.remove(multimesh_update_list.first());
	}
}

/* ---------------------------------------------------------------------- */
/* Immediate                                                              */
/* ---------------------------------------------------------------------- */

RID RasterizerStorageDeko3d::immediate_create() {
	Immediate *im = memnew(Immediate);
	return immediate_owner_dk.make_rid(im);
}

void RasterizerStorageDeko3d::immediate_begin(RID p_immediate, VS::PrimitiveType p_primitive, RID p_texture) {
	ERR_FAIL_INDEX(p_primitive, (int)VS::PRIMITIVE_MAX);
	Immediate *im = immediate_owner_dk.getornull(p_immediate);
	ERR_FAIL_COND(!im);
	ERR_FAIL_COND(im->building);
	Immediate::Chunk ic;
	ic.texture = p_texture;
	ic.primitive = p_primitive;
	im->chunks.push_back(ic);
	im->mask = 0;
	im->building = true;
}

void RasterizerStorageDeko3d::immediate_vertex(RID p_immediate, const Vector3 &p_vertex) {
	Immediate *im = immediate_owner_dk.getornull(p_immediate);
	ERR_FAIL_COND(!im);
	ERR_FAIL_COND(!im->building);
	Immediate::Chunk *c = &im->chunks.back()->get();

	if (c->vertices.empty() && im->chunks.size() == 1) {
		im->aabb.position = p_vertex;
		im->aabb.size = Vector3();
	} else {
		im->aabb.expand_to(p_vertex);
	}
	if (im->mask & VS::ARRAY_FORMAT_NORMAL) {
		c->normals.push_back(chunk_normal);
	}
	if (im->mask & VS::ARRAY_FORMAT_TANGENT) {
		c->tangents.push_back(chunk_tangent);
	}
	if (im->mask & VS::ARRAY_FORMAT_COLOR) {
		c->colors.push_back(chunk_color);
	}
	if (im->mask & VS::ARRAY_FORMAT_TEX_UV) {
		c->uvs.push_back(chunk_uv);
	}
	if (im->mask & VS::ARRAY_FORMAT_TEX_UV2) {
		c->uvs2.push_back(chunk_uv2);
	}
	im->mask |= VS::ARRAY_FORMAT_VERTEX;
	c->vertices.push_back(p_vertex);
}

#define IMMEDIATE_SETTER(m_func, m_type, m_mask, m_member)                            \
	void RasterizerStorageDeko3d::m_func(RID p_immediate, const m_type &p_value) {   \
		Immediate *im = immediate_owner_dk.getornull(p_immediate);                   \
		ERR_FAIL_COND(!im);                                                          \
		ERR_FAIL_COND(!im->building);                                                \
		im->mask |= m_mask;                                                          \
		m_member = p_value;                                                          \
	}

IMMEDIATE_SETTER(immediate_normal, Vector3, VS::ARRAY_FORMAT_NORMAL, chunk_normal)
IMMEDIATE_SETTER(immediate_tangent, Plane, VS::ARRAY_FORMAT_TANGENT, chunk_tangent)
IMMEDIATE_SETTER(immediate_color, Color, VS::ARRAY_FORMAT_COLOR, chunk_color)
IMMEDIATE_SETTER(immediate_uv, Vector2, VS::ARRAY_FORMAT_TEX_UV, chunk_uv)
IMMEDIATE_SETTER(immediate_uv2, Vector2, VS::ARRAY_FORMAT_TEX_UV2, chunk_uv2)

#undef IMMEDIATE_SETTER

void RasterizerStorageDeko3d::immediate_end(RID p_immediate) {
	Immediate *im = immediate_owner_dk.getornull(p_immediate);
	ERR_FAIL_COND(!im);
	ERR_FAIL_COND(!im->building);
	im->building = false;
	im->instance_change_notify(true, false);
}

void RasterizerStorageDeko3d::immediate_clear(RID p_immediate) {
	Immediate *im = immediate_owner_dk.getornull(p_immediate);
	ERR_FAIL_COND(!im);
	ERR_FAIL_COND(im->building);
	im->chunks.clear();
	im->instance_change_notify(true, false);
}

AABB RasterizerStorageDeko3d::immediate_get_aabb(RID p_immediate) const {
	Immediate *im = immediate_owner_dk.getornull(p_immediate);
	ERR_FAIL_COND_V(!im, AABB());
	return im->aabb;
}

void RasterizerStorageDeko3d::immediate_set_material(RID p_immediate, RID p_material) {
	Immediate *im = immediate_owner_dk.getornull(p_immediate);
	ERR_FAIL_COND(!im);
	im->material = p_material;
	im->instance_change_notify(false, true);
}

RID RasterizerStorageDeko3d::immediate_get_material(RID p_immediate) const {
	const Immediate *im = immediate_owner_dk.getornull(p_immediate);
	ERR_FAIL_COND_V(!im, RID());
	return im->material;
}

/* ---------------------------------------------------------------------- */
/* Skeleton                                                               */
/* ---------------------------------------------------------------------- */

RID RasterizerStorageDeko3d::skeleton_create() {
	Skeleton *skeleton = memnew(Skeleton);
	return skeleton_owner_dk.make_rid(skeleton);
}

void RasterizerStorageDeko3d::skeleton_allocate(RID p_skeleton, int p_bones, bool p_2d_skeleton) {
	Skeleton *sk = skeleton_owner_dk.getornull(p_skeleton);
	ERR_FAIL_COND(!sk);
	ERR_FAIL_COND(p_bones < 0);
	if (sk->size == p_bones && sk->use_2d == p_2d_skeleton) {
		return;
	}
	sk->size = p_bones;
	sk->use_2d = p_2d_skeleton;

	const int height = (p_bones + 255) / 256;
	sk->skel_texture.resize(256 * height * (p_2d_skeleton ? 2 : 3) * 4);
	if (sk->skel_texture.size()) {
		memset(sk->skel_texture.ptrw(), 0, sk->skel_texture.size() * sizeof(float));
	}
	if (!sk->update_list.in_list()) {
		skeleton_update_list.add(&sk->update_list);
	}
}

int RasterizerStorageDeko3d::skeleton_get_bone_count(RID p_skeleton) const {
	Skeleton *sk = skeleton_owner_dk.getornull(p_skeleton);
	ERR_FAIL_COND_V(!sk, 0);
	return sk->size;
}

void RasterizerStorageDeko3d::skeleton_bone_set_transform(RID p_skeleton, int p_bone, const Transform &p_transform) {
	Skeleton *sk = skeleton_owner_dk.getornull(p_skeleton);
	ERR_FAIL_COND(!sk);
	ERR_FAIL_INDEX(p_bone, sk->size);
	ERR_FAIL_COND(sk->use_2d);

	float *texture = sk->skel_texture.ptrw();
	int base_ofs = ((p_bone / 256) * 256) * 3 * 4 + (p_bone % 256) * 4;
	for (int r = 0; r < 3; r++) {
		texture[base_ofs + 0] = p_transform.basis[r].x;
		texture[base_ofs + 1] = p_transform.basis[r].y;
		texture[base_ofs + 2] = p_transform.basis[r].z;
		texture[base_ofs + 3] = p_transform.origin[r];
		base_ofs += 256 * 4;
	}
	if (!sk->update_list.in_list()) {
		skeleton_update_list.add(&sk->update_list);
	}
}

Transform RasterizerStorageDeko3d::skeleton_bone_get_transform(RID p_skeleton, int p_bone) const {
	Skeleton *sk = skeleton_owner_dk.getornull(p_skeleton);
	ERR_FAIL_COND_V(!sk, Transform());
	ERR_FAIL_INDEX_V(p_bone, sk->size, Transform());
	ERR_FAIL_COND_V(sk->use_2d, Transform());

	const float *texture = sk->skel_texture.ptr();
	Transform ret;
	int base_ofs = ((p_bone / 256) * 256) * 3 * 4 + (p_bone % 256) * 4;
	for (int r = 0; r < 3; r++) {
		ret.basis[r].x = texture[base_ofs + 0];
		ret.basis[r].y = texture[base_ofs + 1];
		ret.basis[r].z = texture[base_ofs + 2];
		ret.origin[r] = texture[base_ofs + 3];
		base_ofs += 256 * 4;
	}
	return ret;
}

void RasterizerStorageDeko3d::skeleton_bone_set_transform_2d(RID p_skeleton, int p_bone, const Transform2D &p_transform) {
	Skeleton *sk = skeleton_owner_dk.getornull(p_skeleton);
	ERR_FAIL_COND(!sk);
	ERR_FAIL_INDEX(p_bone, sk->size);
	ERR_FAIL_COND(!sk->use_2d);

	float *texture = sk->skel_texture.ptrw();
	int base_ofs = ((p_bone / 256) * 256) * 2 * 4 + (p_bone % 256) * 4;
	texture[base_ofs + 0] = p_transform[0][0];
	texture[base_ofs + 1] = p_transform[1][0];
	texture[base_ofs + 2] = 0;
	texture[base_ofs + 3] = p_transform[2][0];
	base_ofs += 256 * 4;
	texture[base_ofs + 0] = p_transform[0][1];
	texture[base_ofs + 1] = p_transform[1][1];
	texture[base_ofs + 2] = 0;
	texture[base_ofs + 3] = p_transform[2][1];

	if (!sk->update_list.in_list()) {
		skeleton_update_list.add(&sk->update_list);
	}
	sk->revision++;
}

Transform2D RasterizerStorageDeko3d::skeleton_bone_get_transform_2d(RID p_skeleton, int p_bone) const {
	Skeleton *sk = skeleton_owner_dk.getornull(p_skeleton);
	ERR_FAIL_COND_V(!sk, Transform2D());
	ERR_FAIL_INDEX_V(p_bone, sk->size, Transform2D());
	ERR_FAIL_COND_V(!sk->use_2d, Transform2D());

	const float *texture = sk->skel_texture.ptr();
	Transform2D ret;
	int base_ofs = ((p_bone / 256) * 256) * 2 * 4 + (p_bone % 256) * 4;
	ret[0][0] = texture[base_ofs + 0];
	ret[1][0] = texture[base_ofs + 1];
	ret[2][0] = texture[base_ofs + 3];
	base_ofs += 256 * 4;
	ret[0][1] = texture[base_ofs + 0];
	ret[1][1] = texture[base_ofs + 1];
	ret[2][1] = texture[base_ofs + 3];
	return ret;
}

void RasterizerStorageDeko3d::skeleton_set_base_transform_2d(RID p_skeleton, const Transform2D &p_base_transform) {
	Skeleton *sk = skeleton_owner_dk.getornull(p_skeleton);
	ERR_FAIL_COND(!sk);
	ERR_FAIL_COND(!sk->use_2d);
	sk->base_transform_2d = p_base_transform;
}

uint32_t RasterizerStorageDeko3d::skeleton_get_revision(RID p_skeleton) const {
	const Skeleton *sk = skeleton_owner_dk.getornull(p_skeleton);
	ERR_FAIL_COND_V(!sk, 0);
	return sk->revision;
}

void RasterizerStorageDeko3d::skeleton_attach_canvas_item(RID p_skeleton, RID p_canvas_item, bool p_attach) {
	Skeleton *sk = skeleton_owner_dk.getornull(p_skeleton);
	ERR_FAIL_NULL(sk);
	ERR_FAIL_COND(!p_canvas_item.is_valid());
	int64_t found = sk->linked_canvas_items.find(p_canvas_item);
	if (p_attach) {
		if (found == -1) {
			sk->linked_canvas_items.push_back(p_canvas_item);
		}
	} else if (found != -1) {
		sk->linked_canvas_items.remove_unordered(found);
	}
}

void RasterizerStorageDeko3d::update_dirty_skeletons() {
	// 2D skeletons: the polygons using them must refresh their bounds.
	for (SelfList<Skeleton> *ele = skeleton_update_list.first(); ele; ele = ele->next()) {
		Skeleton *sk = ele->self();
		for (uint32_t n = 0; n < sk->linked_canvas_items.size(); n++) {
			VSG::canvas->_canvas_item_invalidate_local_bound(sk->linked_canvas_items[n]);
		}
	}

	while (skeleton_update_list.first()) {
		Skeleton *sk = skeleton_update_list.first()->self();
		if (sk->size) {
			_replace_buffer(sk->buffer, sk->skel_texture.ptr(), sk->skel_texture.size() * sizeof(float));
		} else if (sk->buffer.is_valid()) {
			ctx->free_deferred(sk->buffer);
			sk->buffer = Deko3dAlloc();
		}
		for (Set<RasterizerScene::InstanceBase *>::Element *E = sk->instances.front(); E; E = E->next()) {
			E->get()->base_changed(true, false);
		}
		skeleton_update_list.remove(skeleton_update_list.first());
	}
}

/* ---------------------------------------------------------------------- */
/* Instances                                                              */
/* ---------------------------------------------------------------------- */

void RasterizerStorageDeko3d::instance_add_skeleton(RID p_skeleton, RasterizerScene::InstanceBase *p_instance) {
	Skeleton *sk = skeleton_owner_dk.getornull(p_skeleton);
	ERR_FAIL_COND(!sk);
	sk->instances.insert(p_instance);
}

void RasterizerStorageDeko3d::instance_remove_skeleton(RID p_skeleton, RasterizerScene::InstanceBase *p_instance) {
	Skeleton *sk = skeleton_owner_dk.getornull(p_skeleton);
	ERR_FAIL_COND(!sk);
	sk->instances.erase(p_instance);
}

void RasterizerStorageDeko3d::instance_add_dependency(RID p_base, RasterizerScene::InstanceBase *p_instance) {
	Instantiable *inst = nullptr;
	switch (p_instance->base_type) {
		case VS::INSTANCE_MESH:
			inst = mesh_owner_dk.getornull(p_base);
			break;
		case VS::INSTANCE_MULTIMESH:
			inst = multimesh_owner_dk.getornull(p_base);
			break;
		case VS::INSTANCE_IMMEDIATE:
			inst = immediate_owner_dk.getornull(p_base);
			break;
		case VS::INSTANCE_LIGHT:
			inst = light_owner_dk.getornull(p_base);
			break;
		case VS::INSTANCE_LIGHTMAP_CAPTURE:
			inst = lightmap_capture_data_owner.getornull(p_base);
			break;
		default:
			return; // Probes/particles: still dummy storage, nothing to track.
	}
	ERR_FAIL_COND(!inst);
	inst->instance_list.add(&p_instance->dependency_item);
}

void RasterizerStorageDeko3d::instance_remove_dependency(RID p_base, RasterizerScene::InstanceBase *p_instance) {
	Instantiable *inst = nullptr;
	switch (p_instance->base_type) {
		case VS::INSTANCE_MESH:
			inst = mesh_owner_dk.getornull(p_base);
			break;
		case VS::INSTANCE_MULTIMESH:
			inst = multimesh_owner_dk.getornull(p_base);
			break;
		case VS::INSTANCE_IMMEDIATE:
			inst = immediate_owner_dk.getornull(p_base);
			break;
		case VS::INSTANCE_LIGHT:
			inst = light_owner_dk.getornull(p_base);
			break;
		case VS::INSTANCE_LIGHTMAP_CAPTURE:
			inst = lightmap_capture_data_owner.getornull(p_base);
			break;
		default:
			return;
	}
	ERR_FAIL_COND(!inst);
	inst->instance_list.remove(&p_instance->dependency_item);
}

VS::InstanceType RasterizerStorageDeko3d::get_base_type(RID p_rid) const {
	if (mesh_owner_dk.owns(p_rid)) {
		return VS::INSTANCE_MESH;
	}
	if (multimesh_owner_dk.owns(p_rid)) {
		return VS::INSTANCE_MULTIMESH;
	}
	if (immediate_owner_dk.owns(p_rid)) {
		return VS::INSTANCE_IMMEDIATE;
	}
	if (light_owner_dk.owns(p_rid)) {
		return VS::INSTANCE_LIGHT;
	}
	return RasterizerStorageDummy::get_base_type(p_rid);
}

bool RasterizerStorageDeko3d::_free_geometry(RID p_rid) {
	if (skeleton_owner_dk.owns(p_rid)) {
		Skeleton *sk = skeleton_owner_dk.getornull(p_rid);
		if (sk->update_list.in_list()) {
			skeleton_update_list.remove(&sk->update_list);
		}
		for (Set<RasterizerScene::InstanceBase *>::Element *E = sk->instances.front(); E; E = E->next()) {
			E->get()->skeleton = RID();
		}
		ctx->free_deferred(sk->buffer);
		skeleton_owner_dk.free(p_rid);
		memdelete(sk);
		return true;
	}
	if (mesh_owner_dk.owns(p_rid)) {
		Mesh *mesh = mesh_owner_dk.getornull(p_rid);
		mesh->instance_remove_deps();
		mesh_clear(p_rid);
		while (mesh->multimeshes.first()) {
			MultiMesh *mm = mesh->multimeshes.first()->self();
			mm->mesh = RID();
			mesh->multimeshes.remove(mesh->multimeshes.first());
			MM_MARK_DIRTY(mm, false, true);
		}
		mesh_owner_dk.free(p_rid);
		memdelete(mesh);
		return true;
	}
	if (multimesh_owner_dk.owns(p_rid)) {
		_interpolation_data.notify_free_multimesh(p_rid);
		MultiMesh *mm = multimesh_owner_dk.getornull(p_rid);
		for (uint32_t n = 0; n < mm->linked_canvas_items.size(); n++) {
			VSG::canvas->_canvas_item_remove_references(mm->linked_canvas_items[n], p_rid);
		}
		mm->instance_remove_deps();
		if (mm->mesh.is_valid()) {
			Mesh *mesh = mesh_owner_dk.getornull(mm->mesh);
			if (mesh) {
				mesh->multimeshes.remove(&mm->mesh_list);
			}
		}
		if (mm->update_list.in_list()) {
			multimesh_update_list.remove(&mm->update_list);
		}
		ctx->free_deferred(mm->buffer);
		multimesh_owner_dk.free(p_rid);
		memdelete(mm);
		return true;
	}
	if (immediate_owner_dk.owns(p_rid)) {
		Immediate *im = immediate_owner_dk.getornull(p_rid);
		im->instance_remove_deps();
		immediate_owner_dk.free(p_rid);
		memdelete(im);
		return true;
	}
	if (light_owner_dk.owns(p_rid)) {
		Light *light = light_owner_dk.getornull(p_rid);
		light->instance_remove_deps();
		light_owner_dk.free(p_rid);
		memdelete(light);
		return true;
	}
	if (sky_owner_dk.owns(p_rid)) {
		Sky *sky = sky_owner_dk.getornull(p_rid);
		sky_owner_dk.free(p_rid);
		memdelete(sky);
		return true;
	}
	return false;
}

void RasterizerStorageDeko3d::update_dirty_resources() {
	update_dirty_multimeshes();
	update_dirty_skeletons();
}

/* ---------------------------------------------------------------------- */
/* Render target depth                                                    */
/* ---------------------------------------------------------------------- */

bool RasterizerStorageDeko3d::render_target_ensure_depth(RenderTarget *p_rt) {
	ERR_FAIL_COND_V(!p_rt, false);
	if (p_rt->width <= 0 || p_rt->height <= 0) {
		return false;
	}
	if (p_rt->depth_active && p_rt->depth_width == p_rt->width && p_rt->depth_height == p_rt->height) {
		return true;
	}
	_render_target_free_depth(p_rt);

	dk::ImageLayoutMaker{ ctx->get_device() }
			.setFlags(DkImageFlags_UsageRender | DkImageFlags_HwCompression)
			.setFormat(DkImageFormat_Z24S8)
			.setDimensions(p_rt->width, p_rt->height)
			.initialize(p_rt->depth_layout);
	p_rt->depth_mem = ctx->alloc(DEKO3D_MEM_IMAGE, (uint32_t)p_rt->depth_layout.getSize(), (uint32_t)p_rt->depth_layout.getAlignment());
	ERR_FAIL_COND_V_MSG(!p_rt->depth_mem.is_valid(), false, vformat("deko3d: depth buffer allocation failed (%dx%d).", p_rt->width, p_rt->height));
	p_rt->depth.initialize(p_rt->depth_layout, p_rt->depth_mem.block, p_rt->depth_mem.offset);
	p_rt->depth_width = p_rt->width;
	p_rt->depth_height = p_rt->height;
	p_rt->depth_active = true;
	return true;
}

void RasterizerStorageDeko3d::_render_target_free_depth(RenderTarget *p_rt) {
	if (p_rt->depth_active) {
		ctx->free_deferred(p_rt->depth_mem);
		p_rt->depth_mem = Deko3dAlloc();
		p_rt->depth_active = false;
	}
}

#undef MM_MARK_DIRTY

#endif // DEKO3D_ENABLED
