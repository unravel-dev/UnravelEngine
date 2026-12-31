/*
 * Copyright 2011-2023 Branimir Karadzic. All rights reserved.
 * License: https://github.com/bkaradzic/bgfx/blob/master/LICENSE
 */

#include "common.h"

#include "entry/entry.h"
#include <bgfx/bgfx.h>
#include <bx/commandline.h>
#include <bx/endian.h>
#include <bx/math.h>
#include <bx/readerwriter.h>
#include <bx/string.h>

#include "bgfx_utils.h"

#include "../graphics.h"

#include <bimg/bimg.h>
#include <bimg/decode.h>

#include <bgfx/bgfx.h>
#include <bx/bx.h>
#include <bx/file.h>
#include <bx/sort.h>

#include <time.h>

#include <filesystem/pack.h>
#include <hpp/optional.hpp>

#include <algorithm>
#include <iterator>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>
namespace entry
{
namespace
{

bx::AllocatorI* getDefaultAllocator()
{
    static bx::DefaultAllocator allocator;
    return &allocator;
}

static bx::AllocatorI* g_allocator = getDefaultAllocator();

/// Reads a file from the mounted packs first, then from disk: the textures, shaders and fonts of a
/// deployed game come out of its packs.
class FileReader : public bx::FileReaderI
{
public:
    ~FileReader() override
    {
        close();
    }

    bool open(const bx::FilePath& _filePath, bx::Error* _err) override
    {
        close();
        auto lookup = fs::lookup_packed_file(fs::path(_filePath.getCPtr()));
        if(lookup.status == fs::packed_status::found)
        {
            packed_ = std::move(lookup.file);
            memory_.emplace(packed_.data, uint32_t(packed_.size));
            return true;
        }
        if(lookup.status != fs::packed_status::absent)
        {
            // A deleted entry hides the disk as well; a damaged one was logged.
            BX_ERROR_SET(_err, bx::kErrorReaderWriterOpen, "FileReader: deleted or damaged in its pack.");
            return false;
        }
        is_file_open_ = file_.open(_filePath, _err);
        return is_file_open_;
    }

    void close() override
    {
        memory_.reset();
        packed_ = {};
        if(is_file_open_)
        {
            file_.close();
            is_file_open_ = false;
        }
    }

    int64_t seek(int64_t _offset, bx::Whence::Enum _whence) override
    {
        return memory_ ? memory_->seek(_offset, _whence) : file_.seek(_offset, _whence);
    }

    int32_t read(void* _data, int32_t _size, bx::Error* _err) override
    {
        return memory_ ? memory_->read(_data, _size, _err) : file_.read(_data, _size, _err);
    }

private:
    bx::FileReader file_;
    bool is_file_open_{};
    fs::packed_file packed_;
    hpp::optional<bx::MemoryReader> memory_;
};

class FileWriter : public bx::FileWriter
{
    typedef bx::FileWriter super;

public:
    virtual bool open(const bx::FilePath& _filePath, bool _append, bx::Error* _err) override
    {
        return super::open(_filePath, _append, _err);
    }
};

bx::AllocatorI* getAllocator()
{
    return g_allocator;
}

} // namespace
} // namespace entry

void* load(bx::FileReaderI* _reader, bx::AllocatorI* _allocator, const bx::FilePath& _filePath, uint32_t* _size)
{
    if(bx::open(_reader, _filePath))
    {
        uint32_t size = (uint32_t)bx::getSize(_reader);
        void* data = bx::alloc(_allocator, size);
        bx::read(_reader, data, size, bx::ErrorAssert{});
        bx::close(_reader);
        if(NULL != _size)
        {
            *_size = size;
        }
        return data;
    }
    else
    {
        DBG("Failed to open: %s.", _filePath);
    }

    if(NULL != _size)
    {
        *_size = 0;
    }

    return NULL;
}

void* load(const bx::FilePath& _filePath, uint32_t* _size)
{
    entry::FileReader reader;
    return load(&reader, entry::getAllocator(), _filePath, _size);
}

void unload(void* _ptr)
{
    bx::free(entry::getAllocator(), _ptr);
}

static const bgfx::Memory* loadMem(bx::FileReaderI* _reader, const char* _filePath)
{
    if(bx::open(_reader, _filePath))
    {
        uint32_t size = (uint32_t)bx::getSize(_reader);
        const bgfx::Memory* mem = bgfx::alloc(size + 1);
        bx::read(_reader, mem->data, size, bx::ErrorAssert{});
        bx::close(_reader);
        mem->data[mem->size - 1] = '\0';
        return mem;
    }

    DBG("Failed to load %s.", _filePath);
    return NULL;
}

static void* loadMem(bx::FileReaderI* _reader, bx::AllocatorI* _allocator, const bx::FilePath& _filePath, uint32_t* _size)
{
    if(bx::open(_reader, _filePath))
    {
        uint32_t size = (uint32_t)bx::getSize(_reader);
        void* data = bx::alloc(_allocator, size);
        bx::read(_reader, data, size, bx::ErrorAssert{});
        bx::close(_reader);

        if(NULL != _size)
        {
            *_size = size;
        }
        return data;
    }

    DBG("Failed to load %s.", _filePath);
    return NULL;
}

