#include "terrain_layers.h"

#include <engine/assets/impl/asset_reader.h>
#include <engine/engine.h>
#include <engine/threading/threader.h>

#include <graphics/format.h>
#include <graphics/utils/bgfx_utils.h>
#include <logging/logging.h>

#define XXH_INLINE_ALL
#include <filesystem/xxhash.h>

#include <bimg/bimg.h>
#include <bimg/encode.h>
#include <bx/allocator.h>
#include <bx/error.h>

#include <algorithm>
#include <cmath>

namespace unravel
{

/// A layer's texture as its cooked file holds it; null with the reason when it could not be read.
struct terrain_layer_arrays::read_image
{
    ImagePtr image;
    std::string problem;
    /// The compiled file read, which did not exist yet: the texture is still being compiled.
    fs::path awaited;
};

struct terrain_layer_arrays::array_state
{
    kind which{kind::albedo};
    /// One per layer; invalid for a layer without a texture of this kind.
    std::vector<tpp::job_shared_future<std::shared_ptr<read_image>>> reads;
    gfx::texture::ptr texture;
};

namespace
{
/// The allocator bimg encodes the stand-in blocks with.
auto get_layer_allocator() -> bx::AllocatorI*
{
    static bx::DefaultAllocator allocator;
    return &allocator;
}

/// What a layer without a texture of the kind draws: mid grey at full height, and a flat normal in every layout the
/// shader reads (xy in red and green, z in blue, y in alpha).
constexpr uint8_t STAND_IN_ALBEDO[4] = {128, 128, 128, 255};
constexpr uint8_t STAND_IN_NORMAL[4] = {128, 128, 255, 128};

auto get_texture(const terrain_layer& layer, terrain_layer_arrays::kind which) -> const asset_handle<gfx::texture>&
{
    return which == terrain_layer_arrays::kind::albedo ? layer.albedo : layer.normal;
}

auto hash_texture_key(uint64_t seed, const asset_handle<gfx::texture>& texture) -> uint64_t
{
    const std::string key = texture.id();
    seed = XXH3_64bits_withSeed(key.data(), key.size(), seed);
    // A texture compiled again loads as a new version: its array is made again.
    const uintptr_t version = texture.version();
    return XXH3_64bits_withSeed(&version, sizeof(version), seed);
}

/// Reads the cooked file of the texture @p key on the calling thread.
auto read_cooked_image(const std::string& key) -> std::shared_ptr<terrain_layer_arrays::read_image>
{
    auto result = std::make_shared<terrain_layer_arrays::read_image>();
    const fs::path path = asset_reader::resolve_compiled_path(key);
    uint32_t size = 0;
    void* data = ::load(bx::FilePath(path.string().c_str()), &size);
    if(data == nullptr)
    {
        // With its source beside it (in the editor) the texture is still being compiled; without, it is missing.
        fs::error_code ec;
        if(fs::exists(fs::resolve_protocol(key), ec))
        {
            result->problem = "The texture is not compiled yet, so the layer draws flat until it is.";
            result->awaited = path;
        }
        else
        {
            result->problem = "The texture has no compiled file, so the layer draws flat.";
        }
        return result;
    }
    result->image = ::imageParseShared(data, size);
    ::unload(data);
    if(!result->image)
    {
        result->problem = "The texture's compiled file could not be read, so the layer draws flat.";
    }
    else if(result->image->m_cubeMap || result->image->m_depth > 1 || result->image->m_numLayers > 1)
    {
        result->image.reset();
        result->problem = "The texture is a cube map, a volume or an array, so the layer draws flat. A layer needs a "
                          "flat image.";
    }
    return result;
}

/// Whether @p image can share an array with @p reference: the same format, size and mips.
auto is_same_array_layout(const bimg::ImageContainer& image, const bimg::ImageContainer& reference) -> bool
{
    return image.m_format == reference.m_format && image.m_width == reference.m_width &&
           image.m_height == reference.m_height && image.m_numMips == reference.m_numMips && image.m_srgb == reference.m_srgb;
}

/// A mip of @p width by @p height in @p format whose every texel is @p rgba.
auto make_constant_mip(bimg::TextureFormat::Enum format, uint32_t width, uint32_t height, const uint8_t (&rgba)[4])
    -> const bgfx::Memory*
{
    const bimg::ImageBlockInfo& block = bimg::getBlockInfo(format);
    const uint32_t block_width = std::max<uint32_t>(block.blockWidth, 1u);
    const uint32_t block_height = std::max<uint32_t>(block.blockHeight, 1u);
    const uint32_t blocks_x = std::max<uint32_t>((width + block_width - 1) / block_width, block.minBlockX);
    const uint32_t blocks_y = std::max<uint32_t>((height + block_height - 1) / block_height, block.minBlockY);
    const uint32_t block_bytes = bimg::isCompressed(format) ? block.blockSize : block.bitsPerPixel / 8u;
    // One block of the colour, in the format, repeated over the mip.
    std::vector<uint8_t> source(size_t(block_width) * block_height * 4u);
    for(size_t texel = 0; texel < size_t(block_width) * block_height; ++texel)
    {
        std::copy(std::begin(rgba), std::end(rgba), source.begin() + std::ptrdiff_t(texel * 4u));
    }
    std::vector<uint8_t> encoded(std::max<uint32_t>(block_bytes, 1u));
    if(bimg::isCompressed(format))
    {
        // bimg reads the error it is given: it takes no null one.
        bx::Error error;
        bimg::imageEncodeFromRgba8(get_layer_allocator(), encoded.data(), source.data(), block_width, block_height, 1, format, bimg::Quality::Fastest, &error);
        if(!error.isOk())
        {
            APPLOG_WARNING("A terrain layer's flat stand-in could not be encoded in {}, so it draws black.",
                           gfx::to_string(bgfx::TextureFormat::Enum(format)));
        }
    }
    else
    {
        bimg::imageConvert(get_layer_allocator(), encoded.data(), format, source.data(), bimg::TextureFormat::RGBA8, 1, 1, 1);
    }
    const uint32_t count = blocks_x * blocks_y;
    const bgfx::Memory* memory = bgfx::alloc(count * uint32_t(encoded.size()));
    for(uint32_t i = 0; i < count; ++i)
    {
        std::copy(encoded.begin(), encoded.end(), memory->data + size_t(i) * encoded.size());
    }
    return memory;
}

/// The image every layer of an array takes its format and size from, and its layer: the first layer's that could be
/// read.
auto find_reference(const terrain_layer_arrays::array_state& state, size_t& layer) -> ImagePtr
{
    for(layer = 0; layer < state.reads.size(); ++layer)
    {
        const auto& read = state.reads[layer];
        if(read.valid() && read.get() && read.get()->image)
        {
            return read.get()->image;
        }
    }
    return nullptr;
}

/// Why @p image cannot share the array of @p reference (the texture of layer @p reference_layer), in full sentences.
auto describe_layout_mismatch(const bimg::ImageContainer& image,
                              const bimg::ImageContainer& reference,
                              size_t reference_layer,
                              terrain_layer_arrays::kind which) -> std::string
{
    const auto describe = [](const bimg::ImageContainer& of)
    {
        return fmt::format("{} x {} in {}{} with {} {}",
                           of.m_width,
                           of.m_height,
                           gfx::to_string(bgfx::TextureFormat::Enum(of.m_format)),
                           of.m_srgb ? " (sRGB)" : "",
                           of.m_numMips,
                           of.m_numMips == 1 ? "mip" : "mips");
    };
    return fmt::format("The texture is {}. Every layer's {} texture must match the one of layer {}: {}. The layer draws "
                       "flat until it does.",
                       describe(image),
                       which == terrain_layer_arrays::kind::albedo ? "Albedo" : "Normal",
                       reference_layer,
                       describe(reference));
}
} // namespace

auto has_far_size(const terrain_layer& layer) -> bool
{
    // A far size the same as the near one changes nothing: it is left out, so the layer reads once.
    return layer.far_size > 0.0f && std::abs(std::max(layer.far_size, 0.01f) - std::max(layer.size, 0.01f)) > 0.001f;
}

auto is_read_twice(const terrain_layer& layer) -> bool
{
    return layer.break_up_tiling || has_far_size(layer);
}

auto make_terrain_layer_params(const std::vector<terrain_layer>& layers) -> terrain_layer_params
{
    terrain_layer_params params;
    for(size_t index = 0; index < MAX_TERRAIN_LAYERS; ++index)
    {
        params[index * 2] = math::vec4(1.0f, 1.0f, 0.0f, 0.0f);
        params[index * 2 + 1] = math::vec4(1.0f, 0.0f, 0.0f, 0.0f);
    }
    for(size_t index = 0; index < std::min(layers.size(), MAX_TERRAIN_LAYERS); ++index)
    {
        const auto& layer = layers[index];
        const float size = std::max(layer.size, 0.01f);
        params[index * 2] = math::vec4(1.0f / size, layer.roughness, layer.normal_strength, layer.break_up_tiling ? 1.0f : 0.0f);
        const float angle = math::radians(layer.rotation);
        params[index * 2 + 1] = math::vec4(std::cos(angle),
                                           std::sin(angle),
                                           has_far_size(layer) ? 1.0f / std::max(layer.far_size, 0.01f) : 0.0f,
                                           std::max(layer.far_distance, 1.0f));
    }
    return params;
}

auto terrain_layer_arrays::get_key(const std::vector<terrain_layer>& layers) -> uint64_t
{
    uint64_t key = XXH3_64bits("terrain_layer_arrays", 20);
    for(const auto& layer : layers)
    {
        key = hash_texture_key(key, layer.albedo);
        key = hash_texture_key(key, layer.normal);
    }
    return key;
}

terrain_layer_arrays::terrain_layer_arrays(const std::vector<terrain_layer>& layers)
    : source_key_(get_key(layers))
{
    const size_t count = std::clamp<size_t>(layers.size(), 1, MAX_TERRAIN_LAYERS);
    for(auto& problems : problems_)
    {
        problems.assign(count, {});
    }
    auto& pool = *engine::context().get_cached<threader>().pool;
    for(const kind which : {kind::albedo, kind::normal})
    {
        auto state = std::make_unique<array_state>();
        state->which = which;
        state->reads.resize(count);
        for(size_t index = 0; index < std::min(layers.size(), count); ++index)
        {
            const std::string key = get_texture(layers[index], which).id();
            if(key.empty())
            {
                continue;
            }
            state->reads[index] = pool.schedule("Reading Terrain Layer",
                                                [key]()
                                                {
                                                    return read_cooked_image(key);
                                                })
                                      .share();
        }
        arrays_.push_back(std::move(state));
    }
}

terrain_layer_arrays::~terrain_layer_arrays() = default;

auto terrain_layer_arrays::prepare() -> bool
{
    if(is_made_)
    {
        return true;
    }
    for(const auto& state : arrays_)
    {
        for(const auto& read : state->reads)
        {
            if(read.valid() && !read.is_ready())
            {
                return false;
            }
        }
    }
    for(auto& state : arrays_)
    {
        const auto& stand_in = state->which == kind::albedo ? STAND_IN_ALBEDO : STAND_IN_NORMAL;
        auto& problems = problems_[size_t(state->which)];
        size_t reference_layer = 0;
        const ImagePtr reference = find_reference(*state, reference_layer);
        const auto format = reference ? reference->m_format : bimg::TextureFormat::RGBA8;
        const uint32_t width = reference ? reference->m_width : 4u;
        const uint32_t height = reference ? reference->m_height : 4u;
        const uint8_t mips = reference ? reference->m_numMips : uint8_t(1);
        const uint16_t layers = uint16_t(state->reads.size());
        uint64_t flags = BGFX_SAMPLER_NONE;
        if(reference)
        {
            flags = imageGetTextureFlags(*reference, flags);
        }
        gfx::texture_desc desc;
        desc.size = {width, height};
        desc.format = bgfx::TextureFormat::Enum(format);
        desc.flags = flags;
        desc.has_mips = mips > 1;
        desc.layers = layers;
        state->texture = std::make_shared<gfx::texture>(desc);
        if(!state->texture->is_valid())
        {
            APPLOG_ERROR("The terrain's layer textures did not fit in GPU memory.");
            state->texture.reset();
            continue;
        }
        if(state->which == kind::normal)
        {
            normal_channels_ = float(gfx::get_normal_map_channels(bgfx::TextureFormat::Enum(format), true));
        }
        for(uint16_t layer = 0; layer < layers; ++layer)
        {
            const auto& read = state->reads[layer];
            const auto image = read.valid() && read.get() ? read.get()->image : nullptr;
            const bool fits = image && reference && is_same_array_layout(*image, *reference);
            const char* kind_name = state->which == kind::albedo ? "Albedo" : "Normal";
            if(read.valid() && read.get() && !read.get()->problem.empty())
            {
                problems[layer] = read.get()->problem;
                // A texture still compiling is no problem to report: the arrays are made again once it is compiled.
                if(read.get()->awaited.empty())
                {
                    APPLOG_WARNING("Terrain layer {}'s {} texture: {}", layer, kind_name, problems[layer]);
                }
                else
                {
                    awaited_files_.push_back(read.get()->awaited);
                }
            }
            else if(image && !fits)
            {
                problems[layer] = describe_layout_mismatch(*image, *reference, reference_layer, state->which);
                APPLOG_WARNING("Terrain layer {}'s {} texture: {}", layer, kind_name, problems[layer]);
            }
            for(uint8_t mip = 0; mip < mips; ++mip)
            {
                const uint32_t mip_width = std::max(width >> mip, 1u);
                const uint32_t mip_height = std::max(height >> mip, 1u);
                bimg::ImageMip source{};
                const bgfx::Memory* memory = nullptr;
                if(fits && bimg::imageGetRawData(*image, 0, mip, image->m_data, image->m_size, source))
                {
                    memory = bgfx::copy(source.m_data, source.m_size);
                }
                else
                {
                    memory = make_constant_mip(format, mip_width, mip_height, stand_in);
                }
                bgfx::updateTexture2D(state->texture->native_handle(), layer, mip, 0, 0, uint16_t(mip_width), uint16_t(mip_height), memory);
            }
        }
        // The reads' images go: the arrays hold them now.
        state->reads.clear();
    }
    is_made_ = true;
    return true;
}

auto terrain_layer_arrays::has_awaited_compile_arrived() const -> bool
{
    fs::error_code ec;
    return std::any_of(awaited_files_.begin(),
                       awaited_files_.end(),
                       [&](const fs::path& path)
                       {
                           return fs::exists(path, ec);
                       });
}

auto terrain_layer_arrays::get_source_key() const -> uint64_t
{
    return source_key_;
}

auto terrain_layer_arrays::get_array(kind which) const -> const gfx::texture::ptr&
{
    return arrays_[size_t(which)]->texture;
}

auto terrain_layer_arrays::get_normal_channels() const -> float
{
    return normal_channels_;
}

auto terrain_layer_arrays::get_problem(size_t index, kind which) const -> const std::string&
{
    static const std::string none;
    const auto& problems = problems_[size_t(which)];
    return index < problems.size() ? problems[index] : none;
}

} // namespace unravel
