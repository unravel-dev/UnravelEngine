#ifndef __RT_WORLD_TRIANGLES_SH__
#define __RT_WORLD_TRIANGLES_SH__

/*
 * The world representation of RT_BACKEND_TRIANGLES: the scene's own triangles, through a tree over its instances and a
 * tree over each submesh's triangles (engine/engine/rendering/tracing/world_triangles.h). Included by
 * tracing/rt_world.sh.
 *
 * A hit is exact and names its instance, its triangle and the place on it: tracing/rt_triangle_surface.sh gives the
 * surface there. Skinned submeshes are left out.
 *
 * Three buffers of rows, four words each, floats and uints mixed (gpu_resource::make_uint4_buffer), at stages 0, 1 and 2
 * unless the includer sets RT_WORLD_TREES_STAGE, RT_WORLD_VERTICES_STAGE and RT_WORLD_INSTANCES_STAGE. The trees and the
 * vertices are apart because a device limits the size of each buffer:
 *   trees       for each submesh its nodes, four rows each, then its blocks of four triangles, ten rows each
 *   vertices    for each submesh its triangles, three vertex indices each, then its vertices, three rows each
 *   instances   a row that says where they start (rt_triangle_sections), the top tree's nodes, then eight rows per
 *               instance: its matrices, where its submesh's data starts, and its record
 * A tree is four-wide: a node is its children's bounds in steps of a grid over them, then its child words (packed_node in
 * tree_rows.h). A child word is a node, or a leaf of blocks (raytracing::gpu_tree). A block is nine rows of corners (a
 * lane a triangle: a.x, a.y, a.z, b.x, ... c.z), then its triangles. The top tree's leaves are single instances; a
 * submesh's tree numbers its nodes and blocks from its own first ones.
 *
 * What an instance says of itself (rt_triangle_instance) decides what meets it: the options' mask, the sides its material
 * keeps unless RT_FLAG_BOTH_SIDES asks for both, and with RT_FLAG_ANY_HIT whether its material decides.
 */

#ifndef RT_WORLD_TREES_STAGE
#define RT_WORLD_TREES_STAGE 0
#define RT_WORLD_VERTICES_STAGE 1
#define RT_WORLD_INSTANCES_STAGE 2
#endif

// Typed uvec4, not raw: D3D promises a raw load no more than its words' alignment, and a row then takes four loads.
BUFFER_RO(b_rt_trees, uvec4, RT_WORLD_TREES_STAGE);
BUFFER_RO(b_rt_vertices, uvec4, RT_WORLD_VERTICES_STAGE);
BUFFER_RO(b_rt_instances, uvec4, RT_WORLD_INSTANCES_STAGE);

/// Row @p _row of the rows @p _rows as floats.
#define RT_LOAD_FLOATS(_rows, _row) uintBitsToFloat(_rows[_row])

/// Hits lie on the triangles.
#define RT_WORLD_EXACT 1

/// Rows of a node, of a block, of an instance and of a vertex, and the rows of them that hold words: a node's children, a
/// block's triangles, an instance's submesh and record (triangle_rows in traced_geometry.h and world_triangle_rows.h).
#define RT_NODE_ROWS 4u
#define RT_NODE_CHILDREN_ROW 3u
#define RT_BLOCK_ROWS 10u
#define RT_BLOCK_TRIANGLES_ROW 9u
#define RT_INSTANCE_ROWS 8u
#define RT_INSTANCE_SUBMESH_ROW 6u
#define RT_INSTANCE_RECORD_ROW 7u
#define RT_VERTEX_ROWS 3u
/// The top tree's first node, after the sections' row.
#define RT_TOP_NODES_ROW 1u
/// A leaf's child word: its blocks above this bit, its first block below.
#define RT_LEAF_BLOCKS_SHIFT 29u
#define RT_CHILD_INDEX_MASK 0x1fffffffu

