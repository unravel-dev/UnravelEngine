#ifndef FOLIAGE_WIND_SH_HEADER_GUARD
#define FOLIAGE_WIND_SH_HEADER_GUARD

/*
 * The wind's push on a plant's vertex (the scene's wind: scene_wind in rendering/wind.h; its uniforms:
 * foliage_wind_field), the same in every pass that draws foliage: the G-buffer and shadow FOLIAGE variants at this
 * frame's clock, the velocity one at this and the frame before's, so the velocity pass's EQUAL depth test holds and the
 * plants' motion reaches the velocity buffer.
 *
 * A plant leans downwind by its type's bend times the wind's strength times its height share squared (the vertex swings
 * about the plant's base and keeps its distance from it), and sways about that lean: the strength rises in gusts that
 * roll across the ground with the wind, and each plant swings at its own phase, taller plants slower. Blades and leaves
 * flutter faster and smaller. The push fades out over the last fifth of the type's wind distance from the camera.
 *
 * A type's Wind Stiffness holds the lower share of the plant upright: the part above leans as a shorter plant would.
 * Its Branch Sway moves branches and leaf clusters on their own, faster than the plant, the more the farther they hang
 * out from the trunk's side: each by its direction from the trunk against a direction that turns with the clock, so
 * neighbours move alike, the branches around the plant move in turn, and the motion has no seam.
 *
 * Bodies lay a plant over away from them (its record's bend, foliage_interaction), by its type's Interaction, as far as
 * its lean would take it, wind or none, as far as its meshes are drawn: an impostor stands upright.
 *
 * The clock wraps at WIND_CLOCK_PERIOD seconds and every rate is a whole number of turns over it; the gusts' travel
 * wraps at WIND_GUST_PERIOD gust sizes and their noise repeats over as many. So neither wrap shows.
 */

/// The wind (foliage_wind_field): [0] = (direction x, direction z, strength (speed / 10 m/s), clock),
/// [1] = (gust strength, 1 / gust size in metres, turbulence, the frame before's clock),
/// [2] = (the gusts' travel in gust sizes, the frame before's), [3] = (the camera's world position, 0).
uniform vec4 u_wind_field[4];
/// The drawn type's answer to the wind (foliage_type_draw::wind): (bend, flutter, wind distance in metres, how it moves
/// in its shadows: 0 still, 1 swaying in the wind, 2 animated by its material).
uniform vec4 u_foliage_wind;
/// The drawn type's mesh as drawn up close (foliage_type_draw::shape, its full-detail box): (its lowest y, 1 / its
/// height, its height, the y of its centre, where the cull measures the plant from).
uniform vec4 u_foliage_shape;
/// The drawn type's sway beyond its lean: [0] = (its Wind Stiffness, its Branch Sway, its Interaction, 0)
/// (foliage_type_draw::sway),
/// [1] = (the x and z of its trunk's axis in the mesh's root space, the trunk's radius, 1 / how far past it the mesh
/// reaches, above 0 whenever its Branch Sway is) (foliage_type_draw::branches).
uniform vec4 u_foliage_sway[2];

/// How far a branch swings at a Branch Sway and a wind strength of 1, as a share of its length out from the trunk
/// (FOLIAGE_BRANCH_SWING in foliage_renderer.h).
#define FOLIAGE_BRANCH_SWING 0.12
/// How far a plant lays over at a bend of 1 and an Interaction of 1, as a share of its height (FOLIAGE_INTERACTION_BEND
/// in foliage_interaction.h).
#define FOLIAGE_INTERACTION_BEND 0.8

/// Seconds the clock wraps at (WIND_CLOCK_PERIOD) and gust sizes the gusts' travel wraps at (WIND_GUST_PERIOD).
#define FOLIAGE_WIND_CLOCK_PERIOD 60.0
#define FOLIAGE_WIND_GUST_PERIOD 256.0

