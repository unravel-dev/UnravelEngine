#ifndef FOLIAGE_CULL_SH_HEADER_GUARD
#define FOLIAGE_CULL_SH_HEADER_GUARD

/*
 * The per-plant test of the foliage GPU cull (foliage_gpu_cull.h), shared by cs_foliage_cull.eshader (a camera's view
 * or a light's faces) and cs_foliage_occlusion.eshader (a camera's view that tests occlusion, FOLIAGE_CULL_OCCLUSION).
 * Each record goes to the run of its (face, type, level) key at the slot an atomic counter hands out; a run is sized by
 * the CPU for every plant that could reach it, and a slot past its size is dropped (the count still says how many
 * wanted one). foliage_cull_constants.h lays the tables out.
 */

#include "../bgfx_compute.sh"
#include "../common.sh"
#include "foliage_cull_constants.sh"
#include "foliage_plant.sh"

/// The GPU store: 4 uints an element (foliage_gpu_store.h).
BUFFER_RO(s_foliage_store, uint, 0);
/// foliage_cull_chunk a chunk.
BUFFER_RO(s_foliage_chunks, uint, 1);
/// foliage_cull_type_row a type, floats as their bits.
BUFFER_RO(s_foliage_types, uint, 2);
/// foliage_cull_run a key.
BUFFER_RO(s_foliage_runs, uint, 3);
/// A counter a key, then the plants drawn and their triangles; with occlusion the second pass's counters after them,
/// then the plants put aside (foliage_gpu_cull_layout).
BUFFER_RW(s_foliage_counters, uint, 4);
/// The records the draws read as instance data (foliage_gpu_record): the index's low half, the dither, its high half,
/// the packed bend (pack_foliage_interaction_bend).
BUFFER_WO(s_foliage_records, vec4, 5);
#if FOLIAGE_CULL_OCCLUSION
/// The plants the first pass put aside, by index: the second pass's work.
BUFFER_RW(s_foliage_hidden, uint, 6);
/// The farthest-depth pyramid the plants are tested against (hiz_pass with run_params::farthest), read texel by texel.
SAMPLER2D(s_foliage_occlusion, 7);
#endif

/// xyz = the eye, w = the projection's focal length (the larger of |P[0][0]| and |P[1][1]|).
uniform vec4 u_foliage_cull_view;
/// x = density, y = distance scale, z = types, w = chunks.
uniform vec4 u_foliage_cull_params;
/// x = the element the store's plants start at, y = faces, z = 1 for nested faces, w = the shadow level bias.
uniform vec4 u_foliage_cull_store;
/// Nested faces 0 to 3: how far in from a face's sides, in metres, the lighting's edge band reaches. A plant leaves the
/// farther faces only when it lies that far inside a nearer one.
uniform vec4 u_foliage_cull_nesting;
/// The component's space to world.
uniform mat4 u_foliage_cull_world;
/// FOLIAGE_CULL_FACE_PLANES planes a face (xyz the outward normal, w the offset), FOLIAGE_CULL_MAX_FACES faces.
uniform vec4 u_foliage_cull_planes[FOLIAGE_CULL_PLANES];
/// The bodies that bend plants this frame (foliage_interaction): [0] = (the min of the box the stamps reach, the
/// stamps), [1] = (its max, 0).
uniform vec4 u_foliage_cull_interaction[2];
/// The stamps (write_foliage_interaction_stamps), two vectors each: (the bottom of the axis, radius) and (weight, the
/// axis's height, negative for a flat-sided stamp, the run's x and z).
uniform vec4 u_foliage_cull_stamps[FOLIAGE_INTERACTION_STAMP_VECTORS];
#if FOLIAGE_CULL_OCCLUSION
/// x = the counter of the pass's first run, y = its first record, z = the counter of the plants put aside, w = the
/// plants s_foliage_hidden holds.
uniform vec4 u_foliage_cull_pass;
/// x and y = the pyramid's size, z = its mips (0 for none: nothing is hidden).
uniform vec4 u_foliage_cull_occlusion;
/// xyz = the eye the pyramid's depth was drawn from.
uniform vec4 u_foliage_cull_occlusion_eye;
/// The view-projection the pyramid's depth was drawn with, of offsets from u_foliage_cull_occlusion_eye.
uniform mat4 u_foliage_cull_occlusion_view_proj;

