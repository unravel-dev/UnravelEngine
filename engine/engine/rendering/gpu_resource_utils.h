#pragma once

#include <bgfx/bgfx.h>
#include <graphics/device_caps.h>

#include <algorithm>
#include <cstdint>
#include <vector>

/**
 * @file gpu_resource_utils.h
 * @brief Small bgfx resource helpers shared by the passes and systems that own raw handles.
 */

namespace unravel::gpu_resource
{

/// The layout of a buffer the shaders read as a flat array of vec4 (BUFFER_RO(_, vec4, _)).
inline auto get_vec4_layout() -> const bgfx::VertexLayout&
{
    static const bgfx::VertexLayout layout = []()
    {
        bgfx::VertexLayout decl;
        decl.begin().add(bgfx::Attrib::TexCoord0, 4, bgfx::AttribType::Float).end();
        return decl;
    }();
    return layout;
}

/// How much a GPU resource grows by when its content outgrows it.
constexpr uint32_t CAPACITY_GROWTH_FACTOR = 2;

/**
 * @brief The capacity a GPU resource that holds @p current elements takes to hold @p required: at least that many,
 * at least CAPACITY_GROWTH_FACTOR times @p current, so content that grows a little every frame does not create the
 * resource every frame, and never below @p minimum.
 */
constexpr auto grow_capacity(uint32_t current, uint32_t required, uint32_t minimum) -> uint32_t
{
    const uint32_t grown = current * CAPACITY_GROWTH_FACTOR;
    const uint32_t larger = required > grown ? required : grown;
    return larger > minimum ? larger : minimum;
}

/// A buffer of @p count words (uint) that compute shaders read and write (BUFFER_RW(name, uint, stage)), and pixel
/// shaders read.
inline auto make_uint_buffer(uint32_t count) -> bgfx::DynamicIndexBufferHandle
{
    return bgfx::createDynamicIndexBuffer(count, BGFX_BUFFER_COMPUTE_READ_WRITE | BGFX_BUFFER_INDEX32);
}

/**
 * @brief A static buffer of rows of four words, floats and uints mixed, that compute shaders read whole rows of
 *        (BUFFER_RO(name, uvec4, stage)).
 *
 * On Direct3D bgfx types a buffer's view by how the buffer is made: vec4 for a vertex buffer, uint for an index buffer,
 * and uvec4 for one that may hold the arguments of indirect draws. This one carries that flag for the view alone. A typed
 * view holds at most 2^27 rows there (get_max_uint4_buffer_bytes).
 */
inline auto make_uint4_buffer(const bgfx::Memory* rows) -> bgfx::VertexBufferHandle
{
    return bgfx::createVertexBuffer(rows, get_vec4_layout(), BGFX_BUFFER_COMPUTE_READ | BGFX_BUFFER_DRAW_INDIRECT);
}

/// An empty make_uint4_buffer of @p row_count rows whose rows bgfx::update changes a part at a time.
inline auto make_dynamic_uint4_buffer(uint32_t row_count) -> bgfx::DynamicVertexBufferHandle
{
    return bgfx::createDynamicVertexBuffer(row_count, get_vec4_layout(), BGFX_BUFFER_COMPUTE_READ | BGFX_BUFFER_DRAW_INDIRECT);
}

/// Such a buffer of @p row_count rows that compute shaders write (BUFFER_WO, BUFFER_RW) and shaders read.
inline auto make_compute_uint4_buffer(uint32_t row_count) -> bgfx::DynamicVertexBufferHandle
{
    return bgfx::createDynamicVertexBuffer(row_count, get_vec4_layout(), BGFX_BUFFER_COMPUTE_READ_WRITE | BGFX_BUFFER_DRAW_INDIRECT);
}

/// The most bytes such a buffer holds on this device, less the row bgfx adds to a dynamic one.
inline auto get_max_uint4_buffer_bytes() -> uint64_t
{
    constexpr uint64_t max_view_bytes = (uint64_t(1) << 27) * 4 * sizeof(uint32_t);
    const gfx::device_caps& caps = gfx::get_device_caps();
    const bool is_direct3d = caps.renderer == bgfx::RendererType::Direct3D11 || caps.renderer == bgfx::RendererType::Direct3D12;
    const uint64_t most = is_direct3d ? std::min<uint64_t>(caps.max_storage_buffer_size, max_view_bytes) : caps.max_storage_buffer_size;
    constexpr uint64_t row_bytes = 4 * sizeof(uint32_t);
    return most > row_bytes ? most / row_bytes * row_bytes - row_bytes : 0;
}

/// A static buffer of the @p size bytes at @p data that compute shaders read as uints (BUFFER_RO(name, uint, stage)), one 0
/// when there are none: a binding needs an entry.
inline auto make_uint_table(const void* data, uint32_t size) -> bgfx::IndexBufferHandle
{
    static constexpr uint32_t none = 0;
    const bool is_empty = data == nullptr || size == 0;
    return bgfx::createIndexBuffer(is_empty ? bgfx::copy(&none, uint32_t(sizeof(none))) : bgfx::copy(data, size),
                                   BGFX_BUFFER_COMPUTE_READ | BGFX_BUFFER_INDEX32);
}

/// make_uint_table of @p data.
template<typename T>
auto make_uint_table(const std::vector<T>& data) -> bgfx::IndexBufferHandle
{
    return make_uint_table(data.data(), uint32_t(data.size() * sizeof(T)));
}

/// Destroys a bgfx handle when it is valid and invalidates it.
template<typename Handle>
void destroy_handle(Handle& handle)
{
    if(bgfx::isValid(handle))
    {
        bgfx::destroy(handle);
        handle = {bgfx::kInvalidHandle};
    }
}

} // namespace unravel::gpu_resource
