#ifndef __GI_SDF_COMMON_SH__
#define __GI_SDF_COMMON_SH__

/*
 * GPU side of the baked mesh distance fields.
 *
 * MIRROR OF engine/engine/rendering/gi/mesh_sdf.h AND sdf_atlas.cpp. The constants, the
 * indirection encoding, and the header/instance layouts must match those files exactly; the
 * gi_tests harness validates the CPU reference implementation (sample_mesh_sdf) that this is
 * the transcription of.
 *
 * RESERVED RESOURCE STAGES. This header declares its own resources rather than taking them
 * as function parameters, because GLSL cannot pass a shader storage buffer to a function.
 * Any shader including it must leave stages 0 and 1 alone.
 */

#include "../bgfx_compute.sh"
#include "gi_constants.sh"

#define SDF_BRICK_SIZE   8.0
#define SDF_BRICK_BORDER 1.0
#define SDF_BRICK_STRIDE 10.0
#define SDF_ENCODE_RANGE 4.0

#define SDF_INDIRECTION_EMPTY_FLAG    0x80000000u
#define SDF_INDIRECTION_INSIDE_FLAG   0x40000000u
#define SDF_INDIRECTION_DISTANCE_MASK 0x00FFFFFFu

/// vec4 elements per field header, per sdf_atlas::header_vec4_count.
#define SDF_HEADER_STRIDE 5
/// vec4 elements per instance, per surface_cache_system::instance_vec4_stride.
#define SDF_INSTANCE_STRIDE 7

SAMPLER3D(s_sdf_atlas, 0);
/// Every table the fields are read through, sections of 32-bit words in one buffer (mesh_sdf_tables): the instances
/// from row 0, the headers, the grid over the instances, the brick indirection. A row is four words. D3D reads it as a
/// raw buffer, the one view there that loads four words of any type at once.
#if BGFX_SHADER_LANGUAGE_HLSL
BUFFER_RAW_RO(b_sdf_tables, 1);
#else
BUFFER_RO(b_sdf_tables, uvec4, 1);
#endif

/// Filled by surface_cache_system::bind_sdf_instances. [0] = the grid's origin xyz, cell size w. [1] = its cell counts
/// xyz, w = the first instance entry in the grid's section (after the offsets), 0 without a usable grid. [2] = the
/// atlas size in bricks and in voxels per axis, the instance count. [3] = the first rows of the headers, the grid and
/// the indirection.
uniform vec4 u_sdf_params[GI_SDF_PARAMS_VEC4];
#define u_sdf_grid_origin           u_sdf_params[0].xyz
#define u_sdf_grid_cell_size        u_sdf_params[0].w
#define u_sdf_grid_dim              u_sdf_params[1].xyz
#define u_sdf_grid_enabled          (u_sdf_params[1].w > 0.0)
#define u_sdf_grid_instance_base    uint(u_sdf_params[1].w)
#define u_sdf_atlas_brick_dim       u_sdf_params[2].x
#define u_sdf_atlas_voxel_dim       u_sdf_params[2].y
#define u_sdf_instance_count        int(u_sdf_params[2].z)
#define u_sdf_headers_first_row     uint(u_sdf_params[3].x)
#define u_sdf_grid_first_row        uint(u_sdf_params[3].y)
#define u_sdf_indirection_first_row uint(u_sdf_params[3].z)

/// Row @p row of the tables as floats.
vec4 SdfLoadTableRow(uint row)
{
#if BGFX_SHADER_LANGUAGE_HLSL
	return uintBitsToFloat(b_sdf_tables.Load4(row * 16u));
#else
	return uintBitsToFloat(b_sdf_tables[row]);
#endif
}

/// Word @p index of the section that starts at row @p first_row.
uint SdfLoadTableWord(uint first_row, uint index)
{
#if BGFX_SHADER_LANGUAGE_HLSL
	return b_sdf_tables.Load(first_row * 16u + index * 4u);
#else
	return b_sdf_tables[first_row + (index >> 2u)][index & 3u];
#endif
}

/// Row @p row of instance @p index's record.
vec4 SdfLoadInstanceRow(uint index, uint row)
{
	return SdfLoadTableRow(index * uint(SDF_INSTANCE_STRIDE) + row);
}

/// Row @p row of field header @p header_index.
vec4 SdfLoadHeaderRow(uint header_index, uint row)
{
	return SdfLoadTableRow(u_sdf_headers_first_row + header_index * uint(SDF_HEADER_STRIDE) + row);
}

