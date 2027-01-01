#pragma once

#include "asset_handle.h"
#include <engine/animation/animation.h>
#include "asset_flags.h"
#include <engine/settings/target_platform.h>

#include <context/context.hpp>
#include <hpp/event.hpp>

#include <cassert>
#include <functional>
#include <map>
#include <mutex>
#include <unordered_map>

#include <reflection/registration.h>

namespace unravel
{

//-----------------------------------------------------------------------------
// Shipped info -- what a deployed game reads of an asset's import settings.
// A build ships no .meta: its asset index carries these (asset_database::meta).
//-----------------------------------------------------------------------------

/// Base class for the facts of an asset's import settings that a deployed game reads.
struct asset_shipped_info : crtp_meta_type<asset_shipped_info>
{
    virtual ~asset_shipped_info() = default;
};

/// What a deployed game reads of a texture's import settings.
struct texture_shipped_info : crtp_meta_type<texture_shipped_info, asset_shipped_info>
{
    /// Imported as a normal map, which decides its compiled layout (gfx::get_normal_map_channels: ASTC keeps X in red,
    /// green and blue and Y in alpha).
    bool normal_map{};
};

struct asset_importer_meta : crtp_meta_type<asset_importer_meta>
{
    virtual ~asset_importer_meta() = default;

    /// The facts of these settings a deployed game reads, which its asset index carries; null while every one of
    /// them has its default.
    virtual auto get_shipped_info() const -> std::shared_ptr<asset_shipped_info>
    {
        return nullptr;
    }
};

struct texture_importer_meta : crtp_meta_type<texture_importer_meta, asset_importer_meta>
{
    enum class texture_type
    {
        automatic,
        normal_map,
        equirect,
    };

    /// Color space the texels are authored in. Drives both the compiled container's
    /// sRGB tag (KTX2) and the runtime BGFX_TEXTURE_SRGB sampling flag.
    /// - automatic: raw/linear sampling (legacy behavior). Data maps, UI textures and
    ///   anything untagged keep working exactly as before.
    /// - srgb: display-encoded color data (albedo, emissive). Hardware decodes to
    ///   linear at sample time so lighting math runs in linear space.
    /// - linear: explicitly linear data; also makes texturec filter mips linearly.
    enum class color_space
    {
        automatic,
        srgb,
        linear,
    };

    /// Which way the green channel (Y) of a normal map points. The shaders read a normal map with green pointing
    /// up the image, so the compile turns a green-down map over.
    enum class normal_direction
    {
        /// The compile reads the direction from the file: a convention its name states, else its texels.
        automatic,
        /// Up the image (OpenGL, glTF): compiled as it is.
        up,
        /// Down the image (DirectX): compiled with Y turned over.
        down,
    };

    enum class compression_quality
    {
        project_default,
        none,
        low_quality,
        normal_quality,
        high_quality
    };

    enum class texture_size
    {
        project_default,
        size_32,
        size_64,
        size_128,
        size_256,
        size_512,
        size_1024,
        size_2048,
        size_4096,
        size_8192,
        size_16384
        
    };

    texture_type type{texture_type::automatic};

    auto get_shipped_info() const -> std::shared_ptr<asset_shipped_info> override
    {
        if(type != texture_type::normal_map)
        {
            return nullptr;
        }
        auto info = std::make_shared<texture_shipped_info>();
        info->normal_map = true;
        return info;
    }
    color_space colorspace{color_space::automatic};
    bool generate_mipmaps{true};
    /// For a normal map: the direction of its green channel, which the compile bakes into the texels.
    normal_direction normal_y{normal_direction::automatic};
    /// Each mip keeps the share of texels that pass an alpha test at alpha_cutoff that the full size has, so an
    /// alpha-tested surface (leaves, grass, a fence) keeps its coverage at a distance instead of thinning out.
    bool keep_alpha_coverage{false};
    /// The alpha an alpha test passes at: the Opacity Mask Clip of the materials that clip by the texture.
    float alpha_cutoff{0.5f};

    struct quality_meta
    {
        texture_size max_size{texture_size::project_default};
        compression_quality compression{compression_quality::project_default};

        friend auto operator==(const quality_meta& lhs, const quality_meta& rhs) -> bool = default;
    } quality;

    /// A platform's own quality, used on that platform instead of `quality` while overridden.
    struct platform_quality_meta
    {
        bool is_overridden{false};
        quality_meta quality;

