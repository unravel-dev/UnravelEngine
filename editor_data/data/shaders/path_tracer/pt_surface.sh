#ifndef PT_SURFACE_SH_HEADER_GUARD
#define PT_SURFACE_SH_HEADER_GUARD

/*
 * The surface at a hit, as the G-buffer's vertex shader would have handed it to a material (vs_deferred_geom.sh):
 * each corner's normal, tangent and bitangent turned into world space and normalized, then the three weighted by the
 * hit's barycentric weights, as the rasterizer interpolates them. Needs pt_scene.sh and pt_common.sh.
 */

struct pt_surface
{
    vec3 position;
    /// The normal of the triangle's winding in its mesh's space, carried into world space as normals are, unit: the
    /// side its front faces look out of, a mirroring placement's included.
    vec3 geometric_normal;
    /// Interpolated, not normalized: the material's main normalizes them, as it does its varyings.
    vec3 normal;
    vec3 tangent;
    vec3 bitangent;
    vec2 uv0;
    vec2 uv1;
    vec4 color;
};

/// The words of vertex @p vertex.
uint pt_vertex_word(uint vertex_index, uint word)
{
    return b_pt_geometry_words[pt_header(PT_HEADER_VERTICES) + vertex_index * PT_VERTEX_WORDS + word];
}

/// The position of vertex @p vertex_index, in its mesh's space.
vec3 pt_vertex_position(uint vertex_index)
{
    return PT_LOAD_WORDS3(b_pt_geometry_words, pt_header(PT_HEADER_VERTICES) + vertex_index * PT_VERTEX_WORDS);
}

/// The three vertices of triangle @p triangle of the geometry whose first vertex is @p first_vertex.
uvec3 pt_triangle_vertices(uint triangle_index, uint first_vertex)
{
    uint base = pt_header(PT_HEADER_INDICES) + triangle_index * 3u;
    return uvec3(b_pt_geometry_words[base], b_pt_geometry_words[base + 1u], b_pt_geometry_words[base + 2u]) + uvec3(first_vertex, first_vertex, first_vertex);
}

pt_surface pt_get_surface(uint instance, uint triangle_index, vec2 barycentrics)
{
    uvec4 geometry = pt_geometry_record(pt_instance_record(instance).x);
    uvec3 corner = pt_triangle_vertices(triangle_index, geometry.z);
    vec3 weight = vec3(1.0 - barycentrics.x - barycentrics.y, barycentrics.x, barycentrics.y);
    vec4 o0 = pt_instance_row(instance, 0u);
    vec4 o1 = pt_instance_row(instance, 1u);
    vec4 o2 = pt_instance_row(instance, 2u);
    vec4 w0 = pt_instance_row(instance, 3u);
    vec4 w1 = pt_instance_row(instance, 4u);
    vec4 w2 = pt_instance_row(instance, 5u);
    vec3 q0 = pt_vertex_position(corner.x);
    vec3 q1 = pt_vertex_position(corner.y);
    vec3 q2 = pt_vertex_position(corner.z);
    pt_surface surface;
    surface.position = pt_transform_point(o0, o1, o2, q0 * weight.x + q1 * weight.y + q2 * weight.z);
    vec3 object_winding = cross(q1 - q0, q2 - q0);
    vec3 winding = w0.xyz * object_winding.x + w1.xyz * object_winding.y + w2.xyz * object_winding.z;
    float winding_length = length(winding);
    surface.geometric_normal = winding_length > 0.0 ? winding / winding_length : vec3(0.0, 0.0, 1.0);
    surface.normal = vec3_splat(0.0);
    surface.tangent = vec3_splat(0.0);
    surface.bitangent = vec3_splat(0.0);
    surface.uv0 = vec2_splat(0.0);
    surface.uv1 = vec2_splat(0.0);
    surface.color = vec4_splat(0.0);
    UNROLL
    for(uint i = 0u; i < 3u; ++i)
    {
        uint vertex_index = i == 0u ? corner.x : (i == 1u ? corner.y : corner.z);
        float share = i == 0u ? weight.x : (i == 1u ? weight.y : weight.z);
        // The normal by the inverse transpose (the world-to-object rows' columns), tangents by the matrix itself.
        vec3 n = pt_decode_octahedral(pt_vertex_word(vertex_index, 3u));
        vec3 t = pt_decode_octahedral(pt_vertex_word(vertex_index, 4u));
        vec3 b = pt_decode_octahedral(pt_vertex_word(vertex_index, 5u));
        surface.normal += normalize(w0.xyz * n.x + w1.xyz * n.y + w2.xyz * n.z) * share;
        surface.tangent += normalize(pt_transform_vector(o0, o1, o2, t)) * share;
        surface.bitangent += normalize(pt_transform_vector(o0, o1, o2, b)) * share;
        surface.uv0 += vec2(uintBitsToFloat(pt_vertex_word(vertex_index, 6u)), uintBitsToFloat(pt_vertex_word(vertex_index, 7u))) * share;
        surface.uv1 += vec2(uintBitsToFloat(pt_vertex_word(vertex_index, 8u)), uintBitsToFloat(pt_vertex_word(vertex_index, 9u))) * share;
        surface.color += mg_unpack_color(pt_vertex_word(vertex_index, 10u)) * share;
    }
    return surface;
}

#endif // PT_SURFACE_SH_HEADER_GUARD
