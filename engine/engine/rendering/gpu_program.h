#pragma once
#include <engine/engine_export.h>

#include <engine/assets/asset_handle.h>

#include <graphics/program.h>
#include <graphics/shader.h>
#include <math/math.h>
#include <unordered_set>

namespace unravel
{
/**
 * @brief Class representing a GPU program.
 *
 * The internal program is never null, and every method is safe while it cannot run: a shader that failed to build
 * leaves an empty program whose native_handle() is invalid.
 *
 * begin() is the one gate for a frame's work: a pass calls it before binding anything, and skips its draw or dispatch
 * when it returns false. It also rebuilds the program from reloaded shaders, so work gated on is_valid() instead would
 * never pick up a shader fixed after a failed start. is_valid() only reports the state, for init() results.
 */
class gpu_program
{
public:
    using ptr = std::shared_ptr<gpu_program>;
    using wptr = std::weak_ptr<gpu_program>;
    using uptr = std::unique_ptr<gpu_program>;

    /**
     * @brief Default constructor.
     */
    gpu_program() = default;

    /**
     * @brief Constructor to create a program from a compute shader asset.
     *
     * @param compute_shader The compute shader asset.
     * @param variant The compute shader's variant, as its .eshader lists it.
     * @param is_wanted Whether the program builds now (set_wanted).
     */
    gpu_program(asset_handle<gfx::shader> compute_shader,
                std::string variant = gfx::shader::DEFAULT_VARIANT,
                bool is_wanted = true);

    /**
     * @brief Constructor to create a program from vertex and fragment shader assets.
     *
     * @param vertex_shader The vertex shader asset.
     * @param fragment_shader The fragment shader asset.
     */
    gpu_program(asset_handle<gfx::shader> vertex_shader, asset_handle<gfx::shader> fragment_shader);

    /**
     * @brief Constructor to create a program from variants of vertex and fragment shader assets.
     *
     * @param vertex_shader The vertex shader asset.
     * @param vertex_variant The vertex shader's variant, as its .eshader lists it. Where vertex shaders read their
     *        shader buffers from textures, the program draws with the variant's texture twin when the shader has one
     *        (get_shader_buffer_variant).
     * @param fragment_shader The fragment shader asset.
     * @param fragment_variant The fragment shader's variant, as its .eshader lists it.
     * @param is_wanted Whether the program builds now (set_wanted).
     */
    gpu_program(asset_handle<gfx::shader> vertex_shader,
                std::string vertex_variant,
                asset_handle<gfx::shader> fragment_shader,
                std::string fragment_variant = gfx::shader::DEFAULT_VARIANT,
                bool is_wanted = true);

    /**
     * @brief Whether the program is built. An unwanted one releases its GPU program and stays invalid, begin() false,
     * until it is wanted again, when it builds at once. For programs of features a project's settings may turn off:
     * the GPU program costs memory and, on WebGL 2, a link when it is created. The program object stays, so pointers
     * to it stay good.
     */
    void set_wanted(bool is_wanted);

    /**
     * @brief Begins usage of the program. Checks validity of attached shaders and
     * recreates the internal program if necessary.
     *
     * @return true if the program can run, false if the work that needs it must be skipped.
     */
    auto begin() -> bool;

    /**
     * @brief Indicates the end of working with a program.
     */
    void end();

    /**
     * @brief Sets the texture for a specific stage using a frame buffer.
     *
     * @param _stage The stage number.
     * @param _sampler The sampler name.
     * @param _handle The frame buffer handle.
     * @param _attachment The attachment point.
     * @param _flags The texture flags.
     */
    void set_texture(std::uint8_t stage,
                     const hpp::string_view& sampler,
                     const gfx::frame_buffer* handle,
                     uint8_t attachment = 0,
                     std::uint32_t flags = std::numeric_limits<std::uint32_t>::max());

    /**
     * @brief Sets the texture for a specific stage using a texture.
     *
     * @param _stage The stage number.
     * @param _sampler The sampler name.
     * @param _texture The texture handle.
     * @param _flags The texture flags.
     */
    void set_texture(std::uint8_t stage,
                     const hpp::string_view& sampler,
                     const gfx::texture* texture,
                     std::uint32_t flags = std::numeric_limits<std::uint32_t>::max(),
                     gfx::texture_read read = gfx::texture_read::full);

    /**
     * @brief Sets a uniform value in the shader program.
     *
     * @param _name The name of the uniform.
     * @param _value The value to set.
     * @param _num The number of elements (default is 1).
     */
    void set_uniform(const hpp::string_view& name, const void* value, std::uint16_t num = 1);

    /**
     * @brief Sets a uniform value in the shader program.
     *
     * @param _name The name of the uniform.
     * @param _value The vec4 value to set.
     * @param _num The number of elements (default is 1).
     */
    void set_uniform(const hpp::string_view& name, const math::vec4& value, std::uint16_t num = 1);

    /**
     * @brief Sets a uniform value in the shader program.
     *
     * @param _name The name of the uniform.
     * @param _value The vec3 value to set.
     * @param _num The number of elements (default is 1).
     */
    void set_uniform(const hpp::string_view& name, const math::vec3& value, std::uint16_t num = 1);