static bgfx::ShaderHandle loadShader(bx::FileReaderI* _reader, const bx::StringView& _name)
{
	bx::FilePath filePath("shaders/");

	switch (bgfx::getRendererType() )
	{
	case bgfx::RendererType::Noop:
	case bgfx::RendererType::Direct3D11:
	case bgfx::RendererType::Direct3D12: filePath.join("dx11");  break;
	case bgfx::RendererType::Agc:
	case bgfx::RendererType::Gnm:        filePath.join("pssl");  break;
	case bgfx::RendererType::Metal:      filePath.join("metal"); break;
	case bgfx::RendererType::Nvn:        filePath.join("nvn");   break;
	case bgfx::RendererType::OpenGL:     filePath.join("glsl");  break;
	case bgfx::RendererType::OpenGLES:   filePath.join("essl");  break;
	case bgfx::RendererType::Vulkan:     filePath.join("spirv"); break;
	case bgfx::RendererType::WebGPU:     filePath.join("wgsl");  break;

	case bgfx::RendererType::Count:
		BX_ASSERT(false, "You should not be here!");
		break;
	}

	char fileName[512];
	bx::strCopy(fileName, BX_COUNTOF(fileName), _name);
	bx::strCat(fileName, BX_COUNTOF(fileName), ".bin");

	filePath.join(fileName);

	bgfx::ShaderHandle handle = bgfx::createShader(loadMem(_reader, filePath.getCPtr() ) );
	if (bgfx::isValid(handle) )
	{
		bgfx::setName(handle, _name.getPtr(), _name.getLength() );
	}

	return handle;
}

bgfx::ShaderHandle loadShader(const bx::StringView& _name)
{
    entry::FileReader reader;
    return loadShader(&reader, _name);
}

bgfx::ShaderHandle loadShader(const bx::FilePath& _filePath)
{
    entry::FileReader reader;
    bgfx::ShaderHandle handle = bgfx::createShader(loadMem(&reader, _filePath.getCPtr() ) );
    // createShader rejects binaries from an older shaderc; naming the invalid handle would
    // index past the shader table.
    if(bgfx::isValid(handle))
    {
        bgfx::setName(handle, _filePath.getFileName().getPtr(), int32_t(_filePath.getFileName().getLength() ) );
    }
    return handle;
}

bgfx::ProgramHandle loadProgram(bx::FileReaderI* _reader, const bx::StringView& _vsName, const bx::StringView& _fsName)
{
    bgfx::ShaderHandle vsh = loadShader(_reader, _vsName);
    bgfx::ShaderHandle fsh = BGFX_INVALID_HANDLE;
    if(NULL != _fsName)
    {
        fsh = loadShader(_reader, _fsName);
    }

    return bgfx::createProgram(vsh, fsh, true /* destroy shaders when program is destroyed */);
}

bgfx::ProgramHandle loadProgram(const bx::StringView& _vsName, const bx::StringView& _fsName)
{
    entry::FileReader reader;
    return loadProgram(&reader, _vsName, _fsName);
}

// KTX2 has no ETC1 format of its own: bimg reads an ETC2 RGB container as ETC1, which Vulkan and
// Direct3D have no format for (the texture would be decoded to BGRA8 when it is created) and which
// has no sRGB view. Every ETC1 block is an ETC2 block that decodes the same, so it is read as ETC2.
static void readEtc1AsEtc2(bimg::ImageContainer& imageContainer)
{
    if(imageContainer.m_format == bimg::TextureFormat::ETC1)
    {
        imageContainer.m_format = bimg::TextureFormat::ETC2;
    }
}

// Containers written by the asset compiler (KTX2; also KTX and DX10-header DDS)
// carry an sRGB transfer tag. Decoded source images (PNG/JPG/...) do not reliably
// express intent, so their parse result is never trusted for this.
static bool containerCarriesSrgbTag(const bimg::ImageContainer* imageContainer)
{
    return imageContainer->m_srgb &&
           (imageContainer->m_parser == bimg::ImageParser::Ktx2 ||
            imageContainer->m_parser == bimg::ImageParser::Ktx ||
            imageContainer->m_parser == bimg::ImageParser::Dds);
}

static uint64_t applyContainerSrgbFlag(const bimg::ImageContainer* imageContainer, uint64_t _flags)
{
    if(!containerCarriesSrgbTag(imageContainer))
    {
        return _flags;
    }

    // Only sample through an sRGB view when this backend actually exposes one for
    // the format and texture dimension; otherwise fall back to raw sampling rather
    // than failing texture creation.
    const bgfx::Caps* caps = bgfx::getCaps();
    const uint32_t formatCaps = caps->formats[bgfx::TextureFormat::Enum(imageContainer->m_format)];
    uint32_t srgbCap = BGFX_CAPS_FORMAT_TEXTURE_2D_SRGB;
    if(imageContainer->m_cubeMap)
    {
        srgbCap = BGFX_CAPS_FORMAT_TEXTURE_CUBE_SRGB;
    }
    else if(bimg::isVolume(*imageContainer))
    {
        srgbCap = BGFX_CAPS_FORMAT_TEXTURE_3D_SRGB;
    }

    if(0 != (formatCaps & srgbCap))
    {
        return _flags | BGFX_TEXTURE_SRGB;
    }

    // The texture is tagged sRGB but this backend has no sRGB view for the
    // format/dimension: it will sample GAMMA-ENCODED texels as if linear (whole
    // scene lights too bright). There is no shader-side fallback decode, so at
    // least make the cause diagnosable instead of failing silently.
    gfx::log("warning",
             std::string("sRGB-tagged texture sampled RAW: no sRGB view for format ") +
                 bimg::getName(bimg::TextureFormat::Enum(imageContainer->m_format)) +
                 " on this backend; colors from this texture will be too bright.",
             __FILE__,
             uint16_t(__LINE__));

    return _flags;
}

