#include "video_clip.h"

#include <graphics/device_caps.h>

#include <algorithm>

namespace unravel
{

namespace
{
/// Whether the units of @p clip lie back to back in decode order from the start of its data.
auto are_video_units_contiguous(const video_clip& clip) -> bool
{
    std::uint64_t expected = 0;
    for(const video_access_unit& unit : clip.access_units)
    {
        if(unit.offset != expected)
        {
            return false;
        }
        expected += unit.size;
    }
    return true;
}
} // namespace

auto get_video_codec_name(video_codec codec) -> const char*
{
    // video_codec follows bgfx::VideoCodec.
    return gfx::get_video_codec_name(bgfx::VideoCodec::Enum(codec));
}

auto has_video_parameter_sets(video_codec codec) -> bool
{
    return codec != video_codec::vp9;
}

auto get_video_chroma_name(video_chroma chroma) -> const char*
{
    switch(chroma)
    {
        case video_chroma::yuv420:
            return "4:2:0";
        case video_chroma::yuv422:
            return "4:2:2";
        case video_chroma::yuv444:
            return "4:4:4";
    }
    return "Unknown";
}

auto get_video_duration_seconds(const video_clip& clip) -> double
{
    return double(clip.duration_us) / 1000000.0;
}

auto get_video_frame_count(const video_clip& clip) -> std::size_t
{
    return std::size_t(std::count_if(clip.access_units.begin(),
                                     clip.access_units.end(),
                                     [&](const video_access_unit& unit)
                                     {
                                         return unit.pts_us >= 0 && unit.pts_us <= clip.duration_us;
                                     }));
}

auto get_video_frame_rate(const video_clip& clip) -> double
{
    if(clip.duration_us <= 0)
    {
        return 0.0;
    }
    return double(get_video_frame_count(clip)) / get_video_duration_seconds(clip);
}

auto get_video_picture_bytes(const video_clip& clip) -> std::uint64_t
{
    if(clip.access_units.empty())
    {
        return 0;
    }
    const video_access_unit& last = clip.access_units.back();
    return last.offset + last.size;
}

auto is_browser_video_clip(const video_clip& clip) -> bool
{
    return clip.holds_source_file;
}

auto get_video_clip_problem(const video_clip& clip) -> std::string
{
    if(clip.codec > video_codec::vp9)
    {
        return "The video's compiled file is damaged: its codec is unknown.";
    }
    if(is_browser_video_clip(clip))
    {
        return {};
    }
    if(clip.access_units.empty() || (has_video_parameter_sets(clip.codec) && clip.parameter_sets.empty()))
    {
        return "The video holds no pictures.";
    }
    if(!are_video_units_contiguous(clip))
    {
        return "The video's compiled file is damaged: its pictures lie outside its stream.";
    }
    return {};
}

} // namespace unravel
