/**
 * Validation suite: the tables of the dispatches that morph many models together (morph_deform_plan).
 *
 * Run:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "morph deform plan"
 *
 * No shader runs here: the batches and tables of a plan are followed on the CPU as cs_morph_deform.eshader follows them,
 * over streams that hold garbage before, and every vertex must come out as the CPU deform (write_morphed_vertices) makes it
 * for each model alone. The sizes both sides use are compared by name.
 */

#include "../tests.h"
#include "shader_constants.h"

#include <engine/rendering/morph_deform_plan.h>
#include <engine/rendering/morph_targets.h>
#include <graphics/vertex_decl.h>

#include <algorithm>
#include <array>
#include <functional>
#include <limits>
#include <map>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace unravel::test;
using namespace unravel;

namespace
{
constexpr uint8_t PLAN_GARBAGE = 0xA5;

/// A mesh of the plan's tests: its vertices at rest and its targets.
struct plan_test_mesh
{
    std::vector<uint8_t> vertices;
    uint32_t vertex_count{0};
    morph_target_data targets;
};

/// A mesh of @p vertex_count vertices with @p target_count targets. They move about a half, a third, a fifth and a
/// twentieth of them in turn; the second of several moves none.
auto make_plan_mesh(uint32_t vertex_count, uint32_t target_count, uint32_t seed) -> plan_test_mesh
{
    std::mt19937 random(seed);
    std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
    const auto& layout = gfx::mesh_vertex::get_layout();
    plan_test_mesh made;
    made.vertex_count = vertex_count;
    made.vertices.resize(size_t(vertex_count) * layout.getStride());
    for(uint32_t v = 0; v < vertex_count; ++v)
    {
        const float position[4] = {unit(random), unit(random), unit(random), 1.0f};
        const math::vec3 normal = math::normalize(math::vec3(unit(random), unit(random), 1.5f));
        const math::vec3 tangent = math::normalize(math::cross(normal, math::vec3(0.0f, 1.0f, 0.0f)));
        const math::vec3 bitangent = math::cross(normal, tangent) * (v % 3 == 0 ? -1.0f : 1.0f);
        const std::array<std::pair<bgfx::Attrib::Enum, math::vec3>, 3> basis{
            {{bgfx::Attrib::Normal, normal}, {bgfx::Attrib::Tangent, tangent}, {bgfx::Attrib::Bitangent, bitangent}}};
        bgfx::vertexPack(position, false, bgfx::Attrib::Position, layout, made.vertices.data(), v);
        for(const auto& [attribute, value] : basis)
        {
            const float packed[4] = {value.x, value.y, value.z, 0.0f};
            bgfx::vertexPack(packed, true, attribute, layout, made.vertices.data(), v);
        }
    }
    morph_target_builder builder;
    for(uint32_t t = 0; t < target_count; ++t)
    {
        std::vector<morph_target_builder::vertex_delta> deltas;
        for(uint32_t v = 0; v < vertex_count && t != 1; ++v)
        {
            if(unit(random) > 0.3f * float(t % 4))
            {
                deltas.push_back({v,
                                  math::vec3(unit(random), unit(random), unit(random)) * 0.25f,
                                  math::vec3(unit(random), unit(random), unit(random)) * 0.5f});
            }
        }
        builder.add("Target" + std::to_string(t), 0.0f, deltas);
    }
    made.targets = builder.build(0.0f, 0.0f);
    return made;
}

/// A model given to a plan.
struct plan_test_model
{
    uint32_t mesh{0};
    uint32_t page{0};
    /// Its stream's place among the page's.
    uint32_t place{0};
    std::vector<float> weights;
};

/// A mesh and a page of its streams, which the models of a batch share.
using plan_test_page = std::pair<uint32_t, uint32_t>;

/// The streams the shader writes, and what it does with a batch.
class plan_player
{
public:
    explicit plan_player(const std::vector<plan_test_mesh>& meshes)
        : meshes_(meshes)
    {
        for(const auto& shape : meshes)
        {
            tables_.push_back(morph_deform_plan::make_delta_table(shape.targets));
        }
    }