/// A hash of @p _p in [0, 1).
float foliage_wind_hash(vec2 _p)
{
	vec3 p = fract(vec3(_p.xyx) * 0.1031);
	p += dot(p, p.yzx + 33.33);
	return fract((p.x + p.y) * p.z);
}

/// Smooth value noise in [0, 1) at @p _p on a lattice of 1, repeating every FOLIAGE_WIND_GUST_PERIOD.
float foliage_wind_noise(vec2 _p)
{
	vec2 corner = floor(_p);
	vec2 f = _p - corner;
	vec2 s = f * f * (3.0 - 2.0 * f);
	vec2 c0 = mod(corner, FOLIAGE_WIND_GUST_PERIOD);
	vec2 c1 = mod(corner + 1.0, FOLIAGE_WIND_GUST_PERIOD);
	float a = foliage_wind_hash(c0);
	float b = foliage_wind_hash(vec2(c1.x, c0.y));
	float c = foliage_wind_hash(vec2(c0.x, c1.y));
	float d = foliage_wind_hash(c1);
	return mix(mix(a, b, s.x), mix(c, d, s.x), s.y);
}

/// @p _rate (radians a second) rounded to a whole number of turns over the clock's period, at least one.
float foliage_wind_rate(float _rate)
{
	float turn = 6.2831853 / FOLIAGE_WIND_CLOCK_PERIOD;
	return max(floor(_rate / turn + 0.5), 1.0) * turn;
}

/**
 * The push of the wind at clock @p _clock, its gusts rolled @p _gusts, on a vertex at @p _position of a plant standing
 * at @p _base along unit @p _up, @p _height metres tall, the vertex at @p _share of the mesh's height and at @p _across
 * across it (its x and z in the mesh's root space), the plant bent by bodies as @p _bend says (world x and z, at most
 * 1 long); @p _world_base is
 * the base in world space (the gusts and the sways are laid out in the world, not around the view). All positions but
 * @p _world_base are offsets from the same origin.
 */
