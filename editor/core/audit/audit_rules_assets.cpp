#include "audit_catalog.h"
#include "audit_facts.h"
#include "audit_rules.h"

#include <asset_compiler/asset_compiler.h>
#include <asset_compiler/audio_compression.h>
#include <asset_compiler/texture_target.h>
#include <deploy/files.h>
#include <deploy/keys.h>
#include <deploy/profile_cache.h>
#include <deploy/texture_variants.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/meta/physics/destructible.hpp>
#include <engine/physics/destruction/destructible.h>
#include <engine/video/video_stream.h>
#include <logging/logging.h>

#include <algorithm>
#include <fstream>
#include <map>
#include <unordered_set>

namespace unravel::audit::detail
{
namespace
{

/// A texture's size in one profile's build, from the editor's compiled size.
struct build_size
{
    std::uint32_t width{};
    std::uint32_t height{};
    /// The editor's compile limited the texture below what the profile allows, so the build's texture is at least
    /// this large.
    bool is_lower_bound{false};
};

auto get_size_pixels(texture_importer_meta::texture_size size) -> std::uint32_t
{
    switch(size)
    {
        case texture_importer_meta::texture_size::size_32:
            return 32;
        case texture_importer_meta::texture_size::size_64:
            return 64;
        case texture_importer_meta::texture_size::size_128:
            return 128;
        case texture_importer_meta::texture_size::size_256:
            return 256;
        case texture_importer_meta::texture_size::size_512:
            return 512;
        case texture_importer_meta::texture_size::size_1024:
            return 1024;
        case texture_importer_meta::texture_size::size_2048:
            return 2048;
        case texture_importer_meta::texture_size::size_4096:
            return 4096;
        case texture_importer_meta::texture_size::size_8192:
            return 8192;
        case texture_importer_meta::texture_size::size_16384:
            return 16384;
        case texture_importer_meta::texture_size::project_default:
        default:
            return 0;
    }
}

auto get_build_size(const texture_facts& facts, std::uint32_t editor_max, std::uint32_t profile_max) -> build_size
{
    const auto side = std::max(facts.width, facts.height);
    if(side == 0)
    {
        return {};
    }
    if(profile_max > 0 && side > profile_max)
    {
        const auto scale = [&](std::uint32_t value)
        {
            return std::max<std::uint32_t>(1, static_cast<std::uint32_t>((std::uint64_t(value) * profile_max + side / 2) / side));
        };
        return {scale(facts.width), scale(facts.height), false};
    }
    const bool editor_limited = editor_max > 0 && side >= editor_max && (profile_max == 0 || profile_max > editor_max);
    return {facts.width, facts.height, editor_limited};
}

/// Bytes of a texture of this size and bits per texel, its mipmap chain included when it has one.
auto get_texture_bytes(const build_size& size, std::uint32_t bits_per_pixel, bool has_mips) -> std::uint64_t
{
    const auto base = std::uint64_t(size.width) * size.height * bits_per_pixel / 8;
    return has_mips ? base * 4 / 3 : base;
}

auto describe_size(const build_size& size) -> std::string
{
    return fmt::format("{} x {}", size.width, size.height);
}

auto get_profile_texture_target(const profile_record& profile) -> asset_compiler::texture_target
{
    return deployment::get_profile_texture_target(profile.deploy, profile.resolved);
}

/// The texture's import settings, or null for another asset.
auto as_texture(const asset_record& asset) -> const texture_importer_meta*
{
    return asset.importer ? asset.importer->safe_cast<texture_importer_meta>() : nullptr;
}

auto as_audio(const asset_record& asset) -> const audio_importer_meta*
{
    return asset.importer ? asset.importer->safe_cast<audio_importer_meta>() : nullptr;
}

auto as_mesh(const asset_record& asset) -> const mesh_importer_meta*
{
    return asset.importer ? asset.importer->safe_cast<mesh_importer_meta>() : nullptr;
}

auto make_asset_subject(const asset_record& asset) -> subject
{
    return {subject_kind::asset, asset.key, {}, {}, 0};
}

void check_texture_compression(rule_context& context,
                               const asset_record& asset,
                               const texture_importer_meta& importer,
                               const texture_facts& facts,
                               std::uint32_t editor_max,
                               const profile_record& profile)
{
    const auto parameters = asset_compiler::resolve_texture_parameters(importer, get_profile_texture_target(profile));
    if(parameters.compression != texture_importer_meta::compression_quality::none)
    {
        return;
    }
    auto size = get_build_size(facts, editor_max, get_size_pixels(parameters.max_size));
    // The editor compressed it, so its uncompressed texel size is not known: one byte a texel is the least.
    const bool knows_format = !facts.is_compressed;
    const auto bits = knows_format ? facts.bits_per_pixel : 8u;
    const bool has_mips = importer.generate_mipmaps || facts.mips > 1;
    const auto bytes = get_texture_bytes(size, bits, has_mips);
    const auto limit = context.get_threshold(rules::TEXTURE_UNCOMPRESSED, thresholds::MIN_BYTES, profile.platform);
    if(static_cast<std::int64_t>(bytes) < limit)
    {
        return;
    }
    const bool is_lower_bound = size.is_lower_bound || !knows_format;
    const auto described = knows_format ? fmt::format("{} {}", describe_size(size), facts.format) : describe_size(size);
    auto item = context.make(rules::TEXTURE_UNCOMPRESSED,
                             make_asset_subject(asset),
                             fmt::format("Stored uncompressed: {}{} takes {} {} in memory.",
                                         described,
                                         has_mips ? " with mipmaps" : "",
                                         is_lower_bound ? "at least" : "about",
                                         format_bytes(bytes)));
    item.profiles.push_back(profile.name);
    item.fix = fixes::COMPRESS_TEXTURE;
    context.add(std::move(item));
}

void check_texture_side(rule_context& context,
                        const asset_record& asset,
                        const texture_importer_meta& importer,
                        const texture_facts& facts,
                        std::uint32_t editor_max,
                        const profile_record& profile)
{
    const auto parameters = asset_compiler::resolve_texture_parameters(importer, get_profile_texture_target(profile));
    const auto size = get_build_size(facts, editor_max, get_size_pixels(parameters.max_size));
    const auto side = std::max(size.width, size.height);
    const auto limit = context.get_threshold(rules::TEXTURE_OVERSIZED, thresholds::MAX_SIDE, profile.platform);
    if(limit <= 0 || static_cast<std::int64_t>(side) <= limit)
    {
        return;
    }
    auto item = context.make(rules::TEXTURE_OVERSIZED,
                             make_asset_subject(asset),
                             fmt::format("Its largest side in the build is {}{} pixels ({}), over this platform's "
                                         "{}-pixel guideline.",
                                         size.is_lower_bound ? "at least " : "",
                                         side,
                                         describe_size(size),
                                         limit));
    item.profiles.push_back(profile.name);
    item.fix = fixes::LIMIT_TEXTURE_SIZE;
    context.add(std::move(item));
}

/// The keys of the assets that some material refers to.
auto find_material_references(const input& in) -> std::unordered_set<std::string>
{
    std::unordered_set<std::string> used;
    for(const auto& reference : in.references)
    {
        if(ex::is_format<material>(fs::path(reference.from).extension().generic_string()))
        {
            used.insert(reference.to);
        }
    }
    return used;
}

void check_texture_mips(rule_context& context,
                        const asset_record& asset,
                        const texture_importer_meta& importer,
                        const std::unordered_set<std::string>& material_textures)
{
    if(importer.generate_mipmaps || importer.type == texture_importer_meta::texture_type::equirect ||
       material_textures.count(asset.key) == 0)
    {
        return;
    }
    if(asset.facts.texture && asset.facts.texture->mips > 1)
    {
        // The source carries its own mipmaps.
        return;
    }
    auto item = context.make(rules::TEXTURE_NO_MIPS,
                             make_asset_subject(asset),
                             "A material samples it, and it has no mipmaps.");
    item.fix = fixes::GENERATE_MIPS;
    context.add(std::move(item));
}

void check_normal_map_green(rule_context& context,
                            const asset_record& asset,
                            const texture_importer_meta& importer,
                            const texture_facts& facts)
{
    if(importer.type != texture_importer_meta::texture_type::normal_map ||
       facts.normal_green != asset_compiler::normal_green::down)
    {
        return;
    }
    using direction = texture_importer_meta::normal_direction;
    const char* message = "Its green channel points down, and Auto could not tell that from the file.";
    if(importer.normal_y == direction::down)
    {
        message = "Its green channel points up in the file, and Normal Y is set to Down, which turns it over.";
    }
    else if(importer.normal_y == direction::up)
    {
        message = "Its green channel points down, and Normal Y is set to Up, which keeps it so.";
    }
    auto item = context.make(rules::NORMAL_MAP_GREEN_DOWN, make_asset_subject(asset), message);
    item.fix = importer.normal_y == direction::down ? fixes::SET_NORMAL_Y_UP : fixes::SET_NORMAL_Y_DOWN;
    context.add(std::move(item));
}

void check_textures(rule_context& context)
{
    const auto& in = context.get_input();
    const auto material_textures = find_material_references(in);
    for(const auto& asset : in.assets)
    {
        const auto* importer = as_texture(asset);
        if(importer == nullptr)
        {
            continue;
        }
        check_texture_mips(context, asset, *importer, material_textures);
        if(!asset.facts.texture)
        {
            context.count_unread();
            continue;
        }
        check_normal_map_green(context, asset, *importer, *asset.facts.texture);
        const auto editor_max =
            get_size_pixels(asset_compiler::resolve_texture_parameters(*importer, in.editor_texture_target).max_size);
        for(const auto& profile : in.profiles)
        {
            if(!is_shipped_by(profile, asset.key))
            {
                continue;
            }
            check_texture_compression(context, asset, *importer, *asset.facts.texture, editor_max, profile);
            check_texture_side(context, asset, *importer, *asset.facts.texture, editor_max, profile);
        }
    }
}

auto describe_channels(std::uint32_t channels) -> std::string
{
    switch(channels)
    {
        case 1:
            return "mono";
        case 2:
            return "stereo";
        default:
            return fmt::format("{}-channel", channels);
    }
}

void check_decoded_size(rule_context& context, const asset_record& asset, const audio_facts& facts)
{
    for(const auto& profile : context.get_input().profiles)
    {
        if(!is_shipped_by(profile, asset.key))
        {
            continue;
        }
        const auto limit = context.get_threshold(rules::AUDIO_LARGE_DECODED, thresholds::MAX_DECODED_BYTES, profile.platform);
        if(limit <= 0 || static_cast<std::int64_t>(facts.decoded_bytes) <= limit)
        {
            continue;
        }
        auto item = context.make(rules::AUDIO_LARGE_DECODED,
                                 make_asset_subject(asset),
                                 fmt::format("Decodes to {} when it loads: {:.1f} seconds of {} sound at {} Hz, over this "
                                             "platform's {} guideline.",
                                             format_bytes(facts.decoded_bytes),
                                             facts.seconds,
                                             describe_channels(facts.channels),
                                             facts.sample_rate,
                                             format_bytes(static_cast<std::uint64_t>(limit))));
        item.profiles.push_back(profile.name);
        if(facts.channels > 1)
        {
            item.fix = fixes::FORCE_MONO;
        }
        context.add(std::move(item));
    }
}

auto is_lossless_codec(const std::string& codec) -> bool
{
    return codec == "wav" || codec == "flac";
}

void check_audio_compression(rule_context& context, const asset_record& asset, const audio_importer_meta& importer)
{
    const auto codec = asset_compiler::get_audio_codec(asset.source_file);
    if(!is_lossless_codec(codec))
    {
        return;
    }
    fs::error_code ec;
    const auto file_bytes = fs::file_size(asset.source_file, ec);
    if(ec)
    {
        return;
    }
    for(const auto& profile : context.get_input().profiles)
    {
        if(!is_shipped_by(profile, asset.key))
        {
            continue;
        }
        const auto compression =
            asset_compiler::resolve_audio_compression(importer, profile.platform, profile.resolved.assets.audio);
        if(asset_compiler::get_stored_compression(compression, codec) != audio_importer_meta::compression_quality::none)
        {
            continue;
        }
        const auto limit = context.get_threshold(rules::AUDIO_UNCOMPRESSED, thresholds::MIN_FILE_BYTES, profile.platform);
        if(static_cast<std::int64_t>(file_bytes) < limit)
        {
            continue;
        }
        auto item = context.make(rules::AUDIO_UNCOMPRESSED,
                                 make_asset_subject(asset),
                                 fmt::format("Ships as its {} file, {}.", codec == "wav" ? "WAV" : "FLAC", format_bytes(file_bytes)));
        item.profiles.push_back(profile.name);
        item.fix = fixes::COMPRESS_AUDIO;
        context.add(std::move(item));
    }
}

void check_audio(rule_context& context)
{
    for(const auto& asset : context.get_input().assets)
    {
        const auto* importer = as_audio(asset);
        if(importer == nullptr)
        {
            continue;
        }
        check_audio_compression(context, asset, *importer);
        if(!asset.facts.audio)
        {
            context.count_unread();
            continue;
        }
        check_decoded_size(context, asset, *asset.facts.audio);
    }
}

/// Why the game @p profile builds decodes no video, as a sentence; empty when it decodes some. The browser player plays
/// video in the page's video element, on every graphics API.
auto describe_missing_video_decoder(const profile_record& profile) -> std::string
{
    if(profile.platform == target_platform::web)
    {
        return {};
    }
    const auto& renderers = profile.resolved.build.renderers;
    const bool is_opengl_alone = !renderers.empty() && std::all_of(renderers.begin(),
                                                                   renderers.end(),
                                                                   [](preferred_renderer renderer)
                                                                   {
                                                                       return renderer == preferred_renderer::opengl;
                                                                   });
    return is_opengl_alone ? "The build starts on OpenGL alone, which decodes no video." : std::string{};
}

/// What keeps many devices of @p platform from decoding a clip of @p facts, as a sentence; empty when most decode it.
auto describe_limited_video_decode(const video_facts& facts, target_platform platform) -> std::string
{
    if(platform == target_platform::web)
    {
        if(facts.codec == video_codec::h264 && (facts.bit_depth > 8 || facts.chroma != video_chroma::yuv420))
        {
            return fmt::format("It is {}-bit {} H.264, which most browsers do not play.",
                               facts.bit_depth,
                               get_video_chroma_name(facts.chroma));
        }
        if(facts.codec == video_codec::h265 || facts.codec == video_codec::vp9)
        {
            return fmt::format("It is {}, which only some browsers play.", get_video_codec_name(facts.codec));
        }
    }
    else if(!is_gpu_decodable_video_format(facts.codec, facts.bit_depth, facts.chroma))
    {
        return fmt::format("It is {}-bit {} {}, which the game's video decoder takes on no device, so its Video "
                           "Players show no picture.",
                           facts.bit_depth,
                           get_video_chroma_name(facts.chroma),
                           get_video_codec_name(facts.codec));
    }
    if(facts.codec == video_codec::av1)
    {
        return "It is AV1, which only devices of the last few years decode.";
    }
    return {};
}

/// Reports @p asset under @p rule_id for one profile, @p profile, with @p message.
void add_profile_issue(rule_context& context,
                       const char* rule_id,
                       const asset_record& asset,
                       const profile_record& profile,
                       std::string message)
{
    auto item = context.make(rule_id, make_asset_subject(asset), std::move(message));
    item.profiles.push_back(profile.name);
    context.add(std::move(item));
}

/// The Video Clip rules a clip of @p facts breaks in the game @p profile builds.
void check_video_for(rule_context& context, const asset_record& asset, const video_facts& facts, const profile_record& profile)
{
    if(const auto missing = describe_missing_video_decoder(profile); !missing.empty())
    {
        add_profile_issue(context, rules::VIDEO_NO_DECODER, asset, profile, missing);
    }
    else if(const auto limited = describe_limited_video_decode(facts, profile.platform); !limited.empty())
    {
        add_profile_issue(context, rules::VIDEO_LIMITED_DECODE, asset, profile, limited);
    }
    const auto side = std::max(facts.width, facts.height);
    const auto max_side = context.get_threshold(rules::VIDEO_LARGE_PICTURE, thresholds::MAX_SIDE, profile.platform);
    if(max_side > 0 && static_cast<std::int64_t>(side) > max_side)
    {
        add_profile_issue(context,
                          rules::VIDEO_LARGE_PICTURE,
                          asset,
                          profile,
                          fmt::format("Its pictures are {} x {} pixels, over this platform's {}-pixel guideline.",
                                      facts.width,
                                      facts.height,
                                      max_side));
    }
    const auto max_bytes = context.get_threshold(rules::VIDEO_LARGE_FILE, thresholds::MAX_FILE_BYTES, profile.platform);
    if(max_bytes > 0 && static_cast<std::int64_t>(asset.compiled_size) > max_bytes)
    {
        add_profile_issue(context,
                          rules::VIDEO_LARGE_FILE,
                          asset,
                          profile,
                          fmt::format("Its files take {}{}, over this platform's {} guideline.",
                                      format_bytes(asset.compiled_size),
                                      profile.platform == target_platform::web
                                          ? ", which the page downloads before the game starts and keeps in memory"
                                          : " in the download",
                                      format_bytes(static_cast<std::uint64_t>(max_bytes))));
    }
}

void check_video(rule_context& context)
{
    for(const auto& asset : context.get_input().assets)
    {
        if(!deployment::is_asset_key<video_clip>(asset.key))
        {
            continue;
        }
        if(!asset.facts.video)
        {
            context.count_unread();
            continue;
        }
        for(const auto& profile : context.get_input().profiles)
        {
            if(is_shipped_by(profile, asset.key))
            {
                check_video_for(context, asset, *asset.facts.video, profile);
            }
        }
    }
}

/// What cuts a destructible of @p pattern into fewer pieces, as the end of a sentence: the recipe settings that decide
/// how many there are.
auto describe_fewer_pieces(fracture_pattern pattern) -> const char*
{
    switch(pattern)
    {
        case fracture_pattern::radial:
            return "lower Rings or Sectors in its recipe";
        case fracture_pattern::slices:
            return "lower Slices in its recipe";
        case fracture_pattern::bricks:
            return "make Brick Size larger in its recipe";
        case fracture_pattern::uniform:
        case fracture_pattern::clustered:
        default:
            return "lower Pieces in its recipe";
    }
}

/// The pieces of the cut @p profile's deploy cooked of the destructible at @p key, when that cut is current for the
/// profile's Max Destructible Pieces of @p most.
auto read_profile_cut_pieces(const fs::path& project_root, const profile_record& profile, const std::string& key, int most)
    -> hpp::optional<std::uint32_t>
{
    const auto variant =
        deployment::get_profile_destructible_folder(project_root, profile.name, deployment::CONTENT_PROTOCOL) /
        deployment::get_compiled_relative_path(key);
    std::uint32_t pieces = 0;
    try
    {
        if(asset_compiler::is_destructible_compiled(key, variant, std::uint32_t(most)) &&
           load_piece_count_from_file_bin(variant.string(), pieces))
        {
            return pieces;
        }
    }
    catch(const std::exception&)
    {
    }
    return hpp::nullopt;
}

/// The pieces @p profile's build cuts the destructible at @p key into, which the editor cut into @p pieces: the cut
/// its deploy cooked when that is current, else no more than the profile's Max Destructible Pieces, which its deploy
/// cuts it to where the recipe can cut that few.
auto get_build_pieces(const fs::path& project_root, const profile_record& profile, const std::string& key, std::uint32_t pieces)
    -> std::int64_t
{
    const int most = profile.resolved.physics.max_destructible_pieces;
    if(most <= 0 || pieces <= std::uint32_t(most))
    {
        return pieces;
    }
    const auto cut = read_profile_cut_pieces(project_root, profile, key, most);
    return cut ? std::int64_t(*cut) : std::int64_t(most);
}

/// Reports a destructible of @p facts for each profile that ships it and whose guideline its pieces in that profile's
/// build pass.
void check_destructible_pieces(rule_context& context, const asset_record& asset, const destructible_facts& facts)
{
    for(const auto& profile : context.get_input().profiles)
    {
        if(!is_shipped_by(profile, asset.key))
        {
            continue;
        }
        const auto limit = context.get_threshold(rules::DESTRUCTIBLE_MANY_PIECES, thresholds::MAX_PIECES, profile.platform);
        const auto pieces = get_build_pieces(context.get_input().project_root, profile, asset.key, facts.pieces);
        if(limit <= 0 || pieces <= limit)
        {
            continue;
        }
        add_profile_issue(context,
                          rules::DESTRUCTIBLE_MANY_PIECES,
                          asset,
                          profile,
                          fmt::format("It is cut into {} pieces in this platform's build, over its {}-piece guideline. "
                                      "To cut fewer, {}. A lower Physics > Max Destructible Pieces in the profile cuts "
                                      "it into fewer in its build.",
                                      pieces,
                                      limit,
                                      describe_fewer_pieces(facts.pattern)));
    }
}

/// Reports a destructible of @p facts whose model has holes.
void check_destructible_open_mesh(rule_context& context, const asset_record& asset, const destructible_facts& facts)
{
    if(facts.open_edges == 0)
    {
        return;
    }
    auto item = context.make(rules::DESTRUCTIBLE_OPEN_MESH,
                             make_asset_subject(asset),
                             fmt::format("Its model has {} open {}, so some of its pieces can lack faces. Close the "
                                         "model's holes, or pick another model.",
                                         facts.open_edges,
                                         facts.open_edges == 1 ? "edge" : "edges"));
    if(facts.open_cap_outlines > 0)
    {
        item.details.push_back(fmt::format("The cut left {} {} it could not close with a face.",
                                           facts.open_cap_outlines,
                                           facts.open_cap_outlines == 1 ? "outline" : "outlines"));
    }
    context.add(std::move(item));
}

void check_destructibles(rule_context& context)
{
    for(const auto& asset : context.get_input().assets)
    {
        if(!deployment::is_asset_key<destructible>(asset.key))
        {
            continue;
        }
        if(!asset.facts.destructible)
        {
            context.count_unread();
            continue;
        }
        check_destructible_open_mesh(context, asset, *asset.facts.destructible);
        check_destructible_pieces(context, asset, *asset.facts.destructible);
    }
}

/// The guideline a mesh's morph targets pass on @p profile's platform, as a sentence; empty when they keep to it.
auto describe_heavy_morphs(rule_context& context, const mesh_facts& facts, const profile_record& profile) -> std::string
{
    const auto byte_limit = context.get_threshold(rules::MESH_HEAVY_MORPHS, thresholds::MORPH_BYTES, profile.platform);
    if(byte_limit > 0 && static_cast<std::int64_t>(facts.morph_bytes) > byte_limit)
    {
        return fmt::format("Its {} morph targets hold {:.1f} MB of deltas, over this platform's {:.1f} MB guideline.",
                           facts.morph_targets,
                           double(facts.morph_bytes) / (1024.0 * 1024.0),
                           double(byte_limit) / (1024.0 * 1024.0));
    }
    const auto vertex_limit = context.get_threshold(rules::MESH_HEAVY_MORPHS, thresholds::MORPHED_VERTICES, profile.platform);
    if(vertex_limit > 0 && static_cast<std::int64_t>(facts.morphed_vertices) > vertex_limit)
    {
        return fmt::format("Its morph targets move {} vertices, over this platform's {}-vertex guideline for a CPU "
                           "that deforms them.",
                           facts.morphed_vertices,
                           vertex_limit);
    }
    return {};
}

void check_heavy_morphs(rule_context& context)
{
    for(const auto& asset : context.get_input().assets)
    {
        if(as_mesh(asset) == nullptr || !asset.facts.mesh || asset.facts.mesh->morph_targets == 0)
        {
            continue;
        }
        for(const auto& profile : context.get_input().profiles)
        {
            if(!is_shipped_by(profile, asset.key))
            {
                continue;
            }
            auto message = describe_heavy_morphs(context, *asset.facts.mesh, profile);
            if(message.empty())
            {
                continue;
            }
            auto item = context.make(rules::MESH_HEAVY_MORPHS, make_asset_subject(asset), std::move(message));
            item.profiles.push_back(profile.name);
            context.add(std::move(item));
        }
    }
}

void check_meshes(rule_context& context)
{
    for(const auto& asset : context.get_input().assets)
    {
        const auto* importer = as_mesh(asset);
        if(importer == nullptr || importer->model.generate_lods)
        {
            continue;
        }
        if(!asset.facts.mesh)
        {
            context.count_unread();
            continue;
        }
        const auto& facts = *asset.facts.mesh;
        if(facts.lods > 0)
        {
            continue;
        }
        for(const auto& profile : context.get_input().profiles)
        {
            if(!is_shipped_by(profile, asset.key))
            {
                continue;
            }
            const auto limit = context.get_threshold(rules::MESH_NO_LODS, thresholds::TRIANGLES, profile.platform);
            if(limit <= 0 || static_cast<std::int64_t>(facts.triangles) <= limit)
            {
                continue;
            }
            auto item = context.make(rules::MESH_NO_LODS,
                                     make_asset_subject(asset),
                                     fmt::format("Draws all {} triangles at every distance, over this platform's {}-triangle "
                                                 "guideline.",
                                                 facts.triangles,
                                                 limit));
            item.profiles.push_back(profile.name);
            item.fix = fixes::GENERATE_LODS;
            context.add(std::move(item));
        }
    }
}

void check_missing_textures(rule_context& context)
{
    for(const auto& asset : context.get_input().assets)
    {
        if(as_mesh(asset) == nullptr || !asset.facts.mesh || asset.facts.mesh->missing_textures.empty())
        {
            continue;
        }
        const auto& missing = asset.facts.mesh->missing_textures;
        auto item = context.make(rules::MESH_MISSING_TEXTURE,
                                 make_asset_subject(asset),
                                 missing.size() == 1
                                     ? fmt::format("Its materials name the texture {}, which was not found.", missing.front())
                                     : fmt::format("Its materials name {} textures that were not found.", missing.size()));
        if(missing.size() > 1)
        {
            item.details = missing;
        }
        context.add(std::move(item));
    }
}

/// Whether two files hold the same bytes.
auto have_same_bytes(const fs::path& lhs, const fs::path& rhs) -> bool
{
    std::ifstream left(lhs, std::ios::binary);
    std::ifstream right(rhs, std::ios::binary);
    if(!left.good() || !right.good())
    {
        return false;
    }
    constexpr std::size_t CHUNK = 64 * 1024;
    std::vector<char> left_bytes(CHUNK);
    std::vector<char> right_bytes(CHUNK);
    while(left && right)
    {
        left.read(left_bytes.data(), CHUNK);
        right.read(right_bytes.data(), CHUNK);
        if(left.gcount() != right.gcount() ||
           !std::equal(left_bytes.begin(), left_bytes.begin() + left.gcount(), right_bytes.begin()))
        {
            return false;
        }
    }
    return left.eof() && right.eof();
}

/// Groups of assets of one size whose bytes are the same, each sorted by key.
auto find_duplicate_groups(const std::vector<const asset_record*>& same_size) -> std::vector<std::vector<const asset_record*>>
{
    std::vector<std::vector<const asset_record*>> groups;
    std::vector<bool> grouped(same_size.size(), false);
    for(std::size_t first = 0; first < same_size.size(); ++first)
    {
        if(grouped[first])
        {
            continue;
        }
        std::vector<const asset_record*> group{same_size[first]};
        for(std::size_t other = first + 1; other < same_size.size(); ++other)
        {
            if(!grouped[other] && have_same_bytes(same_size[first]->source_file, same_size[other]->source_file))
            {
                grouped[other] = true;
                group.push_back(same_size[other]);
            }
        }
        if(group.size() > 1)
        {
            groups.push_back(std::move(group));
        }
    }
    return groups;
}

void check_duplicates(rule_context& context)
{
    // Duplicates are judged once for the project; desktop's threshold applies.
    const auto limit = context.get_threshold(rules::DUPLICATE_FILES, thresholds::MIN_FILE_BYTES, target_platform::desktop);
    std::map<std::uintmax_t, std::vector<const asset_record*>> by_size;
    for(const auto& asset : context.get_input().assets)
    {
        if(!asset.importer || asset.is_generated)
        {
            continue;
        }
        fs::error_code ec;
        const auto size = fs::file_size(asset.source_file, ec);
        if(!ec && static_cast<std::int64_t>(size) >= limit)
        {
            by_size[size].push_back(&asset);
        }
    }
    for(const auto& [size, assets] : by_size)
    {
        if(assets.size() < 2)
        {
            continue;
        }
        for(auto& group : find_duplicate_groups(assets))
        {
            std::sort(group.begin(),
                      group.end(),
                      [](const asset_record* lhs, const asset_record* rhs)
                      {
                          return lhs->key < rhs->key;
                      });
            auto item = context.make(rules::DUPLICATE_FILES,
                                     make_asset_subject(*group.front()),
                                     fmt::format("{} other {} the same {} of data, byte for byte.",
                                                 group.size() - 1,
                                                 group.size() == 2 ? "file holds" : "files hold",
                                                 format_bytes(size)));
            for(std::size_t index = 1; index < group.size(); ++index)
            {
                item.details.push_back("The same file: " + group[index]->key + ".");
            }
            context.add(std::move(item));
        }
    }
}

} // namespace

/// The Render Textures whose largest side is over the guideline of a platform that ships them.
void check_render_textures(rule_context& context)
{
    const auto& in = context.get_input();
    for(const auto& asset : in.assets)
    {
        if(!asset.facts.render_texture)
        {
            continue;
        }
        const auto& facts = *asset.facts.render_texture;
        const auto side = std::max(facts.width, facts.height);
        for(const auto& profile : in.profiles)
        {
            const auto limit = context.get_threshold(rules::RENDER_TEXTURE_OVERSIZED, thresholds::MAX_SIDE, profile.platform);
            if(limit <= 0 || static_cast<std::int64_t>(side) <= limit || !is_shipped_by(profile, asset.key))
            {
                continue;
            }
            auto item = context.make(rules::RENDER_TEXTURE_OVERSIZED,
                                     make_asset_subject(asset),
                                     fmt::format("Its cameras render it at {} x {} pixels, over this platform's "
                                                 "{}-pixel guideline.",
                                                 facts.width,
                                                 facts.height,
                                                 limit));
            item.profiles.push_back(profile.name);
            context.add(std::move(item));
        }
    }
}

void check_assets(rule_context& context)
{
    check_textures(context);
    check_render_textures(context);
    check_audio(context);
    check_video(context);
    check_meshes(context);
    check_heavy_morphs(context);
    check_missing_textures(context);
    check_destructibles(context);
    if(context.is_enabled(rules::DUPLICATE_FILES))
    {
        check_duplicates(context);
    }
}

} // namespace unravel::audit::detail