        friend auto operator==(const platform_quality_meta& lhs, const platform_quality_meta& rhs) -> bool = default;
    };

    /// Per-platform quality, keyed by platform (not by profile, so renaming a profile leaves every
    /// texture's settings alone).
    struct platforms_meta
    {
        platform_quality_meta desktop;
        platform_quality_meta android;

        friend auto operator==(const platforms_meta& lhs, const platforms_meta& rhs) -> bool = default;
    } platforms;

    /// The quality a texture compiles with on `platform`: the platform's own while it is overridden,
    /// otherwise the texture's. The web takes the desktop's: computers' browsers read its formats.
    auto get_quality(target_platform platform) const -> const quality_meta&
    {
        const auto& own = platform == target_platform::android ? platforms.android : platforms.desktop;
        return own.is_overridden ? own.quality : quality;
    }
};

struct mesh_importer_meta : crtp_meta_type<mesh_importer_meta, asset_importer_meta>
{
    struct model_meta
    {
        /// Where a morph target's normals come from.
        enum class morph_normals
        {
            /// The file's, or calculated for a target the file stores no turning normals for.
            import,
            /// Calculated from the moved positions, over the mesh's own faces.
            calculate,
            /// None: lighting keeps the rest shape's normals.
            none,
        };

        /// The fewest triangles of a submesh that is drawn from clusters, as the value itself.
        enum class cluster_triangles : uint32_t
        {
            triangles_0 = 0,
            triangles_256 = 256,
            triangles_512 = 512,
            triangles_1024 = 1024,
            triangles_2048 = 2048,
            triangles_4096 = 4096,
            triangles_8192 = 8192,
            triangles_16384 = 16384,
            /// The project's default (settings::asset_settings::mesh).
            project_default = UINT32_MAX,
        };

        bool import_meshes{true};
        bool weld_vertices{true};
        bool optimize_meshes{true};
        bool split_large_meshes{true};
        bool find_degenerates{true};
        bool find_invalid_data{true};
        ///< Import the file's first vertex colour set; off, every vertex is white.
        bool import_vertex_colors{true};
        ///< Import the file's morph targets (blend shapes) and the animation curves that move them.
        bool import_morph_targets{true};
        ///< See morph_normals.
        morph_normals morph_normal_mode{morph_normals::import};
        ///< A vertex a target moves less than this, in the mesh's units, without turning its normal, is left out of it.
        float morph_threshold{0.00001f};

        ///< Enable automatic LOD generation during compilation
        bool generate_lods{true};
        ///< Target error for LOD generation (lower = higher quality, higher = more aggressive)
        float lod_target_error{0.01f};
        ///< Lower LODs drop part of the small separate pieces a submesh is made of and grow the rest to keep its area
        ///< (lod_options::preserve_area).
        bool lod_preserve_area{false};
        ///< A submesh with fewer triangles draws its levels of detail, where its copies share a draw call, while each copy
        ///< drawn from clusters takes one of its own (mesh::load_data::min_cluster_triangles).
        cluster_triangles min_cluster_triangles{cluster_triangles::project_default};
        ///< 0 to 1: how far the normals of leaf cards (the whole mesh without separate cards) bend toward the rounded
        ///< shape of the canopy they fill (mesh::bake_canopy).
        float canopy_normals{0.0f};
    } model;