    /**
     * @brief Sets a uniform value in the shader program.
     *
     * @param _name The name of the uniform.
     * @param _value The vec2 value to set.
     * @param _num The number of elements (default is 1).
     */
    void set_uniform(const hpp::string_view& name, const math::vec2& value, std::uint16_t num = 1);

    /**
     * @brief Retrieves a uniform from the shader program.
     *
     * @param _name The name of the uniform.
     * @return The uniform pointer.
     */
    auto get_uniform(const hpp::string_view& name) -> gfx::program::uniform_ptr;

    /**
     * @brief Retrieves the native handle of the internal shader program.
     *
     * @return The native handle of the program; an invalid handle when the program cannot run.
     */
    auto native_handle() const -> gfx::program::handle_type_t;

    /**
     * @brief Retrieves the shader assets that created the shader program.
     *
     * @return The vector of shader assets.
     */
    auto get_shaders() const -> const std::vector<asset_handle<gfx::shader>>&;

    /**
     * @brief Checks if the GPU program is valid, without picking up reloaded shaders (see begin()).
     *
     * @return true if the program is valid, false otherwise.
     */
    auto is_valid() const -> bool;

    /**
     * @brief Counts the rebuilds of the internal program. Work cached from the program's output, per view for instance,
     *        holds only while this stays the same.
     */
    auto get_revision() const -> std::uint32_t;

    /**
     * @brief Populates the GPU program.
     */
    void populate();

    /**
     * @brief Attaches a shader to the GPU program.
     *
     * @param shader The shader to attach.
     * @param variant The variant to use.
     */
    void attach_shader(asset_handle<gfx::shader> shader, std::string variant = gfx::shader::DEFAULT_VARIANT);

private:
    using shader_assets = std::array<gfx::shader::ptr, 2>;
    using selected_shaders = std::array<const gfx::shader*, 2>;

    /**
     * @brief Why the attached shaders can never make a program, for an error message. Empty when they can, and for a
     *        shader that failed to load, which a reload may still bring.
     *
     * @param assets The attached shaders' assets.
     * @param selected The variant of each that the program uses; null where the asset does not have it.
     */
    auto find_refusal(const shader_assets& assets, const selected_shaders& selected) const -> std::string;

    /**
     * @brief The attached shader for an error message: its key, and its variant when it uses a named one.
     */
    auto describe_shader(std::size_t index) const -> std::string;

    /**
     * @brief Replaces the program with one of the selected shaders, and reports a pair bgfx refuses.
     */
    void create_program(const selected_shaders& selected);

    std::vector<asset_handle<gfx::shader>> shaders_; ///< Shaders that created this program.
    std::vector<std::string> variants_;              ///< The variant used of each shader.
    shader_assets shaders_cached_{nullptr, nullptr}; ///< Cached shaders.
    std::shared_ptr<gfx::program> program_ = std::make_shared<gfx::program>(); ///< The GPU program, never null.
    std::uint32_t revision_ = 0;                     ///< Rebuilds of the program.
    bool is_wanted_ = true;                          ///< Whether the program is built (set_wanted).
};

/**
 * @brief The varyings a vertex and a fragment shader both declare, but not the same way, for an error message: each with
 *        the two declarations. Empty when they agree.
 */
auto describe_varying_mismatches(const gfx::shader& vertex, const gfx::shader& fragment) -> std::string;

/**
 * @brief Structure for caching uniforms.
 */
struct uniforms_cache
{
    /**
     * @brief Caches a uniform in the GPU program.
     *
     * @param program The GPU program.
     * @param uniform The uniform to cache.
     * @param name The name of the uniform.
     */

    /**
     * Creates the uniform directly instead of looking it up in the program: bgfx dedupes
     * uniforms by name, so this yields the same handle the program's own reflection would,
     * on every backend.
     *
     * ORDER CONTRACT: call cache_uniforms() BEFORE constructing the gpu_program. GLSL
     * shaders compiled at profile >= 400 carry no uniform metadata, so the OpenGL renderer
     * can only wire a program's uniforms from ones registered BEFORE the program links --
     * and relinking later cannot repair it, because bgfx dedupes programs by shader pair
     * and returns the already-linked object. A program created before its uniforms leaves
     * every sampler on texture unit 0 under GL: silently sampling the wrong texture, or
     * invalidating the whole draw when unit 0 already serves a different sampler type
     * (GL_INVALID_OPERATION "program texture usage"). The bgfx warning "User defined
     * uniform '...' is not found" in the log means this contract was broken.
     */
    void cache_uniform(gpu_program* program, gfx::program::uniform_ptr& uniform, const hpp::string_view& name, bgfx::UniformType::Enum type, uint16_t num = 1)
    {
        (void)program;
        uniform = std::make_shared<gfx::uniform>(std::string(name), type, num);
    }
};

} // namespace unravel

