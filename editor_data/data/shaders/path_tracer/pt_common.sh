#ifndef PT_COMMON_SH_HEADER_GUARD
#define PT_COMMON_SH_HEADER_GUARD

/*
 * What the path tracer's kernels share (editor/editor/rendering/path_tracer/path_tracer.h): the paths' state, their
 * hits, the queues that order them, the sums of each pixel, the frame's uniforms and the random numbers.
 *
 * A sample of the image is traced in waves of paths, one per pixel from the wave's first pixel on, bounce by bounce. A
 * bounce traces the rays of the paths in its queue (cs_pt_trace), sorts their hits by material slot (cs_pt_sort, then
 * cs_pt_hit_records, which writes each hit's record at its place, the misses last), lets each material draw the range
 * of its own hits (path_tracer_materials), and shades the sorted hits (cs_pt_shade), which queues the paths that go on
 * and the shadow rays they cast. Shadow rays take rounds of their own (cs_pt_trace's shadow variant): one that meets
 * a surface whose material decides whether it stops it (PT_INSTANCE_SHADOW_DECIDED in pt_scene.sh) is sorted and drawn
 * like a hit, and the next round (cs_pt_trace's shadow_resolve variant) traces it on from there when the surface lets
 * it through.
 *
 * Every per-path buffer is of words (uint), floats as their bits, laid out by word: word w of path p is at
 * w * PT_PATH_STRIDE + p, so a group's threads read and write neighbouring words.
 *   paths    PT_PATH_WORDS words a path (PT_PATH_*)
 *   hits     PT_HIT_WORDS words a path (PT_HIT_*)
 *   queues   PT_QUEUES lists of paths, PT_PATH_STRIDE words each (PT_QUEUE_*)
 *   control  each queue's length, then each bucket's count while hits are counted, then its next place while they are
 *            sorted (PT_CONTROL_*): a bucket is a material slot, or the misses (PT_MISS_BUCKET)
 *   args     the indirect dispatches (PT_ARGS_*)
 *   sums     PT_SUM_WORDS words a pixel, one pixel after another: the light of every sample summed, the samples, the
 *            paths traced for it, samples left out (a NaN) included, which number the next path's sample (pt_sampler),
 *            the samples whose camera ray escaped (the lit image's sky shows for those), and the squares of the
 *            samples' luminance summed, from which cs_pt_adapt measures the pixel's noise
 *   active   the pixels the waves trace (PT_ACTIVE_*): how many, then the pixels; cs_pt_adapt lists them, and the
 *            waves of a pass take them from their first place on (pt_wave_pixels), PT_WAVE_SAMPLES paths each
 */

#include "material_graph/mg_path_hit.sh"

#define PT_PATH_ORIGIN 0u
#define PT_PATH_DIRECTION 3u
#define PT_PATH_THROUGHPUT 6u
#define PT_PATH_LIGHT 9u
#define PT_PATH_PIXEL 12u
#define PT_PATH_SAMPLE 13u
/// What the path's ray is (PT_RAY_*).
#define PT_PATH_RAY 14u
/// The shadow ray the path casts at its bounce: its start, its direction, the stretch of it left to trace, and the
/// light it brings where nothing stops it.
#define PT_PATH_SHADOW_ORIGIN 15u
#define PT_PATH_SHADOW_DIRECTION 18u
#define PT_PATH_SHADOW_NEAR 21u
#define PT_PATH_SHADOW_FAR 22u
#define PT_PATH_SHADOW_LIGHT 23u
/// The shadow round whose random numbers (PT_DIMENSION_SHADOW_DITHER, PT_DIMENSION_SHADOW_PASS) decide the surface the
/// shadow ray waits at: the round that found it, or for the other sheet of a place it passed (pt_scene.sh's
/// pt_is_same_place) the round that decided the first sheet.
#define PT_PATH_SHADOW_ROUND 26u
/// The density the BxDF drew the path's direction with at the surface it last scattered off (cs_pt_shade.eshader's
/// pt_scatter_density); 0 for a camera ray, which no light sample shares.
#define PT_PATH_SCATTER_DENSITY 27u
/// 1 where the shadow ray meets and passes surfaces as paths do (pt_scene.sh's pt_trace and pt_mean_passed): the sky's
/// (cs_pt_shade.eshader's pt_sample_sky), so its light and the scattered rays that escape to the sky add up; 0 for a
/// light's.
#define PT_PATH_SHADOW_AS_PATH 28u
#define PT_PATH_WORDS 29u

