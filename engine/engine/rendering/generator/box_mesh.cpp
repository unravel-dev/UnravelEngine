#include "box_mesh.hpp"

using namespace generator;

using namespace generator::detail;

box_face_t::box_face_t(const gml::dvec2& size, const gml::ivec2& segments, double delta)
    : translate_mesh_{{size, segments}, {0.0, 0.0, delta}}
{
}

// Half a turn flips both coordinates. The face at -delta, which flip_mesh_t leaves showing its image mirrored,
// flips only v: a flip of u unmirrors it and half a turn flips u back.
box_faces_t::box_faces_t(const gml::dvec2& size, const gml::ivec2& segments, double delta, bool turn_front)
    : merge_mesh_{{{size, segments, delta}, turn_front, turn_front}, {{{size, segments, -delta}}, false, true}}
{
}

// The side faces read upright from outside only turned half a turn.
box_flat_faces_t::box_flat_faces_t(const gml::dvec3& size, const gml::ivec3& segments, double outset)
    : merge_mesh_{
          {{{size[1], size[2]}, {segments[1], segments[2]}, size[0] + outset, true}, axis_t::Z, axis_t::X, axis_t::Y},
          {{{size[0], size[2]}, {segments[0], segments[2]}, size[1] + outset, true}, axis_t::X, axis_t::Z, axis_t::Y},
          {{size[0], size[1]}, {segments[0], segments[1]}, size[2] + outset, false}}
{
}

box_mesh_t::box_mesh_t(const gml::dvec3& size, const gml::ivec3& segments) noexcept : faces_{size, segments, 0.0}
{
}