/// The texture shapes bgfx tells apart in its emulated format caps.
enum class texture_shape : int
{
    flat,
    volume,
    cube,
};

static auto getTextureShape(const bimg::ImageContainer* imageContainer) -> texture_shape
{
    if(imageContainer->m_cubeMap)
    {
        return texture_shape::cube;
    }
    return imageContainer->m_depth > 1 ? texture_shape::volume : texture_shape::flat;
}

/// The emulated cap of one texture shape: a backend may sample a format in 2D and not in 3D (WebGL 2 has no
/// compressed 3D textures of the BC formats), and bgfx marks the format emulated for that shape only.
static auto getEmulatedCap(texture_shape shape) -> uint32_t
{
    switch(shape)
    {
        case texture_shape::cube:
            return BGFX_CAPS_FORMAT_TEXTURE_CUBE_EMULATED;
        case texture_shape::volume:
            return BGFX_CAPS_FORMAT_TEXTURE_3D_EMULATED;
        case texture_shape::flat:
        default:
            return BGFX_CAPS_FORMAT_TEXTURE_2D_EMULATED;
    }
}

static auto getTextureShapeText(texture_shape shape) -> const char*
{
    switch(shape)
    {
        case texture_shape::cube:
            return "Cube textures";
        case texture_shape::volume:
            return "3D textures";
        case texture_shape::flat:
        default:
            return "Textures";
    }
}

// A format the GPU cannot sample is decoded to RGBA8 (BGRA8 on Direct3D and Vulkan) when the texture is created:
// it loads slower, takes four to eight times the memory and loses its sRGB view. Warned once per format and shape,
// so a texture compression the deploy target lacks shows in the log.
static void warnEmulatedFormat(const bimg::ImageContainer* imageContainer)
{
    const texture_shape shape = getTextureShape(imageContainer);
    const uint32_t formatCaps = bgfx::getCaps()->formats[bgfx::TextureFormat::Enum(imageContainer->m_format)];
    if(0 == (formatCaps & getEmulatedCap(shape)))
    {
        return;
    }
    static std::mutex mutex;
    static std::set<std::pair<int, int>> warnedFormats;
    std::lock_guard<std::mutex> lock(mutex);
    if(!warnedFormats.insert({int(imageContainer->m_format), int(shape)}).second)
    {
        return;
    }
    gfx::log("warning",
             std::string(getTextureShapeText(shape)) + " in " +
                 bimg::getName(bimg::TextureFormat::Enum(imageContainer->m_format)) +
                 " are decoded when they load because this GPU cannot sample the format. They take more memory "
                 "and lose their sRGB view.",
             __FILE__,
             uint16_t(__LINE__));
}

/// Whether @p _image is laid out as bgfx reads texture memory: each side's mips largest first, sides
/// one after the other, from the start of its data. Images parsed with an allocator always are.
static bool isUploadLayout(const bimg::ImageContainer& _image)
{
    return NULL != _image.m_data && 0 == _image.m_offset && !_image.m_ktx && !_image.m_ktx2 && !_image.m_pvr3;
}

static uint16_t getSideCount(const bimg::ImageContainer& _image)
{
    return uint16_t(bx::max<uint16_t>(1, _image.m_numLayers) * (_image.m_cubeMap ? 6 : 1));
}

static void releaseImageRef(void* _ptr, void* _userData)
{
    BX_UNUSED(_ptr);
    delete static_cast<ImagePtr*>(_userData);
}

static void releaseGatheredMips(void* _ptr, void* _userData)
{
    BX_UNUSED(_ptr);
    delete static_cast<std::vector<uint8_t>*>(_userData);
}

ImagePtr imageParseShared(const void* _data, uint32_t _size, bx::Error* _err)
{
    bx::Error localErr;
    bx::Error* err = (NULL != _err) ? _err : &localErr;
    bimg::ImageContainer* image =
        bimg::imageParse(entry::getAllocator(), _data, _size, bimg::TextureFormat::Count, err);
    if(NULL == image)
    {
        return {};
    }
    readEtc1AsEtc2(*image);
    return ImagePtr(image, bimg::imageFree);
}

uint64_t imageGetTextureFlags(const bimg::ImageContainer& _image, uint64_t _flags)
{
    warnEmulatedFormat(&_image);
    return applyContainerSrgbFlag(&_image, _flags);
}

bool imageGetTextureInfo(const bimg::ImageContainer& _image, uint8_t _skip, bgfx::TextureInfo& _info)
{
    if(_skip >= _image.m_numMips)
    {
        return false;
    }
    bgfx::calcTextureSize(_info,
                          uint16_t(bx::max<uint32_t>(1, _image.m_width >> _skip)),
                          uint16_t(bx::max<uint32_t>(1, _image.m_height >> _skip)),
                          uint16_t(bx::max<uint32_t>(1, _image.m_depth >> _skip)),
                          _image.m_cubeMap,
                          1 < _image.m_numMips - _skip,
                          _image.m_numLayers,
                          bgfx::TextureFormat::Enum(_image.m_format));
    return true;
}

uint32_t imageGetSkippedSize(const bimg::ImageContainer& _image, uint8_t _skip)
{
    bgfx::TextureInfo info;
    return imageGetTextureInfo(_image, _skip, info) ? info.storageSize : 0;
}