/// The camera's ray, through surfaces that left it out only.
#define PT_RAY_CAMERA 0u
/// The camera's ray, through a see-through surface: where it escapes it gathers the sky as a scattered ray does, since
/// the lit image's sky there holds the raster's surface too.
#define PT_RAY_PASSED 1u
/// A ray a surface scattered.
#define PT_RAY_SCATTERED 2u
/// The camera's ray escaped: the sample is the lit image's pixel (fs_pt_compose).
#define PT_RAY_BACKGROUND 3u

/// A hit: the instance (PT_INVALID for none), the triangle, and the weights of the triangle's second and third corner.
#define PT_HIT_INSTANCE 0u
#define PT_HIT_TRIANGLE 1u
#define PT_HIT_BARYCENTRICS 2u
#define PT_HIT_WORDS 4u
/// No instance: a ray that hit nothing.
#define PT_INVALID 0xffffffffu

/// The queues: the paths a bounce traces (alternating), the path at each place of the sorted order, the shadow rays a
/// bounce casts, and the shadow rays a round stopped at a surface whose material decides (alternating).
#define PT_QUEUE_PATHS_A 0u
#define PT_QUEUE_PATHS_B 1u
#define PT_QUEUE_SORTED 2u
#define PT_QUEUE_SHADOWS 3u
#define PT_QUEUE_PENDING_A 4u
#define PT_QUEUE_PENDING_B 5u
#define PT_QUEUES 6u
/// A kernel's output queue when it queues nothing: after the last bounce, and in a bounce's last shadow round.
#define PT_NO_QUEUE PT_QUEUES

/// Control words: the queues' lengths, then the buckets' counts, then their next places.
#define PT_CONTROL_BUCKETS PT_QUEUES
#define PT_CONTROL_CURSORS (PT_CONTROL_BUCKETS + PT_BUCKET_CAPACITY)

/// The indirect dispatches: over a queue of rays, over the places of the sorted order, over a queue of shadow rays.
#define PT_ARGS_RAYS 0u
#define PT_ARGS_SORTED 1u
#define PT_ARGS_SHADOWS 2u

#define PT_SUM_LIGHT 0u
#define PT_SUM_SAMPLES 3u
#define PT_SUM_PATHS 4u
#define PT_SUM_BACKGROUND 5u
#define PT_SUM_SQUARES 6u
#define PT_SUM_WORDS 7u

/// The active pixels' words: how many there are, then the pixels.
#define PT_ACTIVE_COUNT 0u
#define PT_ACTIVE_LIST 1u

/// Threads of a kernel's group.
#define PT_GROUP_SIZE 64

/// The stages the kernels bind their buffers at (pt_*_stage in path_tracer.cpp): the scene's take 0 to 3
/// (pt_scene.sh) and the hit records MG_PATH_HIT_STAGE.
#define PT_PATHS_STAGE 4
#define PT_HITS_STAGE 5
#define PT_SUMS_STAGE 6
#define PT_ACTIVE_STAGE 7
#define PT_QUEUES_STAGE 13
#define PT_CONTROL_STAGE 14
#define PT_ARGS_STAGE 15
/// The stages the kernels that read the hits' surfaces sample them at (pt_hit_*_stage in path_tracer.cpp): the
/// G-buffer's colour, normal and emissive targets as the materials wrote them.
#define PT_HIT_COLOR_STAGE 8
#define PT_HIT_NORMAL_STAGE 9
#define PT_HIT_EMISSIVE_STAGE 10

/// x, y: the image's size in pixels; z: the wave's first place in the active pixels; w: the paths the wave has room
/// for.
uniform vec4 u_pt_frame;
/// x: the bounce the kernel runs for, 0 for the camera's rays; y: the step, 0 for the paths' rays and 1 + the round
/// for shadow rays (the round whose hits a kernel resolves or records); z: the buckets, the material slots and the
/// misses; w: the paths the wave traces of each of its pixels.
uniform vec4 u_pt_bounce;
/// x: the paths' stride; y: the queue the kernel reads; z: the queue it writes (PT_NO_QUEUE for none); w: the buckets
/// the control buffer has room for.
uniform vec4 u_pt_layout;