/// The counter of the pass's first run.
uint foliage_counter_base()
{
	return uint(u_foliage_cull_pass.x);
}

/// The pass's first record.
uint foliage_record_base()
{
	return uint(u_foliage_cull_pass.y);
}
#else
uint foliage_counter_base()
{
	return 0u;
}

uint foliage_record_base()
{
	return 0u;
}
#endif

/// Field @p _field (FOLIAGE_TYPE_*) of type @p _type's row as a float.
float foliage_type_float(uint _type, uint _field)
{
	return uintBitsToFloat(s_foliage_types[_type * uint(FOLIAGE_TYPE_UINTS) + _field]);
}

/// foliage_lod_table::find_base_lod: the coarsest level whose screen size still holds @p _size.
int foliage_base_lod(uint _type, uint _levels, float _size)
{
	for(int lod = int(_levels) - 1; lod >= 0; --lod)
	{
		if(foliage_type_float(_type, uint(FOLIAGE_TYPE_SCREEN_SIZES) + uint(lod)) >= _size)
		{
			return lod;
		}
	}
	return 0;
}

/// make_foliage_run_key: the run of type @p _type's plants at level @p _lod drawn into face @p _face.
uint foliage_run_key(uint _face, uint _type, uint _lod, uint _types)
{
	return (_face * _types + _type) * uint(FOLIAGE_MAX_LODS) + min(_lod, uint(FOLIAGE_MAX_LODS) - 1u);
}

/// The half width and half height a body reaches into of a plant whose upright ones are @p _half_size, standing with an
/// up axis whose height is @p _upright (get_foliage_interaction_half_size).
vec2 foliage_interaction_half_size(vec2 _half_size, float _upright)
{
	float cosine = clamp(abs(_upright), 0.0, 1.0);
	float sine = sqrt(1.0 - cosine * cosine);
	return vec2(_half_size.x, cosine * _half_size.y + sine * _half_size.x);
}

/// The bend of a plant of type @p _type at @p _scale, its box's centre at @p _centre and its up axis's height
/// @p _upright, packed as its record carries it (get_foliage_plant_bend, get_foliage_interaction_bend,
/// pack_foliage_interaction_bend): the way the pushes of the stamps that reach into the plant add up to, as far as the
/// strongest pushes it; 0 without stamps, for a type bodies do not bend, and outside the stamps' box.
float foliage_cull_bend(uint _type, vec3 _centre, float _scale, float _upright)
{
	uint stamps = uint(u_foliage_cull_interaction[0].w);
	if(stamps == 0u || !(foliage_type_float(_type, uint(FOLIAGE_TYPE_INTERACTION)) > 0.0))
	{
		return 0.0;
	}
	vec2 upright_half = vec2(foliage_type_float(_type, uint(FOLIAGE_TYPE_INTERACTION_HALF_WIDTH)),
	                         foliage_type_float(_type, uint(FOLIAGE_TYPE_INTERACTION_HALF_HEIGHT))) * _scale;
	vec2 half_size = foliage_interaction_half_size(upright_half, _upright);
	float half_width = half_size.x;
	float half_height = half_size.y;
	vec3 reach_box = vec3(half_width, half_height, half_width);
	if(!all(greaterThan(_centre + reach_box, u_foliage_cull_interaction[0].xyz)) ||
	   !all(lessThan(_centre - reach_box, u_foliage_cull_interaction[1].xyz)))
	{
		return 0.0;
	}
	vec2 sum = vec2_splat(0.0);
	float total = 0.0;
	float strongest = 0.0;
	float fade = max(half_width, FOLIAGE_INTERACTION_MIN_RADIUS);
	for(uint i = 0u; i < stamps; ++i)
	{
		vec4 stamp = u_foliage_cull_stamps[i * 2u];
		vec4 shape = u_foliage_cull_stamps[i * 2u + 1u];
		// The capsule's width at the plant's nearest height, as get_foliage_interaction_bend works it out: a flat side
		// reaches its whole radius between its axis's ends and nothing past them.
		bool is_flat = shape.y < 0.0;
		float axis = abs(shape.y);
		float gap = max(max(stamp.y - (_centre.y + half_height), _centre.y - half_height - (stamp.y + axis)), 0.0);
		float width_squared = is_flat ? (gap > 0.0 ? -1.0 : stamp.w * stamp.w) : stamp.w * stamp.w - gap * gap;
		float width = sqrt(max(width_squared, 0.0));
		// The wake reaches past the side; the push fades out across it and the plant's half width short of the full
		// depth.
		float wake = min(width * FOLIAGE_INTERACTION_WAKE, FOLIAGE_INTERACTION_MAX_WAKE);
		float reach = width + wake + half_width;
		// From the nearest place along the run.
		float run_squared = dot(shape.zw, shape.zw);
		float along = run_squared > 1.0e-8 ? clamp(dot(_centre.xz - stamp.xz, shape.zw) / run_squared, 0.0, 1.0) : 0.0;
		vec2 away = _centre.xz - (stamp.xz + shape.zw * along);
		float distance = length(away);
		if(width_squared > 0.0 && distance < reach && distance > 0.0001)
		{
			float push = shape.x * min((reach - distance) / (wake + FOLIAGE_INTERACTION_FULL_DEPTH * fade), 1.0);
			sum += away * (push / distance);
			total += push;
			strongest = max(strongest, push);
		}
	}
	vec2 bend = total > 0.0 ? sum * (strongest / total) : vec2_splat(0.0);
	vec2 steps = floor(clamp(bend, -1.0, 1.0) * float(FOLIAGE_INTERACTION_PACK_STEPS) + 0.5);
	return steps.x + steps.y * float(FOLIAGE_INTERACTION_PACK_ROW);
}