bool imageGetSkippedRange(const bimg::ImageContainer& _image, uint8_t _skip, uint32_t& _offset, uint32_t& _size)
{
    const uint32_t size = imageGetSkippedSize(_image, _skip);
    if(0 == size || !isUploadLayout(_image) || (0 != _skip && 1 != getSideCount(_image)))
    {
        return false;
    }
    bimg::ImageMip mip;
    if(!bimg::imageGetRawData(_image, 0, _skip, _image.m_data, _image.m_size, mip))
    {
        return false;
    }
    const uint64_t offset = uint64_t(mip.m_data - static_cast<const uint8_t*>(_image.m_data));
    if(offset + size > _image.m_size)
    {
        return false;
    }
    _offset = uint32_t(offset);
    _size = size;
    return true;
}

uint32_t imageCopySkipped(const bimg::ImageContainer& _image, uint8_t _skip, void* _dst, uint32_t _dstSize)
{
    const uint32_t size = imageGetSkippedSize(_image, _skip);
    if(0 == size || _dstSize < size)
    {
        return 0;
    }
    uint8_t* dst = static_cast<uint8_t*>(_dst);
    uint32_t written = 0;
    for(uint16_t side = 0, numSides = getSideCount(_image); side < numSides; ++side)
    {
        for(uint8_t lod = _skip; lod < _image.m_numMips; ++lod)
        {
            bimg::ImageMip mip;
            if(!bimg::imageGetRawData(_image, side, lod, _image.m_data, _image.m_size, mip) || written + mip.m_size > size)
            {
                return 0;
            }
            bx::memCopy(dst + written, mip.m_data, mip.m_size);
            written += mip.m_size;
        }
    }
    return written == size ? written : 0;
}

/// The memory a texture of @p _image made at @p _skip uploads: a reference to the image when one
/// range holds it, a copy gathered from every side otherwise. Null when there is nothing to upload or
/// the gather fails: memory handed to bgfx cannot be taken back, so it is filled first.
static const bgfx::Memory* makeImageMemory(const ImagePtr& _image, uint8_t _skip)
{
    uint32_t offset = 0;
    uint32_t size = 0;
    if(imageGetSkippedRange(*_image, _skip, offset, size))
    {
        auto* ref = new ImagePtr(_image);
        return bgfx::makeRef(static_cast<const uint8_t*>(_image->m_data) + offset, size, releaseImageRef, ref);
    }
    size = imageGetSkippedSize(*_image, _skip);
    if(0 == size)
    {
        return NULL;
    }
    auto* gathered = new std::vector<uint8_t>(size);
    if(0 == imageCopySkipped(*_image, _skip, gathered->data(), size))
    {
        delete gathered;
        return NULL;
    }
    return bgfx::makeRef(gathered->data(), size, releaseGatheredMips, gathered);
}

bgfx::TextureHandle createTextureFromImage(const ImagePtr& _image, uint64_t _flags, uint8_t _skip)
{
    bgfx::TextureInfo info;
    if(!_image || !imageGetTextureInfo(*_image, _skip, info))
    {
        return BGFX_INVALID_HANDLE;
    }
    const bool isVolume = 1 < info.depth;
    if(!_image->m_cubeMap && !isVolume && !bgfx::isTextureValid(0, false, info.numLayers, info.format, _flags))
    {
        return BGFX_INVALID_HANDLE;
    }
    const bgfx::Memory* mem = makeImageMemory(_image, _skip);
    if(NULL == mem)
    {
        return BGFX_INVALID_HANDLE;
    }
    const bool hasMips = 1 < info.numMips;
    if(_image->m_cubeMap)
    {
        return bgfx::createTextureCube(info.width, hasMips, info.numLayers, info.format, _flags, mem);
    }
    if(isVolume)
    {
        return bgfx::createTexture3D(info.width, info.height, info.depth, hasMips, info.format, _flags, mem);
    }
    return bgfx::createTexture2D(info.width, info.height, hasMips, info.numLayers, info.format, _flags, mem);
}

