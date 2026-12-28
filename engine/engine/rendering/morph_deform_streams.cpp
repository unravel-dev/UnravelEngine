#include "morph_deform_streams.h"
#include "morph_deform_plan.h"

#include <engine/rendering/gpu_resource_utils.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/pipeline/passes/pass_helpers.h>

#include <graphics/vertex_buffer.h>

#include <algorithm>
#include <cstring>
#include <utility>

namespace unravel
{
namespace
{
/// Whether @p layout keeps position and basis in its first 24 bytes, as the compute shaders read them.
auto has_mesh_vertex_prefix(const bgfx::VertexLayout& layout) -> bool
{
    return layout.has(bgfx::Attrib::Position) && layout.has(bgfx::Attrib::Normal) && layout.has(bgfx::Attrib::Tangent) &&
           layout.has(bgfx::Attrib::Bitangent) && layout.getOffset(bgfx::Attrib::Position) == 0 &&
           layout.getOffset(bgfx::Attrib::Normal) == 12 && layout.getOffset(bgfx::Attrib::Tangent) == 16 &&
           layout.getOffset(bgfx::Attrib::Bitangent) == 20 && layout.getStride() % 4 == 0;
}

/// The vertices of @p mesh_layout's buffer read with position and basis skipped: no attribute is in two streams.
auto make_morph_rest_layout(const bgfx::VertexLayout& mesh_layout) -> bgfx::VertexLayout
{
    struct attribute
    {
        bgfx::Attrib::Enum attrib;
        uint16_t offset;
    };
    std::vector<attribute> attributes;
    for(uint32_t a = 0; a < bgfx::Attrib::Count; ++a)
    {
        const auto attrib = bgfx::Attrib::Enum(a);
        if(mesh_layout.has(attrib))
        {
            attributes.push_back({attrib, mesh_layout.getOffset(attrib)});
        }
    }
    std::sort(attributes.begin(),
              attributes.end(),
              [](const attribute& lhs, const attribute& rhs)
              {
                  return lhs.offset < rhs.offset;
              });
    bgfx::VertexLayout layout;
    layout.begin();
    uint16_t written = 0;
    for(const auto& entry : attributes)
    {
        if(entry.offset > written)
        {
            layout.skip(uint8_t(entry.offset - written));
            written = entry.offset;
        }
        uint8_t num = 0;
        bgfx::AttribType::Enum type{};
        bool normalized = false;
        bool as_int = false;
        mesh_layout.decode(entry.attrib, num, type, normalized, as_int);
        const bool is_deformed = entry.attrib == bgfx::Attrib::Position || entry.attrib == bgfx::Attrib::Normal ||
                                 entry.attrib == bgfx::Attrib::Tangent || entry.attrib == bgfx::Attrib::Bitangent;
        // The size the attribute takes: bgfx pads 8 and 16-bit attributes to 4 bytes.
        bgfx::VertexLayout single;
        single.begin().add(entry.attrib, num, type, normalized, as_int).end();
        const uint16_t size = single.getStride();
        if(is_deformed)
        {
            layout.skip(uint8_t(size));
        }
        else
        {
            layout.add(entry.attrib, num, type, normalized, as_int);
        }
        written = uint16_t(written + size);
    }
    if(mesh_layout.getStride() > written)
    {
        layout.skip(uint8_t(mesh_layout.getStride() - written));
    }
    layout.end();
    return layout;
}

/// The previous stream's vertices: the position as TexCoord7, the basis skipped.
auto make_morph_previous_layout() -> bgfx::VertexLayout
{
    bgfx::VertexLayout layout;
    const auto& deform = get_morph_deform_layout();
    layout.begin()
        .add(bgfx::Attrib::TexCoord7, 3, bgfx::AttribType::Float)
        .skip(uint8_t(deform.getStride() - 3 * sizeof(float)))
        .end();
    return layout;
}
} // namespace

auto morph_mesh_streams::create(const std::shared_ptr<mesh>& deformed,
                                const std::shared_ptr<const morph_target_data>& targets,
                                bool is_written_by_compute) -> std::unique_ptr<morph_mesh_streams>
{
    const auto& layout = deformed->get_vertex_format();
    const uint32_t vertex_count = deformed->get_vertex_count();
    const uint8_t* rest = deformed->get_system_vb();
    const auto vb = deformed->get_hardware_vb();
    if(vertex_count == 0 || !vb || !vb->is_valid() || !has_mesh_vertex_prefix(layout) || (!is_written_by_compute && rest == nullptr))
    {
        return nullptr;
    }
    std::unique_ptr<morph_mesh_streams> streams(new morph_mesh_streams());
    streams->mesh_ = deformed;
    streams->targets_ = targets;
    streams->vertex_count_ = vertex_count;
    streams->is_written_by_compute_ = is_written_by_compute;
    // bgfx keeps one layout for all that are equal.
    streams->rest_layout_ = bgfx::createVertexLayout(make_morph_rest_layout(layout));
    streams->previous_layout_ = bgfx::createVertexLayout(make_morph_previous_layout());
    if(is_written_by_compute)
    {
        streams->delta_table_ = gpu_resource::make_uint_table(morph_deform_plan::make_delta_table(*targets));
    }
    else
    {
        streams->staging_.resize(size_t(vertex_count) * get_morph_deform_layout().getStride());
        write_rest_vertices(layout, rest, vertex_count, streams->staging_.data());
    }
    return streams;
}

morph_mesh_streams::~morph_mesh_streams()
{
    for(auto& held : pages_)
    {
        gpu_resource::destroy_handle(held.buffer);
    }
    gpu_resource::destroy_handle(rest_layout_);
    gpu_resource::destroy_handle(previous_layout_);
    gpu_resource::destroy_handle(delta_table_);
}

auto morph_mesh_streams::pick_page_capacity() const -> uint32_t
{
    if(!is_written_by_compute_)
    {
        return 1;
    }
    // One axis of the dispatch that copies the rest vertices goes over the page's streams.
    constexpr uint32_t MAX_PAGE_MODELS = MAX_DISPATCH_GROUPS_PER_AXIS / STREAMS_PER_MODEL;
    const uint64_t model_bytes = uint64_t(vertex_count_) * STREAMS_PER_MODEL * get_morph_deform_layout().getStride();
    const auto most = uint32_t(std::clamp<uint64_t>(MAX_PAGE_BYTES / model_bytes, 1, MAX_PAGE_MODELS));
    return std::clamp(std::max(model_count_, expected_count_), 1u, most);
}

auto morph_mesh_streams::add_page() -> uint32_t
{
    page added;
    added.capacity = pick_page_capacity();
    added.needs_rest = is_written_by_compute_;
    const auto& layout = get_morph_deform_layout();
    if(is_written_by_compute_)
    {
        // Readable too: the selection wireframe pulls the deformed vertices from it as a buffer.
        const uint32_t vertices = added.capacity * STREAMS_PER_MODEL * vertex_count_;
        added.buffer = bgfx::createDynamicVertexBuffer(vertices, layout, BGFX_BUFFER_COMPUTE_READ_WRITE);
    }
    else
    {
        // Both streams at rest where no target moves them; where one does, a write comes before the first draw.
        const bgfx::Memory* memory = bgfx::alloc(uint32_t(staging_.size()) * STREAMS_PER_MODEL);
        for(uint32_t stream = 0; stream < STREAMS_PER_MODEL; ++stream)
        {
            std::memcpy(memory->data + stream * staging_.size(), staging_.data(), staging_.size());
        }
        added.buffer = bgfx::createDynamicVertexBuffer(memory, layout);
    }
    // The lowest slot is taken first.
    for(uint32_t slot = added.capacity; slot > 0; --slot)
    {
        added.free_slots.push_back(slot - 1);
    }
    const auto place = std::find_if(pages_.begin(),
                                    pages_.end(),
                                    [](const page& held)
                                    {
                                        return !bgfx::isValid(held.buffer);
                                    });
    const auto index = uint32_t(place - pages_.begin());
    if(place == pages_.end())
    {
        pages_.push_back(std::move(added));
    }
    else
    {
        *place = std::move(added);
    }
    return index;
}

auto morph_mesh_streams::acquire() -> morph_stream_slot
{
    // The fullest page with room: the others can empty and go.
    const page* fullest = nullptr;
    for(const auto& held : pages_)
    {
        if(!held.free_slots.empty() && (fullest == nullptr || held.free_slots.size() < fullest->free_slots.size()))
        {
            fullest = &held;
        }
    }
    const uint32_t index = fullest != nullptr ? uint32_t(fullest - pages_.data()) : add_page();
    auto& free_slots = pages_[index].free_slots;
    const morph_stream_slot at{index, free_slots.back()};
    free_slots.pop_back();
    ++model_count_;
    expected_count_ -= std::min(expected_count_, 1u);
    return at;
}

void morph_mesh_streams::release(const morph_stream_slot& at)
{
    auto& held = pages_[at.page];
    held.free_slots.push_back(at.slot);
    --model_count_;
    if(held.free_slots.size() == held.capacity)
    {
        gpu_resource::destroy_handle(held.buffer);
        held = {};
    }
}

auto morph_mesh_streams::take_needs_rest(uint32_t page) -> bool
{
    return std::exchange(pages_[page].needs_rest, false);
}

void morph_mesh_streams::write_on_cpu(const morph_stream_slot& at, uint32_t stream, hpp::span<const float> weights)
{
    // Every vertex a target moves is written, so nothing is left of the model before.
    accumulate_morph_deltas(*targets_, weights, sums_);
    write_morphed_vertices(*targets_, mesh_->get_vertex_format(), mesh_->get_system_vb(), sums_, staging_.data());
    // One upload, of the first vertex a target moves to the last.
    const uint32_t first = targets_->morphed_vertices.front();
    const uint32_t count = targets_->morphed_vertices.back() + 1 - first;
    const uint32_t stride = get_morph_deform_layout().getStride();
    const auto written = get_stream(at, stream);
    bgfx::update(written.buffer, written.first_vertex + first, bgfx::copy(staging_.data() + size_t(first) * stride, count * stride));
}

auto morph_mesh_streams::make_binding(const morph_stream_slot& at, uint32_t current, uint32_t previous) const -> morph_deform_binding
{
    morph_deform_binding binding;
    binding.deformed_mesh = mesh_.get();
    binding.current = get_stream(at, current);
    binding.previous = get_stream(at, previous);
    binding.rest_layout = rest_layout_;
    binding.previous_layout = previous_layout_;
    binding.is_shader_readable = is_written_by_compute_;
    return binding;
}

} // namespace unravel