    /// Page @p page with room for @p streams of them: at rest, with garbage where a target moves a vertex. The fourth byte
    /// of a basis vector is padding, which nothing writes or reads: it stays as it is.
    void add_page(const plan_test_page& page, uint32_t streams)
    {
        const auto& shape = meshes_[page.first];
        const size_t stride = get_morph_deform_layout().getStride();
        std::vector<uint8_t> stream(shape.vertex_count * stride);
        write_rest_vertices(gfx::mesh_vertex::get_layout(), shape.vertices.data(), shape.vertex_count, stream.data());
        for(const uint32_t vertex : shape.targets.morphed_vertices)
        {
            for(size_t byte = 0; byte < stride; ++byte)
            {
                const bool is_padding = byte >= sizeof(float) * 3 && byte % 4 == 3;
                stream[vertex * stride + byte] = is_padding ? stream[vertex * stride + byte] : PLAN_GARBAGE;
            }
        }
        auto& bytes = pages_[page];
        bytes.clear();
        for(uint32_t i = 0; i < streams; ++i)
        {
            bytes.insert(bytes.end(), stream.begin(), stream.end());
        }
    }
    auto get_stream(const plan_test_page& page, uint32_t place) const -> std::vector<uint8_t>
    {
        const auto& bytes = pages_.at(page);
        const size_t size = size_t(meshes_[page.first].vertex_count) * get_morph_deform_layout().getStride();
        return {bytes.begin() + ptrdiff_t(place * size), bytes.begin() + ptrdiff_t((place + 1) * size)};
    }

    /// The dispatch of cs_morph_deform.eshader for @p batch, whose models are in @p models and draw from @p page.
    void play(const morph_deform_plan::batch& batch, const std::vector<uint32_t>& models, const plan_test_page& page)
    {
        const auto& shape = meshes_[page.first];
        const auto& table = tables_[page.first];
        const size_t slot_count = shape.targets.morphed_vertices.size();
        for(uint32_t group = 0; group < batch.model_count; ++group)
        {
            const size_t model = size_t(batch.first_block) * morph_deform_plan::BLOCK_UINTS + size_t(group) * batch.model_uints;
            std::vector<float> sums;
            for(size_t slot = 0; slot < slot_count; ++slot)
            {
                const auto sum = add_deltas(table, slot_count, slot, models.data() + model + 1);
                sums.insert(sums.end(), sum.begin(), sum.end());
                has_right_vertices_ =
                    has_right_vertices_ && table[slot * morph_deform_plan::SLOT_UINTS] == shape.targets.morphed_vertices[slot];
            }
            const size_t first_byte = size_t(models[model]) * get_morph_deform_layout().getStride();
            write_morphed_vertices(shape.targets,
                                   gfx::mesh_vertex::get_layout(),
                                   shape.vertices.data(),
                                   sums,
                                   pages_.at(page).data() + first_byte);
        }
    }
    /// Whether the tables named the vertex of every slot played.
    auto has_right_vertices() const -> bool
    {
        return has_right_vertices_;
    }

private:
    /// What a thread adds up for its slot: the position delta, then the normal delta.
    static auto add_deltas(const std::vector<uint32_t>& table, size_t slot_count, size_t slot, const uint32_t* weights)
        -> std::array<float, k_morph_slot_values>
    {
        constexpr size_t SLOT_UINTS = morph_deform_plan::SLOT_UINTS;
        const size_t targets = (slot_count + 1) * SLOT_UINTS;
        const size_t deltas = targets + table[slot_count * SLOT_UINTS + 1];
        std::array<float, k_morph_slot_values> sum{};
        for(uint32_t i = table[slot * SLOT_UINTS + 1]; i < table[(slot + 1) * SLOT_UINTS + 1]; ++i)
        {
            const float weight = math::uintBitsToFloat(weights[table[targets + i]]);
            if(weight == 0.0f)
            {
                continue;
            }
            const uint32_t* delta = table.data() + deltas + size_t(i) * morph_deform_plan::DELTA_UINTS;
            const math::vec3 normal = unpack_morph_normal(delta[3]);
            for(int axis = 0; axis < 3; ++axis)
            {
                sum[size_t(axis)] += math::uintBitsToFloat(delta[axis]) * weight;
                sum[size_t(axis) + 3] += normal[axis] * weight;
            }
        }
        return sum;
    }

