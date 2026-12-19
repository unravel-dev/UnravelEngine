#include "video_clip.hpp"

#include <engine/meta/core/compiled_file.hpp>
#include <serialization/binary_archive.h>
#include <serialization/types/packed.hpp>
#include <serialization/types/vector.hpp>

namespace unravel
{

SERIALIZE(video_access_unit)
{
    try_serialize(ar, ser20::make_nvp("offset", obj.offset));
    try_serialize(ar, ser20::make_nvp("size", obj.size));
    try_serialize(ar, ser20::make_nvp("pts_us", obj.pts_us));
    try_serialize(ar, ser20::make_nvp("is_key", obj.is_key));
}
SERIALIZE_INSTANTIATE(video_access_unit, ser20::oarchive_binary_t);
SERIALIZE_INSTANTIATE(video_access_unit, ser20::iarchive_binary_t);

namespace
{
/// The clip's description, first in its document: what load_description_from_file_bin reads from the file's first
/// bytes. Every field is serialized, in order, whichever fails; false when one does. A change here changes the clip's
/// format, as one in SERIALIZE(video_clip) does: ex::get_format_version<video_clip>() in asset_extensions.h.
template<typename Archive>
auto serialize_video_description(Archive& ar, video_clip& obj) -> bool
{
    bool serialized = try_serialize(ar, ser20::make_nvp("codec", obj.codec));
    serialized = try_serialize(ar, ser20::make_nvp("width", obj.width)) && serialized;
    serialized = try_serialize(ar, ser20::make_nvp("height", obj.height)) && serialized;
    serialized = try_serialize(ar, ser20::make_nvp("bit_depth", obj.bit_depth)) && serialized;
    serialized = try_serialize(ar, ser20::make_nvp("chroma", obj.chroma)) && serialized;
    return try_serialize(ar, ser20::make_nvp("duration_us", obj.duration_us)) && serialized;
}
} // namespace

// The clip's data is not in its document: it lies in the file beside it (get_video_data_file).
SERIALIZE(video_clip)
{
    serialize_video_description(ar, obj);
    try_serialize(ar, ser20::make_nvp("coded_width", obj.coded_width));
    try_serialize(ar, ser20::make_nvp("coded_height", obj.coded_height));
    try_serialize(ar, ser20::make_nvp("parameter_sets", obj.parameter_sets));
    try_serialize(ar, ser20::make_nvp("access_units", serialization::packed(obj.access_units)));
    try_serialize(ar, ser20::make_nvp("holds_source_file", obj.holds_source_file));

    // Changes here should be reflected in ex::get_format_version<video_clip>() in asset_extensions.h
}
SERIALIZE_INSTANTIATE(video_clip, ser20::oarchive_binary_t);
SERIALIZE_INSTANTIATE(video_clip, ser20::iarchive_binary_t);

auto save_to_file_bin(const std::string& absolute_path, const video_clip& obj) -> bool
{
    return save_compiled_file(absolute_path, "video_clip", obj);
}

auto load_from_file_bin(const std::string& absolute_path, video_clip& obj) -> bool
{
    if(!load_compiled_file(absolute_path, "video_clip", obj))
    {
        return false;
    }
    obj.data_file = get_video_data_file(absolute_path);
    return true;
}

auto get_video_data_file(const std::string& compiled_path) -> std::string
{
    return compiled_path + ".video";
}

auto is_video_data_file(const fs::path& file) -> bool
{
    return file.extension() == ".video";
}

auto load_description_from_file_bin(const std::string& absolute_path, video_clip& obj) -> bool
{
    auto input = fs::open_readable_stream(absolute_path);
    if(!input)
    {
        return false;
    }
    // The description comes first in the document and takes a few dozen bytes past its dictionary. A file that is no
    // binary document, or one of an older format, reads as false with nothing logged.
    constexpr size_t head_bytes = 4 * 1024;
    return serialization::read_binary_head(*input,
                                           head_bytes,
                                           [&](auto& ar)
                                           {
                                               if(!ar.hasNextName("video_clip"))
                                               {
                                                   return false;
                                               }
                                               ar.setNextName("video_clip");
                                               ar.startNode();
                                               const bool read = serialize_video_description(ar, obj);
                                               ar.finishNode();
                                               return read;
                                           });
}
} // namespace unravel