    ///< Signed distance field bake, consumed by the surface cache GI tracer. The field is
    ///< rigid, so it is generated for every mesh; skinned meshes use it through per-segment
    ///< proxies rather than as a single instance.
    struct sdf_meta
    {
        ///< Generate a distance field for this mesh at compile time.
        bool generate_sdf{true};
        ///< Edge length of one voxel, in local units. 0 = Auto, which derives it from
        ///< @ref resolution. The one setting worth reaching for: it is what decides the detail
        ///< the field resolves, how far it can report a distance, and what it costs.
        float target_voxel_size{0.0f};
        ///< Fallback for Auto: target voxel count along the longest bounds axis.
        uint32_t resolution{64};
        ///< Clamps on the derived voxel size, in local units.
        float min_voxel_size{0.01f};
        float max_voxel_size{1.0f};
        ///< Ceiling on total grid voxels in one field. The dominant control on both bake time
        ///< and atlas footprint, since both scale with voxel count. Lower this on models split
        ///< into very many submeshes, where the per-field cost is multiplied by the split.
        uint64_t max_total_voxels{262144};
        ///< LOD the field is baked from. 0 is the full-detail topology. Higher levels cost less
        ///< to bake -- a closest-point query scales with roughly the square root of the triangle
        ///< count -- and the field is coarse enough that the lost detail is usually below its
        ///< voxel size anyway. A level beyond the last one generated is clamped to the coarsest
        ///< available, so a mesh with no generated LODs bakes from the base.
        uint32_t lod_index{2};
        ///< Bake an unsigned shell instead of a signed field. Required for foliage and any
        ///< other mesh that is not a closed surface, where inside/outside is meaningless.
        bool two_sided{false};
        ///< Local-space half thickness given to the shell when @ref two_sided is set.
        float two_sided_thickness{0.05f};
        ///< Refuse a submesh whose bounds span more than this many times its largest connected
        ///< piece. A submesh grouped by MATERIAL rather than by location is scattered over the
        ///< whole model, so its field is sized to the gaps and cannot resolve the parts; what it
        ///< bakes instead is a phantom the size of the spread. 0 disables the check.
        float max_component_spread{32.0f};
    } sdf;

    ///< The GI's surface cache cards, built at compile time next to the distance field.
    struct cards_meta
    {
        ///< Build the cards at compile time. Off: no submesh of this mesh gets cards, so the surface cache has nothing
        ///< to light it with and its distance field reads unlit to the GI.
        bool generate_cards{true};
        ///< The most cards one submesh gets.
        uint32_t max_cards{12};
        ///< LOD the cards are built from. 0 is the full-detail topology; LOD 1 keeps the shape at a fraction of the
        ///< triangles, and a level beyond the last one generated is clamped to the coarsest available.
        uint32_t lod_index{1};
    } cards;

    struct rig_meta
    {
        /// Humanoid roles set by hand where the ones found from the skeleton's shape are wrong. They
        /// hold for the model (played on by clips) and for every clip of the file (played on others).
        std::vector<humanoid_bone_override> humanoid_overrides;
    } rig;

    struct animations_meta
    {
        bool import_animations{true};

    } animations;

    struct materials_meta
    {
        bool import_materials{true};
        bool remove_redundant_materials{true};

    } materials;
};

struct animation_importer_meta : crtp_meta_type<animation_importer_meta, asset_importer_meta>
{

    struct root_motion_meta
    {
        bool keep_position_y{true};
        bool keep_position_xz{};
        bool keep_rotation{};

        bool keep_in_place{};

    } root_motion;

    /// Timeline markers authored for this clip. The clip source is regenerated on every model
    /// reimport, so authored data lives here and is compiled into the clip.
    std::vector<animation_event> events;

    /// Float tracks authored for this clip.
    std::vector<animation_curve> curves;
};

struct audio_importer_meta : crtp_meta_type<audio_importer_meta, asset_importer_meta>
{
    /// How a lossless source (WAV, FLAC) is stored in the build: its own bytes, or Ogg Vorbis (decoded when the clip
    /// loads) at a quality. A compressed source (OGG, MP3) always keeps its own bytes: encoding it again only loses
    /// quality. The same values as texture_importer_meta::compression_quality.
    enum class compression_quality
    {
        /// The project's default (settings::asset_settings::audio).
        project_default,
        /// The source file's own bytes.
        none,
        low_quality,
        normal_quality,
        high_quality,
    };

    bool force_to_mono{false};
    compression_quality compression{compression_quality::project_default};

    /// A platform's own compression, used on that platform instead of `compression` while overridden.
    struct platform_compression_meta
    {
        bool is_overridden{false};
        compression_quality compression{compression_quality::project_default};

        friend auto operator==(const platform_compression_meta& lhs, const platform_compression_meta& rhs) -> bool = default;
    };

    /// Per-platform compression, keyed by platform (not by profile, so renaming a profile leaves every clip's
    /// settings alone). The web has its own: its downloads are what audio size matters most for.
    struct platforms_meta
    {
        platform_compression_meta desktop;
        platform_compression_meta android;
        platform_compression_meta web;

        friend auto operator==(const platforms_meta& lhs, const platforms_meta& rhs) -> bool = default;
    } platforms;