/// The sides of its triangles rays meet an instance from (triangle_sides): both, the side their corners wind
/// clockwise around in the mesh's own space, or the other.
#define RT_SIDES_BOTH 0u
#define RT_SIDES_FRONT 1u
#define RT_SIDES_BACK 2u
/// How an instance's surface blends over what is behind it (material_blend_mode in material_graph.h): the two of the
/// G-buffer, which cover it where they are not clipped or dithered away, then those of the translucency pass.
#define RT_BLEND_OPAQUE 0u
#define RT_BLEND_DITHERED 1u
#define RT_BLEND_TRANSLUCENT 2u
#define RT_BLEND_PREMULTIPLIED 3u
#define RT_BLEND_ADDITIVE 4u
#define RT_BLEND_MODULATE 5u
/// The bits of an instance record's second word: its sides, whether its material decides, its mask.
#define RT_INSTANCE_SIDES_MASK 3u
#define RT_INSTANCE_DECIDES 4u
#define RT_INSTANCE_MASK_SHIFT 8u

/// Pushed when a ray enters an instance: popped, the ray is back in the top tree.
#define RT_LEAVE_INSTANCE 0xfffffffeu
/// The traversal stack's entries: a node pushes RT_NODE_PUSHES at most, an instance one, and the trees are a few dozen
/// levels deep. A ray that finds no room left gives up, as one that visits too much.
#define RT_STACK_SIZE 128u
#define RT_NODE_PUSHES 3u
/// A traversal that visits more nodes and leaves than this gives up, rather than hang the GPU.
#define RT_MAX_VISITS 262144u
/// Where a ray leaves a box is widened by this share, for the rounding of the distances to its sides.
#define RT_BOX_EXIT_WIDENING 1.0000006
/// The share of the distance to a node's corner its sides are widened by, for the rounding of what cancels against it.
#define RT_GRID_SLACK 3.6e-7
/// Where a ray enters a box it misses: a distance no ray reaches.
#define RT_BOX_MISSED 3.0e38
/// The share of a ray's distance within which two hits of one instance are at the same place: the two sheets of a
/// two-sided plane or leaf card, whose distances differ by rounding alone.
#define RT_SAME_PLACE_SHARE 1e-5

/// The row of their buffer the instances start at, how many there are, and the row of the trees' buffer the submeshes' rows
/// count from. That row is the first one; the traversal adds it all the same, because D3D12 drivers compile its loop into
/// slower code without the addition. Time the path tracer's rays before taking it out.
struct rt_triangle_sections
{
	uint instances;
	uint instance_count;
	uint trees;
};

rt_triangle_sections rt_load_triangle_sections()
{
	uvec4 row = b_rt_instances[0u];
	rt_triangle_sections sections;
	sections.instances = row.x;
	sections.instance_count = row.y;
	sections.trees = row.z;
	return sections;
}

/// Where the data of an instance's submesh starts, whose numbers count from these (triangle_submesh): rows of the trees'
/// buffer, counted from its sections' trees, a vertex and a triangle of the vertices' buffer.
struct rt_triangle_submesh
{
	uint first_node_row;
	uint first_block_row;
	uint first_vertex;
	uint first_triangle;
};

/// What an instance says of itself (triangle_instance in world_triangle_rows.h).
struct rt_triangle_instance
{
	/// The material that shades it: its place in world_triangles::get_materials.
	uint material_slot;
	/// RT_SIDES_*.
	uint sides;
	/// Its material decides hit by hit whether it stops a ray (RT_FLAG_ANY_HIT).
	bool decides;
	/// The categories it belongs to (RT_MASK_*).
	uint mask;
	/// RT_BLEND_*.
	uint blend;
};

/// The first row of instance @p instance.
uint rt_instance_row(rt_triangle_sections sections, uint instance)
{
	return sections.instances + instance * RT_INSTANCE_ROWS;
}

