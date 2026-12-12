#ifndef PT_QUEUES_SH_HEADER_GUARD
#define PT_QUEUES_SH_HEADER_GUARD

/*
 * Counts and appends a whole group makes at once (the queues and buckets of pt_common.sh): the group's threads of the
 * same key share one atomic add, so a material slot most hits have or a queue most paths go on into costs each group
 * one atomic, not one per thread. Needs pt_common.sh.
 */

SHARED uint s_pt_group_keys[PT_GROUP_SIZE];
SHARED uint s_pt_group_bases[PT_GROUP_SIZE];

/**
 * Adds one for each thread of the group to word @p _base plus the thread's @p _key of @p _buffer (nothing for a key of
 * PT_INVALID), and gives each thread in @p _place the word's value before the group's add plus the threads of its key
 * before it in the group: an append's place, or a sorted hit's. Every thread of the group runs it: it holds barriers.
 */
#define PT_GROUP_ADD(_buffer, _base, _key, _place)                                                                     \
    {                                                                                                                  \
        uint pt_local = gl_LocalInvocationIndex;                                                                       \
        uint pt_key = (_key);                                                                                          \
        barrier();                                                                                                     \
        s_pt_group_keys[pt_local] = pt_key;                                                                            \
        barrier();                                                                                                     \
        uint pt_first = pt_local;                                                                                      \
        uint pt_rank = 0u;                                                                                             \
        uint pt_count = 0u;                                                                                            \
        for(uint pt_other = 0u; pt_other < uint(PT_GROUP_SIZE); ++pt_other)                                            \
        {                                                                                                              \
            if(s_pt_group_keys[pt_other] == pt_key)                                                                    \
            {                                                                                                          \
                pt_first = min(pt_first, pt_other);                                                                    \
                pt_rank += pt_other < pt_local ? 1u : 0u;                                                              \
                ++pt_count;                                                                                            \
            }                                                                                                          \
        }                                                                                                              \
        if(pt_key != PT_INVALID && pt_first == pt_local)                                                               \
        {                                                                                                              \
            uint pt_old;                                                                                               \
            atomicFetchAndAdd(_buffer[(_base) + pt_key], pt_count, pt_old);                                            \
            s_pt_group_bases[pt_local] = pt_old;                                                                       \
        }                                                                                                              \
        barrier();                                                                                                     \
        _place = s_pt_group_bases[pt_first] + pt_rank;                                                                 \
    }

/**
 * Appends @p _path to queue @p _queue of @p _queues (nothing for PT_INVALID), whose length is word @p _queue of
 * @p _control. Every thread of the group runs it, as PT_GROUP_ADD.
 */
#define PT_GROUP_APPEND(_queues, _control, _queue, _path)                                                              \
    {                                                                                                                  \
        uint pt_append_queue = (_queue);                                                                               \
        uint pt_append_place;                                                                                          \
        PT_GROUP_ADD(_control, 0u, pt_append_queue, pt_append_place)                                                   \
        if(pt_append_queue != PT_INVALID)                                                                              \
        {                                                                                                              \
            _queues[PT_QUEUE_AT(pt_append_queue, pt_append_place)] = (_path);                                          \
        }                                                                                                              \
    }

#endif // PT_QUEUES_SH_HEADER_GUARD
