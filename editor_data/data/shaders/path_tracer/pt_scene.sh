#ifndef PT_SCENE_SH_HEADER_GUARD
#define PT_SCENE_SH_HEADER_GUARD

/*
 * The path tracer's scene (editor/editor/rendering/path_tracer/path_tracer_scene.h) and the closest and any hit of a
 * ray through it.
 *
 * Four buffers at stages 0 to 3:
 *   geometry rows    the geometries' tree bounds, six rows a node, then their blocks' corners, nine rows a block
 *   geometry words   the geometries' child words, four a node, their blocks' triangles, four a block, the geometry
 *                    records, the triangles (three vertex indices each) and the vertices
 *   instance rows    the top tree's bounds, six rows a node, then each instance's matrices
 *   instance words   the header (PT_HEADER_*), the top tree's child words, then the instance records
 * A tree is four-wide: a child word is a node, or a leaf of blocks of four triangles (raytracing::gpu_tree). The top
 * tree's leaves are single instances; a geometry's tree numbers its nodes and blocks from its record's first ones.
 */

#define PT_HEADER_TLAS_CHILDREN 0u
#define PT_HEADER_INSTANCE_ROWS 1u
#define PT_HEADER_INSTANCE_RECORDS 2u
#define PT_HEADER_GEOMETRY_RECORDS 3u
#define PT_HEADER_INDICES 4u
#define PT_HEADER_VERTICES 5u
#define PT_HEADER_BLOCK_TRIANGLES 6u
#define PT_HEADER_BLOCK_CORNERS 7u
#define PT_HEADER_INSTANCE_COUNT 8u

#define PT_INSTANCE_WORDS 4u
#define PT_GEOMETRY_WORDS 8u
#define PT_INSTANCE_ROWS 6u
#define PT_VERTEX_WORDS 11u
#define PT_BOUNDS_ROWS 6u
#define PT_CORNER_ROWS 9u
#define PT_LEAF_BLOCKS_SHIFT 29u
#define PT_CHILD_INDEX_MASK 0x1fffffffu
/// The sides a path's rays hit an instance from (pt_sides in path_tracer_scene.h): both, the side its corners wind
/// clockwise around, the other. Shadow rays hit both.
#define PT_SIDES_BOTH 0u
#define PT_SIDES_FRONT 1u
#define PT_SIDES_BACK 2u
/// An instance's flags (pt_instance_flags in path_tracer_scene.h): the lights' shadow rays pass it; its material
/// decides, hit by hit, whether it stops a shadow ray (a mask, a Dithered surface's alpha, a see-through surface's
/// Opacity); how its surface blends over what is behind it (PT_BLEND_*), in the bits from PT_INSTANCE_BLEND_SHIFT on.
#define PT_INSTANCE_CASTS_NO_SHADOW 1u
#define PT_INSTANCE_SHADOW_DECIDED 2u
#define PT_INSTANCE_BLEND_SHIFT 2u
#define PT_INSTANCE_BLEND_MASK 7u
/// The blends (pt_blend in path_tracer_scene.h): the G-buffer's surfaces, which cover what is behind them where they
/// are not clipped, then the translucency pass's Blend Modes.
#define PT_BLEND_OPAQUE 0u
#define PT_BLEND_TRANSLUCENT 1u
#define PT_BLEND_PREMULTIPLIED 2u
#define PT_BLEND_ADDITIVE 3u
#define PT_BLEND_MODULATE 4u

/**
 * What a surface of blend @p blend (PT_BLEND_*) that is there by @p coverage, of colour @p color, passes of what is
 * behind it, on average over the paths that meet it (cs_pt_shade.eshader's pt_choose): a G-buffer surface all where it
 * is clipped and nothing elsewhere, a translucent or premultiplied one what its coverage leaves, an additive one all,
 * a modulating one all tinted by its colour where it covers.
 */
vec3 pt_mean_passed(uint blend, float coverage, vec3 color)
{
    vec3 passed = vec3_splat(1.0 - coverage);
    if(blend == PT_BLEND_OPAQUE)
    {
        passed = vec3_splat(coverage >= 0.5 ? 0.0 : 1.0);
    }
    else if(blend == PT_BLEND_ADDITIVE)
    {
        passed = vec3_splat(1.0);
    }
    else if(blend == PT_BLEND_MODULATE)
    {
        passed = mix(vec3_splat(1.0), color, coverage);
    }
    return passed;
}