/// Where the submesh of the instance whose rows start at @p instance_row starts.
rt_triangle_submesh rt_load_instance_submesh(uint instance_row)
{
	uvec4 row = b_rt_instances[instance_row + RT_INSTANCE_SUBMESH_ROW];
	rt_triangle_submesh submesh;
	submesh.first_node_row = row.x;
	submesh.first_block_row = row.y;
	submesh.first_vertex = row.z;
	submesh.first_triangle = row.w;
	return submesh;
}

/// The record of the instance whose rows start at @p instance_row.
rt_triangle_instance rt_load_instance_record(uint instance_row)
{
	uvec4 record = b_rt_instances[instance_row + RT_INSTANCE_RECORD_ROW];
	rt_triangle_instance instance;
	instance.material_slot = record.x;
	instance.sides = record.y & RT_INSTANCE_SIDES_MASK;
	instance.decides = (record.y & RT_INSTANCE_DECIDES) != 0u;
	instance.mask = record.y >> RT_INSTANCE_MASK_SHIFT;
	instance.blend = record.z;
	return instance;
}

/// The record of instance @p instance: of a hit's, for a caller.
rt_triangle_instance rt_load_triangle_instance(uint instance)
{
	return rt_load_instance_record(rt_instance_row(rt_load_triangle_sections(), instance));
}

/// The three rows of a 3x4 matrix, which maps a point p to (dot(row0, (p, 1)), ...).
struct rt_matrix_rows
{
	vec4 row0;
	vec4 row1;
	vec4 row2;
};

/// The object to world matrix of the instance whose rows start at @p instance_row.
rt_matrix_rows rt_load_object_to_world(uint instance_row)
{
	rt_matrix_rows m;
	m.row0 = RT_LOAD_FLOATS(b_rt_instances, instance_row);
	m.row1 = RT_LOAD_FLOATS(b_rt_instances, instance_row + 1u);
	m.row2 = RT_LOAD_FLOATS(b_rt_instances, instance_row + 2u);
	return m;
}

/// The world to object matrix of the instance whose rows start at @p instance_row.
rt_matrix_rows rt_load_world_to_object(uint instance_row)
{
	rt_matrix_rows m;
	m.row0 = RT_LOAD_FLOATS(b_rt_instances, instance_row + 3u);
	m.row1 = RT_LOAD_FLOATS(b_rt_instances, instance_row + 4u);
	m.row2 = RT_LOAD_FLOATS(b_rt_instances, instance_row + 5u);
	return m;
}

/// The point @p p mapped by @p m.
vec3 rt_transform_point(rt_matrix_rows m, vec3 p)
{
	vec4 h = vec4(p, 1.0);
	return vec3(dot(m.row0, h), dot(m.row1, h), dot(m.row2, h));
}

/// The vector @p v mapped by @p m.
vec3 rt_transform_vector(rt_matrix_rows m, vec3 v)
{
	return vec3(dot(m.row0.xyz, v), dot(m.row1.xyz, v), dot(m.row2.xyz, v));
}

/// The normal @p n of an instance's space in world space, not normalized, by its world to object matrix @p m.
vec3 rt_transform_normal(rt_matrix_rows m, vec3 n)
{
	return m.row0.xyz * n.x + m.row1.xyz * n.y + m.row2.xyz * n.z;
}

/// The three vertices of triangle @p primitive of the submesh whose first vertex is @p first_vertex.
uvec3 rt_load_triangle_vertices(uint primitive, uint first_vertex)
{
	uint word = primitive * 3u;
	return uvec3(b_rt_vertices[word >> 2u][word & 3u], b_rt_vertices[(word + 1u) >> 2u][(word + 1u) & 3u],
	             b_rt_vertices[(word + 2u) >> 2u][(word + 2u) & 3u]) +
	       uvec3(first_vertex, first_vertex, first_vertex);
}

/// The first row of vertex @p vertex_index (make_traced_geometry).
uint rt_vertex_row(uint vertex_index)
{
	return vertex_index * RT_VERTEX_ROWS;
}

/// The position of vertex @p vertex_index in its mesh's space.
vec3 rt_load_vertex_position(uint vertex_index)
{
	return RT_LOAD_FLOATS(b_rt_vertices, rt_vertex_row(vertex_index)).xyz;
}