namespace
{

auto can_flip_normal_y_format(bimg::TextureFormat::Enum _format) -> bool
{
    if(bimg::isCompressed(_format) || bimg::isFloat(_format))
    {
        return false;
    }

    return bimg::getUnpack(_format) != nullptr && bimg::getPack(_format) != nullptr;
}

auto flip_normal_y_mip_ldr(bimg::ImageMip& _mip, bimg::TextureFormat::Enum _format) -> bool
{
    const bimg::UnpackFn unpack = bimg::getUnpack(_format);
    const bimg::PackFn pack = bimg::getPack(_format);
    if(nullptr == unpack || nullptr == pack)
    {
        return false;
    }

    const uint32_t bpp = bimg::getBitsPerPixel(_format);
    if(0 == bpp || (bpp % 8) != 0)
    {
        return false;
    }

    const uint32_t bytes_per_pixel = bpp / 8;
    const uint32_t width = _mip.m_width;
    const uint32_t height = _mip.m_height;
    const uint32_t depth = bx::max<uint32_t>(1, _mip.m_depth);
    const uint32_t row_stride = width * bytes_per_pixel;
    const uint32_t slice_stride = row_stride * height;

    uint8_t* slice = const_cast<uint8_t*>(_mip.m_data);
    for(uint32_t zz = 0; zz < depth; ++zz)
    {
        uint8_t* row = slice + zz * slice_stride;
        for(uint32_t yy = 0; yy < height; ++yy)
        {
            uint8_t* pixel = row;
            for(uint32_t xx = 0; xx < width; ++xx)
            {
                float rgba[4];
                unpack(rgba, pixel);
                rgba[1] = 1.0f - rgba[1];
                pack(pixel, rgba);
                pixel += bytes_per_pixel;
            }
            row += row_stride;
        }
    }

    return true;
}

auto flip_normal_y_all_mips_ldr(bimg::ImageContainer* _image) -> bool
{
    if(!can_flip_normal_y_format(_image->m_format))
    {
        return false;
    }

    for(uint8_t mip = 0; mip < _image->m_numMips; ++mip)
    {
        for(uint16_t layer = 0; layer < _image->m_numLayers; ++layer)
        {
            bimg::ImageMip mipData;
            if(!bimg::imageGetRawData(*_image, layer, mip, _image->m_data, _image->m_size, mipData))
            {
                continue;
            }

            if(!flip_normal_y_mip_ldr(mipData, _image->m_format))
            {
                return false;
            }
        }
    }

    return true;
}

auto ensure_rgba8_opaque_alpha(bimg::ImageContainer* _image) -> void
{
    if(nullptr == _image)
    {
        return;
    }

    if(_image->m_format != bimg::TextureFormat::RGBA8)
    {
        return;
    }

    for(uint8_t mip = 0; mip < _image->m_numMips; ++mip)
    {
        for(uint16_t layer = 0; layer < _image->m_numLayers; ++layer)
        {
            bimg::ImageMip mipData;
            if(!bimg::imageGetRawData(*_image, layer, mip, _image->m_data, _image->m_size, mipData))
            {
                continue;
            }

            const uint32_t width = mipData.m_width;
            const uint32_t height = mipData.m_height;
            const uint32_t depth = bx::max<uint32_t>(1, mipData.m_depth);
            const uint32_t row_stride = width * 4;
            const uint32_t slice_stride = row_stride * height;

            uint8_t* slice = const_cast<uint8_t*>(mipData.m_data);
            for(uint32_t zz = 0; zz < depth; ++zz)
            {
                uint8_t* row = slice + zz * slice_stride;
                for(uint32_t yy = 0; yy < height; ++yy)
                {
                    uint8_t* pixel = row;
                    for(uint32_t xx = 0; xx < width; ++xx)
                    {
                        // PNG RGB sources often decode with alpha=0; make preview/texturec input opaque.
                        if(0 == pixel[3])
                        {
                            pixel[3] = 255;
                        }
                        pixel += 4;
                    }
                    row += row_stride;
                }
            }
        }
    }
}

} // namespace

bool imageFlipTangentSpaceNormalY(bimg::ImageContainer*& _image)
{
    if(NULL == _image)
    {
        return false;
    }

    if(bimg::isCompressed(_image->m_format))
    {
        bimg::ImageContainer* decoded =
            bimg::imageConvert(entry::getAllocator(), bimg::TextureFormat::RGBA8, *_image);
        if(NULL == decoded)
        {
            return false;
        }

        bimg::imageFree(_image);
        _image = decoded;
    }

    if(!flip_normal_y_all_mips_ldr(_image))
    {
        return false;
    }

    return true;
}

bool imagePrepareNormalMapBakePng(bimg::ImageContainer*& _image)
{
    if(nullptr == _image)
    {
        return false;
    }

    if(_image->m_format != bimg::TextureFormat::RGBA8)
    {
        bimg::ImageContainer* converted =
            bimg::imageConvert(entry::getAllocator(), bimg::TextureFormat::RGBA8, *_image);
        if(nullptr == converted)
        {
            return false;
        }

        bimg::imageFree(_image);
        _image = converted;
    }

    ensure_rgba8_opaque_alpha(_image);
    return true;
}

bgfx::TextureHandle loadTexture(const void* _data,
                                uint32_t _size,
                                uint64_t _flags,
                                uint8_t _skip,
                                bgfx::TextureInfo* _info,
                                bimg::Orientation::Enum* _orientation,
                                const char* _name,
                                bx::Error* _err,
                                const TexturePreCreateFn& _preCreate)
{
    bgfx::TextureHandle handle = BGFX_INVALID_HANDLE;

    if(NULL != _info)
    {
        bx::memSet(_info, 0, sizeof(*_info));
        _info->format = bgfx::TextureFormat::Unknown;
    }

    if(NULL != _orientation)
    {
        *_orientation = bimg::Orientation::R0;
    }

    const ImagePtr image = imageParseShared(_data, _size, _err);
    if(!image)
    {
        return handle;
    }
    if(NULL != _orientation)
    {
        *_orientation = image->m_orientation;
    }

    const uint8_t skip = bx::min<uint8_t>(_skip, uint8_t(image->m_numMips - 1));
    bgfx::TextureInfo info;
    if(!imageGetTextureInfo(*image, skip, info))
    {
        return handle;
    }
    if(NULL != _info)
    {
        *_info = info;
    }

    // The image is parsed and its GPU footprint is known; the caller may reject the allocation.
    if(_preCreate && !_preCreate(info))
    {
        return handle;
    }

    handle = createTextureFromImage(image, imageGetTextureFlags(*image, _flags), skip);
    if(bgfx::isValid(handle) && NULL != _name)
    {
        bgfx::setName(handle, _name, int32_t(bx::strLen(_name)));
    }
    return handle;
}