/// Pushed when a ray enters an instance: popped, the ray is back in the top tree.
#define PT_LEAVE_INSTANCE 0xfffffffeu
/// The traversal stack's entries: a node pushes three at most, the trees are a few dozen levels deep.
#define PT_STACK_SIZE 128u
/// A traversal that visits more nodes and leaves than this stops with what it found, rather than hang the GPU.
#define PT_MAX_STEPS 262144u
/// Ray-box exit distances are widened by this to stay conservative under float rounding (raytracing native_scene).
#define PT_BOX_EXIT_WIDENING 1.0000003576
/// A distance no ray reaches.
#define PT_FAR 3.0e38

// At stages 0 to 3, as path_tracer_scene::bind(0) binds them.
BUFFER_RO(b_pt_geometry_rows, vec4, 0);
BUFFER_RO(b_pt_geometry_words, uint, 1);
BUFFER_RO(b_pt_instance_rows, vec4, 2);
BUFFER_RO(b_pt_instance_words, uint, 3);

uint pt_header(uint word)
{
    return b_pt_instance_words[word];
}

/// A traced ray's closest hit, or what stops a shadow ray.
struct pt_hit
{
    /// The instance hit; PT_INVALID for none.
    uint instance;
    /// The triangle hit, in the geometry words' triangle list.
    uint triangle_index;
    /// The weights of the triangle's second and third corner at the hit.
    vec2 barycentrics;
    /// The distance along the ray, in units of its direction's length.
    float t;
    /// How far, besides its share of t, a hit of the same instance can lie from it and be at the same place
    /// (pt_place_slack); 0 for none.
    float slack;
};

/// What one ray's box and triangle tests precompute (a watertight triangle test's shear included).
struct pt_ray_frame
{
    vec3 origin;
    vec3 inverse;
    /// The axis the direction is longest along (axis_z), and the two after it, as unit vectors.
    vec3 axis_x;
    vec3 axis_y;
    vec3 axis_z;
    /// The shear that turns the ray into +z: x and y components per unit z, and 1 / the direction's z.
    vec3 shear;
};

pt_ray_frame pt_make_ray_frame(vec3 origin, vec3 direction)
{
    pt_ray_frame frame;
    frame.origin = origin;
    vec3 size = max(abs(direction), vec3_splat(1.0e-20));
    frame.inverse = vec3(direction.x < 0.0 ? -1.0 : 1.0, direction.y < 0.0 ? -1.0 : 1.0, direction.z < 0.0 ? -1.0 : 1.0) / size;
    vec3 a = abs(direction);
    frame.axis_z = (a.x >= a.y && a.x >= a.z) ? vec3(1.0, 0.0, 0.0) : (a.y >= a.z ? vec3(0.0, 1.0, 0.0) : vec3(0.0, 0.0, 1.0));
    frame.axis_x = frame.axis_z.zxy;
    frame.axis_y = frame.axis_x.zxy;
    float dz = dot(direction, frame.axis_z);
    frame.shear = vec3(dot(direction, frame.axis_x) / dz, dot(direction, frame.axis_y) / dz, 1.0 / dz);
    return frame;
}

/// The point @p p of an instance's three matrix rows maps.
vec3 pt_transform_point(vec4 row0, vec4 row1, vec4 row2, vec3 p)
{
    vec4 h = vec4(p, 1.0);
    return vec3(dot(row0, h), dot(row1, h), dot(row2, h));
}

vec3 pt_transform_vector(vec4 row0, vec4 row1, vec4 row2, vec3 v)
{
    return vec3(dot(row0.xyz, v), dot(row1.xyz, v), dot(row2.xyz, v));
}

/// A geometry's first node, first block, first vertex and first triangle.
uvec4 pt_geometry_record(uint geometry)
{
    uint base = pt_header(PT_HEADER_GEOMETRY_RECORDS) + geometry * PT_GEOMETRY_WORDS;
    return uvec4(b_pt_geometry_words[base], b_pt_geometry_words[base + 1u], b_pt_geometry_words[base + 2u], b_pt_geometry_words[base + 3u]);
}