/// The normal of the winding of a triangle whose corners in its mesh's space are @p a, @p b and @p c, in world space by
/// its instance's world to object matrix, unit: the side its front faces look out of, a mirroring placement's included.
vec3 rt_triangle_normal(rt_matrix_rows world_to_object, vec3 a, vec3 b, vec3 c)
{
	vec3 winding = rt_transform_normal(world_to_object, cross(b - a, c - a));
	float winding_length = length(winding);
	return winding_length > 0.0 ? winding / winding_length : vec3(0.0, 0.0, 1.0);
}

/// What a ray's hits are ordered by (rt_is_before).
struct rt_place
{
	/// RT_NO_INSTANCE for a distance alone: where a ray starts or ends.
	uint instance;
	uint primitive;
	float t;
	/// How far, besides its share of t, a hit of the same instance can lie from it and be at the same place.
	float slack;
};

rt_place rt_make_place(float t, uint instance, uint primitive, float slack)
{
	rt_place place;
	place.instance = instance;
	place.primitive = primitive;
	place.t = t;
	place.slack = slack;
	return place;
}

/// The slack of the hits of a ray that starts at @p local_origin and runs along @p local_direction in an instance's
/// space: their distances round by a share of the coordinates they are computed from, which grow with how far the ray
/// starts from the instance's origin.
float rt_place_slack(vec3 local_origin, vec3 local_direction)
{
	return RT_SAME_PLACE_SHARE * length(local_origin) * inversesqrt(dot(local_direction, local_direction));
}

/// The place of @p hit, a hit of @p ray.
rt_place rt_hit_place(rt_ray ray, rt_hit hit)
{
	rt_matrix_rows m = rt_load_world_to_object(rt_instance_row(rt_load_triangle_sections(), hit.instance));
	return rt_make_place(hit.t, hit.instance, hit.primitive,
	                     rt_place_slack(rt_transform_point(m, ray.origin), rt_transform_vector(m, ray.direction)));
}

/// The nearest a hit at the same place as @p place lies.
float rt_same_place_from(rt_place place)
{
	return place.t - place.t * RT_SAME_PLACE_SHARE - place.slack;
}

/// The farthest a hit at the same place as @p place lies.
float rt_same_place_to(rt_place place)
{
	return place.t + place.t * RT_SAME_PLACE_SHARE + place.slack;
}

/// Whether @p a is at the same place as @p b: of the same instance, within b's share of its distance and its slack.
bool rt_are_same_place(rt_place a, rt_place b)
{
	return a.instance == b.instance && a.t >= rt_same_place_from(b) && a.t <= rt_same_place_to(b);
}

/// Whether hit @p a of @p ray is at the same place as its hit @p b: the other sheet of a two-sided plane.
bool rt_is_same_place(rt_ray ray, rt_hit a, rt_hit b)
{
	return a.instance == b.instance &&
	       rt_are_same_place(rt_make_place(a.t, a.instance, a.primitive, 0.0), rt_hit_place(ray, b));
}

/**
 * Whether @p a comes before @p b. Hits are ordered by distance, hits at the same place (rt_are_same_place) by triangle and
 * hits of different instances at exactly the same distance by instance, so the sheets of a place and the surfaces of
 * instances that touch come one after the other in the same order on every graphics API, however rounding orders their
 * distances.
 */
bool rt_is_before(rt_place a, rt_place b)
{
	bool is_nearer = a.t < b.t || (a.t == b.t && a.instance < b.instance);
	return rt_are_same_place(a, b) ? a.primitive < b.primitive : is_nearer;
}

/// What one ray's box and triangle tests precompute (a watertight triangle test's shear included).
struct rt_ray_frame
{
	vec3 origin;
	vec3 inverse;
	/// The axis the direction is longest along (z), and the two after it (x and y): a corner's rows in the ray's order.
	uvec3 axes;
	/// The origin's coordinates along them.
	vec3 axes_origin;
	/// The shear that turns the ray into +z: x and y components per unit z, and 1 / the direction's z.
	vec3 shear;
};