/// The entries of the grid's section that list cell @p cell's instances: [x, y), each read with SdfLoadGridInstance.
uvec2 SdfLoadGridCell(uint cell)
{
	return uvec2(SdfLoadTableWord(u_sdf_grid_first_row, cell), SdfLoadTableWord(u_sdf_grid_first_row, cell + 1u)) +
	       uvec2_splat(u_sdf_grid_instance_base);
}

/// The instance entry @p entry of the grid's section lists.
int SdfLoadGridInstance(uint entry)
{
	return int(SdfLoadTableWord(u_sdf_grid_first_row, entry));
}

struct SdfHeader
{
	vec3 bounds_min;
	float voxel_size;
	vec3 brick_dim;
	float indirection_offset;
	/// Local-space half thickness for two-sided (shell) fields; 0 when the field is signed.
	/// INFORMATIONAL ONLY: the bake has already applied it to the stored voxels, so sampling
	/// must not subtract it again.
	float two_sided_thickness;
	vec3 grid_dim;
};

SdfHeader SdfLoadHeader(uint header_index)
{
	vec4 h0 = SdfLoadHeaderRow(header_index, 0u);
	vec4 h1 = SdfLoadHeaderRow(header_index, 1u);
	vec4 h2 = SdfLoadHeaderRow(header_index, 2u);
	SdfHeader header;
	header.bounds_min = h0.xyz;
	header.voxel_size = h0.w;
	header.brick_dim = h1.xyz;
	header.indirection_offset = h1.w;
	header.two_sided_thickness = h2.x;
	header.grid_dim = h2.yzw;
	return header;
}

/**
 * Transforms are stored as the three ROWS of an affine 3x4 rather than as a mat4.
 *
 * Reconstructing a mat4 from four vec4s would depend on whether the backend treats those
 * vec4s as rows or columns, and on which side mul() puts the matrix -- a convention mismatch
 * that produces a plausible-looking but wrong transform. Explicit rows plus explicit dot
 * products have exactly one interpretation, and the packing side
 * (surface_cache_system::pack_instances) writes them the same way.
 */
struct SdfInstance
{
	vec4 world_to_local_rows[3];
	vec3 world_bounds_min;
	vec3 world_bounds_max;
	uint header_index;
	/// The least the transform stretches in any direction: converts a local-space distance to a conservative world
	/// distance.
	float local_to_world_scale;
	/// The submesh's material renders both faces: the GI coverage leaves space near only such instances uncovered.
	bool is_two_sided;
	/// The scale of distances along each local axis: the per-axis bounds of SdfInstanceWorldDistance. A lower bound under
	/// shear, never the instance's size.
	vec3 axis_scale;
	/// Radius of the sphere around the instance's geometry box.
	float world_radius;
	/// The material emits (a derived emissive light source): the GI cascade keeps it however small.
	bool is_emissive_light_source;
	/// The chain's coarsest resident level, or header_index when that is the coarsest (SdfInstanceStandaloneDistance).
	uint coarse_header_index;
};

SdfInstance SdfLoadInstance(int index)
{
	uint record = uint(index);
	SdfInstance inst;
	inst.world_to_local_rows[0] = SdfLoadInstanceRow(record, 0u);
	inst.world_to_local_rows[1] = SdfLoadInstanceRow(record, 1u);
	inst.world_to_local_rows[2] = SdfLoadInstanceRow(record, 2u);
	vec4 b0 = SdfLoadInstanceRow(record, 3u);
	vec4 b1 = SdfLoadInstanceRow(record, 4u);
	inst.world_bounds_min = b0.xyz;
	inst.header_index = uint(b0.w);
	inst.world_bounds_max = b1.xyz;
	inst.local_to_world_scale = b1.w;
	vec4 flags_and_scale = SdfLoadInstanceRow(record, 5u);
	uint flags = uint(flags_and_scale.x + 0.5);
	inst.is_two_sided = (flags & 1u) != 0u;
	inst.is_emissive_light_source = (flags & 2u) != 0u;
	inst.axis_scale = flags_and_scale.yzw;
	vec4 coarse_and_radius = SdfLoadInstanceRow(record, 6u);
	inst.coarse_header_index = uint(coarse_and_radius.x + 0.5);
	inst.world_radius = coarse_and_radius.y;
	return inst;
}

/// The world bounds of instance @p index: two of its record's rows, so a loop over candidates rejects most of them
/// before it loads the rest.
void SdfLoadInstanceBounds(int index, out vec3 bounds_min, out vec3 bounds_max)
{
	bounds_min = SdfLoadInstanceRow(uint(index), 3u).xyz;
	bounds_max = SdfLoadInstanceRow(uint(index), 4u).xyz;
}