/// An instance's geometry, material slot, sides (PT_SIDES_*) and flags (PT_INSTANCE_*).
uvec4 pt_instance_record(uint instance)
{
    uint base = pt_header(PT_HEADER_INSTANCE_RECORDS) + instance * PT_INSTANCE_WORDS;
    return uvec4(b_pt_instance_words[base], b_pt_instance_words[base + 1u], b_pt_instance_words[base + 2u],
                 b_pt_instance_words[base + 3u]);
}

/// The sign a lane's det * shear.z must not oppose for the ray to hit the side @p sides keeps: positive for the side
/// the corners wind clockwise around, as the ray sees them, negative for the other, zero for both.
float pt_kept_side(uint sides)
{
    return sides == PT_SIDES_FRONT ? 1.0 : (sides == PT_SIDES_BACK ? -1.0 : 0.0);
}

/// Row @p row of an instance's matrices: 0 to 2 map object to world, 3 to 5 world to object.
vec4 pt_instance_row(uint instance, uint row)
{
    return b_pt_instance_rows[pt_header(PT_HEADER_INSTANCE_ROWS) + instance * PT_INSTANCE_ROWS + row];
}

/// Where each of the four boxes of a node's @p r0 .. @p r5 rows the ray enters within [t_near, t_far]; PT_FAR for
/// the boxes it misses.
vec4 pt_enter_boxes(pt_ray_frame frame, vec4 r0, vec4 r1, vec4 r2, vec4 r3, vec4 r4, vec4 r5, float t_near, float t_far)
{
    vec4 near_x = frame.inverse.x >= 0.0 ? r0 : r1;
    vec4 far_x = frame.inverse.x >= 0.0 ? r1 : r0;
    vec4 near_y = frame.inverse.y >= 0.0 ? r2 : r3;
    vec4 far_y = frame.inverse.y >= 0.0 ? r3 : r2;
    vec4 near_z = frame.inverse.z >= 0.0 ? r4 : r5;
    vec4 far_z = frame.inverse.z >= 0.0 ? r5 : r4;
    vec4 enter = max(max((near_x - frame.origin.x) * frame.inverse.x, (near_y - frame.origin.y) * frame.inverse.y),
                     max((near_z - frame.origin.z) * frame.inverse.z, vec4_splat(t_near)));
    vec4 leave = min(min((far_x - frame.origin.x) * frame.inverse.x, (far_y - frame.origin.y) * frame.inverse.y),
                     min((far_z - frame.origin.z) * frame.inverse.z, vec4_splat(t_far))) * PT_BOX_EXIT_WIDENING;
    return vec4(enter.x <= leave.x ? enter.x : PT_FAR,
                enter.y <= leave.y ? enter.y : PT_FAR,
                enter.z <= leave.z ? enter.z : PT_FAR,
                enter.w <= leave.w ? enter.w : PT_FAR);
}

/// The corners of a block's four triangles relative to the ray, sheared into its space: x, y and z of each corner.
struct pt_block_corners
{
    vec4 ax; vec4 ay; vec4 az;
    vec4 bx; vec4 by; vec4 bz;
    vec4 cx; vec4 cy; vec4 cz;
};

/// Corner rows @p x, @p y, @p z of four triangles, relative to the ray and turned into its axes.
void pt_shear_corner(pt_ray_frame frame, vec4 x, vec4 y, vec4 z, out vec4 sx, out vec4 sy, out vec4 sz)
{
    x -= frame.origin.x;
    y -= frame.origin.y;
    z -= frame.origin.z;
    vec4 px = x * frame.axis_x.x + y * frame.axis_x.y + z * frame.axis_x.z;
    vec4 py = x * frame.axis_y.x + y * frame.axis_y.y + z * frame.axis_y.z;
    sz = x * frame.axis_z.x + y * frame.axis_z.y + z * frame.axis_z.z;
    sx = px - frame.shear.x * sz;
    sy = py - frame.shear.y * sz;
}

/// Puts the nearer of two lanes first, with its child word.
void pt_sort_lanes(inout float near_d, inout uint near_c, inout float far_d, inout uint far_c)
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

