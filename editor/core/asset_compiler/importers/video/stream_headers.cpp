#include "stream_headers.h"

#include <mini_video/av1.h>
#include <mini_video/h264.h>
#include <mini_video/h265.h>
#include <mini_video/vp9.h>

#include <hpp/optional.hpp>

#include <algorithm>
#include <iterator>
#include <limits>
#include <memory>

namespace unravel
{
namespace importer
{
namespace
{

constexpr const char* MONOCHROME_ERROR = "the video track is monochrome, which no GPU video decoder takes";

/// @p size as the parsers take sizes; a larger buffer is read up to that.
auto to_parser_size(std::size_t size) -> unsigned
{
    return unsigned(std::min<std::size_t>(size, std::numeric_limits<unsigned>::max()));
}

/// Where the next Annex B start code (00 00 01) begins at or after @p from; @p size when none does.
auto find_start_code(const std::uint8_t* data, std::size_t size, std::size_t from) -> std::size_t
{
    for(std::size_t i = from; i + 3 <= size; ++i)
    {
        if(data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1)
        {
            return i;
        }
    }
    return size;
}

/// Calls @p visit with each NAL unit of Annex B @p data, without its start code, until @p visit returns false.
template<typename Visit>
void for_each_annex_b_nal(const std::uint8_t* data, std::size_t size, Visit&& visit)
{
    for(std::size_t code = find_start_code(data, size, 0); code < size;)
    {
        const std::size_t begin = code + 3;
        const std::size_t next = find_start_code(data, size, begin);
        // A zero before the next start code belongs to it (00 00 00 01) or pads the unit.
        std::size_t end = next;
        while(end > begin && data[end - 1] == 0)
        {
            --end;
        }
        if(end > begin && !visit(data + begin, end - begin))
        {
            return;
        }
        code = next;
    }
}

/// A NAL unit as the parsers read it: without the 03 bytes that keep 00 00 0x out of the stream.
auto get_unescaped_nal(const std::uint8_t* nal, std::size_t size) -> std::vector<std::uint8_t>
{
    std::vector<std::uint8_t> bytes;
    bytes.reserve(size);
    std::size_t zeros = 0;
    for(std::size_t i = 0; i < size; ++i)
    {
        if(zeros >= 2 && nal[i] == 3)
        {
            zeros = 0;
            continue;
        }
        zeros = nal[i] == 0 ? zeros + 1 : 0;
        bytes.push_back(nal[i]);
    }
    return bytes;
}

/**
 * @brief The first NAL unit of Annex B @p headers that @p is_sps takes, unescaped; empty when none is. @p is_sps reads
 * a unit's raw bytes: its header, which comes first, never holds an escape byte.
 */
template<typename IsSps>
auto find_sps(const std::uint8_t* headers, std::size_t size, IsSps&& is_sps) -> std::vector<std::uint8_t>
{
    std::vector<std::uint8_t> sps;
    for_each_annex_b_nal(headers,
                         size,
                         [&](const std::uint8_t* nal, std::size_t nal_size)
                         {
                             if(!is_sps(nal, nal_size))
                             {
                                 return true;
                             }
                             sps = get_unescaped_nal(nal, nal_size);
                             return false;
                         });
    return sps;
}

/// Sets @p clip's bit depth and chroma from an H.264 or H.265 sequence parameter set's fields; false for monochrome.
auto set_sps_format(video_clip& clip,
                    int chroma_format_idc,
                    int luma_depth_minus8,
                    int chroma_depth_minus8,
                    int largest_depth_minus8,
                    std::string& error) -> bool
{
    if(chroma_format_idc == 0)
    {
        error = MONOCHROME_ERROR;
        return false;
    }
    clip.bit_depth = std::uint8_t(8 + std::clamp(std::max(luma_depth_minus8, chroma_depth_minus8), 0, largest_depth_minus8));
    clip.chroma = chroma_format_idc == 3   ? video_chroma::yuv444
                  : chroma_format_idc == 2 ? video_chroma::yuv422
                                           : video_chroma::yuv420;
    return true;
}

/// Sets @p clip's chroma from AV1's or VP9's chroma subsampling; false for 4:4:0 (subsampled rows only).
auto set_subsampled_chroma(video_clip& clip, bool subsampling_x, bool subsampling_y, std::string& error) -> bool
{
    if(!subsampling_x && subsampling_y)
    {
        error = "the video track's chroma is sampled 4:4:0, which no GPU video decoder takes";
        return false;
    }
    clip.chroma = subsampling_y ? video_chroma::yuv420 : subsampling_x ? video_chroma::yuv422 : video_chroma::yuv444;
    return true;
}

/// Sets @p clip's coded size; false, naming the damaged @p header, when the size cannot be a picture's.
auto set_coded_size(video_clip& clip, std::int64_t width, std::int64_t height, const char* header, std::string& error)
    -> bool
{
    constexpr std::int64_t largest = std::numeric_limits<std::uint16_t>::max();
    if(width <= 0 || height <= 0 || width > largest || height > largest)
    {
        error = std::string("the video track's ") + header + " is damaged";
        return false;
    }
    clip.coded_width = std::uint16_t(width);
    clip.coded_height = std::uint16_t(height);
    return true;
}

/// Whether the parser reads an H.264 sequence parameter set of @p profile whole: the profiles whose format fields it
/// reads, and those that have none. 144 is the first edition's High 4:4:4, which later editions removed.
auto is_read_h264_profile(int profile) -> bool
{
    constexpr int profiles[] = {h264::PROFILE_IDC_BASELINE,
                                h264::PROFILE_IDC_MAIN,
                                h264::PROFILE_IDC_EXTENDED,
                                h264::PROFILE_IDC_HIGH,
                                h264::PROFILE_IDC_HIGH_10,
                                h264::PROFILE_IDC_HIGH_422,
                                144};
    return std::find(std::begin(profiles), std::end(profiles), profile) != std::end(profiles);
}

auto read_h264_format(const std::uint8_t* headers, std::size_t size, video_clip& clip, std::string& error) -> bool
{
    const auto bytes = find_sps(headers,
                                size,
                                [](const std::uint8_t* nal, std::size_t nal_size)
                                {
                                    h264::Bitstream bits{};
                                    bits.init(nal, nal_size);
                                    h264::NALHeader header{};
                                    return h264::read_nal_header(&header, &bits) &&
                                           header.type == h264::NAL_UNIT_TYPE_SPS;
                                });
    if(bytes.empty())
    {
        error = "the video track holds no H.264 sequence parameter set";
        return false;
    }
    h264::Bitstream bits{};
    bits.init(bytes.data(), bytes.size());
    h264::NALHeader header{};
    h264::read_nal_header(&header, &bits);
    // The parsers' header structures run to kilobytes: they live on the heap.
    auto sps = std::make_unique<h264::SPS>();
    h264::read_sps(sps.get(), &bits);
    if(!is_read_h264_profile(sps->profile_idc))
    {
        error = "the video track's H.264 profile is not Baseline, Main, Extended, High, High 10 or High 4:2:2";
        return false;
    }
    const std::int64_t width = (std::int64_t(sps->pic_width_in_mbs_minus1) + 1) * 16;
    const std::int64_t height =
        (std::int64_t(sps->pic_height_in_map_units_minus1) + 1) * 16 * (sps->frame_mbs_only_flag != 0 ? 1 : 2);
    return set_sps_format(clip,
                          sps->chroma_format_idc,
                          sps->bit_depth_luma_minus8,
                          sps->bit_depth_chroma_minus8,
                          6,
                          error) &&
           set_coded_size(clip, width, height, "H.264 sequence parameter set", error);
}

auto read_h265_format(const std::uint8_t* headers, std::size_t size, video_clip& clip, std::string& error) -> bool
{
    const auto bytes = find_sps(headers,
                                size,
                                [](const std::uint8_t* nal, std::size_t nal_size)
                                {
                                    h265::Bitstream bits{};
                                    bits.init(nal, nal_size);
                                    h265::NALHeader header{};
                                    return h265::read_nal_header(&header, &bits) &&
                                           header.type == h265::NAL_UNIT_TYPE_SPS && header.nuh_layer_id == 0;
                                });
    if(bytes.empty())
    {
        error = "the video track holds no H.265 sequence parameter set";
        return false;
    }
    h265::Bitstream bits{};
    bits.init(bytes.data(), bytes.size());
    h265::NALHeader header{};
    h265::read_nal_header(&header, &bits);
    auto sps = std::make_unique<h265::SPS>();
    h265::read_sps(sps.get(), &bits);
    return set_sps_format(clip,
                          sps->chroma_format_idc,
                          sps->bit_depth_luma_minus8,
                          sps->bit_depth_chroma_minus8,
                          8,
                          error) &&
           set_coded_size(clip,
                          sps->pic_width_in_luma_samples,
                          sps->pic_height_in_luma_samples,
                          "H.265 sequence parameter set",
                          error);
}

/// Finds the first sequence header OBU in @p size bytes of OBUs: its header, and where it starts; false when an OBU
/// before it, or its own header, is damaged, or there is none.
auto find_sequence_header_obu(const std::uint8_t* obus, std::size_t size, av1::OBUHeader& obu, std::size_t& offset)
    -> bool
{
    for(offset = 0; offset < size;)
    {
        if(!av1::read_obu_header(&obu, obus + offset, to_parser_size(size - offset)))
        {
            return false;
        }
        if(obu.type == av1::OBU_TYPE_SEQUENCE_HEADER)
        {
            return true;
        }
        offset += std::size_t(obu.header_size) + obu.payload_size;
    }
    return false;
}

auto read_av1_format(const std::uint8_t* headers, std::size_t size, video_clip& clip, std::string& error) -> bool
{
    auto sequence = std::make_unique<av1::SequenceHeader>();
    av1::OBUHeader obu{};
    std::size_t offset = 0;
    bool is_read = find_sequence_header_obu(headers, size, obu, offset);
    if(is_read)
    {
        av1::Bitstream bits{};
        bits.init(headers + offset + obu.header_size, obu.payload_size);
        is_read = av1::read_sequence_header(sequence.get(), &bits);
    }
    if(!is_read)
    {
        error = "the video track's AV1 sequence header is missing or damaged";
        return false;
    }
    const auto& color = sequence->color_config;
    if(color.mono_chrome != 0)
    {
        error = MONOCHROME_ERROR;
        return false;
    }
    clip.bit_depth = std::uint8_t(sequence->BitDepth);
    return set_subsampled_chroma(clip, color.subsampling_x != 0, color.subsampling_y != 0, error) &&
           set_coded_size(clip,
                          std::int64_t(sequence->max_frame_width_minus_1) + 1,
                          std::int64_t(sequence->max_frame_height_minus_1) + 1,
                          "AV1 sequence header",
                          error);
}

auto read_vp9_format(const std::uint8_t* key_frame, std::size_t size, video_clip& clip, std::string& error) -> bool
{
    vp9::Superframe superframe{};
    vp9::read_superframe(&superframe, key_frame, to_parser_size(size));
    // Before a stream the references are zeroed, as the parser wants them; a key frame refers to none.
    const vp9::References references{};
    vp9::FrameHeader header{};
    hpp::optional<vp9::ColorConfig> key_color;
    std::int64_t width = 0;
    std::int64_t height = 0;
    // The coded size is the largest frame's of the picture, as bgfx sizes its decoder.
    for(int index = 0; index < superframe.num_frames; ++index)
    {
        vp9::Bitstream bits{};
        bits.init(key_frame + superframe.offset[index], superframe.size[index]);
        if(!vp9::read_frame_header(&header, &references, &bits))
        {
            continue;
        }
        if(header.show_existing_frame == 0 && header.frame_type == vp9::FRAME_TYPE_KEY)
        {
            key_color = header.color_config;
        }
        width = std::max<std::int64_t>(width, header.FrameWidth);
        height = std::max<std::int64_t>(height, header.FrameHeight);
    }
    if(!key_color)
    {
        error = "the video track's first VP9 picture is not a readable key frame";
        return false;
    }
    clip.bit_depth = std::uint8_t(key_color->BitDepth);
    return set_subsampled_chroma(clip, key_color->subsampling_x != 0, key_color->subsampling_y != 0, error) &&
           set_coded_size(clip, width, height, "first VP9 key frame", error);
}

} // namespace

auto read_video_stream_format(const std::uint8_t* headers, std::size_t size, video_clip& clip, std::string& error)
    -> bool
{
    switch(clip.codec)
    {
        case video_codec::h264:
            return read_h264_format(headers, size, clip, error);
        case video_codec::h265:
            return read_h265_format(headers, size, clip, error);
        case video_codec::av1:
            return read_av1_format(headers, size, clip, error);
        case video_codec::vp9:
            return read_vp9_format(headers, size, clip, error);
    }
    error = "the video track's codec is unknown";
    return false;
}

auto find_av1_sequence_header(const std::uint8_t* obus, std::size_t size, std::vector<std::uint8_t>& out) -> bool
{
    av1::OBUHeader obu{};
    std::size_t offset = 0;
    if(!find_sequence_header_obu(obus, size, obu, offset))
    {
        return false;
    }
    const std::uint8_t* begin = obus + offset;
    out.assign(begin, begin + obu.header_size + obu.payload_size);
    return true;
}

} // namespace importer
} // namespace unravel