namespace gfx
{

/**
 * @brief Sets the transformation matrices.
 *
 * @param matrices The vector of transformation matrices.
 */
void set_transform(const std::vector<math::transform::mat4_t>& matrices);

/**
 * @brief Sets the transformations.
 *
 * @param matrices The vector of transformations.
 */
void set_transform(const std::vector<math::transform>& matrices);

/**
 * @brief Sets the transformation matrix.
 *
 * @param matrix The transformation matrix.
 */
void set_world_transform(const math::transform::mat4_t& matrix);
void set_transform(const math::transform::mat4_t& matrix);

/**
 * @brief Sets the transformation.
 *
 * @param matrix The transformation.
 */
void set_world_transform(const math::transform& matrix);
void set_transform(const math::transform& matrix);

/**
 * @brief Previous-frame counterpart of set_world_transform (uniform u_prev_world), used by
 * the velocity (motion vector) pass to deliver last frame's world matrix.
 */
void set_prev_world_transform(const math::transform::mat4_t& matrix);

/**
 * @brief Sets the texture for a specific stage using a frame buffer.
 *
 * @param uniform The uniform pointer.
 * @param _stage The stage number.
 * @param _handle The frame buffer handle.
 * @param _attachment The attachment point.
 * @param _flags The texture flags.
 */
void set_texture(const gfx::program::uniform_ptr& uniform,
                 std::uint8_t stage,
                 const gfx::frame_buffer::ptr& handle,
                 uint8_t attachment = 0,
                 std::uint32_t flags = std::numeric_limits<std::uint32_t>::max());

/**
 * @brief Sets the texture for a specific stage using a texture.
 *
 * @param uniform The uniform pointer.
 * @param _stage The stage number.
 * @param _texture The texture handle.
 * @param _flags The texture flags.
 */
void set_texture(const gfx::program::uniform_ptr& uniform,
                 std::uint8_t stage,
                 const gfx::texture::ptr& texture,
                 std::uint32_t flags = std::numeric_limits<std::uint32_t>::max(),
                 gfx::texture_read read = gfx::texture_read::full);

/**
 * @brief Sets the texture for a specific stage using a frame buffer.
 *
 * @param uniform The uniform pointer.
 * @param _stage The stage number.
 * @param _handle The frame buffer handle.
 * @param _attachment The attachment point.
 * @param _flags The texture flags.
 */
void set_texture(const gfx::program::uniform_ptr& uniform,
                 std::uint8_t stage,
                 const gfx::frame_buffer* handle,
                 uint8_t attachment = 0,
                 std::uint32_t flags = std::numeric_limits<std::uint32_t>::max());

/**
 * @brief Sets the texture for a specific stage using a texture.
 *
 * @param uniform The uniform pointer.
 * @param _stage The stage number.
 * @param _texture The texture handle.
 * @param _flags The texture flags.
 * @param read Whether a copy without the top mips will do: texture_read::any_level for a shader that
 * samples by UV with hardware mip selection, so an evicted texture binds its tail and never allocates.
 */
void set_texture(const gfx::program::uniform_ptr& uniform,
                 std::uint8_t stage,
                 const gfx::texture* texture,
                 std::uint32_t flags = std::numeric_limits<std::uint32_t>::max(),
                 gfx::texture_read read = gfx::texture_read::full);

/**
 * @brief Sets the texture for a specific stage using a texture.
 *
 * @param uniform The uniform pointer.
 * @param _stage The stage number.
 * @param _texture The texture handle.
 * @param _flags The texture flags.
 */
void set_texture(const gfx::program::uniform_ptr& uniform,
                 std::uint8_t stage,
                 const asset_handle<gfx::texture>& texture,
                 std::uint32_t flags = std::numeric_limits<std::uint32_t>::max(),
                 gfx::texture_read read = gfx::texture_read::full);

/**
 * @brief Sets a uniform value.
 *
 * @param uniform The uniform pointer.
 * @param _value The value to set.
 * @param _num The number of elements (default is 1).
 */
void set_uniform(const gfx::program::uniform_ptr& uniform, const void* value, std::uint16_t num = 1);

/**
 * @brief Sets a uniform value.
 *
 * @param uniform The uniform pointer.
 * @param _value The mat4 value to set.
 * @param _num The number of elements (default is 1).
 */
void set_uniform(const gfx::program::uniform_ptr& uniform, const math::mat4& value, std::uint16_t num = 1);

/**
 * @brief Sets a uniform value.
 *
 * @param uniform The uniform pointer.
 * @param _value The vec4 value to set.
 * @param _num The number of elements (default is 1).
 */
void set_uniform(const gfx::program::uniform_ptr& uniform, const math::vec4& value, std::uint16_t num = 1);

/**
 * @brief Sets a uniform value.
 *
 * @param uniform The uniform pointer.
 * @param _value The vec3 value to set.
 * @param _num The number of elements (default is 1).
 */
void set_uniform(const gfx::program::uniform_ptr& uniform, const math::vec3& value, std::uint16_t num = 1);

/**
 * @brief Sets a uniform value.
 *
 * @param uniform The uniform pointer.
 * @param _value The vec2 value to set.
 * @param _num The number of elements (default is 1).
 */
void set_uniform(const gfx::program::uniform_ptr& uniform, const math::vec2& value, std::uint16_t num = 1);

} // namespace gfx