/// Loads a node's six bound rows into r0 .. r5 and its child words into child, from @p _rows and @p _words at row
/// @p _row and word @p _word.
#define PT_LOAD_NODE(_rows, _words, _row, _word)                                                                        \
    r0 = _rows[_row];                                                                                                   \
    r1 = _rows[_row + 1u];                                                                                              \
    r2 = _rows[_row + 2u];                                                                                              \
    r3 = _rows[_row + 3u];                                                                                              \
    r4 = _rows[_row + 4u];                                                                                              \
    r5 = _rows[_row + 5u];                                                                                              \
    child = uvec4(_words[_word], _words[_word + 1u], _words[_word + 2u], _words[_word + 3u])

/// The share of a ray's distance within which two hits of one instance are at the same place: the two sheets of a
/// two-sided plane or leaf card, whose distances differ by rounding alone.
#define PT_SAME_PLACE_SHARE 1e-5

/// The slack of the hits of a ray that starts at @p local_origin and runs along @p local_direction in an instance's
/// space: their distances round by a share of the coordinates they are computed from, which grow with how far the
/// ray starts from the instance's origin.
float pt_local_place_slack(vec3 local_origin, vec3 local_direction)
{
    return PT_SAME_PLACE_SHARE * length(local_origin) * inversesqrt(dot(local_direction, local_direction));
}

/// The slack (pt_hit) of the hits of instance @p instance by the ray from @p origin along @p direction.
float pt_place_slack(uint instance, vec3 origin, vec3 direction)
{
    vec4 w0 = pt_instance_row(instance, 3u);
    vec4 w1 = pt_instance_row(instance, 4u);
    vec4 w2 = pt_instance_row(instance, 5u);
    return pt_local_place_slack(pt_transform_point(w0, w1, w2, origin), pt_transform_vector(w0, w1, w2, direction));
}

/// The nearest a hit at the same place as @p hit lies.
float pt_same_place_from(pt_hit hit)
{
    return hit.t - hit.t * PT_SAME_PLACE_SHARE - hit.slack;
}

/// The farthest a hit at the same place as @p hit lies.
float pt_same_place_to(pt_hit hit)
{
    return hit.t + hit.t * PT_SAME_PLACE_SHARE + hit.slack;
}

/// A hit at @p t of instance @p instance's triangle @p triangle_index, at no particular point of it, with no slack.
pt_hit pt_make_hit(float t, uint instance, uint triangle_index)
{
    pt_hit hit;
    hit.instance = instance;
    hit.triangle_index = triangle_index;
    hit.barycentrics = vec2(0.0, 0.0);
    hit.t = t;
    hit.slack = 0.0;
    return hit;
}

/// Whether hit @p a is at the same place as hit @p b: of the same instance, within b's share of its distance and
/// its slack.
bool pt_is_same_place(pt_hit a, pt_hit b)
{
    return a.instance == b.instance && a.t >= pt_same_place_from(b) && a.t <= pt_same_place_to(b);
}

/**
 * Whether hit @p a comes before hit @p b. Hits are ordered by distance, hits at the same place (pt_is_same_place) by
 * triangle and hits of different instances at exactly the same distance by instance, so the sheets of a place and the
 * surfaces of instances that touch come one after the other in the same order on every backend, however rounding
 * orders their distances.
 */
bool pt_is_hit_before(pt_hit a, pt_hit b)
{
    bool is_nearer = a.t < b.t || (a.t == b.t && a.instance < b.instance);
    return pt_is_same_place(a, b) ? a.triangle_index < b.triangle_index : is_nearer;
}

/**
 * @brief The hit of the ray from @p origin along @p direction nearest to it within @p t_far that comes after
 *        @p passed, the surface it passed (pt_is_hit_before; PT_INVALID for none, at the distance it starts from,
 *        with its slack: pt_place_slack).
 *        A closest hit counts a triangle from the sides its instance keeps, in its mesh's own space. A shadow ray
 *        (@p is_shadow) counts a triangle from both sides and passes the instances that cast no shadow: the first hit
 *        it finds of an instance whose material does not decide (PT_INSTANCE_SHADOW_DECIDED) ends the search, the ray
 *        is in shadow; otherwise the nearest hit of one that decides, if any, is the one its material is asked about.
 *        A shadow ray that meets surfaces as paths do (@p meets_as_path) meets those a closest hit would: the sides
 *        each instance keeps, the instances that cast no shadow too.
 */