    /// The compression a clip compiles with on `platform`: the platform's own while it is overridden, otherwise the
    /// clip's.
    auto get_compression(target_platform platform) const -> compression_quality
    {
        const auto& own = platform == target_platform::android ? platforms.android
                          : platform == target_platform::web   ? platforms.web
                                                               : platforms.desktop;
        return own.is_overridden ? own.compression : compression;
    }
};

//-----------------------------------------------------------------------------
// Asset header info -- lightweight per-type metadata readable without full load.
// Populated during compilation, stored in .meta files (never in a deployed game).
//-----------------------------------------------------------------------------

/// Base class for per-type asset header information.
struct asset_header_info : crtp_meta_type<asset_header_info>
{
    virtual ~asset_header_info() = default;
    size_t file_size{};
};

struct texture_header_info : crtp_meta_type<texture_header_info, asset_header_info>
{
    uint32_t width{};
    uint32_t height{};
    uint16_t depth{1};
    uint16_t num_layers{1};
    uint16_t num_mips{1};
    std::string format{};
};

struct mesh_header_info : crtp_meta_type<mesh_header_info, asset_header_info>
{
    uint32_t vertex_count{};
    uint32_t index_count{};
    uint32_t submesh_count{};
    uint32_t lod_count{};
};

struct animation_header_info : crtp_meta_type<animation_header_info, asset_header_info>
{
    float duration{};
    uint32_t channel_count{};
    float sample_rate{};
};

struct audio_header_info : crtp_meta_type<audio_header_info, asset_header_info>
{
    float duration{};
    uint32_t sample_rate{};
    uint16_t channels{};
};

/**
 * @struct asset_generated_info
 * @brief Marks an asset an importer writes as a by-product of another asset, such as a model's default
 *        materials. The importer rewrites it only while it still holds what the importer last wrote.
 */
struct asset_generated_info
{
    /// The asset whose import writes this one. Nil when the asset is not generated.
    hpp::uuid source_uid{};
    /// Fingerprint of the content the import last wrote. A file that no longer matches it was edited,
    /// and the import keeps it as it is.
    std::string fingerprint{};

    auto is_generated() const -> bool
    {
        return !source_uid.is_nil();
    }
};

/**
 * @struct asset_meta
 * @brief Metadata for an asset, including its UUID and type.
 */
struct asset_meta
{
    /// Unique identifier for the asset.
    hpp::uuid uid{};
    /// Type of the asset.
    std::string type{};
    /// Importer meta
    std::shared_ptr<asset_importer_meta> importer;
    /// Per-type header info (populated during compilation, never in a deployed game).
    std::shared_ptr<asset_header_info> header;
    /// Set when an importer writes this asset as a by-product of another one.
    asset_generated_info generated;
};

/**
 * @class asset_database
 * @brief Manages asset metadata and provides functionality for adding, removing, and querying assets.
 */
class asset_database
{
public:
    /**
     * @struct meta
     * @brief Metadata information for an asset including its location.
     */
    struct meta
    {
        /// Location of the asset.
        std::string location{};
        /// Metadata of the asset.
        asset_meta meta;
        /// What a deployed game reads of the import settings, as its asset index carries it.
        std::shared_ptr<asset_shipped_info> shipped;

        /// What the runtime reads of the import settings: from the importer where the .meta is at hand,
        /// else as the asset index carries it (a deployed game, which ships no .meta).
        auto get_shipped_info() const -> std::shared_ptr<asset_shipped_info>
        {
            return meta.importer ? meta.importer->get_shipped_info() : shipped;
        }
    };

    /// Type definition for the asset database.
    using database_t = std::map<hpp::uuid, meta>;

    /**
     * @brief Gets the entire asset database.
     * @return A constant reference to the asset database.
     */
    auto get_database() const -> const database_t&
    {
        return asset_meta_;
    }

    /**
     * @brief Sets the asset database.
     * @param rhs The asset database to set.
     */
    void set_database(const database_t& rhs)
    {
        std::lock_guard<std::mutex> lock(asset_mutex_);
        asset_meta_ = rhs;
    }

    /**
     * @brief Removes all assets from the database.
     */
    void remove_all()
    {
        std::lock_guard<std::mutex> lock(asset_mutex_);
        asset_meta_.clear();
    }