/// World distance from @p p to instance @p index's bounds, 0 inside them: a lower bound of the distance to its surface.
float SdfInstanceBoundsDistance(int index, vec3 p)
{
	vec3 bounds_min;
	vec3 bounds_max;
	SdfLoadInstanceBounds(index, bounds_min, bounds_max);
	return length(p - clamp(p, bounds_min, bounds_max));
}

vec3 SdfTransformPoint(vec4 rows[3], vec3 p)
{
	return vec3(dot(rows[0].xyz, p) + rows[0].w,
	            dot(rows[1].xyz, p) + rows[1].w,
	            dot(rows[2].xyz, p) + rows[2].w);
}

vec3 SdfTransformDirection(vec4 rows[3], vec3 d)
{
	return vec3(dot(rows[0].xyz, d), dot(rows[1].xyz, d), dot(rows[2].xyz, d));
}

/// The world normal, not normalized, of the local normal @p n of an instance, by its WORLD TO LOCAL rows @p rows: a
/// normal goes through the transposed inverse. As a direction it would leave the surface of a stretched or sheared
/// instance.
vec3 SdfTransformNormal(vec4 rows[3], vec3 n)
{
	return rows[0].xyz * n.x + rows[1].xyz * n.y + rows[2].xyz * n.z;
}

/**
 * Samples a resident field at a LOCAL-space position, returning a LOCAL-space distance.
 *
 * The result is a conservative under-estimate of the true distance, never an over-estimate:
 * voxels saturate at SDF_ENCODE_RANGE and empty bricks report a distance valid for every
 * point they contain. Sphere tracing therefore never overshoots through a surface.
 */
float SdfSampleLocal(SdfHeader header, vec3 local_position)
{
	// Reject an unpopulated header before it can poison the arithmetic. With voxel_size 0 the
	// division below yields inf, the outside test then compares NaN (inf * 0) which is false
	// for every operator, and execution falls through to a garbage brick index that decodes as
	// "surface brick, slot 0" -- an instant hit on an arbitrary brick. The visible result is a
	// solid noise-filled box the size of the field's bounds, with nothing to indicate that the
	// header never arrived. Returning a large positive distance instead makes a mis-bound or
	// under-sized table read as empty space, which is obvious rather than misleading.
	if(!(header.voxel_size > 0.0))
	{
		return 1e8;
	}
	// Position in voxels from the field origin.
	vec3 grid = (local_position - header.bounds_min) / header.voxel_size;
	// Outside the field entirely: report the distance to the bounds PLUS the padding the bake
	// guarantees between the bounds and the surface (mesh_sdf::get_bounds_padding).
	//
	// The padding term is required, not cosmetic. Distance-to-bounds alone is zero exactly on
	// the boundary, and that is precisely where a ray entering the field starts -- so the very
	// first sample of every entering ray reads as a hit and the tracer draws the bounding box,
	// shaded by the box's own face normals, instead of the mesh. Adding the padding is still
	// conservative: any straight path from outside to the surface crosses the boundary, so the
	// true distance is at least distance-to-bounds plus the padding.
	vec3 clamped_grid = clamp(grid, vec3_splat(0.0), header.grid_dim);
	vec3 outside_delta = (grid - clamped_grid) * header.voxel_size;
	float outside_distance = length(outside_delta);
	// Outside the field the reading below is taken at the nearest BOUNDARY point and the two
	// lower bounds are combined at the end (see the CPU transcription, sample_mesh_sdf: the
	// padding bound alone would make every bounding-box face a phantom surface at the coarse
	// cascade levels).
	grid = clamped_grid;
	vec3 brick_coord = clamp(floor(grid / SDF_BRICK_SIZE), vec3_splat(0.0), header.brick_dim - vec3_splat(1.0));
	uint brick_index = uint(brick_coord.x) +
	                   uint(brick_coord.y) * uint(header.brick_dim.x) +
	                   uint(brick_coord.z) * uint(header.brick_dim.x) * uint(header.brick_dim.y);
	uint entry = SdfLoadTableWord(u_sdf_indirection_first_row, uint(header.indirection_offset) + brick_index);
	if((entry & SDF_INDIRECTION_EMPTY_FLAG) != 0u)
	{
		float distance = float(entry & SDF_INDIRECTION_DISTANCE_MASK) * header.voxel_size;
		distance = (entry & SDF_INDIRECTION_INSIDE_FLAG) != 0u ? -distance : distance;
		return outside_distance > 0.0
		           ? max(outside_distance + SDF_ENCODE_RANGE * header.voxel_size, distance - outside_distance)
		           : distance;
	}
	// Surface brick: `entry` is the absolute atlas slot.
	float atlas_brick_dim = u_sdf_atlas_brick_dim;
	float slot = float(entry);
	vec3 slot_coord;
	slot_coord.x = mod(slot, atlas_brick_dim);
	slot_coord.y = mod(floor(slot / atlas_brick_dim), atlas_brick_dim);
	slot_coord.z = floor(slot / (atlas_brick_dim * atlas_brick_dim));
	// Position within the brick, in voxels, in [0, SDF_BRICK_SIZE].
	vec3 brick_local = grid - brick_coord * SDF_BRICK_SIZE;
	// Storage index l holds the value at brick-local position l - border + 0.5, so the
	// continuous texel coordinate (texel centres at index + 0.5) for position p is p + border.
	// Every filter tap then lands inside this brick's own tile, which is exactly what the
	// border is for -- see the note on mesh_sdf::brick_border.
	vec3 atlas_coord = slot_coord * SDF_BRICK_STRIDE + brick_local + vec3_splat(SDF_BRICK_BORDER);
	vec3 uvw = atlas_coord / u_sdf_atlas_voxel_dim;
	float encoded = texture3DLod(s_sdf_atlas, uvw, 0.0).x;
	float distance_voxels = (encoded - 0.5) * (2.0 * SDF_ENCODE_RANGE);
	// The shell thickness of a two-sided field is ALREADY baked into the stored voxels (see
	// bake_mesh_sdf), so it must not be subtracted again here. Doing so shifts the whole field
	// inward by the thickness, which turns the samples just inside the bounds negative -- and
	// the tracer reads any negative sample as a hit, so the field's bounding box renders solid,
	// dithering in and out as the ray direction crosses the sign boundary.
	float distance = distance_voxels * header.voxel_size;
	return outside_distance > 0.0
	           ? max(outside_distance + SDF_ENCODE_RANGE * header.voxel_size, distance - outside_distance)
	           : distance;
}