bgfx::TextureHandle loadTexture(bx::FileReaderI* _reader,
                                const bx::FilePath& _filePath,
                                uint64_t _flags,
                                uint8_t _skip,
                                bgfx::TextureInfo* _info,
                                bimg::Orientation::Enum* _orientation,
                                bx::Error* _err,
                                const TexturePreCreateFn& _preCreate = nullptr)
{
    bgfx::TextureHandle handle = BGFX_INVALID_HANDLE;

    if (NULL != _info)
	{
		bx::memSet(_info, 0, sizeof(*_info) );
		_info->format = bgfx::TextureFormat::Unknown;
	}

	if (NULL != _orientation)
	{
		*_orientation = bimg::Orientation::R0;
	}

    uint32_t size;
    void* data = load(_reader, entry::getAllocator(), _filePath, &size);
    if(NULL != data)
    {
        const bx::StringView name(_filePath);
        handle = loadTexture(data, size, _flags, _skip, _info, _orientation, name.getPtr(), _err, _preCreate);
        unload(data);
    }

    return handle;
}

bgfx::TextureHandle loadTexture(const bx::FilePath& _filePath,
                                uint64_t _flags,
                                uint8_t _skip,
                                bgfx::TextureInfo* _info,
                                bimg::Orientation::Enum* _orientation,
                                bx::Error* _err,
                                const TexturePreCreateFn& _preCreate)
{
    entry::FileReader reader;
    return loadTexture(&reader, _filePath, _flags, _skip, _info, _orientation, _err, _preCreate);
}

bimg::ImageContainer* imageLoad(const void* data, uint32_t size, bgfx::TextureFormat::Enum _dstFormat)
{
    bimg::ImageContainer* image =
        bimg::imageParse(entry::getAllocator(), data, size, bimg::TextureFormat::Enum(_dstFormat));
    if(image != nullptr)
    {
        readEtc1AsEtc2(*image);
    }
    return image;
}

bimg::ImageContainer* imageLoad(const bx::FilePath& _filePath, bgfx::TextureFormat::Enum _dstFormat)
{
    entry::FileReader reader;

    uint32_t size = 0;
    void* data = loadMem(&reader, entry::getAllocator(), _filePath, &size);

    if(data == nullptr)
    {
        return nullptr;
    }

    // imageParse copies what it decodes into a container of its own; the file bytes are ours to free.
    bimg::ImageContainer* image =
        bimg::imageParse(entry::getAllocator(), data, size, bimg::TextureFormat::Enum(_dstFormat));
    bx::free(entry::getAllocator(), data);
    if(image != nullptr)
    {
        readEtc1AsEtc2(*image);
    }
    return image;
}

bool imageParseInfo(const void* _data, uint32_t _size, bimg::ImageContainer& _info, bx::Error* _err)
{
    if(_data == nullptr || _size == 0)
    {
        return false;
    }

    const bool parsed = bimg::imageParseInfo(entry::getAllocator(), _info, _data, _size, _err);
    readEtc1AsEtc2(_info);
    return parsed;
}

bool imageParseInfo(const bx::FilePath& _filePath, bimg::ImageContainer& _info, bx::Error* _err)
{
    uint32_t size = 0;
    entry::FileReader reader;
    void* data = load(&reader, entry::getAllocator(), _filePath, &size);
    if(data == nullptr)
    {
        return false;
    }

    const bool parsed = bimg::imageParseInfo(entry::getAllocator(), _info, data, size, _err);
    unload(data);
    readEtc1AsEtc2(_info);
    return parsed;
}