rt_ray_frame rt_make_ray_frame(vec3 origin, vec3 direction)
{
	rt_ray_frame frame;
	frame.origin = origin;
	vec3 size = max(abs(direction), vec3_splat(1.0e-20));
	frame.inverse = vec3(direction.x < 0.0 ? -1.0 : 1.0, direction.y < 0.0 ? -1.0 : 1.0, direction.z < 0.0 ? -1.0 : 1.0) / size;
	vec3 a = abs(direction);
	uint longest = (a.x >= a.y && a.x >= a.z) ? 0u : (a.y >= a.z ? 1u : 2u);
	frame.axes = longest == 0u ? uvec3(1u, 2u, 0u) : (longest == 1u ? uvec3(2u, 0u, 1u) : uvec3(0u, 1u, 2u));
	frame.axes_origin = longest == 0u ? origin.yzx : (longest == 1u ? origin.zxy : origin);
	vec3 along = longest == 0u ? direction.yzx : (longest == 1u ? direction.zxy : direction);
	frame.shear = vec3(along.xy / along.z, 1.0 / along.z);
	return frame;
}

/// The sign a lane's det * shear.z must not oppose for the ray to meet the sides @p sides keeps: positive for the side
/// the corners wind clockwise around, as the ray sees them, negative for the other, zero for both.
float rt_kept_side(uint sides)
{
	return sides == RT_SIDES_FRONT ? 1.0 : (sides == RT_SIDES_BACK ? -1.0 : 0.0);
}

/// The bytes of @p word, a lane each from the lowest one on.
vec4 rt_unpack_lanes(uint word)
{
	return vec4(uvec4(word & 255u, (word >> 8u) & 255u, (word >> 16u) & 255u, word >> 24u));
}

/**
 * Where the ray enters the bounds of each of a node's four children within [t_near, t_far]; RT_BOX_MISSED for those it
 * misses. @p r0 .. @p r2 are the node's rows before its child words (packed_node in tree_rows.h).
 */
vec4 rt_enter_boxes(rt_ray_frame frame, uvec4 r0, uvec4 r1, uvec4 r2, float t_near, float t_far)
{
	// Along each axis the ray reaches side s of the node's grid at start + s * step.
	vec3 start = (uintBitsToFloat(r0.xyz) - frame.origin) * frame.inverse;
	vec3 step_t = uintBitsToFloat(uvec3(r0.w, r2.zw)) * frame.inverse;
	vec3 slack = abs(start) * RT_GRID_SLACK;
	vec3 near_start = start - slack;
	vec3 far_start = start + slack;
	bvec3 is_forward = greaterThanEqual(frame.inverse, vec3_splat(0.0));
	vec4 near_x = rt_unpack_lanes(is_forward.x ? r1.x : r1.y) * step_t.x + near_start.x;
	vec4 far_x = rt_unpack_lanes(is_forward.x ? r1.y : r1.x) * step_t.x + far_start.x;
	vec4 near_y = rt_unpack_lanes(is_forward.y ? r1.z : r1.w) * step_t.y + near_start.y;
	vec4 far_y = rt_unpack_lanes(is_forward.y ? r1.w : r1.z) * step_t.y + far_start.y;
	vec4 near_z = rt_unpack_lanes(is_forward.z ? r2.x : r2.y) * step_t.z + near_start.z;
	vec4 far_z = rt_unpack_lanes(is_forward.z ? r2.y : r2.x) * step_t.z + far_start.z;
	vec4 enter = max(max(near_x, near_y), max(near_z, vec4_splat(t_near)));
	vec4 leave = min(min(far_x, far_y), min(far_z, vec4_splat(t_far))) * RT_BOX_EXIT_WIDENING;
	return vec4(enter.x <= leave.x ? enter.x : RT_BOX_MISSED,
	            enter.y <= leave.y ? enter.y : RT_BOX_MISSED,
	            enter.z <= leave.z ? enter.z : RT_BOX_MISSED,
	            enter.w <= leave.w ? enter.w : RT_BOX_MISSED);
}

