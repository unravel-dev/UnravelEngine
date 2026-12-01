#pragma once
#include <engine/engine_export.h>

#include <engine/foliage/foliage_area.h>
#include <engine/foliage/foliage_cull_constants.h>
#include <engine/rendering/gi/gi_canopy.h>
#include <engine/rendering/gpu_program.h>
#include <engine/rendering/pipeline/passes/buffer_clear.h>

#include <context/context.hpp>
#include <math/math.h>

#include <bgfx/bgfx.h>
#include <hpp/optional.hpp>

#include <cstdint>
#include <memory>
#include <vector>

namespace unravel
{

class mesh;
struct foliage_view_draw;

/// The plants shorter than this at scale 1 (their mesh's full detail, mesh::get_detail_bounds) stay out of GI's
/// canopy: grass and small shrubs take their light from the ground's.
constexpr float FOLIAGE_GI_MIN_HEIGHT = 2.0f;
/// The share of a leaf's area a ray meets on average, for leaves turned every way (the canopy's leaf projection).
constexpr float FOLIAGE_GI_LEAF_PROJECTION = 0.5f;
/// The share of a leaf card its leaves fill: a card is a quad with leaves painted on, the rest cut away by its alpha.
/// A card modelled with a front and a back face counts twice.
constexpr float FOLIAGE_GI_CARD_COVERAGE = 0.5f;
/// The canopy volume: voxels a side (x, y up, z), their edge in metres, and the step its box moves by.
constexpr uint32_t FOLIAGE_GI_CANOPY_SIZE_X = 128;
constexpr uint32_t FOLIAGE_GI_CANOPY_SIZE_Y = 64;
constexpr uint32_t FOLIAGE_GI_CANOPY_SIZE_Z = 128;
constexpr float FOLIAGE_GI_CANOPY_VOXEL = 2.0f;
constexpr float FOLIAGE_GI_CANOPY_SNAP = 8.0f;
/// The volume's mips, its whole chain: each voxel of one holds the mean extinction of the finest voxels it covers, so a
/// long ray samples the mip whose voxels match its steps and misses no crown between them.
constexpr uint32_t FOLIAGE_GI_CANOPY_MIPS = 8;
static_assert((FOLIAGE_GI_CANOPY_SIZE_X >> (FOLIAGE_GI_CANOPY_MIPS - 1)) == 1 && FOLIAGE_GI_CANOPY_SIZE_X == FOLIAGE_GI_CANOPY_SIZE_Z &&
                  FOLIAGE_GI_CANOPY_SIZE_Y <= FOLIAGE_GI_CANOPY_SIZE_X,
              "FOLIAGE_GI_CANOPY_MIPS is the chain of the volume's widest side.");
/// The extinction per metre the volume's 1 stands for (R16, a step of 0.00003 per metre, so a lone crown's share of a
/// coarse mip stays in it): denser canopies are held to it.
constexpr float FOLIAGE_GI_MAX_EXTINCTION = 2.0f;

/// A plant's canopy as GI sees it (foliage_gi_canopy_volume): an ellipsoid of even extinction.
struct foliage_gi_canopy_shape
{
    /// The ellipsoid's centre and radii in the mesh's root space: the one inscribed in its canopy's box.
    math::vec3 centre{0.0f};
    math::vec3 radii{0.0f};
    /// The light lost per metre through the canopy of a plant at scale 1. A plant at scale s spreads s^2 the leaves
    /// through s^3 the volume, and loses 1/s of it per metre; 0 for a plant outside GI.
    float extinction = 0.0f;
};

/**
 * @brief The canopy of a plant whose mesh's canopy fills the box @p canopy (mesh::get_canopy_bounds), holds leaf cards
 * of @p leaf_area (mesh::get_canopy_leaf_area) and stands @p height tall at full detail, as GI sees it: the share
 * FOLIAGE_GI_CARD_COVERAGE of the cards' area is leaves, spread evenly through the ellipsoid inscribed in the box, and a
 * ray loses FOLIAGE_GI_LEAF_PROJECTION of the light per unit of leaf area it meets (Beer-Lambert through leaves turned
 * every way). No extinction without leaf cards or under FOLIAGE_GI_MIN_HEIGHT.
 */
ENGINE_EXPORT auto get_foliage_gi_canopy_shape(const math::bbox& canopy, float leaf_area, float height) -> foliage_gi_canopy_shape;

/// get_foliage_gi_canopy_shape of @p mesh.
ENGINE_EXPORT auto get_foliage_gi_canopy_shape(const mesh& mesh) -> foliage_gi_canopy_shape;

/**
 * @brief The minimum corner of the canopy volume's box for an eye at @p eye among plants whose canopies span heights
 * @p canopy_low to @p canopy_high around it (get_foliage_area_box_min with the volume's size and
 * FOLIAGE_GI_CANOPY_SNAP): a camera high above a forest keeps the forest's canopy, and the box @p held the volume has
 * stays while the eye is near it.
 */
ENGINE_EXPORT auto get_foliage_gi_canopy_box_min(const math::vec3& eye,
                                                 float canopy_low,
                                                 float canopy_high,
                                                 const hpp::optional<math::vec3>& held = hpp::nullopt) -> math::vec3;

/// One Foliage component as the canopy reads it (foliage_area_source), with its types' canopies by type index.
struct foliage_gi_canopy_source
{
    foliage_area_source area;
    std::vector<foliage_gi_canopy_shape> shapes;
};

/// The source of the component @p draw was prepared from (make_foliage_area_source), or none when no type of it
/// enters GI.
ENGINE_EXPORT auto make_foliage_gi_canopy_source(const foliage_view_draw& draw) -> hpp::optional<foliage_gi_canopy_source>;

/**
 * @class foliage_gi_canopy_volume
 * @brief A camera's canopy volume (gi_canopy): the extinction of the plants that enter GI in a box around it, a voxel
 * of FOLIAGE_GI_CANOPY_VOXEL metres each and FOLIAGE_GI_CANOPY_MIPS mips, which foliage_gi_canopy_builder fills. One a
 * render view, kept between frames.
 */
class ENGINE_EXPORT foliage_gi_canopy_volume
{
public:
    /// What GI reads: the volume and its box, or none while no plant of the view enters GI.
    auto get_canopy() const -> const gi_canopy&
    {
        return canopy_;
    }

private:
    friend class foliage_gi_canopy_builder;

