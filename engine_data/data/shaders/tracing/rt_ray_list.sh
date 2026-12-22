#ifndef __RT_RAY_LIST_SH__
#define __RT_RAY_LIST_SH__

/*
 * Rays handed from one compute pass to the next. A tracer that answers only some of its rays (the screen) appends the
 * others to a list, and the next pass runs one thread per entry through an indirect dispatch, so no group of threads
 * waits for a ray another one answered. The same list carries the hits of a trace to the pass that lights them, so the
 * march does not hold the registers of the lighting.
 *
 * A list is a uint buffer (engine/rendering/tracing/ray_list.h): its number of entries, then the entries, each of a
 * number of uints its passes agree on. A ray's entry starts with its key: the texel that owns the ray, from which a
 * pass rebuilds it.
 *
 * Appending: rt_append_list_slot, with RT_RAY_LIST_OUT naming the buffer. The group counts its entries first and takes
 * its place in the list with one add on the buffer.
 *
 * Reading: a pass with NUM_THREADS(RT_RAY_LIST_GROUP, 1, 1), dispatched with the arguments
 * tracing/cs_rt_ray_list_args.eshader writes, takes entry rt_list_thread(group, thread) where that is below the count.
 */

/// The threads per group of a pass over a list, and the groups per row of its dispatch: the last row runs whole, so a
/// row is short; 65535 of them, the most a dispatch takes, still hold any list.
#define RT_RAY_LIST_GROUP 64
#define RT_RAY_LIST_ROW_GROUPS 512

/// The entry thread @p thread of group @p group takes.
uint rt_list_thread(uvec3 group, uint thread)
{
	return (group.y * uint(RT_RAY_LIST_ROW_GROUPS) + group.x) * uint(RT_RAY_LIST_GROUP) + thread;
}

/// The first uint of entry @p entry in a list of @p stride uints per entry.
uint rt_list_slot(uint entry, int stride)
{
	return 1u + uint(stride) * entry;
}

/// Texel @p texel (each axis below 65536) as a key.
uint rt_pack_texel_key(ivec2 texel)
{
	return uint(texel.x) | (uint(texel.y) << 16u);
}

ivec2 rt_unpack_texel_key(uint key)
{
	return ivec2(int(key & 0xFFFFu), int(key >> 16u));
}

#ifdef RT_RAY_LIST_OUT
/// The group's entries, and the first of them in the list.
SHARED uint s_rt_list_entries;
SHARED uint s_rt_list_base;

/// Adds an entry of @p stride uints for thread @p thread of the group where it @p appends one; the entry's first uint
/// in the list. It holds barriers: every thread of the group calls it, whatever it appends.
uint rt_append_list_slot(uint thread, bool appends, int stride)
{
	if(thread == 0u)
	{
		s_rt_list_entries = 0u;
	}
	barrier();
	uint entry = 0u;
	if(appends)
	{
		atomicFetchAndAdd(s_rt_list_entries, 1u, entry);
	}
	barrier();
	if(thread == 0u && s_rt_list_entries > 0u)
	{
		uint base = 0u;
		atomicFetchAndAdd(RT_RAY_LIST_OUT[0], s_rt_list_entries, base);
		s_rt_list_base = base;
	}
	barrier();
	return rt_list_slot(s_rt_list_base + entry, stride);
}
#endif

#endif // __RT_RAY_LIST_SH__
