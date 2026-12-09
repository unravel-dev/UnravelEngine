#include "nav_voxel_cache.h"

#include <compression/compression.h>

#include <Recast.h>
#include <RecastAlloc.h>

#include <cstring>
#include <string>

namespace unravel
{
namespace
{
/// "NVXC": the first word of a voxel cache.
constexpr uint32_t cache_magic = 0x4358564Eu;
/// The layout of what follows the header; another version reads as damaged, and the tile rebuilds from its sources.
constexpr uint32_t cache_version = 1;
/// The most bytes a cache unpacks to: far above the largest tile's field, so a damaged size reads as damaged rather than
/// asking for gigabytes.
constexpr uint32_t cache_max_raw_bytes = 256u << 20u;

/// What precedes the compressed body.
struct cache_header
{
    uint32_t magic = cache_magic;
    uint32_t version = cache_version;
    uint32_t codec = 0;
    uint32_t raw_size = 0;
};

/// The field's numbers, first in the compressed body. Its arrays follow, each whole: the span count of each cell, then
/// each span's y, its connections (three bytes), its height and its area.
struct field_numbers
{
    int32_t width = 0;
    int32_t height = 0;
    int32_t span_count = 0;
    int32_t walkable_height = 0;
    int32_t walkable_climb = 0;
    int32_t border_size = 0;
    float bmin[3]{};
    float bmax[3]{};
    float cs = 0.0f;
    float ch = 0.0f;
};

void append(std::vector<uint8_t>& out, const void* data, size_t size)
{
    const auto* bytes = static_cast<const uint8_t*>(data);
    out.insert(out.end(), bytes, bytes + size);
}

/// Reads @p size bytes at @p offset of @p data into @p into, moving the offset; false past the end.
auto take(const std::vector<uint8_t>& data, size_t& offset, void* into, size_t size) -> bool
{
    if(offset + size > data.size())
    {
        return false;
    }
    std::memcpy(into, data.data() + offset, size);
    offset += size;
    return true;
}

void free_field_arrays(rcCompactHeightfield& field)
{
    rcFree(field.cells);
    rcFree(field.spans);
    rcFree(field.dist);
    rcFree(field.areas);
    field.cells = nullptr;
    field.spans = nullptr;
    field.dist = nullptr;
    field.areas = nullptr;
    field.spanCount = 0;
}
} // namespace

auto make_nav_voxel_cache(const rcCompactHeightfield& field) -> std::vector<uint8_t>
{
    field_numbers numbers;
    numbers.width = field.width;
    numbers.height = field.height;
    numbers.span_count = field.spanCount;
    numbers.walkable_height = field.walkableHeight;
    numbers.walkable_climb = field.walkableClimb;
    numbers.border_size = field.borderSize;
    std::memcpy(numbers.bmin, field.bmin, sizeof(numbers.bmin));
    std::memcpy(numbers.bmax, field.bmax, sizeof(numbers.bmax));
    numbers.cs = field.cs;
    numbers.ch = field.ch;

    const size_t cell_count = size_t(field.width) * size_t(field.height);
    const size_t span_count = size_t(field.spanCount);
    std::vector<uint8_t> raw;
    raw.reserve(sizeof(numbers) + cell_count + span_count * 7);
    append(raw, &numbers, sizeof(numbers));
    for(size_t i = 0; i < cell_count; ++i)
    {
        raw.push_back(uint8_t(field.cells[i].count));
    }
    for(size_t i = 0; i < span_count; ++i)
    {
        const uint16_t y = field.spans[i].y;
        append(raw, &y, sizeof(y));
    }
    for(size_t i = 0; i < span_count; ++i)
    {
        const uint32_t con = field.spans[i].con;
        raw.push_back(uint8_t(con));
        raw.push_back(uint8_t(con >> 8u));
        raw.push_back(uint8_t(con >> 16u));
    }
    for(size_t i = 0; i < span_count; ++i)
    {
        raw.push_back(uint8_t(field.spans[i].h));
    }
    append(raw, field.areas, span_count);

    thread_local compression::compressor compressor(compression::level::fast);
    cache_header header;
    header.codec = compression::get_codec_id();
    header.raw_size = uint32_t(raw.size());
    std::vector<uint8_t> bytes(sizeof(header) + compressor.get_bound(raw.size()));
    std::string error;
    const size_t packed =
        compressor.compress(raw.data(), raw.size(), bytes.data() + sizeof(header), bytes.size() - sizeof(header), error);
    if(packed == 0)
    {
        return {};
    }
    std::memcpy(bytes.data(), &header, sizeof(header));
    bytes.resize(sizeof(header) + packed);
    return bytes;
}

auto read_nav_voxel_cache(const std::vector<uint8_t>& bytes, rcCompactHeightfield& field) -> bool
{
    cache_header header;
    if(bytes.size() < sizeof(header))
    {
        return false;
    }
    std::memcpy(&header, bytes.data(), sizeof(header));
    if(header.magic != cache_magic || header.version != cache_version || header.codec != compression::get_codec_id() ||
       header.raw_size > cache_max_raw_bytes)
    {
        return false;
    }
    std::vector<uint8_t> raw(header.raw_size);
    thread_local compression::decompressor decompressor;
    if(!decompressor.decompress(bytes.data() + sizeof(header), bytes.size() - sizeof(header), raw.data(), raw.size()))
    {
        return false;
    }

    size_t offset = 0;
    field_numbers numbers;
    if(!take(raw, offset, &numbers, sizeof(numbers)) || numbers.width < 0 || numbers.height < 0 ||
       numbers.span_count < 0)
    {
        return false;
    }
    const size_t cell_count = size_t(numbers.width) * size_t(numbers.height);
    const size_t span_count = size_t(numbers.span_count);
    if(raw.size() != sizeof(numbers) + cell_count + span_count * 7)
    {
        return false;
    }

    free_field_arrays(field);
    field.width = numbers.width;
    field.height = numbers.height;
    field.spanCount = numbers.span_count;
    field.walkableHeight = numbers.walkable_height;
    field.walkableClimb = numbers.walkable_climb;
    field.borderSize = numbers.border_size;
    field.maxDistance = 0;
    field.maxRegions = 0;
    std::memcpy(field.bmin, numbers.bmin, sizeof(field.bmin));
    std::memcpy(field.bmax, numbers.bmax, sizeof(field.bmax));
    field.cs = numbers.cs;
    field.ch = numbers.ch;
    field.cells = static_cast<rcCompactCell*>(rcAlloc(sizeof(rcCompactCell) * (cell_count > 0 ? cell_count : 1), RC_ALLOC_PERM));
    field.spans = static_cast<rcCompactSpan*>(rcAlloc(sizeof(rcCompactSpan) * (span_count > 0 ? span_count : 1), RC_ALLOC_PERM));
    field.areas = static_cast<unsigned char*>(rcAlloc(span_count > 0 ? span_count : 1, RC_ALLOC_PERM));
    if(field.cells == nullptr || field.spans == nullptr || field.areas == nullptr)
    {
        free_field_arrays(field);
        return false;
    }

    const uint8_t* counts = raw.data() + offset;
    uint32_t index = 0;
    for(size_t i = 0; i < cell_count; ++i)
    {
        field.cells[i].index = index;
        field.cells[i].count = counts[i];
        index += counts[i];
    }
    if(index != span_count)
    {
        free_field_arrays(field);
        return false;
    }
    offset += cell_count;
    const uint8_t* ys = raw.data() + offset;
    const uint8_t* cons = ys + span_count * 2;
    const uint8_t* heights = cons + span_count * 3;
    const uint8_t* areas = heights + span_count;
    for(size_t i = 0; i < span_count; ++i)
    {
        uint16_t y = 0;
        std::memcpy(&y, ys + i * 2, sizeof(y));
        auto& span = field.spans[i];
        span.y = y;
        span.reg = 0;
        span.con = uint32_t(cons[i * 3]) | (uint32_t(cons[i * 3 + 1]) << 8u) | (uint32_t(cons[i * 3 + 2]) << 16u);
        span.h = heights[i];
    }
    std::memcpy(field.areas, areas, span_count);
    return true;
}

} // namespace unravel