void calcTangents(void* _vertices,
                  uint16_t _numVertices,
                  bgfx::VertexLayout _layout,
                  const uint16_t* _indices,
                  uint32_t _numIndices)
{
    struct PosTexcoord
    {
        float m_x;
        float m_y;
        float m_z;
        float m_pad0;
        float m_u;
        float m_v;
        float m_pad1;
        float m_pad2;
    };

    float* tangents = new float[6 * _numVertices];
    bx::memSet(tangents, 0, 6 * _numVertices * sizeof(float));

    PosTexcoord v0;
    PosTexcoord v1;
    PosTexcoord v2;

    for(uint32_t ii = 0, num = _numIndices / 3; ii < num; ++ii)
    {
        const uint16_t* indices = &_indices[ii * 3];
        uint32_t i0 = indices[0];
        uint32_t i1 = indices[1];
        uint32_t i2 = indices[2];

        bgfx::vertexUnpack(&v0.m_x, bgfx::Attrib::Position, _layout, _vertices, i0);
        bgfx::vertexUnpack(&v0.m_u, bgfx::Attrib::TexCoord0, _layout, _vertices, i0);

        bgfx::vertexUnpack(&v1.m_x, bgfx::Attrib::Position, _layout, _vertices, i1);
        bgfx::vertexUnpack(&v1.m_u, bgfx::Attrib::TexCoord0, _layout, _vertices, i1);

        bgfx::vertexUnpack(&v2.m_x, bgfx::Attrib::Position, _layout, _vertices, i2);
        bgfx::vertexUnpack(&v2.m_u, bgfx::Attrib::TexCoord0, _layout, _vertices, i2);

        const float bax = v1.m_x - v0.m_x;
        const float bay = v1.m_y - v0.m_y;
        const float baz = v1.m_z - v0.m_z;
        const float bau = v1.m_u - v0.m_u;
        const float bav = v1.m_v - v0.m_v;

        const float cax = v2.m_x - v0.m_x;
        const float cay = v2.m_y - v0.m_y;
        const float caz = v2.m_z - v0.m_z;
        const float cau = v2.m_u - v0.m_u;
        const float cav = v2.m_v - v0.m_v;

        const float det = (bau * cav - bav * cau);
        const float invDet = 1.0f / det;

        const float tx = (bax * cav - cax * bav) * invDet;
        const float ty = (bay * cav - cay * bav) * invDet;
        const float tz = (baz * cav - caz * bav) * invDet;

        const float bx = (cax * bau - bax * cau) * invDet;
        const float by = (cay * bau - bay * cau) * invDet;
        const float bz = (caz * bau - baz * cau) * invDet;

        for(uint32_t jj = 0; jj < 3; ++jj)
        {
            float* tanu = &tangents[indices[jj] * 6];
            float* tanv = &tanu[3];
            tanu[0] += tx;
            tanu[1] += ty;
            tanu[2] += tz;

            tanv[0] += bx;
            tanv[1] += by;
            tanv[2] += bz;
        }
    }

    for(uint32_t ii = 0; ii < _numVertices; ++ii)
    {
        const bx::Vec3 tanu = bx::load<bx::Vec3>(&tangents[ii * 6]);
        const bx::Vec3 tanv = bx::load<bx::Vec3>(&tangents[ii * 6 + 3]);

        float nxyzw[4];
        bgfx::vertexUnpack(nxyzw, bgfx::Attrib::Normal, _layout, _vertices, ii);

        const bx::Vec3 normal = bx::load<bx::Vec3>(nxyzw);
        const float ndt = bx::dot(normal, tanu);
        const bx::Vec3 nxt = bx::cross(normal, tanu);
        const bx::Vec3 tmp = bx::sub(tanu, bx::mul(normal, ndt));

        float tangent[4];
        bx::store(tangent, bx::normalize(tmp));
        tangent[3] = bx::dot(nxt, tanv) < 0.0f ? -1.0f : 1.0f;

        bgfx::vertexPack(tangent, true, bgfx::Attrib::Tangent, _layout, _vertices, ii);
    }

    delete[] tangents;
}

namespace
{
/// A readTexture or readBuffer copy that has not landed yet. The render thread writes the pixels when it
/// executes the frame the read was issued in, so the readback texture and the pixel buffer must both
/// outlive that copy.
struct PendingReadback
{
    /// None for a buffer, which is read as it is.
    bgfx::TextureHandle readback = BGFX_INVALID_HANDLE;
    ReadbackImage image;
    uint32_t readyFrame = 0;
    ReadbackFn onLanded;
};

/// Each readback lives on the heap, so its pixel buffer never moves while bgfx holds a pointer into it.
std::vector<std::unique_ptr<PendingReadback>>& getPendingReadbacks()
{
    static std::vector<std::unique_ptr<PendingReadback>> readbacks;
    return readbacks;
}

void writePng(const bx::FilePath& _filePath, const ReadbackImage& _image)
{
    bx::FileWriter writer;
    if(!bx::makeAll(_filePath.getPath()) || !bx::open(&writer, _filePath))
    {
        gfx::log("error", std::string("saveToFile: cannot open ") + _filePath.getCPtr(), __FILE__, __LINE__);
        return;
    }
    bx::Error err;
    bimg::imageWritePng(&writer,
                        _image.width,
                        _image.height,
                        _image.width * 4,
                        _image.pixels.data(),
                        bimg::TextureFormat::RGBA8,
                        false,
                        &err);
    bx::close(&writer);
    if(!err.isOk())
    {
        gfx::log("error", std::string("saveToFile: cannot write ") + _filePath.getCPtr(), __FILE__, __LINE__);
    }
}
} // namespace

bool readTexture(bgfx::ViewId viewId,
                 bgfx::TextureHandle _texture,
                 uint32_t width,
                 uint32_t height,
                 ReadbackFn _onLanded,
                 bgfx::TextureFormat::Enum _format)
{
    if(!bgfx::isValid(_texture) || 0 == width || 0 == height)
    {
        return false;
    }
    // A blit copies texels without converting them, so the readback has the format of the texture.
    constexpr uint64_t flags = BGFX_TEXTURE_BLIT_DST | BGFX_TEXTURE_READ_BACK | BGFX_SAMPLER_U_CLAMP |
                               BGFX_SAMPLER_V_CLAMP;
    auto pending = std::make_unique<PendingReadback>();
    pending->readback = bgfx::createTexture2D(uint16_t(width), uint16_t(height), false, 1, _format, flags);
    if(!bgfx::isValid(pending->readback))
    {
        return false;
    }
    bgfx::TextureInfo info;
    bgfx::calcTextureSize(info, uint16_t(width), uint16_t(height), 1, false, false, 1, _format);
    pending->image.pixels.resize(info.storageSize);
    pending->image.width = width;
    pending->image.height = height;
    pending->onLanded = std::move(_onLanded);
    bgfx::touch(viewId);
    bgfx::blit(viewId, bgfx::TextureRegion{.handle = pending->readback}, bgfx::TextureRegion{.handle = _texture});
    pending->readyFrame = bgfx::read(bgfx::TextureRegion{.handle = pending->readback}, pending->image.pixels.data());
    getPendingReadbacks().push_back(std::move(pending));
    return true;
}

