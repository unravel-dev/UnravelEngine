#pragma once

#include "handle_impl.h"
#include <string>

#include "frame_buffer.h"
#include "texture.h"

#include <limits>
#include <map>
#include <memory>

namespace gfx
{

void deinit_uniform_cache();

/**
 * @brief Creates a uniform that changes at the given frequency (per draw, view or frame).
 *
 * The frequency is remembered by name: every later reference to the uniform (a shader's
 * reflected uniforms, gfx::uniform) keeps it, where a plain bgfx::createUniform by name would
 * reset it to per draw. Every uniform that is not per draw is created here, never with
 * bgfx::createUniform directly: a frequency only bgfx was told is lost at the next reference.
 */
auto create_uniform(const std::string& _name,
                    bgfx::UniformFreq::Enum _freq,
                    bgfx::UniformType::Enum _type,
                    std::uint16_t _num = 1) -> bgfx::UniformHandle;

struct uniform : public handle_impl<uniform, bgfx::UniformHandle>
{
    uniform() = default;
    ~uniform();
    //-----------------------------------------------------------------------------
    //  Name : populate ()
    /// <summary>
    ///
    ///
    ///
    /// </summary>
    //-----------------------------------------------------------------------------
    uniform(const std::string& _name, bgfx::UniformType::Enum _type, std::uint16_t _num = 1);

    //-----------------------------------------------------------------------------
    //  Name : populate ()
    /// <summary>
    ///
    ///
    ///
    /// </summary>
    //-----------------------------------------------------------------------------
    uniform(handle_type_t _handle);

    //-----------------------------------------------------------------------------
    //  Name : set_texture ()
    /// <summary>
    ///
    ///
    ///
    /// </summary>
    //-----------------------------------------------------------------------------
    void set_texture(uint8_t _stage,
                     const gfx::frame_buffer* _handle,
                     uint8_t _attachment = 0,
                     uint32_t _flags = std::numeric_limits<uint32_t>::max());

    //-----------------------------------------------------------------------------
    //  Name : set_texture ()
    /// <summary>
    ///
    ///
    ///
    /// </summary>
    //-----------------------------------------------------------------------------
    /// Binds @p _texture; @p _read says whether a copy without its top mips will do (texture_read).
    void set_texture(uint8_t _stage,
                     const gfx::texture* _texture,
                     uint32_t _flags = std::numeric_limits<uint32_t>::max(),
                     texture_read _read = texture_read::full);

    //-----------------------------------------------------------------------------
    //  Name : set_uniform ()
    /// <summary>
    ///
    ///
    ///
    /// </summary>
    //-----------------------------------------------------------------------------
    void set_uniform(const void* _value, uint16_t _num = 1);

    /// Uniform info
    bgfx::UniformInfo info;
};

} // namespace gfx