    /**
     * @brief Adds an asset to the database.
     *
     * If an entry already exists for `location`:
     *   - `override == false`: returns the existing UUID and does nothing else.
     *   - `override == true`:  updates the entry's metadata *in place*, keeping
     *     the original UUID so that any link referencing it stays valid.
     *
     * Otherwise inserts a new entry keyed by `meta.uid`.
     *
     * The entire operation runs under a single lock: looking up the existing
     * entry, deciding whether to insert vs. update, and mutating the map all
     * happen atomically. The previous implementation released the lock between
     * the lookup and the insert, which opened a TOC-TOU window where another
     * thread could remove the entry and we'd end up inserting under a fresh
     * random UUID instead of preserving the existing one (or, with override,
     * creating a duplicate entry that aliased the same location under two
     * different UUIDs).
     *
     * @param location The location of the asset.
     * @param meta The metadata of the asset.
     * @param override Whether to overwrite an existing entry's metadata.
     * @return The UUID of the added (or pre-existing) asset.
     */
    auto add_asset(const std::string& location, const asset_meta& meta, bool override) -> hpp::uuid
    {
        std::lock_guard<std::mutex> lock(asset_mutex_);

        auto existing = find_entry_by_location_unlocked(location);
        if(existing != asset_meta_.end())
        {
            if(!override)
            {
                return existing->first;
            }

            // Update in place, preserving the existing UUID so that other
            // assets that reference it (e.g. materials -> textures) don't get
            // orphaned by an override pass.
            existing->second.location = location;
            existing->second.meta = meta;
            existing->second.meta.uid = existing->first;
            return existing->first;
        }

        auto& metainfo = asset_meta_[meta.uid];
        metainfo.location = location;
        metainfo.meta = meta;
        // APPLOG_TRACE("{} - {} -> {}", __func__, hpp::to_string(metainfo.meta.uid), location);
        return metainfo.meta.uid;
    }

    /**
     * @brief Gets the UUID of an asset based on its location.
     * @param location The location of the asset.
     * @return The UUID of the asset, or a nil UUID if not found.
     */
    auto get_uuid(const std::string& location) const -> const hpp::uuid&
    {
        std::lock_guard<std::mutex> lock(asset_mutex_);

        auto it = find_entry_by_location_unlocked(location);
        if(it != asset_meta_.end())
        {
            return it->first;
        }

        static const hpp::uuid uid;
        return uid;
    }

    auto get_metadata(const std::string& location) const -> const meta&
    {
        std::lock_guard<std::mutex> lock(asset_mutex_);

        auto it = find_entry_by_location_unlocked(location);
        if(it != asset_meta_.end())
        {
            return it->second;
        }

        static const meta empty;
        return empty;
    }

    /**
     * @brief Gets the metadata of an asset based on its UUID.
     * @param id The UUID of the asset.
     * @return The metadata of the asset.
     */
    auto get_metadata(const hpp::uuid& id) const -> const meta&
    {
        std::lock_guard<std::mutex> lock(asset_mutex_);

        auto it = asset_meta_.find(id);
        if(it == asset_meta_.end())
        {
            static const meta empty;
            return empty;
        }

        return it->second;
    }

    /**
     * @brief Renames an asset.
     * @param key The current key of the asset.
     * @param new_key The new key for the asset.
     */
    void rename_asset(const std::string& key, const std::string& new_key)
    {
        std::lock_guard<std::mutex> lock(asset_mutex_);
        // Nothing at key: the entry has moved already (the meta syncer and the compiled-asset watcher
        // both report a rename), and whatever is at new_key is it.
        if(key == new_key || find_entry_by_location_unlocked(key) == asset_meta_.end())
        {
            return;
        }
        // An entry already at new_key was registered by a load of the new path that ran before this
        // rename arrived. The renamed entry is the asset (its .meta carries that id), so the early one
        // goes rather than alias the same location.
        std::erase_if(asset_meta_,
                      [&new_key](const auto& kvp)
                      {
                          return kvp.second.location == new_key;
                      });
        for(auto& kvp : asset_meta_)
        {
            auto& uid = kvp.first;
            auto& metainfo = kvp.second;
            if(metainfo.location == key)
            {
                APPLOG_TRACE("{}::{} - {} -> {}", __func__, hpp::to_string(uid), key, new_key);

                metainfo.location = new_key;
            }
        }
    }