/// Appends the record of plant @p _index with dither @p _param and packed bend @p _bend to the run of @p _key, in this
/// pass's counters and records (u_foliage_cull_pass).
void foliage_emit(uint _key, uint _index, float _param, float _bend)
{
	uint slot;
	atomicFetchAndAdd(s_foliage_counters[foliage_counter_base() + _key], 1u, slot);
	uint run = _key * uint(FOLIAGE_RUN_UINTS);
	if(slot < s_foliage_runs[run + 1u])
	{
		s_foliage_records[foliage_record_base() + s_foliage_runs[run] + slot] =
			vec4(float(_index & 0xFFFFu), _param, float(_index >> 16u), _bend);
	}
}

/// foliage_lod_table::get_thinning_progress, then get_thinning_share: the share of type @p _type's plants kept at
/// screen size @p _size.
float foliage_thinning_share(uint _type, float _size, float _cull_size)
{
	float thinning = foliage_type_float(_type, uint(FOLIAGE_TYPE_THINNING_SCREEN_SIZE));
	if(!(thinning > 0.0) || !(_size < thinning))
	{
		return 1.0;
	}
	float progress = _size > _cull_size ? (thinning - _size) * _cull_size / (_size * (thinning - _cull_size)) : 1.0;
	return 1.0 + (foliage_type_float(_type, uint(FOLIAGE_TYPE_THINNING_KEEP)) - 1.0) * progress;
}

/// get_foliage_thinning_presence: the share of its pixels a plant of rank @p _rank (over the density drawn) keeps
/// where @p _share of the plants are kept.
float foliage_thinning_presence(float _rank, float _share)
{
	if(!(_share > 0.0))
	{
		return 0.0;
	}
	return saturate((_share * (1.0 + FOLIAGE_THINNING_FADE) - _rank) / (_share * FOLIAGE_THINNING_FADE));
}

/// -1 outside face @p _face's planes, 1 wholly inside them, 0 across one (frustum::classify_sphere).
int foliage_classify_sphere(uint _face, vec3 _centre, float _radius)
{
	int result = 1;
	for(uint p = 0u; p < uint(FOLIAGE_CULL_PLANES / FOLIAGE_CULL_MAX_FACES); ++p)
	{
		vec4 plane = u_foliage_cull_planes[_face * uint(FOLIAGE_CULL_PLANES / FOLIAGE_CULL_MAX_FACES) + p];
		float distance = dot(plane.xyz, _centre) + plane.w;
		if(distance >= _radius)
		{
			return -1;
		}
		if(distance >= -_radius)
		{
			result = 0;
		}
	}
	return result;
}