bool readBuffer(bgfx::BufferHandle _buffer, uint32_t _size, BufferReadbackFn _onLanded)
{
    if(!bgfx::isValid(_buffer) || 0 == _size)
    {
        return false;
    }
    auto pending = std::make_unique<PendingReadback>();
    pending->image.pixels.resize(_size);
    pending->onLanded = [onLanded = std::move(_onLanded)](ReadbackImage&& _image)
    {
        onLanded(std::move(_image.pixels));
    };
    pending->readyFrame = bgfx::read(bgfx::BufferRegion{.handle = _buffer, .size = _size}, pending->image.pixels.data());
    getPendingReadbacks().push_back(std::move(pending));
    return true;
}

bool saveToFile(bgfx::ViewId viewId, const bx::FilePath& _filePath, bgfx::FrameBufferHandle fbo, uint32_t width, uint32_t height)
{
    return readTexture(viewId,
                       bgfx::getTexture(fbo),
                       width,
                       height,
                       [_filePath](ReadbackImage&& _image)
                       {
                           writePng(_filePath, _image);
                       });
}

void deliverLandedReadbacks(uint32_t _renderFrame)
{
    auto& readbacks = getPendingReadbacks();
    if(readbacks.empty())
    {
        return;
    }
    // Taken out of the list before any callback runs: a callback may issue a new readback.
    const auto landed = std::stable_partition(readbacks.begin(),
                                              readbacks.end(),
                                              [_renderFrame](const std::unique_ptr<PendingReadback>& _pending)
                                              {
                                                  return _pending->readyFrame > _renderFrame;
                                              });
    std::vector<std::unique_ptr<PendingReadback>> delivered(std::make_move_iterator(landed),
                                                            std::make_move_iterator(readbacks.end()));
    readbacks.erase(landed, readbacks.end());
    for(const auto& pending : delivered)
    {
        if(bgfx::isValid(pending->readback))
        {
            bgfx::destroy(pending->readback);
        }
        if(pending->onLanded)
        {
            pending->onLanded(std::move(pending->image));
        }
    }
}

void finishReadbacks()
{
    // bgfx::read lands within two frames, so this loop ends after at most a couple of iterations.
    while(!getPendingReadbacks().empty())
    {
        deliverLandedReadbacks(bgfx::frame());
    }
}

bool imageSave(const char* saveAs, bimg::ImageContainer* image, const char* format_hint)
{
    if (!image || !saveAs)
    {
        return false;
    }
    // Format dispatch key: explicit hint (final destination path/ext) or save path.
    const char* format_key = (format_hint && format_hint[0] != '\0') ? format_hint : saveAs;
    bx::FileWriter writer;
    bx::Error err;

    if (bx::open(&writer, saveAs, false, &err))
    {
        if (!bx::strFindI(format_key, "tga").isEmpty())
        {
            bimg::imageWriteTga(&writer, image->m_width, image->m_height, image->m_width * 4, image->m_data, false, false, &err);
        }
        else if (!bx::strFindI(format_key, "ktx").isEmpty())
        {
            bimg::imageWriteKtx(&writer, *image, image->m_data, image->m_size, &err);
        }
        else if (!bx::strFindI(format_key, "dds").isEmpty())
        {
            bimg::imageWriteDds(&writer, *image, image->m_data, image->m_size, &err);
        }
        else if (!bx::strFindI(format_key, "png").isEmpty())
        {
            if (image->m_format != bimg::TextureFormat::RGBA8)
            {
                auto converted = bimg::imageConvert(entry::getAllocator(), bimg::TextureFormat::RGBA8, *image);
                if(converted)
                {
                    bimg::ImageMip mip;
                    bimg::imageGetRawData(*converted, 0, 0, converted->m_data, converted->m_size, mip);
                    bimg::imageWritePng(&writer
                                        , mip.m_width
                                        , mip.m_height
                                        , mip.m_width*4
                                        , mip.m_data
                                        , converted->m_format
                                        , false
                                        , &err
                                        );
                    bimg::imageFree(converted);
                }
                else
                {
                    //err.setError(bx::ErrorResult())
                }
                //help("Incompatible image texture format. image PNG format must be RGBA8.", err);
            }
            else
            {
                bimg::ImageMip mip;
                bimg::imageGetRawData(*image, 0, 0, image->m_data, image->m_size, mip);
                bimg::imageWritePng(&writer
                                    , mip.m_width
                                    , mip.m_height
                                    , mip.m_width*4
                                    , mip.m_data
                                    , image->m_format
                                    , false
                                    , &err
                                    );
            }
        }
        else if (!bx::strFindI(format_key, "exr").isEmpty())
        {
            bimg::ImageMip mip;
            bimg::imageGetRawData(*image, 0, 0, image->m_data, image->m_size, mip);
            bimg::imageWriteExr(&writer
                                , mip.m_width
                                , mip.m_height
                                , mip.m_width*8
                                , mip.m_data
                                , image->m_format
                                , false
                                , &err
                                );
        }
        else if (!bx::strFindI(format_key, "hdr").isEmpty())
        {
            bimg::ImageMip mip;
            bimg::imageGetRawData(*image, 0, 0, image->m_data, image->m_size, mip);
            bimg::imageWriteHdr(&writer
                                , mip.m_width
                                , mip.m_height
                                , mip.m_width*getBitsPerPixel(mip.m_format)/8
                                , mip.m_data
                                , image->m_format
                                , false
                                , &err
                                );
        }

        bx::close(&writer);
    }

    return err.isOk();
}