    /**
     * @brief Removes an asset from the database.
     * @param key The key of the asset to remove.
     */
    void remove_asset(const std::string& key)
    {
        std::lock_guard<std::mutex> lock(asset_mutex_);
        for(auto& kvp : asset_meta_)
        {
            auto& uid = kvp.first;
            auto& metainfo = kvp.second;
            if(metainfo.location == key)
            {
                APPLOG_TRACE("{}::{} - {}", __func__, hpp::to_string(uid), key);

                asset_meta_.erase(uid);
                return;
            }
        }
    }

private:
    /**
     * @brief Linear-scan lookup by location. Caller must hold `asset_mutex_`.
     *
     * Returned iterator is into `asset_meta_` and remains valid for the
     * duration of the lock (std::map iterators stay valid across insertions
     * and across erases of *other* elements).
     */
    auto find_entry_by_location_unlocked(const std::string& location) -> database_t::iterator
    {
        for(auto it = asset_meta_.begin(); it != asset_meta_.end(); ++it)
        {
            if(it->second.location == location)
            {
                return it;
            }
        }
        return asset_meta_.end();
    }

    auto find_entry_by_location_unlocked(const std::string& location) const -> database_t::const_iterator
    {
        for(auto it = asset_meta_.cbegin(); it != asset_meta_.cend(); ++it)
        {
            if(it->second.location == location)
            {
                return it;
            }
        }
        return asset_meta_.cend();
    }

    /// Mutex for asset database operations.
    mutable std::mutex asset_mutex_{};
    /// The asset database.+
    database_t asset_meta_{};
};

/**
 * @struct basic_storage
 * @brief Abstract base class for asset storage.
 */
struct basic_storage
{
    virtual ~basic_storage() = default;

    /**
     * @brief Unloads all assets.
     * @param pool The thread pool for unloading tasks.
     */
    virtual void unload_all(tpp::thread_pool& pool) = 0;

    /**
     * @brief Unloads a single asset by its key.
     * @param pool The thread pool for unloading tasks.
     * @param key The key of the asset to unload.
     */
    virtual void unload_single(tpp::thread_pool& pool, const std::string& key) = 0;

    /**
     * @brief Unloads all assets in a specified group.
     * @param pool The thread pool for unloading tasks.
     * @param group The group to unload.
     */
    virtual void unload_group(tpp::thread_pool& pool, const std::string& group) = 0;

    /**
     * @brief Evicts loaded assets not accessed within the given duration.
     * Demotes them back to deferred state so memory is freed.
     * @param pool The thread pool.
     * @param max_idle Maximum idle duration before eviction.
     */
    virtual void evict_unused(tpp::thread_pool& pool, const std::string& group, std::chrono::steady_clock::duration max_idle) = 0;

    /**
     * @brief Triggers loading on all deferred handles in this storage.
     * Non-blocking: starts background loads but does not wait.
     */
    virtual void preload_all() = 0;
};

/**
 * @struct asset_storage
 * @brief Manages storage and loading of assets of a specific type.
 * @tparam T The type of the assets.
 */
template<typename T>
struct asset_storage : public basic_storage
{
    /// Container for asset requests.
    using request_container_t = std::unordered_map<std::string, asset_handle<T>>;
    /// Index from asset uid to the handle stored in @ref container.
    using uid_container_t = std::unordered_map<hpp::uuid, asset_handle<T>>;
    /// Type alias for callable functions.
    template<typename F>
    using callable = std::function<F>;

    /// Function type for loading from file.
    using load_from_file_t = callable<bool(tpp::thread_pool& pool, asset_handle<T>&, const std::string&, load_mode)>;

    /// Function type for loading from instance. Predicate function type.
    using predicate_t = callable<bool(const asset_handle<T>&)>;
    using load_from_instance_t = callable<bool(asset_handle<T>&, std::shared_ptr<T>)>;

    ~asset_storage() override = default;

    /**
     * @brief Unloads a handle.
     * @param pool The thread pool for unloading tasks.
     * @param handle The handle to unload.
     */
    void unload_handle(tpp::thread_pool& pool, asset_handle<T>& handle)
    {
        pool.stop(handle.task_id());
        handle.invalidate();
    }