/// The corners of a block's four triangles relative to the ray, sheared into its space: x, y and z of each corner.
struct rt_block_corners
{
	vec4 ax; vec4 ay; vec4 az;
	vec4 bx; vec4 by; vec4 bz;
	vec4 cx; vec4 cy; vec4 cz;
};

/// The corner of a block's four triangles whose three rows start at @p row, relative to the ray and sheared into its space.
void rt_load_corner(rt_ray_frame frame, uint row, out vec4 sx, out vec4 sy, out vec4 sz)
{
	sz = RT_LOAD_FLOATS(b_rt_trees, row + frame.axes.z) - frame.axes_origin.z;
	sx = RT_LOAD_FLOATS(b_rt_trees, row + frame.axes.x) - frame.axes_origin.x - frame.shear.x * sz;
	sy = RT_LOAD_FLOATS(b_rt_trees, row + frame.axes.y) - frame.axes_origin.y - frame.shear.y * sz;
}

/// The corners of the block whose rows start at @p row, sheared into the ray's space.
rt_block_corners rt_load_block_corners(rt_ray_frame frame, uint row)
{
	rt_block_corners corners;
	rt_load_corner(frame, row, corners.ax, corners.ay, corners.az);
	rt_load_corner(frame, row + 3u, corners.bx, corners.by, corners.bz);
	rt_load_corner(frame, row + 6u, corners.cx, corners.cy, corners.cz);
	return corners;
}

/// Puts the nearer of two lanes first, with its child word.
void rt_sort_lanes(inout float near_d, inout uint near_c, inout float far_d, inout uint far_c)
{
	if(far_d < near_d)
	{
		float d = near_d;
		near_d = far_d;
		far_d = d;
		uint c = near_c;
		near_c = far_c;
		far_c = c;
	}
}

/// Loads the node of @p _rows whose rows start at @p _row: its children's bounds into r0 .. r2, its child words into child.
#define RT_LOAD_NODE(_rows, _row)                                                                                       \
	r0 = _rows[_row];                                                                                               \
	r1 = _rows[(_row) + 1u];                                                                                        \
	r2 = _rows[(_row) + 2u];                                                                                        \
	child = _rows[(_row) + RT_NODE_CHILDREN_ROW]

/**
 * The first surface along @p ray that comes after @p passed (rt_is_before), without its normal; with RT_FLAG_ANY_HIT the
 * first one found whose material does not decide, or, where the search finds none, the nearest of those whose does.
 */