vec3 foliage_wind_offset(vec3 _base,
                         vec3 _world_base,
                         vec3 _up,
                         float _height,
                         vec3 _position,
                         float _share,
                         vec2 _across,
                         vec2 _bend,
                         float _clock,
                         vec2 _gusts)
{
	vec4 field = u_wind_field[0];
	vec4 gusts = u_wind_field[1];
	vec4 response = u_foliage_wind;
	float distance = length(_world_base - u_wind_field[3].xyz);
	float fade = clamp((response.z - distance) / max(response.z * 0.2, 0.001), 0.0, 1.0);
	// A vertex above the full-detail level's top (a card a coarser level grew) sways as the top does, so the plant moves
	// alike at every level and within the margin its cull sphere grows by (get_foliage_sway_margin).
	float share = clamp(_share, 0.0, 1.0);
	bool is_bent = dot(_bend, _bend) > 0.0;
	if(share <= 0.0 || (fade <= 0.0 && !is_bent))
	{
		return vec3_splat(0.0);
	}
	vec3 down_wind = vec3(field.x, 0.0, field.y);
	// Gusts roll across the ground with the wind: noise over the base, moved downwind by the gusts' travel.
	float gust = foliage_wind_noise(_world_base.xz * gusts.y - _gusts) * 2.0 - 1.0;
	float wind = field.z * max(1.0 + gusts.x * gust, 0.0);
	// Each plant sways about its lean at its own phase, taller ones slower, as a stalk's sway slows with its length.
	float seed = foliage_wind_hash(_world_base.xz);
	float sway_rate = foliage_wind_rate((5.0 + 2.0 * seed) / sqrt(max(_height, 0.3)));
	float sway = 0.75 + 0.25 * sin(_clock * sway_rate + seed * 6.2831853);
	vec3 lever = _position - _base;
	float reach = length(lever);
	// The lean grows from the stiff share of the plant up, as a plant as tall as the part above it would lean.
	float stiffness = u_foliage_sway[0].x;
	float lean = saturate((share - stiffness) / max(1.0 - stiffness, 0.05));
	vec3 push = down_wind * (response.x * wind * sway * lean * lean * (1.0 - stiffness) * reach);
	// Blades and leaves flutter across the wind and up and down, faster and smaller, more toward their tips.
	float flutter_rate = foliage_wind_rate(20.0 + 10.0 * seed);
	float flutter_phase = _clock * flutter_rate + dot(lever, vec3(3.1, 2.3, 2.7));
	float flutter = sin(flutter_phase) * response.y * gusts.z * wind * share * 0.04 * reach;
	push += (vec3(-field.y, 0.0, field.x) + _up * 0.5) * flutter;
	// The vertex swings about the base: it keeps its distance, so the plant bends instead of stretching. Bodies lay it
	// over as its lean would, wind or none.
	vec3 moved = lever + push * fade;
	moved += vec3(_bend.x, 0.0, _bend.y) * (u_foliage_sway[0].z * FOLIAGE_INTERACTION_BEND * lean * lean * (1.0 - stiffness) * reach);
	vec3 offset = moved * (reach / max(length(moved), 0.0001)) - lever;
	// Branches and leaf clusters sway on their own, with the wind and up and down, by as much more as they reach out
	// from the trunk's side: each by its direction from the trunk against a direction that turns with the clock (half a
	// turn later at the top, and at each plant's own phase), so neighbours move alike and the motion has no seam. They
	// swing about the trunk, not the base, so they bob up and down as they sway.
	float branch_sway = u_foliage_sway[0].y;
	if(branch_sway > 0.0)
	{
		vec4 trunk = u_foliage_sway[1];
		vec2 out_from_trunk = _across - trunk.xy;
		float distance_out = length(out_from_trunk);
		vec2 direction = out_from_trunk / max(distance_out, 0.0001);
		// The branch's length out from the trunk, at most the type's span, in metres at the plant's scale.
		float span = trunk.w > 0.0 ? 1.0 / trunk.w : 0.0;
		float branch_length = min(max(distance_out - trunk.z, 0.0), span) * _height * u_foliage_shape.y;
		float branch_rate = foliage_wind_rate((8.0 + 4.0 * seed) / sqrt(max(_height, 0.3)));
		float turn = _clock * branch_rate + share * 3.1415927 + seed * 6.2831853;
		float bob = dot(direction, vec2(cos(turn), sin(turn)));
		// The foot of the plant stays planted: the sway grows in over its lowest quarter.
		float branch = branch_sway * wind * saturate(share * 4.0) * FOLIAGE_BRANCH_SWING * branch_length;
		offset += (down_wind * (0.5 + 0.5 * bob) + _up * (0.5 * bob)) * (branch * fade);
	}
	return offset;
}

/// Whether the drawn type sways in the wind: it bends, its branches sway, or it flutters and the wind is turbulent.
bool foliage_wind_moves()
{
	return u_wind_field[0].z > 0.0 &&
	       (u_foliage_wind.x > 0.0 || u_foliage_sway[0].y > 0.0 || u_foliage_wind.y * u_wind_field[1].z > 0.0);
}

/// Whether a plant at @p _world_base moves in a shadow (foliage_shadow_band): its type is small enough to move in its
/// shadow (u_foliage_wind.w, apply_foliage_wind) and it stands within @p _shadow_distance of the camera, where its
/// material animates it, and the wind sways it as far as its type's wind distance.
bool foliage_wind_sways_in_shadow(vec3 _world_base, float _shadow_distance)
{
	float reach = -1.0;
	if(u_foliage_wind.w > 1.5)
	{
		reach = _shadow_distance;
	}
	else if(u_foliage_wind.w > 0.5 && foliage_wind_moves())
	{
		reach = min(_shadow_distance, u_foliage_wind.z);
	}
	return length(_world_base - u_wind_field[3].xyz) < reach;
}

#endif // FOLIAGE_WIND_SH_HEADER_GUARD