    /**
     * @brief Unloads assets that satisfy a condition.
     * @param pool The thread pool for unloading tasks.
     * @param predicate The predicate function to determine which assets to unload.
     */
    void unload_with_condition(tpp::thread_pool& pool, const predicate_t& predicate)
    {
        std::lock_guard<std::recursive_mutex> lock(container_mutex);
        for(auto it = container.begin(); it != container.end();)
        {
            if(predicate(it->second))
            {
                auto& handle = it->second;
                // The uid is cleared by unload_handle, so drop the index entry first.
                container_by_uid.erase(handle.uid());
                unload_handle(pool, handle);
                it = container.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }

    /**
     * @brief Unloads all assets.
     * @param pool The thread pool for unloading tasks.
     */
    void unload_all(tpp::thread_pool& pool) final
    {
        unload_with_condition(pool,
                              [](const auto& it)
                              {
                                  return true;
                              });
    }

    /**
     * @brief Unloads all assets in a specified group.
     * @param pool The thread pool for unloading tasks.
     * @param group The group to unload.
     */
    void unload_group(tpp::thread_pool& pool, const std::string& group) final
    {
        unload_with_condition(pool,
                              [&](const auto& it)
                              {
                                  const auto& id = it.id();
                                  hpp::string_view id_view(id);
                                  return id_view.starts_with(group);
                              });
    }

    /**
     * @brief Unloads a single asset by its key.
     * @param pool The thread pool for unloading tasks.
     * @param key The key of the asset to unload.
     */
    void unload_single(tpp::thread_pool& pool, const std::string& key) final
    {
        unload_with_condition(pool,
                              [&](const auto& it)
                              {
                                  const auto& id = it.id();
                                  return id == key;
                              });
    }

    /**
     * @brief Gets assets that satisfy a condition.
     * @param predicate The predicate function to determine which assets to get.
     * @return A vector of asset handles that satisfy the condition.
     */
    auto get_with_condition(const predicate_t& predicate) const -> std::vector<asset_handle<T>>
    {
        std::lock_guard<std::recursive_mutex> lock(container_mutex);
        std::vector<asset_handle<T>> result;
        result.reserve(container.size() + 1);
        result.emplace_back(asset_handle<T>::get_empty());

        for(const auto& kvp : container)
        {
            if(predicate(kvp.second))
            {
                result.emplace_back(kvp.second);
            }
        }

        return result;
    }

    /**
     * @brief Gets all assets in a specified group.
     * @param group The group to get assets from.
     * @return A vector of asset handles in the group.
     */
    auto get_group(const std::string& group) const -> std::vector<asset_handle<T>>
    {
        return get_with_condition(
            [&](const auto& it)
            {
                const auto& id = it.id();
                hpp::string_view id_view(id);
                return id_view.starts_with(group);
            });
    }

    /**
     * @brief Evicts loaded assets not accessed within the given duration.
     * Assets whose weak_ptr has expired (no external references) and that
     * have been idle longer than max_idle are demoted back to deferred state.
     * @param pool The thread pool.
     * @param max_idle Maximum idle duration before eviction.
     */
    void evict_unused(tpp::thread_pool& pool, const std::string& group, std::chrono::steady_clock::duration max_idle) final
    {
        auto now = std::chrono::steady_clock::now();
        std::lock_guard<std::recursive_mutex> lock(container_mutex);
        for(auto& [key, handle] : container)
        {
            const auto& id = handle.id();
            hpp::string_view id_view(id);
            if(!id_view.starts_with(group))
            {
                continue;
            }
            if(!handle.is_ready())
            {
                continue;
            }
            bool is_idle = (now - handle.last_access()) > max_idle;
            if(!is_idle)
            {
                continue;
            }
            pool.stop(handle.task_id());
            handle.demote_to_deferred();
            load_from_file(pool, handle, key, load_mode::deferred);
        }
    }

    void preload_all() final
    {
        std::lock_guard<std::recursive_mutex> lock(container_mutex);
        for(auto& [key, handle] : container)
        {
            if(handle.is_deferred())
            {
                handle.submit();
            }
        }
    }

    /// Function for loading assets from file.
    load_from_file_t load_from_file;
    /// Function for loading assets from instance.
    load_from_instance_t load_from_instance;
    /// Container for asset requests.
    request_container_t container;
    /// Uid index mirroring @ref container, so uid lookups skip the metadata database scan.
    /// Handles are cheap shared references to the same link, so entries stay in sync with
    /// @ref container automatically; only insertion and erasure need mirroring.
    uid_container_t container_by_uid;
    /// Mutex for container operations.
    mutable std::recursive_mutex container_mutex;
};

} // namespace unravel