/// How far in from face @p _face's sides the lighting's edge band reaches (u_foliage_cull_nesting).
float foliage_nesting_margin(uint _face)
{
	vec4 margins = u_foliage_cull_nesting;
	return _face == 0u ? margins.x : (_face == 1u ? margins.y : (_face == 2u ? margins.z : margins.w));
}

#if FOLIAGE_CULL_OCCLUSION
/// Whether the sphere at world point @p _centre of @p _radius lies behind the pyramid wherever it shows: the nearest
/// depth of its box's eight corners, seen through u_foliage_cull_occlusion_view_proj (the matrix the pyramid's depth
/// was drawn with, its jitter included), is farther than the farthest depth of the pyramid's texels under the box's
/// screen rectangle, read at the mip where that rectangle spans at most two texels each way. A pixel whose centre lies
/// in the rectangle has its texel among those, with half a texel to spare, which the projection's rounding stays
/// within. A box reaching behind the eye, or wholly off the screen, is not hidden: the pyramid knows nothing of it.
bool foliage_is_occluded(vec3 _centre, float _radius)
{
	// A pyramid without mips: none was built.
	if(u_foliage_cull_occlusion.z < 1.0)
	{
		return false;
	}
	vec3 offset = _centre - u_foliage_cull_occlusion_eye.xyz;
	vec2 low = vec2_splat(1.0e30);
	vec2 high = vec2_splat(-1.0e30);
	float nearest = DEPTH_FAR;
	for(int corner = 0; corner < 8; ++corner)
	{
		vec3 side = vec3(float(corner & 1), float((corner >> 1) & 1), float((corner >> 2) & 1)) * 2.0 - 1.0;
		vec4 clip = mul(u_foliage_cull_occlusion_view_proj, vec4(offset + side * _radius, 1.0));
		if(clip.w <= 0.0)
		{
			return false;
		}
		vec3 ndc = clip.xyz / clip.w;
		low = min(low, ndc.xy);
		high = max(high, ndc.xy);
		nearest = nearerDepth(nearest, ndc.z);
	}
	if(any(greaterThanEqual(low, vec2_splat(1.0))) || any(lessThanEqual(high, vec2_splat(-1.0))))
	{
		return false;
	}
	// The rectangle in texels of mip 0, x right and y down (clipToUv), cut to the screen: what lies past it shows nowhere.
	vec2 size = u_foliage_cull_occlusion.xy;
	vec2 texel_low = clamp(vec2(low.x * 0.5 + 0.5, 0.5 - high.y * 0.5) * size, vec2_splat(0.0), size);
	vec2 texel_high = clamp(vec2(high.x * 0.5 + 0.5, 0.5 - low.y * 0.5) * size, vec2_splat(0.0), size);
	vec2 extent = texel_high - texel_low;
	float largest = max(max(extent.x, extent.y), 1.0);
	int mip = int(ceil(log2(largest)));
	// log2 can round down just past a power of two.
	mip += largest > float(1 << mip) ? 1 : 0;
	mip = clamp(mip, 0, int(u_foliage_cull_occlusion.z) - 1);
	// Mips halve and round down, and a mip's last texel also covers the odd texel past its parents (cs_hiz_downsample).
	ivec2 last_texel = max(ivec2(size) >> mip, ivec2(1, 1)) - ivec2(1, 1);
	float to_mip = 1.0 / float(1 << mip);
	ivec2 first = min(ivec2(texel_low * to_mip), last_texel);
	ivec2 last = min(ivec2(texel_high * to_mip), last_texel);
	float farthest = fartherDepth(fartherDepth(texelFetch(s_foliage_occlusion, first, mip).x,
	                                           texelFetch(s_foliage_occlusion, ivec2(last.x, first.y), mip).x),
	                              fartherDepth(texelFetch(s_foliage_occlusion, ivec2(first.x, last.y), mip).x,
	                                           texelFetch(s_foliage_occlusion, last, mip).x));
	return isDepthNearer(farthest, nearest);
}

/// Puts plant @p _index aside for the second pass.
void foliage_put_aside(uint _index)
{
	uint slot;
	atomicFetchAndAdd(s_foliage_counters[uint(u_foliage_cull_pass.z)], 1u, slot);
	if(slot < uint(u_foliage_cull_pass.w))
	{
		s_foliage_hidden[slot] = _index;
	}
}
#endif