/// Signed distance from a point at the absolute per-axis @p offset from a box's centre to the box of half extent
/// @p extent, each axis scaled by @p scale: exact in world units for a scaled, rotated box.
float SdfScaledBoxDistance(vec3 offset, vec3 extent, vec3 scale)
{
	vec3 to_box = (offset - extent) * scale;
	return length(max(to_box, vec3_splat(0.0))) + min(max(to_box.x, max(to_box.y, to_box.z)), 0.0);
}

/**
 * World distance from an instance's surface at the LOCAL position @p local_position, for the composed fields (the
 * global distance field and the GI object grid). MIRROR OF sample_instance_distance (mesh_sdf_baker.cpp).
 *
 * A local distance times one scale is exact only along that scale's axis. With the smallest scale (the conservative
 * choice) a wall scaled (10, 3, 0.2) reads 50x too close past its ends, so stretched primitives swell along their
 * long axes and close the gaps between them. Two per-axis lower bounds keep the result tight and conservative: the
 * world distance to the box the surface lies in (header lanes 3-4, the baked geometry's box; the field's bounds
 * pad it unevenly), and outside the bounds the field at the nearest boundary point less the world distance to it
 * (1-Lipschitz). Inside the bounds the field is converted with the smallest scale, and a negative reading
 * there stands: an open sheet signed by the bake's vote is solid beyond its own box. @p sheet
 * reads a two-sided field as the zero-thickness sheet it represents (the stored shell plus its half thickness); read
 * as stored, a shell reaches its thickness past the box.
 */
float SdfInstanceWorldDistance(SdfInstance inst, SdfHeader header, vec3 local_position, bool sheet)
{
	vec3 surface_min = SdfLoadHeaderRow(inst.header_index, 3u).xyz;
	vec3 surface_max = SdfLoadHeaderRow(inst.header_index, 4u).xyz;
	vec3 surface_extent = 0.5 * (surface_max - surface_min) + vec3_splat(sheet ? 0.0 : header.two_sided_thickness);
	vec3 surface_offset = abs(local_position - 0.5 * (surface_min + surface_max));
	float to_surface_box = SdfScaledBoxDistance(surface_offset, surface_extent, inst.axis_scale);
	vec3 extent = 0.5 * header.grid_dim * header.voxel_size;
	vec3 offset = abs(local_position - (header.bounds_min + extent));
	float to_bounds = SdfScaledBoxDistance(offset, extent, inst.axis_scale);
	vec3 boundary = clamp(local_position, header.bounds_min, header.bounds_min + 2.0 * extent);
	float field = SdfSampleLocal(header, boundary) + (sheet ? header.two_sided_thickness : 0.0);
	if(to_bounds <= 0.0)
	{
		float inside = field * inst.local_to_world_scale;
		return field < 0.0 ? inside : max(inside, to_surface_box);
	}
	// The field less the way to it, both by the axis scales: the difference of two lengths is a bound only while one
	// measure gives both.
	float axis_min_scale = min(inst.axis_scale.x, min(inst.axis_scale.y, inst.axis_scale.z));
	return max(field * axis_min_scale - to_bounds, to_surface_box);
}