pt_hit pt_trace(vec3 origin, vec3 direction, pt_hit passed, float t_far, bool is_shadow, bool meets_as_path)
{
    pt_hit best = pt_make_hit(t_far, PT_INVALID, 0u);
    float t_from = pt_same_place_from(passed);
    uint tlas_children = pt_header(PT_HEADER_TLAS_CHILDREN);
    uint block_triangles = pt_header(PT_HEADER_BLOCK_TRIANGLES);
    uint block_corners = pt_header(PT_HEADER_BLOCK_CORNERS);
    if(pt_header(PT_HEADER_INSTANCE_COUNT) == 0u)
    {
        return best;
    }
    pt_ray_frame world = pt_make_ray_frame(origin, direction);
    pt_ray_frame frame = world;
    uint stack[PT_STACK_SIZE];
    uint stack_size = 0u;
    uint current = 0u;
    bool in_instance = false;
    uint instance = PT_INVALID;
    uint node_base = 0u;
    uint block_base = 0u;
    uint triangle_base = 0u;
    float kept_side = 0.0;
    float place_slack = 0.0;
    bool stops_shadow = false;
    bool is_light_shadow = is_shadow && !meets_as_path;
    LOOP
    for(uint visit = 0u; visit < PT_MAX_STEPS; ++visit)
    {
        uint blocks = current >> PT_LEAF_BLOCKS_SHIFT;
        uint index = current & PT_CHILD_INDEX_MASK;
        bool has_next = false;
        BRANCH
        if(blocks == 0u)
        {
            vec4 r0;
            vec4 r1;
            vec4 r2;
            vec4 r3;
            vec4 r4;
            vec4 r5;
            uvec4 child;
            BRANCH
            if(in_instance)
            {
                PT_LOAD_NODE(b_pt_geometry_rows, b_pt_geometry_words, (node_base + index) * PT_BOUNDS_ROWS, (node_base + index) * 4u);
            }
            else
            {
                PT_LOAD_NODE(b_pt_instance_rows, b_pt_instance_words, index * PT_BOUNDS_ROWS, tlas_children + index * 4u);
            }
            vec4 enter = pt_enter_boxes(frame, r0, r1, r2, r3, r4, r5, t_from, pt_same_place_to(best));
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
            pt_sort_lanes(d0, c0, d1, c1);
            pt_sort_lanes(d2, c2, d3, c3);
            pt_sort_lanes(d0, c0, d2, c2);
            pt_sort_lanes(d1, c1, d3, c3);
            pt_sort_lanes(d1, c1, d2, c2);
            if(d3 < PT_FAR && stack_size < PT_STACK_SIZE) { stack[stack_size] = c3; ++stack_size; }
            if(d2 < PT_FAR && stack_size < PT_STACK_SIZE) { stack[stack_size] = c2; ++stack_size; }
            if(d1 < PT_FAR && stack_size < PT_STACK_SIZE) { stack[stack_size] = c1; ++stack_size; }
            if(d0 < PT_FAR)
            {
                current = c0;
                has_next = true;
            }
        }
        else if(!in_instance)
        {
            // A leaf of the top tree is an instance: the ray goes on in its space, through its geometry's tree,
            // until the entry pushed here is popped. With the stack full the instance is left out, and so is one that
            // a light's shadow rays pass.
            uvec4 record = pt_instance_record(index);
            bool is_passed = is_light_shadow && (record.w & PT_INSTANCE_CASTS_NO_SHADOW) != 0u;
            if(stack_size < PT_STACK_SIZE && !is_passed)
            {
                instance = index;
                uvec4 geometry = pt_geometry_record(record.x);
                node_base = geometry.x;
                block_base = geometry.y;
                triangle_base = geometry.w;
                // Matter stops light whichever way it faces: a light's shadow ray counts both sides.
                kept_side = is_light_shadow ? 0.0 : pt_kept_side(record.z);
                stops_shadow = is_shadow && (record.w & PT_INSTANCE_SHADOW_DECIDED) == 0u;
                vec4 w0 = pt_instance_row(instance, 3u);
                vec4 w1 = pt_instance_row(instance, 4u);
                vec4 w2 = pt_instance_row(instance, 5u);
                vec3 local_origin = pt_transform_point(w0, w1, w2, origin);
                vec3 local_direction = pt_transform_vector(w0, w1, w2, direction);
                frame = pt_make_ray_frame(local_origin, local_direction);
                place_slack = pt_local_place_slack(local_origin, local_direction);
                in_instance = true;
                stack[stack_size] = PT_LEAVE_INSTANCE;
                ++stack_size;
                current = 0u;
                has_next = true;
            }
        }
        else
        {
            bool found = false;
            LOOP
            for(uint block = block_base + index; block < block_base + index + blocks; ++block)
            {
                uint rows = block_corners + block * PT_CORNER_ROWS;
                pt_block_corners corners;
                pt_shear_corner(frame, b_pt_geometry_rows[rows], b_pt_geometry_rows[rows + 1u], b_pt_geometry_rows[rows + 2u], corners.ax, corners.ay, corners.az);
                pt_shear_corner(frame, b_pt_geometry_rows[rows + 3u], b_pt_geometry_rows[rows + 4u], b_pt_geometry_rows[rows + 5u], corners.bx, corners.by, corners.bz);
                pt_shear_corner(frame, b_pt_geometry_rows[rows + 6u], b_pt_geometry_rows[rows + 7u], b_pt_geometry_rows[rows + 8u], corners.cx, corners.cy, corners.cz);
                // Watertight: the signed areas each edge makes with the ray, which agree in sign inside the triangle.
                vec4 u = corners.cx * corners.by - corners.cy * corners.bx;
                vec4 v = corners.ax * corners.cy - corners.ay * corners.cx;
                vec4 w = corners.bx * corners.ay - corners.by * corners.ax;
                vec4 det = u + v + w;
                vec4 smallest = min(u, min(v, w));
                vec4 largest = max(u, max(v, w));
                vec4 inside = step(vec4_splat(0.0), smallest) + step(largest, vec4_splat(0.0));
                vec4 t = (u * corners.az + v * corners.bz + w * corners.cz) * frame.shear.z / det;
                // The sign of det * shear.z is the side the ray meets: positive where the corners wind clockwise
                // around it as it looks at them.
                vec4 side = det * (frame.shear.z * kept_side);
                UNROLL
                for(uint lane = 0u; lane < 4u; ++lane)
                {
                    if(inside[lane] > 0.0 && det[lane] != 0.0 && side[lane] >= 0.0 && t[lane] >= t_from &&
                       t[lane] < t_far && t[lane] <= pt_same_place_to(best))
                    {
                        pt_hit hit = pt_make_hit(t[lane], instance, triangle_base + b_pt_geometry_words[block_triangles + block * 4u + lane]);
                        hit.slack = place_slack;
                        // Clear of both places, the distances alone order it.
                        bool is_clear = t[lane] > pt_same_place_to(passed) && t[lane] < pt_same_place_from(best);
                        if(is_clear || (pt_is_hit_before(passed, hit) && pt_is_hit_before(hit, best)))
                        {
                            best = hit;
                            best.barycentrics = vec2(v[lane], w[lane]) / det[lane];
                            found = true;
                        }
                    }
                }
                if(found && stops_shadow)
                {
                    return best;
                }
            }
        }
        if(has_next)
        {
            continue;
        }
        // The next entry, leaving an instance's space where its geometry's entries end.
        bool popped = false;
        LOOP
        while(stack_size > 0u && !popped)
        {
            --stack_size;
            uint entry = stack[stack_size];
            if(entry == PT_LEAVE_INSTANCE)
            {
                in_instance = false;
                frame = world;
                node_base = 0u;
                block_base = 0u;
                continue;
            }
            current = entry;
            popped = true;
        }
        if(!popped)
        {
            break;
        }
    }
    return best;
}

#endif // PT_SCENE_SH_HEADER_GUARD