/// Tests plant @p _index of the store and appends its records: what every pass does with one plant. @p _faces is the
/// mask of the faces its chunk reaches (shadows).
void foliage_cull_plant(uint _index, uint _faces)
{
	uint word = foliage_plant_first_word(uint(u_foliage_cull_store.x), _index);
	uint w0 = s_foliage_store[word];
	uint w1 = s_foliage_store[word + 1u];
	uint w2 = s_foliage_store[word + 2u];
	uint w3 = s_foliage_store[word + 3u];
	uint w4 = s_foliage_store[word + 4u];
	uint w5 = s_foliage_store[word + 5u];

	uint type = foliage_plant_type(w5);
	uint types = uint(u_foliage_cull_params.z);
	if(type >= types)
	{
		return;
	}
	uint flags_and_levels = s_foliage_types[type * uint(FOLIAGE_TYPE_UINTS) + uint(FOLIAGE_TYPE_FLAGS_AND_LEVELS)];
	if((flags_and_levels & uint(FOLIAGE_CULL_TYPE_DRAWN)) == 0u)
	{
		return;
	}
	float density = u_foliage_cull_params.x;
	if(density < 1.0 && foliage_thinning_rank(w3) >= density)
	{
		return;
	}

	uint cell_word = foliage_cell_first_word(w4);
	vec3 box_min = uintBitsToFloat(uvec3(s_foliage_store[cell_word], s_foliage_store[cell_word + 1u], s_foliage_store[cell_word + 2u]));
	vec3 box_size = uintBitsToFloat(uvec3(s_foliage_store[cell_word + 4u], s_foliage_store[cell_word + 5u], s_foliage_store[cell_word + 6u]));
	vec3 local_position = foliage_plant_position(box_min, box_size, w0, w1);
	float scale = foliage_plant_scale(w2);
	vec3 up = foliage_plant_up(w2);
	// The sphere's centre rises along the plant's up axis; its offset off that axis widens its radius instead.
	vec3 centre_local = local_position + up * (foliage_type_float(type, uint(FOLIAGE_TYPE_CENTRE_HEIGHT)) * scale);
	vec3 centre = mul(u_foliage_cull_world, vec4(centre_local, 1.0)).xyz;
	vec3 to_centre = centre - u_foliage_cull_view.xyz;
	float distance_squared = dot(to_centre, to_centre);
	if(distance_squared > foliage_type_float(type, uint(FOLIAGE_TYPE_MAX_DISTANCE_SQUARED)))
	{
		return;
	}
	// get_foliage_screen_size, times the component's distance scale, in the CPU's order.
	float plant_radius = foliage_type_float(type, uint(FOLIAGE_TYPE_RADIUS)) * scale;
	float size = u_foliage_cull_view.w * plant_radius / sqrt(max(distance_squared, 0.0001)) * u_foliage_cull_params.y;
	float cull_size = foliage_type_float(type, uint(FOLIAGE_TYPE_CULL_SCREEN_SIZE));
	float fade_width = foliage_type_float(type, uint(FOLIAGE_TYPE_FADE_WIDTH));
	uint levels = (flags_and_levels >> 8u) & 0xFFu;
	float radius = foliage_type_float(type, uint(FOLIAGE_TYPE_CULL_RADIUS)) * scale;
	// As the type thins out with distance, the share of its pixels the plant keeps (get_foliage_plant_thinning), and the
	// sphere a kept plant drawn wider fills (foliage_lod_table::get_thinning_widening).
	float share = foliage_thinning_share(type, size, cull_size);
	float presence = share < 1.0 ? foliage_thinning_presence(foliage_thinning_rank(w3) / density, share) : 1.0;
	radius *= inversesqrt(max(share, 0.0001));
	// A World Position Offset moves the vertices in metres, whatever the plant's scale.
	radius += foliage_type_float(type, uint(FOLIAGE_TYPE_OFFSET_MARGIN));

#if FOLIAGE_CULL_SHADOW
	bool casts = (flags_and_levels & uint(FOLIAGE_CULL_TYPE_CASTS_SHADOWS)) != 0u;
	if(!casts || distance_squared > foliage_type_float(type, uint(FOLIAGE_TYPE_SHADOW_DISTANCE_SQUARED)))
	{
		return;
	}
	// foliage_lod_table::choose_single, then the faces' bias; a plant thinning leaves mostly out casts none.
	if(!(size >= cull_size * (1.0 + fade_width * 0.5)) || levels == 0u || presence < FOLIAGE_SHADOW_MIN_PRESENCE)
	{
		return;
	}
	uint lod = min(uint(foliage_base_lod(type, levels, size)) + uint(u_foliage_cull_store.w), levels - 1u);
	// Worked out once a plant that casts, for every face it reaches.
	float bend = foliage_cull_bend(type, centre, scale, up.y);
	uint faces = uint(u_foliage_cull_store.y);
	bool nested = u_foliage_cull_store.z > 0.5;
	for(uint f = 0u; f < faces; ++f)
	{
		if((_faces & (1u << f)) == 0u)
		{
			continue;
		}
		int query = foliage_classify_sphere(f, centre, radius);
		if(query < 0)
		{
			continue;
		}
		foliage_emit(foliage_run_key(f, type, lod, types), _index, 0.0, bend);
		if(nested && query > 0 && foliage_classify_sphere(f, centre, radius + foliage_nesting_margin(f)) > 0)
		{
			break;
		}
	}
#else
	// foliage_lod_table::choose: no level below the cull size, none for a plant thinning leaves out.
	if(!(size >= cull_size) || levels == 0u || !(presence > 0.0))
	{
		return;
	}
	if(foliage_classify_sphere(0u, centre, radius) < 0)
	{
		return;
	}
#if FOLIAGE_CULL_OCCLUSION
	if(foliage_is_occluded(centre, radius))
	{
#if !FOLIAGE_CULL_REVEALED
		foliage_put_aside(_index);
#endif
		return;
	}
#endif
	// Worked out once a plant drawn, for every record it gets.
	float bend = foliage_cull_bend(type, centre, scale, up.y);
	int base = foliage_base_lod(type, levels, size);
	// Dithered out over the fade width above the cull size: 1 at its top, 0 at the cull size; and as thinning leaves
	// the plant out.
	float cull_band = cull_size * fade_width;
	float fade = cull_band > 0.0 ? min((size - cull_size) / cull_band, 1.0) : 1.0;
	float dither = min(fade, presence);
	if(dither < 1.0)
	{
		foliage_emit(foliage_run_key(0u, type, uint(base), types), _index, max(dither, FOLIAGE_MIN_FADE), bend);
		return;
	}
	// Within half the fade width either side of a boundary between levels, the finer level dithers into the coarser.
	float half_width = fade_width * 0.5;
	int last = min(base + 1, int(levels) - 1);
	for(int j = max(base, 1); j <= last; ++j)
	{
		float boundary = foliage_type_float(type, uint(FOLIAGE_TYPE_SCREEN_SIZES) + uint(j));
		float low = boundary * (1.0 - half_width);
		float high = boundary * (1.0 + half_width);
		if(high > low && size > low && size < high)
		{
			float finer = (size - low) / (high - low);
			foliage_emit(foliage_run_key(0u, type, uint(j - 1), types), _index, max(finer, FOLIAGE_MIN_FADE), bend);
			foliage_emit(foliage_run_key(0u, type, uint(j), types), _index, -max(1.0 - finer, FOLIAGE_MIN_FADE), bend);
			return;
		}
	}
	foliage_emit(foliage_run_key(0u, type, uint(base), types), _index, 0.0, bend);
#endif
}

/// Thread @p _local of group @p _group: a group a chunk of one cell, a thread a plant of it.
void foliage_cull_chunk(uint _group, uint _local)
{
	if(_group >= uint(u_foliage_cull_params.w))
	{
		return;
	}
	uint first = s_foliage_chunks[_group * uint(FOLIAGE_CHUNK_UINTS)];
	uint plants = s_foliage_chunks[_group * uint(FOLIAGE_CHUNK_UINTS) + 1u];
	if(_local >= plants)
	{
		return;
	}
	foliage_cull_plant(first + _local, s_foliage_chunks[_group * uint(FOLIAGE_CHUNK_UINTS) + 2u]);
}

#endif // FOLIAGE_CULL_SH_HEADER_GUARD