/// World reach of a level's exact readings around the instance: its encoded band less the half voxel the filter
/// blends with saturated neighbours, plus a two-sided level's shell.
float SdfInstanceExactReach(SdfInstance inst, SdfHeader header)
{
	return ((SDF_ENCODE_RANGE - 0.5) * header.voxel_size + header.two_sided_thickness) * inst.local_to_world_scale;
}

/**
 * An instance's distance over its two resident levels: the coarsest answers where it reads farther than a quarter of
 * the distance it encodes (one of its voxels), the traced level nearer the surface. The traced level's narrow band
 * saturates short of the GI cascade's coverage band; the coarsest level's reaches it. x = the world distance
 * (SdfInstanceWorldDistance), y = the answering level's exact reach (SdfInstanceExactReach).
 */
vec2 SdfInstanceStandaloneDistance(SdfInstance inst, SdfHeader header, vec3 local_position, bool sheet)
{
	BRANCH
	if(inst.coarse_header_index != inst.header_index)
	{
		SdfHeader coarse = SdfLoadHeader(inst.coarse_header_index);
		float coarse_distance = SdfInstanceWorldDistance(inst, coarse, local_position, sheet);
		if(abs(coarse_distance) > 0.25 * SDF_ENCODE_RANGE * coarse.voxel_size * inst.local_to_world_scale)
		{
			return vec2(coarse_distance, SdfInstanceExactReach(inst, coarse));
		}
	}
	return vec2(SdfInstanceWorldDistance(inst, header, local_position, sheet), SdfInstanceExactReach(inst, header));
}

/**
 * Whether a GI cascade level of voxel size @p voxel holds the instance: an object whose bounding sphere is no larger
 * than max(@p min_radius, @p min_radius_voxels voxels) is left out, unless an emissive light source.
 */
bool SdfGiCascadeKeepsInstance(SdfInstance inst, float voxel, float min_radius, float min_radius_voxels)
{
	return inst.is_emissive_light_source || inst.world_radius > max(min_radius, min_radius_voxels * voxel);
}

/**
 * Gradient of the field at a local-space position, giving the surface normal.
 *
 * FOUR tetrahedral taps rather than six central differences. The four corners of a tetrahedron
 * sample the directional derivative along four directions whose sum cancels every axis bias, so
 * the reconstructed gradient matches central differences to well within the field's own R8
 * quantisation -- and gradients are the bulk of every surface resolve, which is the bulk of the
 * pass's fixed cost, so a third fewer taps here is a third off the most-run code in GI.
 */
vec3 SdfGradientLocal(SdfHeader header, vec3 local_position)
{
	float e = header.voxel_size;
	vec3 k0 = vec3(1.0, -1.0, -1.0);
	vec3 k1 = vec3(-1.0, -1.0, 1.0);
	vec3 k2 = vec3(-1.0, 1.0, -1.0);
	vec3 k3 = vec3(1.0, 1.0, 1.0);
	vec3 gradient = k0 * SdfSampleLocal(header, local_position + k0 * e) +
	                k1 * SdfSampleLocal(header, local_position + k1 * e) +
	                k2 * SdfSampleLocal(header, local_position + k2 * e) +
	                k3 * SdfSampleLocal(header, local_position + k3 * e);
	float len = length(gradient);
	return len > 1e-8 ? gradient / len : vec3(0.0, 1.0, 0.0);
}

/**
 * Slab test of a ray against an axis-aligned box. Returns false when the ray misses.
 * `t_near` is clamped to zero so a ray starting inside the box begins at its origin.
 */
bool SdfIntersectBounds(vec3 origin, vec3 inv_direction, vec3 bounds_min, vec3 bounds_max,
                        float t_max, out float t_near, out float t_far)
{
	vec3 t0 = (bounds_min - origin) * inv_direction;
	vec3 t1 = (bounds_max - origin) * inv_direction;
	vec3 t_small = min(t0, t1);
	vec3 t_big = max(t0, t1);
	t_near = max(max(t_small.x, t_small.y), max(t_small.z, 0.0));
	t_far = min(min(t_big.x, t_big.y), min(t_big.z, t_max));
	return t_near <= t_far;
}

#endif // __GI_SDF_COMMON_SH__