rt_hit rt_march_triangles(rt_ray ray, rt_world_options options, rt_place passed)
{
	rt_hit result = rt_make_miss(ray);
	rt_triangle_sections sections = rt_load_triangle_sections();
	if(sections.instance_count == 0u)
	{
		return result;
	}
	bool any_hit = (options.flags & RT_FLAG_ANY_HIT) != 0u;
	bool both_sides = (options.flags & RT_FLAG_BOTH_SIDES) != 0u;
	vec3 origin = ray.origin;
	if(options.starts_on_surface)
	{
		// On the side the ray leaves it on.
		origin = rt_offset_from_surface(origin, dot(options.start_normal, ray.direction) < 0.0 ? -options.start_normal
		                                                                                        : options.start_normal);
	}
	rt_place best = rt_make_place(ray.t_max, RT_NO_INSTANCE, 0u, 0.0);
	vec2 best_barycentrics = vec2_splat(0.0);
	float t_from = rt_same_place_from(passed);
	rt_ray_frame world = rt_make_ray_frame(origin, ray.direction);
	rt_ray_frame frame = world;
	uint stack[RT_STACK_SIZE];
	uint stack_size = 0u;
	uint current = 0u;
	bool in_instance = false;
	uint instance = RT_NO_INSTANCE;
	uint first_node_row = 0u;
	uint first_block_row = 0u;
	uint first_triangle = 0u;
	float kept_side = 0.0;
	float slack = 0.0;
	bool ends_search = false;
	bool is_done = false;
	LOOP
	for(uint visit = 0u; visit < RT_MAX_VISITS && !is_done; ++visit)
	{
		uint blocks = current >> RT_LEAF_BLOCKS_SHIFT;
		uint index = current & RT_CHILD_INDEX_MASK;
		bool has_next = false;
		BRANCH
		if(blocks == 0u)
		{
			if(stack_size + RT_NODE_PUSHES > RT_STACK_SIZE)
			{
				break;
			}
			uvec4 r0;
			uvec4 r1;
			uvec4 r2;
			uvec4 child;
			BRANCH
			if(in_instance)
			{
				RT_LOAD_NODE(b_rt_trees, first_node_row + index * RT_NODE_ROWS);
			}
			else
			{
				RT_LOAD_NODE(b_rt_instances, RT_TOP_NODES_ROW + index * RT_NODE_ROWS);
			}
			vec4 enter = rt_enter_boxes(frame, r0, r1, r2, t_from, rt_same_place_to(best));
			// Nearest first: sort the four lanes by where the ray enters them (a sorting network), push the others
			// farthest first, and go on with the nearest.
			float d0 = enter.x;
			float d1 = enter.y;
			float d2 = enter.z;
			float d3 = enter.w;
			uint c0 = child.x;
			uint c1 = child.y;
			uint c2 = child.z;
			uint c3 = child.w;
			rt_sort_lanes(d0, c0, d1, c1);
			rt_sort_lanes(d2, c2, d3, c3);
			rt_sort_lanes(d0, c0, d2, c2);
			rt_sort_lanes(d1, c1, d3, c3);
			rt_sort_lanes(d1, c1, d2, c2);
			if(d3 < RT_BOX_MISSED) { stack[stack_size] = c3; ++stack_size; }
			if(d2 < RT_BOX_MISSED) { stack[stack_size] = c2; ++stack_size; }
			if(d1 < RT_BOX_MISSED) { stack[stack_size] = c1; ++stack_size; }
			if(d0 < RT_BOX_MISSED)
			{
				current = c0;
				has_next = true;
			}
		}
		else if(!in_instance)
		{
			// A leaf of the top tree is an instance: the ray goes on in its space, through its submesh's tree, until the
			// entry pushed here is popped.
			uint instance_row = rt_instance_row(sections, index);
			rt_triangle_instance record = rt_load_instance_record(instance_row);
			if((record.mask & options.mask) != 0u)
			{
				if(stack_size == RT_STACK_SIZE)
				{
					break;
				}
				instance = index;
				rt_triangle_submesh submesh = rt_load_instance_submesh(instance_row);
				first_node_row = sections.trees + submesh.first_node_row;
				first_block_row = sections.trees + submesh.first_block_row;
				first_triangle = submesh.first_triangle;
				kept_side = both_sides ? 0.0 : rt_kept_side(record.sides);
				ends_search = any_hit && !record.decides;
				rt_matrix_rows m = rt_load_world_to_object(instance_row);
				vec3 local_origin = rt_transform_point(m, origin);
				vec3 local_direction = rt_transform_vector(m, ray.direction);
				frame = rt_make_ray_frame(local_origin, local_direction);
				slack = rt_place_slack(local_origin, local_direction);
				in_instance = true;
				stack[stack_size] = RT_LEAVE_INSTANCE;
				++stack_size;
				current = 0u;
				has_next = true;
			}
		}
		else
		{
			LOOP
			for(uint block = index; block < index + blocks; ++block)
			{
				uint block_row = first_block_row + block * RT_BLOCK_ROWS;
				rt_block_corners corners = rt_load_block_corners(frame, block_row);
				// Watertight: the signed areas each edge makes with the ray, which agree in sign inside the triangle.
				vec4 u = corners.cx * corners.by - corners.cy * corners.bx;
				vec4 v = corners.ax * corners.cy - corners.ay * corners.cx;
				vec4 w = corners.bx * corners.ay - corners.by * corners.ax;
				vec4 det = u + v + w;
				vec4 smallest = min(u, min(v, w));
				vec4 largest = max(u, max(v, w));
				vec4 inside = step(vec4_splat(0.0), smallest) + step(largest, vec4_splat(0.0));
				BRANCH
				if(any(greaterThan(inside, vec4_splat(0.0))))
				{
					vec4 t = (u * corners.az + v * corners.bz + w * corners.cz) * frame.shear.z / det;
					// The sign of det * shear.z is the side the ray meets: positive where the corners wind clockwise
					// around it as it looks at them.
					vec4 side = det * (frame.shear.z * kept_side);
					UNROLL
					for(uint lane = 0u; lane < 4u; ++lane)
					{
						if(inside[lane] > 0.0 && det[lane] != 0.0 && side[lane] >= 0.0 && t[lane] >= t_from &&
						   t[lane] < ray.t_max && t[lane] <= rt_same_place_to(best))
						{
							uint primitive = first_triangle +
							                 b_rt_trees[block_row + RT_BLOCK_TRIANGLES_ROW][lane];
							rt_place place = rt_make_place(t[lane], instance, primitive, slack);
							// Clear of both places, the distances alone order it.
							bool is_clear = t[lane] > rt_same_place_to(passed) && t[lane] < rt_same_place_from(best);
							if(is_clear || (rt_is_before(passed, place) && rt_is_before(place, best)))
							{
								best = place;
								best_barycentrics = vec2(v[lane], w[lane]) / det[lane];
								is_done = ends_search;
							}
						}
					}
				}
				if(is_done)
				{
					break;
				}
			}
		}
		// The next entry, leaving an instance's space where its submesh's entries end.
		LOOP
		while(!has_next && !is_done)
		{
			if(stack_size == 0u)
			{
				is_done = true;
				break;
			}
			--stack_size;
			current = stack[stack_size];
			if(current == RT_LEAVE_INSTANCE)
			{
				in_instance = false;
				frame = world;
			}
			else
			{
				has_next = true;
			}
		}
	}
	result.unresolved = !is_done;
	if(best.instance != RT_NO_INSTANCE)
	{
		result.found = true;
		result.t = best.t;
		result.instance = best.instance;
		result.primitive = best.primitive;
		result.barycentrics = best_barycentrics;
	}
	return result;
}