#define PT_IMAGE_WIDTH uint(u_pt_frame.x)
#define PT_IMAGE_HEIGHT uint(u_pt_frame.y)
#define PT_WAVE_FIRST uint(u_pt_frame.z)
#define PT_WAVE_PATHS uint(u_pt_frame.w)
#define PT_BOUNCE uint(u_pt_bounce.x)
#define PT_SHADOW_STEP uint(u_pt_bounce.y)
#define PT_BUCKETS uint(u_pt_bounce.z)
#define PT_WAVE_SAMPLES uint(u_pt_bounce.w)
/// The misses' bucket, after the slots'.
#define PT_MISS_BUCKET (PT_BUCKETS - 1u)
#define PT_PATH_STRIDE uint(u_pt_layout.x)
#define PT_QUEUE_IN uint(u_pt_layout.y)
#define PT_QUEUE_OUT uint(u_pt_layout.z)
#define PT_BUCKET_CAPACITY uint(u_pt_layout.w)

/// Where word @p _word of path @p _path is in a buffer laid out by word with the paths' stride.
#define PT_AT(_path, _word) ((_word) * PT_PATH_STRIDE + (_path))
/// Where entry @p _index of queue @p _queue is.
#define PT_QUEUE_AT(_queue, _index) ((_queue) * PT_PATH_STRIDE + (_index))

/// Reads three floats of path @p _path from word @p _word on.
#define PT_LOAD_VEC3(_buffer, _path, _word)                                                                             \
    vec3(uintBitsToFloat(_buffer[PT_AT(_path, _word)]), uintBitsToFloat(_buffer[PT_AT(_path, (_word) + 1u)]),          \
         uintBitsToFloat(_buffer[PT_AT(_path, (_word) + 2u)]))

/// Writes the three floats of @p _value into path @p _path from word @p _word on.
#define PT_STORE_VEC3(_buffer, _path, _word, _value)                                                                    \
    {                                                                                                                   \
        vec3 pt_stored3 = (_value);                                                                                     \
        _buffer[PT_AT(_path, _word)] = floatBitsToUint(pt_stored3.x);                                                   \
        _buffer[PT_AT(_path, (_word) + 1u)] = floatBitsToUint(pt_stored3.y);                                            \
        _buffer[PT_AT(_path, (_word) + 2u)] = floatBitsToUint(pt_stored3.z);                                            \
    }

/// Reads three floats from word @p _word on of a buffer that keeps a record's words together (the sums, the vertices).
#define PT_LOAD_WORDS3(_buffer, _word)                                                                                  \
    vec3(uintBitsToFloat(_buffer[_word]), uintBitsToFloat(_buffer[(_word) + 1u]), uintBitsToFloat(_buffer[(_word) + 2u]))

/// Writes the three floats of @p _value from word @p _word on.
#define PT_STORE_WORDS3(_buffer, _word, _value)                                                                         \
    {                                                                                                                   \
        vec3 pt_words3 = (_value);                                                                                      \
        _buffer[_word] = floatBitsToUint(pt_words3.x);                                                                  \
        _buffer[(_word) + 1u] = floatBitsToUint(pt_words3.y);                                                           \
        _buffer[(_word) + 2u] = floatBitsToUint(pt_words3.z);                                                           \
    }

/// Where a pixel's sums start.
#define PT_SUM_AT(_pixel) ((_pixel) * PT_SUM_WORDS)

/**
 * The light of the pixel whose sums start at word @p _sum, summed over its samples as the composed image shows it:
 * pre-exposed by @p _pre_exposure, with the lit image's @p _lit for each sample whose camera ray escaped.
 */
#define PT_PIXEL_TOTAL(_sums, _sum, _pre_exposure, _lit)                                                                \
    (PT_LOAD_WORDS3(_sums, (_sum) + PT_SUM_LIGHT) * (_pre_exposure) + (_lit) * float(_sums[(_sum) + PT_SUM_BACKGROUND]))

