#pragma once

#include <engine/rendering/morph_targets.h>

#include <hpp/span.hpp>

#include <cstddef>
#include <cstdint>
#include <vector>

namespace unravel
{

/**
 * @brief Lays out what the compute shader that morphs models reads (cs_morph_deform.eshader): the deltas of a mesh by the
 *        vertex they move, and the models of a frame in batches, each of which one dispatch writes however many models it
 *        has.
 *
 * Holds no GPU resource: morph_deform_dispatcher uploads the tables and dispatches the batches.
 */
class morph_deform_plan
{
public:
    /// The models one dispatch writes, whose groups go over the slots of the mesh along x and over the models along y.
    struct batch
    {
        /// The block of the table of models they start at (BLOCK_UINTS).
        uint32_t first_block{0};
        uint32_t model_count{0};
        /// The uints a model takes: the first vertex of its stream, then its weight for each target as float bits.
        uint32_t model_uints{0};
        /// The models, one after another.
        std::vector<uint32_t> models;
    };

    /// The sizes the shaders read the tables by (morph_common.sh): the threads of a group, the uints of a slot and of a
    /// delta in the table of deltas, and those of a block of the table of models.
    static constexpr uint32_t GROUP_SIZE = 64;
    static constexpr uint32_t SLOT_UINTS = 2;
    static constexpr uint32_t DELTA_UINTS = 4;
    static constexpr uint32_t BLOCK_UINTS = 16;
    /// The most groups a dispatch has along an axis, and so the most models of a batch.
    static constexpr uint32_t MAX_GROUPS = 65535;
    /// The most slots or vertices a dispatch goes over.
    static constexpr uint32_t MAX_ITEMS = MAX_GROUPS * GROUP_SIZE;
    /// The most deltas a mesh's table holds, 320 MB of them. No dispatch goes over the deltas.
    static constexpr uint32_t MAX_DELTAS = 1u << 24;

    /// Whether a dispatch can go over every slot and vertex of a mesh, and a buffer hold its deltas; a larger one deforms
    /// on the CPU.
    static auto fits(const morph_target_data& targets, uint32_t vertex_count) -> bool;

    /// The deltas of a mesh, those of a slot together: SLOT_UINTS for each slot (its vertex, the first of its deltas) and
    /// once more for the end, then the target of each delta, then DELTA_UINTS for each delta (the position as float bits,
    /// the packed normal). A slot's deltas are in the order of their targets.
    static auto make_delta_table(const morph_target_data& targets) -> std::vector<uint32_t>;

    /// Forgets the models and the batches.
    void clear();

    /// Adds a batch for models of a mesh with @p target_count targets.
    /// @return Its index, counted from 0 since the last clear().
    auto add_batch(size_t target_count) -> uint32_t;

    /// Adds a model with @p weights to batch @p index, whose stream starts at vertex @p first_vertex. A batch takes
    /// MAX_GROUPS at most.
    void add_model(uint32_t index, uint32_t first_vertex, hpp::span<const float> weights);

    /// Gives the batches their places in the table of models, from block @p first_block on.
    /// @return The blocks they take.
    auto place(uint32_t first_block) -> uint32_t;

    /// Writes the models of every batch into @p table, which stands for the blocks place() took.
    void write_models(hpp::span<uint32_t> table) const;

    auto is_empty() const -> bool
    {
        return batch_count_ == 0;
    }
    auto get_batches() const -> hpp::span<const batch>
    {
        return {batches_.data(), batch_count_};
    }

private:
    /// The first batch_count_ are in use; the others keep their room for the next models.
    std::vector<batch> batches_;
    size_t batch_count_{0};
};

} // namespace unravel
