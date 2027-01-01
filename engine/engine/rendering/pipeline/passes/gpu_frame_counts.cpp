#include "gpu_frame_counts.h"
#include "pass_helpers.h"
#include "shader_print.h"

#include <engine/assets/asset_manager.h>
#include <engine/engine.h>
#include <engine/rendering/gpu_resource_utils.h>

#include <graphics/graphics.h>
#include <graphics/render_pass.h>
#include <graphics/utils/bgfx_utils.h>
#include <math/math.h>

#include <hpp/string_view.hpp>

#include <algorithm>
#include <cstring>
#include <utility>
#include <vector>

namespace unravel
{
namespace
{
/// The stages of cs_add_counts.eshader.
constexpr uint8_t ADD_COUNTERS_STAGE = 0;
constexpr uint8_t ADD_COUNTS_STAGE = 1;
/// Those of cs_print_counts.eshader.
constexpr uint8_t PRINT_COUNTS_STAGE = 0;
constexpr uint8_t PRINT_TEXT_STAGE = 1;
/// The symbols of a label in fours, COUNT_LABEL_CHUNKS of cs_print_counts.eshader.
constexpr size_t PRINT_LABEL_CHUNKS = 4;
constexpr size_t PRINT_LABEL_SYMBOLS = PRINT_LABEL_CHUNKS * 4;
/// The most symbols of a row: a label, two numbers of ten digits and four symbols between them.
constexpr uint32_t PRINT_ROW_SYMBOLS = uint32_t(PRINT_LABEL_SYMBOLS) + 2 * 10 + 4;
/// The registers of u_print_row.
constexpr size_t PRINT_ROW_REGISTERS = 2;

constexpr uint32_t GPU_COUNT_BUFFER_WORDS = gpu_count_words * uint32_t(gpu_count_source::count);

auto get_counts_shader(const char* name) -> asset_handle<gfx::shader>
{
    auto& am = engine::context().get_cached<asset_manager>();
    return am.get_asset<gfx::shader>(std::string("engine:/data/shaders/gpu_counts/") + name + ".eshader");
}

/// A row that cs_print_counts.eshader prints.
struct print_row
{
    gpu_count_source source;
    /// gpu_count_*.
    uint32_t count;
    hpp::string_view label;
    /// A number of the CPU's: how many a count of what was drawn is out of, or what the total starts from.
    uint32_t known = 0;
};

/// The rows of every source in the order they are printed. Plants are never lost, nor coarser than asked.
constexpr std::array<print_row, 10> PRINT_ROWS = {{
    {gpu_count_source::clusters, gpu_count_drawn, "Clusters"},
    {gpu_count_source::clusters, gpu_count_triangles, "Triangles"},
    {gpu_count_source::clusters, gpu_count_lost, "Lost Triangles"},
    {gpu_count_source::clusters, gpu_count_error, "Error Raised"},
    {gpu_count_source::shadow_clusters, gpu_count_drawn, "Shadow Clusters"},
    {gpu_count_source::shadow_clusters, gpu_count_triangles, "Shadow Triangles"},
    {gpu_count_source::shadow_clusters, gpu_count_lost, "Shadow Lost"},
    {gpu_count_source::shadow_clusters, gpu_count_error, "Shadow Error"},
    {gpu_count_source::plants, gpu_count_drawn, "Plants"},
    {gpu_count_source::plants, gpu_count_triangles, "Plant Triangles"},
}};
/// The row below them: the triangles of everything.
constexpr print_row PRINT_TOTAL_ROW{gpu_count_source::count, gpu_count_words, "Total Triangles"};

/// The symbol codes of @p label for u_print_label.
auto make_print_label(hpp::string_view label) -> std::array<math::vec4, PRINT_LABEL_CHUNKS>
{
    std::array<math::vec4, PRINT_LABEL_CHUNKS> codes;
    codes.fill(math::vec4(0.0f));
    for(size_t i = 0; i < (std::min)(label.size(), PRINT_LABEL_SYMBOLS); ++i)
    {
        codes[i / 4][int(i % 4)] = float(label[i]);
    }
    return codes;
}

auto make_draw_counts(const std::vector<uint8_t>& bytes) -> gpu_draw_counts
{
    std::array<uint32_t, GPU_COUNT_BUFFER_WORDS> words{};
    std::memcpy(words.data(), bytes.data(), sizeof(words));
    gpu_draw_counts counts;
    for(size_t i = 0; i < counts.sources.size(); ++i)
    {
        const uint32_t* source = words.data() + i * gpu_count_words;
        counts.sources[i] = {source[gpu_count_drawn],
                             source[gpu_count_triangles],
                             source[gpu_count_lost],
                             (std::max)(math::uintBitsToFloat(source[gpu_count_error]), 1.0f)};
    }
    return counts;
}
} // namespace

void gpu_source_counts::add(const gpu_source_counts& other)
{
    drawn += other.drawn;
    triangles += other.triangles;
    lost_triangles += other.lost_triangles;
    error_raised = (std::max)(error_raised, other.error_raised);
}

auto gpu_draw_counts::get(gpu_count_source source) const -> const gpu_source_counts&
{
    return sources[size_t(source)];
}

auto gpu_draw_counts::get_triangles() const -> uint32_t
{
    uint32_t triangles = 0;
    for(const auto& source : sources)
    {
        triangles += source.triangles;
    }
    return triangles;
}

void gpu_draw_counts::add(const gpu_draw_counts& other)
{
    for(size_t i = 0; i < sources.size(); ++i)
    {
        sources[i].add(other.sources[i]);
    }
}

void gpu_frame_counts::count_programs::cache_uniforms()
{
    cache_uniform(add.get(), u_add_counts, "u_add_counts", bgfx::UniformType::Vec4);
    cache_uniform(print.get(), u_print_row, "u_print_row", bgfx::UniformType::Vec4, uint16_t(PRINT_ROW_REGISTERS));
    cache_uniform(print.get(), u_print_label, "u_print_label", bgfx::UniformType::Vec4, uint16_t(PRINT_LABEL_CHUNKS));
}

gpu_frame_counts::~gpu_frame_counts()
{
    gpu_resource::destroy_handle(counts_);
}

void gpu_frame_counts::load_programs()
{
    if(programs_.add)
    {
        return;
    }
    // Uniforms before programs: the OpenGL renderer wires a program's uniforms at link time.
    programs_.cache_uniforms();
    programs_.add = std::make_unique<gpu_program>(get_counts_shader("cs_add_counts"));
    programs_.print = std::make_unique<gpu_program>(get_counts_shader("cs_print_counts"));
    clear_.init(engine::context());
}

auto gpu_frame_counts::has_counts() const -> bool
{
    return std::any_of(run_sources_.begin(),
                       run_sources_.end(),
                       [](const run_source& source)
                       {
                           return source.is_added;
                       });
}

void gpu_frame_counts::request_readback()
{
    last_ = std::make_shared<hpp::optional<gpu_draw_counts>>();
    is_readback_requested_ = true;
}

void gpu_frame_counts::request_print(uint32_t device_triangles)
{
    is_print_requested_ = true;
    // Two may ask for one run, and only one of them know the device's.
    requested_device_triangles_ = (std::max)(requested_device_triangles_, device_triangles);
}

void gpu_frame_counts::begin_run()
{
    is_counting_ = false;
    is_printing_ = false;
    if(!is_print_requested_ && !is_readback_requested_)
    {
        return;
    }
    load_programs();
    if(!begin_program(programs_.add) || !clear_.begin())
    {
        return;
    }
    is_counting_ = true;
    is_printing_ = std::exchange(is_print_requested_, false);
    device_triangles_ = std::exchange(requested_device_triangles_, 0);
    reads_back_ = std::exchange(is_readback_requested_, false);
    run_sources_ = {};
    if(!bgfx::isValid(counts_))
    {
        counts_ = gpu_resource::make_uint_buffer(GPU_COUNT_BUFFER_WORDS);
    }
    const gfx::render_pass pass("GPU Counts/Clear");
    clear_.dispatch(pass.id, counts_, 0, GPU_COUNT_BUFFER_WORDS);
}

void gpu_frame_counts::add(bgfx::ViewId view, gpu_count_source source, const cull_counts& counted)
{
    run_source& added = run_sources_[size_t(source)];
    added.is_added = true;
    added.tested += counted.tested;
    bgfx::setBuffer(ADD_COUNTERS_STAGE, counted.counters, bgfx::Access::Read);
    bgfx::setBuffer(ADD_COUNTS_STAGE, counts_, bgfx::Access::ReadWrite);
    const uint32_t word = gpu_count_words * uint32_t(source);
    gfx::set_uniform(programs_.u_add_counts,
                     math::vec4(float(counted.first), float(word), counted.has_all ? 1.0f : 0.0f, float(counted.drawn_otherwise)));
    gfx::dispatch(view, programs_.add->native_handle(), 1, 1, 1);
    programs_.add->end();
}

void gpu_frame_counts::read_back()
{
    if(!std::exchange(reads_back_, false))
    {
        return;
    }
    if(!has_counts())
    {
        *last_ = gpu_draw_counts{};
        return;
    }
    readBuffer(counts_,
               GPU_COUNT_BUFFER_WORDS * sizeof(uint32_t),
               [last = last_](std::vector<uint8_t>&& bytes)
               {
                   *last = make_draw_counts(bytes);
               });
}

void gpu_frame_counts::print(shader_print& text, const usize32_t& view_size)
{
    if(!is_printing_ || !has_counts() || !begin_program(programs_.print))
    {
        return;
    }
    text.begin_frame(view_size);
    std::vector<print_row> rows;
    for(print_row row : PRINT_ROWS)
    {
        const run_source& source = run_sources_[size_t(row.source)];
        if(source.is_added)
        {
            row.known = source.tested;
            rows.push_back(row);
        }
    }
    if(device_triangles_ > 0)
    {
        rows.push_back(PRINT_TOTAL_ROW);
        rows.back().known = device_triangles_;
    }
    const gfx::render_pass pass("GPU Counts/Print");
    // The dispatches of a view run one after another: each row finds where the one before ended.
    for(const print_row& row : rows)
    {
        const bool is_last = &row == &rows.back();
        const std::array<math::vec4, PRINT_ROW_REGISTERS> about{
            math::vec4(float(row.source), float(row.count), is_last ? 1.0f : 0.0f, 0.0f),
            math::vec4(split_halves(row.known), 0.0f, 0.0f)};
        const auto label = make_print_label(row.label);
        bgfx::setBuffer(PRINT_COUNTS_STAGE, counts_, bgfx::Access::Read);
        text.bind(PRINT_TEXT_STAGE, PRINT_ROW_SYMBOLS);
        gfx::set_uniform(programs_.u_print_row, about.data(), uint16_t(about.size()));
        gfx::set_uniform(programs_.u_print_label, label.data(), uint16_t(label.size()));
        gfx::dispatch(pass.id, programs_.print->native_handle(), 1, 1, 1);
    }
    programs_.print->end();
}

auto gpu_frame_counts::get_last() const -> const hpp::optional<gpu_draw_counts>&
{
    return *last_;
}

} // namespace unravel