/// The first surface along @p ray, without its normal.
rt_hit rt_world_march(rt_ray ray, rt_world_options options)
{
	return rt_march_triangles(ray, options, rt_make_place(ray.t_min, RT_NO_INSTANCE, RT_NO_PRIMITIVE, 0.0));
}

/// The first surface along @p ray after its hit @p passed, without its normal.
rt_hit rt_world_march_past(rt_ray ray, rt_world_options options, rt_hit passed)
{
	return rt_march_triangles(ray, options, rt_hit_place(ray, passed));
}

/// The unit normal of the triangle @p hit lies on, on the side the ray met.
vec3 rt_world_normal(rt_ray ray, rt_hit hit)
{
	uint instance_row = rt_instance_row(rt_load_triangle_sections(), hit.instance);
	uvec3 corners = rt_load_triangle_vertices(hit.primitive, rt_load_instance_submesh(instance_row).first_vertex);
	vec3 normal = rt_triangle_normal(rt_load_world_to_object(instance_row), rt_load_vertex_position(corners.x),
	                                 rt_load_vertex_position(corners.y), rt_load_vertex_position(corners.z));
	return dot(normal, ray.direction) > 0.0 ? -normal : normal;
}

/// The triangles have no cells.
float rt_world_cell_size(vec3 position)
{
	return 0.0;
}

#endif // __RT_WORLD_TRIANGLES_SH__
