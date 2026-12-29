#pragma once

#include <math/lane_bounds.h>
#include <math/math.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace spatial
{

/**
 * @brief What a query of a box_index found: the slots, in ascending order whatever order the index keeps its boxes in,
 *        each with what the query's test gave its box. Kept by the caller and reused, so a query allocates nothing.
 */
class slot_hits
{
public:
    /// Forgets the last query, for one over the slots below @p slot_count.
    void reset(uint32_t slot_count)
    {
        words_.assign((size_t(slot_count) + BITS - 1) / BITS, 0);
        values_.resize(slot_count);
    }

    void add(uint32_t slot, uint8_t value)
    {
        words_[slot / BITS] |= uint64_t(1) << (slot % BITS);
        values_[slot] = value;
    }

    /// Calls @p visit with each slot found and what the test gave it, the lowest slot first.
    template<typename Visitor>
    void for_each(Visitor&& visit) const
    {
        for(size_t word = 0; word < words_.size(); ++word)
        {
            for(uint64_t bits = words_[word]; bits != 0; bits &= bits - 1)
            {
                const auto slot = uint32_t(word * BITS + size_t(std::countr_zero(bits)));
                visit(slot, values_[slot]);
            }
        }
    }

private:
    static constexpr uint32_t BITS = 64;

    std::vector<uint64_t> words_;
    /// By slot; only those of the slots found are of the last query.
    std::vector<uint8_t> values_;
};

/**
 * @brief A test of a box_index query that learns from the box around a group what it can skip for the boxes inside:
 *        - test(bounds, candidates) gives the bits of @p candidates that accept the box: no box inside another has a bit
 *          that the other has not;
 *        - test.holds(bounds, value) tells whether every box inside gets the @p value the test gave @p bounds.
 */
template<typename Test>
concept group_test = requires(const Test& test, const math::bbox& bounds, uint8_t value)
{
    uint8_t(test(bounds, value));
    bool(test.holds(bounds, value));
};

/**
 * @brief The boxes of many things that move, come and go, ordered so that a query reads few of them.
 *
 * Whoever knows the things gives all their boxes again whenever they may have changed (begin, set, finish), each under a
 * slot: a small number of its own that the thing keeps. Nothing has to report a move. A query takes a test of a box and
 * finds the slots whose box passes it.
 *
 * How the boxes are kept is the index's own matter: no caller sees it, so it can become another structure. They lie in
 * blocks of BLOCK_SIZE near one another, each with a box around them that a query tests first. A block's box follows its
 * members every time, so what a query finds is right wherever they move; it only reads more boxes than it has to once
 * they moved apart. Then the boxes need another order (start_upkeep), which another thread can find meanwhile.
 */
class box_index
{
public:
    /// Starts giving the boxes again: no slot below @p slot_count holds one until it is set.
    void begin(uint32_t slot_count);

    /// Gives the thing at @p slot its box. Between begin and finish; tasks may set different slots at once.
    void set(uint32_t slot, const math::bbox& bounds)
    {
        auto& member = members_[places_[slot]];
        member.min[0] = bounds.min.x;
        member.min[1] = bounds.min.y;
        member.min[2] = bounds.min.z;
        member.slot = slot;
        member.max[0] = bounds.max.x;
        member.max[1] = bounds.max.y;
        member.max[2] = bounds.max.z;
        member.pass = pass_;
    }

    /// Ends what begin started: queries find the boxes set since.
    void finish();

    /**
     * @brief The work that makes queries cheap again after the boxes changed, for the caller to run on any thread; empty
     *        while it would not help, and while an earlier one is still on its way. After finish.
     *
     * It reads and writes nothing of the index, which may be gone by then and takes what it found at a later begin.
     */
    auto start_upkeep() -> std::function<void()>;

    /**
     * @brief Finds the slots whose box @p test accepts.
     *
     * @param test Takes a math::bbox and gives a bool or a mask of up to eight bits; zero turns the box down. One that turns
     *        a box down has to turn down every box inside it: a frustum, a sphere, a ray or a mask of several of them does.
     *        It may be a group_test, which costs less.
     * @param hits Takes the slots found and what @p test gave each.
     */
    template<typename Test>
    void query(const Test& test, slot_hits& hits) const
    {
        hits.reset(slot_count_);
        for(size_t block_index = 0; block_index < blocks_.size(); ++block_index)
        {
            const auto& around = blocks_[block_index];
            if(around.is_empty)
            {
                continue;
            }
            const uint8_t group_value = run_test(test, around.bounds, ALL_BITS);
            if(group_value == 0)
            {
                continue;
            }
            // What a test makes of infinite coordinates says nothing of the boxes inside.
            const bool is_held = around.is_finite && holds(test, around.bounds, group_value);
            const size_t first = block_index * BLOCK_SIZE;
            const size_t last = std::min(first + BLOCK_SIZE, members_.size());
            for(size_t place = first; place < last; ++place)
            {
                const auto& member = members_[place];
                if(member.pass != pass_)
                {
                    continue;
                }
                const uint8_t value = is_held ? group_value : run_test(test, member.get_bounds(), group_value);
                if(value != 0)
                {
                    hits.add(member.slot, value);
                }
            }
        }
    }

private:
    /// Finds a better order for the boxes the index held when it was made.
    struct ordering;

    /// The boxes a query tests one by one where it could not turn them down together.
    static constexpr uint32_t BLOCK_SIZE = 64;
    static constexpr uint8_t ALL_BITS = 0xFF;

    /// What @p test gives @p bounds, inside a box it gave @p candidates.
    template<typename Test>
    static auto run_test(const Test& test, const math::bbox& bounds, uint8_t candidates) -> uint8_t
    {
        if constexpr(group_test<Test>)
        {
            return test(bounds, candidates);
        }
        else
        {
            return uint8_t(test(bounds));
        }
    }

    /// Whether @p test is known to give every box inside @p bounds the @p value it gave that.
    template<typename Test>
    static auto holds(const Test& test, const math::bbox& bounds, uint8_t value) -> bool
    {
        if constexpr(group_test<Test>)
        {
            return test.holds(bounds, value);
        }
        else
        {
            return false;
        }
    }

    /// A box in its place in the order. Two of them fill a cache line.
    struct alignas(16) placed_box
    {
        float min[3]{};
        uint32_t slot{0};
        float max[3]{};
        /// The pass that set the box: one of an earlier pass is of nothing.
        uint32_t pass{0};

        auto get_bounds() const -> math::bbox
        {
            return {min[0], min[1], min[2], max[0], max[1], max[2]};
        }

        /// The box in SIMD rows, whose w lanes hold the slot and the pass.
        auto get_lane_bounds() const -> math::lane_bounds;
    };
    static_assert(sizeof(placed_box) == 32);

    struct block
    {
        /// Around the boxes of its members.
        math::bbox bounds;
        /// Half the surface it had when its members were put together; 0 for members that never were.
        float ordered_area{0.0f};
        bool is_empty{true};
        /// False when a member has a coordinate that is no number, or lies too far off to tell a size.
        bool is_finite{false};
    };

    /// The blocks that hold @p place_count places.
    static auto get_block_count(size_t place_count) -> size_t;

    /// Whether so many blocks grew apart, or lie idle, that ordering the boxes again is worth its time.
    auto needs_ordering() const -> bool;

    uint32_t slot_count_{0};
    /// Counts the calls of begin; 0 before the first.
    uint32_t pass_{0};
    /// By slot: its place in members_. A permutation of the places, those of slots past slot_count_ included.
    std::vector<uint32_t> places_;
    std::vector<placed_box> members_;
    std::vector<block> blocks_;
    /// The blocks whose members lie far further apart than when they were put together, as of the last finish.
    uint32_t loose_blocks_{0};
    /// The places the last order put in order: the first ones.
    size_t ordered_places_{0};
    /// The order was taken since the last finish: that one notes how large the blocks start.
    bool is_order_new_{false};
    std::shared_ptr<ordering> ordering_;
};

} // namespace spatial