    const std::vector<plan_test_mesh>& meshes_;
    std::vector<std::vector<uint32_t>> tables_;
    std::map<plan_test_page, std::vector<uint8_t>> pages_;
    bool has_right_vertices_{true};
};

/// What the CPU deform makes of @p shape with @p weights.
auto deform_alone(const plan_test_mesh& shape, const std::vector<float>& weights) -> std::vector<uint8_t>
{
    const auto& layout = gfx::mesh_vertex::get_layout();
    std::vector<uint8_t> deformed(size_t(shape.vertex_count) * get_morph_deform_layout().getStride());
    write_rest_vertices(layout, shape.vertices.data(), shape.vertex_count, deformed.data());
    std::vector<float> deltas;
    accumulate_morph_deltas(shape.targets, weights, deltas);
    write_morphed_vertices(shape.targets, layout, shape.vertices.data(), deltas, deformed.data());
    return deformed;
}

/// Plans @p models over @p meshes with a table that starts at block @p first_block, plays the plan and compares every
/// stream with its model alone.
void check_plan(const std::vector<plan_test_mesh>& meshes,
                const std::vector<plan_test_model>& models,
                uint32_t streams_per_page,
                uint32_t first_block,
                morph_deform_plan& plan,
                const std::string& what)
{
    plan_player player(meshes);
    std::map<plan_test_page, uint32_t> batches;
    plan.clear();
    for(const auto& model : models)
    {
        const plan_test_page page{model.mesh, model.page};
        const auto [batch, is_new] = batches.try_emplace(page, uint32_t(batches.size()));
        if(is_new)
        {
            player.add_page(page, streams_per_page);
            check_eq(plan.add_batch(meshes[model.mesh].targets.targets.size()), batch->second, what + ": batches count from 0");
        }
        plan.add_model(batch->second, model.place * meshes[model.mesh].vertex_count, model.weights);
    }
    constexpr uint32_t BLOCK_UINTS = morph_deform_plan::BLOCK_UINTS;
    const uint32_t blocks = plan.place(first_block);
    std::vector<uint32_t> table(size_t(first_block + blocks) * BLOCK_UINTS, 0xDEADBEEFu);
    plan.write_models({table.data() + size_t(first_block) * BLOCK_UINTS, size_t(blocks) * BLOCK_UINTS});
    for(const auto& [page, batch] : batches)
    {
        player.play(plan.get_batches()[batch], table, page);
    }
    bool is_same = true;
    for(const auto& model : models)
    {
        is_same = is_same && player.get_stream({model.mesh, model.page}, model.place) == deform_alone(meshes[model.mesh], model.weights);
    }
    check(is_same, what + ": every model has the shape it has alone");
    check(player.has_right_vertices(), what + ": every slot names its vertex");
    check(std::all_of(table.begin(),
                      table.begin() + ptrdiff_t(size_t(first_block) * BLOCK_UINTS),
                      [](uint32_t value)
                      {
                          return value == 0xDEADBEEFu;
                      }),
          what + ": the models of another plan before it stay");
}

auto make_plan_meshes() -> std::vector<plan_test_mesh>
{
    return {make_plan_mesh(70, 4, 1), make_plan_mesh(9, 1, 2), make_plan_mesh(700, 60, 3)};
}

/// @p count models of random meshes, pages and weights, some of which are 0, past 1, negative, missing or no numbers.
auto make_plan_models(const std::vector<plan_test_mesh>& meshes, uint32_t count, uint32_t streams_per_page) -> std::vector<plan_test_model>
{
    std::mt19937 random(7);
    std::uniform_real_distribution<float> weight(-1.5f, 2.0f);
    std::vector<plan_test_model> models;
    std::map<uint32_t, uint32_t> used;
    for(uint32_t i = 0; i < count; ++i)
    {
        plan_test_model model;
        model.mesh = random() % uint32_t(meshes.size());
        const uint32_t index = used[model.mesh]++;
        model.page = index / streams_per_page;
        model.place = index % streams_per_page;
        for(size_t t = 0; t < meshes[model.mesh].targets.targets.size() + i % 2; ++t)
        {
            const uint32_t pick = random() % 6;
            model.weights.push_back(pick == 0   ? 0.0f
                                    : pick == 1 ? std::numeric_limits<float>::quiet_NaN()
                                                : weight(random));
        }
        if(i % 7 == 0 && !model.weights.empty())
        {
            model.weights.pop_back();
        }
        models.push_back(std::move(model));
    }
    std::shuffle(models.begin(), models.end(), random);
    return models;
}

void test_plan_matches_models_alone()
{
    const auto meshes = make_plan_meshes();
    morph_deform_plan plan;
    check_plan(meshes, {{0, 0, 0, {1.0f, 0.5f, 0.0f, -0.25f}}}, 1, 0, plan, "one model");
    check_plan(meshes, {{0, 0, 0, {0.0f, 1.0f}}}, 1, 0, plan, "a model whose active target moves nothing");
    check_plan(meshes, make_plan_models(meshes, 60, 8), 8, 0, plan, "sixty models of three meshes in shared pages");
    check_plan(meshes, make_plan_models(meshes, 5, 1), 1, 0, plan, "a plan is used again");
    check_plan(meshes, make_plan_models(meshes, 40, 8), 8, 1000, plan, "a plan after another in the buffer");
}

void test_plan_batches()
{
    const auto meshes = make_plan_meshes();
    morph_deform_plan plan;
    check(plan.is_empty() && plan.place(3) == 0 && plan.get_batches().empty(), "no models, no dispatches");

    const uint32_t first = plan.add_batch(4);
    const uint32_t second = plan.add_batch(60);
    for(uint32_t i = 0; i < 100; ++i)
    {
        plan.add_model(first, i * meshes[0].vertex_count, std::vector<float>{1.0f, 0.0f, 0.0f, 0.0f});
    }
    plan.add_model(second, 0, std::vector<float>(60, 0.5f));
    // A model takes a uint for its stream and one for each target: 500 uints, then 61.
    check_eq(plan.place(3), 32 + 4, "the batches take whole blocks");
    const auto batches = plan.get_batches();
    check(batches.size() == 2 && batches[first].model_count == 100 && batches[second].model_count == 1,
          "a hundred models of a page take one dispatch");
    check(batches[first].first_block == 3 && batches[second].first_block == 3 + 32, "and lie one after the other from the block given");
    plan.clear();
    check(plan.is_empty() && plan.get_batches().empty(), "a cleared plan has no dispatches");
}

void test_delta_table_groups_by_vertex()
{
    const auto shape = make_plan_mesh(700, 60, 3);
    const auto& targets = shape.targets;
    const auto table = morph_deform_plan::make_delta_table(targets);
    const size_t slot_count = targets.morphed_vertices.size();
    const size_t first_target = (slot_count + 1) * morph_deform_plan::SLOT_UINTS;
    check_eq(table.size(), first_target + targets.deltas.size() * (1 + morph_deform_plan::DELTA_UINTS), "the table holds every delta once");
    bool is_ascending = true;
    for(size_t slot = 0; slot < slot_count; ++slot)
    {
        const uint32_t begin = table[slot * morph_deform_plan::SLOT_UINTS + 1];
        const uint32_t end = table[(slot + 1) * morph_deform_plan::SLOT_UINTS + 1];
        // Each target moves a vertex once: no target twice.
        is_ascending = is_ascending && begin < end &&
                       std::adjacent_find(table.begin() + ptrdiff_t(first_target + begin),
                                          table.begin() + ptrdiff_t(first_target + end),
                                          std::greater_equal<>()) == table.begin() + ptrdiff_t(first_target + end);
    }
    check(is_ascending, "every slot has deltas, in the order of their targets");
}

void test_which_meshes_fit()
{
    // A dispatch goes over the vertices, so they have its reach; the deltas only have to fit their table.
    morph_target_data targets;
    targets.deltas.resize(morph_deform_plan::MAX_ITEMS + 1);
    check(morph_deform_plan::fits(targets, morph_deform_plan::MAX_ITEMS), "a mesh may have more deltas than a dispatch has threads");
    check(!morph_deform_plan::fits(targets, morph_deform_plan::MAX_ITEMS + 1), "but not more vertices");
    targets.deltas.resize(morph_deform_plan::MAX_DELTAS + 1);
    check(!morph_deform_plan::fits(targets, 1), "nor more deltas than the table holds");
}

void test_shader_sizes_match_cpp()
{
    const auto& stream = get_morph_deform_layout();
    check_shader_constants(std::string(GI_TESTS_SHADER_DIR) + "/morph/morph_common.sh",
                           "MORPH_",
                           {{"MORPH_GROUP_SIZE", morph_deform_plan::GROUP_SIZE},
                            {"MORPH_SLOT_UINTS", morph_deform_plan::SLOT_UINTS},
                            {"MORPH_DELTA_UINTS", morph_deform_plan::DELTA_UINTS},
                            {"MORPH_BLOCK_UINTS", morph_deform_plan::BLOCK_UINTS},
                            {"MORPH_STREAM_UINTS", uint32_t(stream.getStride() / sizeof(uint32_t))},
                            {"MORPH_BASIS_UINT", uint32_t(stream.getOffset(bgfx::Attrib::Normal) / sizeof(uint32_t))}});
}

void run_morph_deform_plan(rtti::context& /*ctx*/)
{
    RUN_CASE(test_plan_matches_models_alone());
    RUN_CASE(test_plan_batches());
    RUN_CASE(test_delta_table_groups_by_vertex());
    RUN_CASE(test_which_meshes_fit());
    RUN_CASE(test_shader_sizes_match_cpp());
}

} // namespace

REGISTER_TEST_SUITE("morph deform plan", run_morph_deform_plan)