    gi_canopy canopy_;
    /// What the volume holds (make_foliage_area_build_key); 0 for nothing.
    uint64_t key_ = 0;
    /// The plan of the sources over the box's column.
    foliage_area_plan plan_;
    /// The box last chosen, which get_foliage_gi_canopy_box_min holds while the eye stays near it.
    hpp::optional<math::vec3> box_min_;
};

/**
 * @class foliage_gi_canopy_builder
 * @brief Fills a camera's foliage_gi_canopy_volume from the scene's Foliage components that enter GI
 * (foliage/cs_foliage_gi_canopy.eshader): clears the sums, adds each plant's canopy (get_foliage_gi_canopy_shape at its
 * place, turn and scale) to the voxels its ellipsoid holds, the whole canopy to the voxel at its centre when it holds
 * none, then turns the sums into the volume and its mips. Builds only when the box or the plants in it change, with
 * buffers that last one build. Runs where GI does and the foliage stores are buffers
 * (render_feature::global_illumination, vertex_storage_buffers).
 */
class ENGINE_EXPORT foliage_gi_canopy_builder
{
public:
    /// A builder without kernels: init loads them.
    foliage_gi_canopy_builder();
    /// Releases the kernels (release).
    ~foliage_gi_canopy_builder();

    /// Loads the kernels where they run; a device without GI or storage buffers gets none and builds nothing.
    auto init(rtti::context& ctx) -> bool;
    /// Releases the kernels; the volumes built keep their textures until they go.
    void release();

    /**
     * @brief Brings @p volume up to date for an eye at @p eye among @p sources: dispatches a build into views of its
     * own when its box or plants changed. A volume no canopy reaches holds none and costs nothing.
     */
    void update(foliage_gi_canopy_volume& volume, const std::vector<foliage_gi_canopy_source>& sources, const math::vec3& eye);

private:
    struct programs : uniforms_cache
    {
        void cache_uniforms();

        gfx::program::uniform_ptr u_foliage_gi_canopy_grid;
        gfx::program::uniform_ptr u_foliage_gi_canopy_box;
        gfx::program::uniform_ptr u_foliage_gi_canopy_world;
        gfx::program::uniform_ptr u_foliage_gi_canopy_params;
        gfx::program::uniform_ptr u_foliage_gi_canopy_hidden;
        gfx::program::uniform_ptr u_foliage_gi_canopy_mip;
        std::unique_ptr<gpu_program> splat;
        std::unique_ptr<gpu_program> resolve;
    };

    /// Whether the kernels can run this frame.
    auto can_build() const -> bool;
    /// The revisions of the kernels, folded: a kernel loaded again builds again.
    auto get_kernels_revision() const -> uint64_t;
    /// Builds @p volume from @p sources into the box at @p box_min: the sums, the splat of every planned source, the
    /// resolve into its mips.
    void build(foliage_gi_canopy_volume& volume, const std::vector<foliage_gi_canopy_source>& sources, const math::vec3& box_min);
    /// The splat of the planned chunks @p chunks of @p source into @p sums, the box's corner at @p box_min.
    void dispatch_splat(bgfx::ViewId view,
                        const foliage_gi_canopy_source& source,
                        const std::vector<foliage_cull_chunk>& chunks,
                        bgfx::DynamicIndexBufferHandle sums,
                        const math::vec3& box_min);
    /// Turns @p sums into the mips of @p volume, finest first.
    void dispatch_resolve(foliage_gi_canopy_volume& volume, bgfx::DynamicIndexBufferHandle sums);

    programs programs_;
    buffer_clear clear_;
    bool is_supported_ = false;
};

} // namespace unravel