/// The active pixels the wave traces of the @p listed pixels the active list holds: as many as its room holds at
/// PT_WAVE_SAMPLES paths each, from its first place on, or what is left of them. Path p of the wave is the pixel's
/// sample p / pixels of its pixel p % pixels.
uint pt_wave_pixels(uint listed)
{
	return PT_WAVE_FIRST < listed ? min(PT_WAVE_PATHS / PT_WAVE_SAMPLES, listed - PT_WAVE_FIRST) : 0u;
}

/// The groups an indirect dispatch takes for @p count threads.
uint pt_group_count(uint count)
{
    return (count + uint(PT_GROUP_SIZE) - 1u) / uint(PT_GROUP_SIZE);
}

/// A hash of @p value whose bits are all well mixed (PCG).
uint pt_hash(uint value)
{
    uint state = value * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

/**
 * What a sample draws random numbers for, a dimension each (pt_random1, pt_random2). Every sample of a pixel draws a
 * use's numbers from the same dimension, so the pixel's samples spread evenly over each use. A use with many items
 * takes a dimension per item: the use in the high bits, the item in the low ones (PT_DIMENSION_OF).
 *   CAMERA         the point of the pixel the camera's ray goes through (2D)
 *   BLEND          whether a path takes or passes a see-through surface (pt_choose)
 *   DITHER         the dither the material of a path's hit clips by (MG_PATH_HIT_DITHER)
 *   LOBE           the BxDF's lobe the next ray samples
 *   DIRECTION      the next ray's direction in that lobe (2D)
 *   ROULETTE       whether Russian roulette ends the path
 *   SKY            the direction a light sample draws from the sky map (2D)
 *   SHADOW_DITHER  of each shadow round (PT_PATH_SHADOW_ROUND): the dither the material of the surface the shadow ray
 *                  waits at clips by (cs_pt_hit_records.eshader)
 *   SHADOW_PASS    of each shadow round: whether that surface stops the ray (cs_pt_trace.eshader's shadow_resolve).
 *                  Both sheets of one place draw the same numbers, so the ray passes the place where neither covers it.
 *   LIGHT_POINT    of each light: the point of a sphere light's cone (2D)
 *   LIGHT_ALONG    of each light: where along a tube light the sphere lies
 *   LIGHT_CHOICE   of each light: whether it is the light chosen
 */
#define PT_DIMENSION_CAMERA 0u
#define PT_DIMENSION_BLEND 1u
#define PT_DIMENSION_DITHER 2u
#define PT_DIMENSION_LOBE 3u
#define PT_DIMENSION_DIRECTION 4u
#define PT_DIMENSION_ROULETTE 5u
#define PT_DIMENSION_SKY 6u
#define PT_DIMENSION_OF(_use, _item) (((_use) << 16u) | (_item))
#define PT_DIMENSION_SHADOW_DITHER(_round) PT_DIMENSION_OF(1u, _round)
#define PT_DIMENSION_SHADOW_PASS(_round) PT_DIMENSION_OF(2u, _round)
#define PT_DIMENSION_LIGHT_POINT(_light) PT_DIMENSION_OF(3u, _light)
#define PT_DIMENSION_LIGHT_ALONG(_light) PT_DIMENSION_OF(4u, _light)
#define PT_DIMENSION_LIGHT_CHOICE(_light) PT_DIMENSION_OF(5u, _light)

/// One sample of a pixel at a bounce: the random numbers it draws (pt_random1, pt_random2).
struct pt_sampler
{
    /// A hash of the pixel and the bounce, which the seeds of their dimensions start from.
    uint key;
    /// The pixel's paths before this one: the point of each dimension's sequence the sample takes.
    uint sample_index;
};

pt_sampler pt_make_sampler(uint pixel, uint sample_index, uint bounce)
{
    pt_sampler numbers;
    numbers.key = pt_hash(pixel ^ pt_hash(bounce + 0x9e3779b9u));
    numbers.sample_index = sample_index;
    return numbers;
}

/// The numbers of path @p _path of @p _paths at the kernel's bounce.
#define PT_PATH_SAMPLER(_paths, _path)                                                                                  \
    pt_make_sampler(_paths[PT_AT(_path, PT_PATH_PIXEL)], _paths[PT_AT(_path, PT_PATH_SAMPLE)], PT_BOUNCE)

/// Laine and Karras's permutation of @p x by @p seed: each bit changes with the bits below it alone.
uint pt_laine_karras(uint x, uint seed)
{
    x += seed;
    x ^= x * 0x6c50b47cu;
    x ^= x * 0xb82f1e52u;
    x ^= x * 0xc7afe638u;
    x ^= x * 0x8d22f6e6u;
    return x;
}

/// Owen's scramble by @p seed of the binary fraction whose digits are the bits of @p reversed, its first digit the
/// lowest bit: each digit flipped by a hash of the digits before it. The result's first digit is its highest bit.
uint pt_scramble(uint reversed, uint seed)
{
    return bitfieldReverse(pt_laine_karras(reversed, seed));
}

/// @p bits as a number in [0, 1): a binary fraction, its first digit the highest bit.
float pt_fraction(uint bits)
{
    return float(bits >> 8u) * (1.0 / 16777216.0);
}

/// Sobol's second dimension at @p index, its first digit the lowest bit: digit j is the parity of the bits of @p index
/// at the positions that hold every bit of j (the dimension's generator is Pascal's triangle mod 2).
uint pt_sobol_second_reversed(uint index)
{
    index ^= (index >> 1u) & 0x55555555u;
    index ^= (index >> 2u) & 0x33333333u;
    index ^= (index >> 4u) & 0x0f0f0f0fu;
    index ^= (index >> 8u) & 0x00ff00ffu;
    index ^= (index >> 16u) & 0x0000ffffu;
    return index;
}

/// The seed of @p dimension at the pixel and bounce of @p numbers: the same for each of the pixel's samples, apart from
/// every other pixel's, bounce's and dimension's.
uint pt_dimension_seed(pt_sampler numbers, uint dimension)
{
    return pt_hash(dimension ^ numbers.key);
}

/// The place of sample @p sample_index in the order @p seed shuffles a pixel's samples into: each dimension takes the
/// pixel's points in an order of its own, so no two dimensions pair the same points.
uint pt_shuffled_index(uint sample_index, uint seed)
{
    return pt_scramble(bitfieldReverse(sample_index), seed);
}

/**
 * The number the sample of @p numbers draws for @p dimension, in [0, 1): a point of Sobol's first dimension at the
 * sample's place in the dimension's order (pt_shuffled_index), Owen-scrambled by the dimension's seed (Burley's
 * hash-based Owen scrambling).
 */
float pt_random1(pt_sampler numbers, uint dimension)
{
    uint seed = pt_dimension_seed(numbers, dimension);
    uint index = pt_shuffled_index(numbers.sample_index, seed);
    return pt_fraction(pt_scramble(index, pt_hash(seed)));
}

/// The point the sample of @p numbers draws for the 2D @p dimension, in [0, 1)^2: as pt_random1, of Sobol's first two
/// dimensions, each scrambled by a seed of its own.
vec2 pt_random2(pt_sampler numbers, uint dimension)
{
    uint seed = pt_dimension_seed(numbers, dimension);
    uint index = pt_shuffled_index(numbers.sample_index, seed);
    return vec2(pt_fraction(pt_scramble(index, pt_hash(seed))),
                pt_fraction(pt_scramble(pt_sobol_second_reversed(index), pt_hash(seed + 1u))));
}

/// The unit vector of an octahedral word (path_tracer_mesh's pt_encode_octahedral): two 16-bit signed components.
vec3 pt_decode_octahedral(uint word)
{
    vec2 p = vec2(float(int(word << 16u) >> 16), float(int(word) >> 16)) * (1.0 / 32767.0);
    p = clamp(p, vec2_splat(-1.0), vec2_splat(1.0));
    vec3 v = vec3(p, 1.0 - abs(p.x) - abs(p.y));
    if(v.z < 0.0)
    {
        vec2 folded = vec2_splat(1.0) - abs(v.yx);
        v.xy = vec2(v.x >= 0.0 ? folded.x : -folded.x, v.y >= 0.0 ? folded.y : -folded.y);
    }
    return normalize(v);
}

#endif // PT_COMMON_SH_HEADER_GUARD
