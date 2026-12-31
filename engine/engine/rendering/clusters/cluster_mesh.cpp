#include "cluster_mesh.h"

#include <engine/assets/impl/asset_writer.h>
#include <engine/rendering/mesh.h>
#include <engine/rendering/mesh_triangles.h>

#include <concurrency/parallel.h>
#include <filesystem/pack.h>
#include <logging/logging.h>

#include <meshoptimizer/src/meshoptimizer.h>

// The functions of the header, which no other file includes.
#include <cassert>
#define CLUSTERLOD_IMPLEMENTATION
#include <clusterlod.h>

#define XXH_INLINE_ALL
#include <filesystem/xxhash.h>

#include <algorithm>
#include <fstream>
#include <stdexcept>
#include <utility>

namespace unravel
{
namespace
{

/// The version of what a mesh's file of clusters holds: a new one whenever build_cluster_mesh builds something else from the
/// same mesh, so files written before read as missing.
constexpr uint64_t cluster_file_version = 7;

/// How much a normal that turns by one unit counts as an error, beside a position that moves.
constexpr float cluster_normal_weight = 0.5f;
/// The least share of the area its triangles have at full detail that a group may keep. Below it the group is thinned: many
/// small pieces are gone, as the leaves of a crown, each of them within the error, and what they covered shows.
constexpr float cluster_least_kept_area = 0.7f;
/// The error of a thinned group, in radii of the group: it may be drawn once it is a few pixels wide.
constexpr float cluster_thinned_error = 0.125f;
/// The step that the positions of a cluster are kept in, in errors of its own triangles: where those do not show, the step is a
/// small part of what may.
constexpr float cluster_step_of_error = 1.0f / 16.0f;
/// How much smaller or larger an error is taken for when a chunk is tested, so rounding never leaves out a cluster.
constexpr float cluster_chunk_error_slack = 1.001f;
/// The same for the radius of what holds several spheres.
constexpr float cluster_chunk_radius_slack = 1.0001f;

/// What a file of clusters starts with. Its submeshes, chunks, groups, clusters and words follow, as they lie in memory.
struct cluster_file_start
{
    uint64_t version = 0;
    uint64_t fingerprint_hash = 0;
    uint64_t content_hash = 0;
    /// The items of each array, in the order of for_each_file_array.
    std::array<uint64_t, 5> counts{};
};

/// The attributes the simplification reads of a vertex.
struct cluster_vertex_attributes
{
    float normal[3];
    float uv[2];
};
/// The normal alone weighs in the error; a seam of the texture coordinates keeps its place.
constexpr size_t cluster_weighted_attributes = 3;
constexpr unsigned int cluster_seam_attributes = (1u << 3u) | (1u << 4u);

/// The triangles of a submesh and the vertices they use, as they are simplified.
struct cluster_source
{
    /// Each vertex in the mesh.
    std::vector<uint32_t> vertices;
    std::vector<math::vec3> positions;
    std::vector<cluster_vertex_attributes> attributes;
    std::vector<uint32_t> indices;
};

auto read_cluster_source(mesh& source, uint32_t submesh) -> cluster_source
{
    cluster_source out;
    out.indices = get_submesh_corners(source, submesh, 0);
    if(out.indices.empty())
    {
        return out;
    }
    out.vertices = take_used_vertices(out.indices);
    const mesh_attribute_reader reader{source.get_vertex_format(), source.get_system_vb()};
    out.positions.reserve(out.vertices.size());
    out.attributes.reserve(out.vertices.size());
    for(const uint32_t vertex : out.vertices)
    {
        const math::vec4 normal = reader.read(bgfx::Attrib::Normal, vertex, math::vec4(0.0f));
        const math::vec4 uv = reader.read(bgfx::Attrib::TexCoord0, vertex, math::vec4(0.0f));
        out.positions.emplace_back(reader.read(bgfx::Attrib::Position, vertex, math::vec4(0.0f)));
        out.attributes.push_back({{normal.x, normal.y, normal.z}, {uv.x, uv.y}});
    }
    return out;
}

auto make_sphere(const clodBounds& bounds) -> cluster_sphere
{
    return {{bounds.center[0], bounds.center[1], bounds.center[2]}, bounds.radius};
}

/// A sphere that holds @p spheres.
auto merge_spheres(const std::vector<cluster_sphere>& spheres) -> cluster_sphere
{
    const meshopt_Bounds merged = meshopt_computeSphereBounds(spheres[0].center,
                                                              spheres.size(),
                                                              sizeof(cluster_sphere),
                                                              &spheres[0].radius,
                                                              sizeof(cluster_sphere));
    return {{merged.center[0], merged.center[1], merged.center[2]}, merged.radius * cluster_chunk_radius_slack};
}

/// What the triangles of @p cluster face.
auto make_cone(const cluster_source& source, const clodCluster& cluster) -> cluster_cone
{
    const meshopt_Bounds bounds = meshopt_computeClusterBounds(cluster.indices,
                                                               cluster.index_count,
                                                               &source.positions[0].x,
                                                               source.positions.size(),
                                                               sizeof(math::vec3));
    cluster_cone cone;
    cone.packed = uint32_t(uint8_t(bounds.cone_axis_s8[0])) | uint32_t(uint8_t(bounds.cone_axis_s8[1])) << 8u |
                  uint32_t(uint8_t(bounds.cone_axis_s8[2])) << 16u | uint32_t(uint8_t(bounds.cone_cutoff_s8)) << 24u;
    return cone;
}

auto get_area(const cluster_source& source, const clodCluster& cluster) -> float
{
    float area = 0.0f;
    for(size_t corner = 0; corner < cluster.index_count; corner += 3)
    {
        area += get_triangle_area(source.positions[cluster.indices[corner]],
                                  source.positions[cluster.indices[corner + 1]],
                                  source.positions[cluster.indices[corner + 2]]);
    }
    return area;
}

/// A group of clusters that is simplified as one.
struct cluster_group
{
    clodBounds simplified{};
    /// Its clusters in the mesh.
    uint32_t first_cluster = 0;
    uint32_t cluster_count = 0;
    /// The area at full detail of what its triangles stand for, and the area that is left of it once it is simplified.
    float full_area = 0.0f;
    float kept_area = 0.0f;
};

/// What a cluster was cut from.
struct cluster_origin
{
    /// The group whose simplified triangles it holds; negative at full detail.
    int group = -1;
    float area = 0.0f;
};

/// Raises the errors of the groups that are thinned, and those of the coarser ones made from them, which are never smaller.
/// @p groups lie from fine to coarse, and @p origins are those of the clusters.
void raise_thinned_errors(std::vector<cluster_group>& groups, const std::vector<cluster_origin>& origins)
{
    for(cluster_group& group : groups)
    {
        for(uint32_t i = 0; i < group.cluster_count; ++i)
        {
            const cluster_origin& origin = origins[group.first_cluster + i];
            if(origin.group < 0)
            {
                group.full_area += origin.area;
                continue;
            }
            const cluster_group& finer = groups[size_t(origin.group)];
            group.full_area += finer.kept_area > 0.0f ? finer.full_area * origin.area / finer.kept_area : 0.0f;
            group.simplified.error = std::max(group.simplified.error, finer.simplified.error);
        }
        if(group.kept_area < group.full_area * cluster_least_kept_area)
        {
            group.simplified.error = std::max(group.simplified.error, group.simplified.radius * cluster_thinned_error);
        }
    }
}

/// Tells the clusters of @p out the groups they are measured at.
void set_cluster_groups(const std::vector<cluster_group>& groups, const std::vector<cluster_origin>& origins, cluster_mesh& out)
{
    // The clusters at full detail come from the first.
    out.groups.assign(1, cluster_group_record());
    for(const cluster_group& group : groups)
    {
        const auto place = uint32_t(out.groups.size());
        out.groups.push_back({make_sphere(group.simplified), std::min(group.simplified.error, cluster_endless_error)});
        for(uint32_t i = group.first_cluster; i < group.first_cluster + group.cluster_count; ++i)
        {
            out.clusters[i].own_group = uint32_t(origins[i].group + 1);
            out.clusters[i].coarser_group = place;
        }
    }
}

/// Adds the vertices and triangles of @p cluster, of level @p level and with an error of @p own_error, to the words of @p out,
/// and their place and counts to @p record.
void add_cluster_words(const cluster_source& source,
                       const clodCluster& cluster,
                       uint32_t level,
                       float own_error,
                       cluster_record& record,
                       cluster_mesh& out)
{
    std::array<unsigned int, cluster_max_vertices> used{};
    std::array<unsigned char, size_t(cluster_max_triangles) * 3> corners{};
    std::array<uint32_t, cluster_max_vertices> vertices{};
    std::array<math::vec3, cluster_max_vertices> positions{};
    std::array<cluster_triangle, cluster_max_triangles> triangles{};
    const size_t vertex_count = clodLocalIndices(used.data(), corners.data(), cluster.indices, cluster.index_count);
    const size_t triangle_count = cluster.index_count / 3;
    record.counts = uint32_t(triangle_count | (vertex_count << 8u) | (size_t(level) << 16u));
    for(size_t vertex = 0; vertex < vertex_count; ++vertex)
    {
        vertices[vertex] = source.vertices[used[vertex]];
        positions[vertex] = source.positions[used[vertex]];
    }
    for(size_t triangle = 0; triangle < triangle_count; ++triangle)
    {
        const unsigned char* corner = corners.data() + triangle * 3;
        triangles[triangle] = {corner[0], corner[1], corner[2]};
    }
    pack_cluster({{vertices.data(), vertex_count},
                  {positions.data(), vertex_count},
                  {triangles.data(), triangle_count},
                  own_error * cluster_step_of_error},
                 record,
                 out.words);
}

/// The chunk of @p cluster_count clusters of @p out from @p first_cluster on.
auto make_chunk(const cluster_mesh& out, uint32_t first_cluster, uint32_t cluster_count) -> cluster_chunk
{
    cluster_chunk chunk;
    chunk.first_cluster = first_cluster;
    chunk.cluster_count = cluster_count;
    chunk.least_own_error = cluster_endless_error;
    std::vector<cluster_sphere> bounds;
    std::vector<cluster_sphere> groups;
    for(uint32_t i = 0; i < cluster_count; ++i)
    {
        const cluster_record& cluster = out.clusters[first_cluster + i];
        const cluster_group_record& own_group = out.groups[cluster.own_group];
        const cluster_group_record& coarser_group = out.groups[cluster.coarser_group];
        bounds.push_back(cluster.bounds);
        groups.push_back(coarser_group.bounds);
        if(own_group.error > 0.0f)
        {
            groups.push_back(own_group.bounds);
        }
        chunk.triangle_count += cluster.get_triangle_count();
        chunk.least_own_error = std::min(chunk.least_own_error, own_group.error);
        chunk.most_coarser_error = std::max(chunk.most_coarser_error, coarser_group.error);
    }
    chunk.bounds = merge_spheres(bounds);
    chunk.groups = merge_spheres(groups);
    return chunk;
}

/// Cuts the clusters of @p out, which lie level by level, into chunks.
void add_chunks(cluster_mesh& out)
{
    const auto count = uint32_t(out.clusters.size());
    uint32_t first = 0;
    for(uint32_t next = 1; next <= count; ++next)
    {
        if(next == count || next - first == cluster_chunk_size || out.clusters[next].get_level() != out.clusters[first].get_level())
        {
            out.chunks.push_back(make_chunk(out, first, next - first));
            first = next;
        }
    }
}

auto get_cluster_config() -> clodConfig
{
    clodConfig config = clodDefaultConfig(cluster_max_triangles);
    config.max_vertices = cluster_max_vertices;
    // Groups that follow one another lie together, and with them the clusters of a chunk.
    config.partition_sort = true;
    config.optimize_bounds = true;
    return config;
}

/// The clusters of submesh @p submesh of @p source, as those of a mesh of its own.
auto build_submesh_clusters(mesh& source, uint32_t submesh) -> cluster_mesh
{
    cluster_mesh out;
    const mesh::submesh* info = source.get_submesh(submesh, 0);
    // One with few triangles draws its levels of detail (takes_clusters).
    if(info == nullptr || info->dense_lods == 0)
    {
        return out;
    }
    const cluster_source triangles = read_cluster_source(source, submesh);
    if(triangles.indices.empty())
    {
        return out;
    }
    const std::array<float, cluster_weighted_attributes> weights{cluster_normal_weight, cluster_normal_weight, cluster_normal_weight};
    clodMesh input{};
    input.indices = triangles.indices.data();
    input.index_count = triangles.indices.size();
    input.vertex_count = triangles.positions.size();
    input.vertex_positions = &triangles.positions[0].x;
    input.vertex_positions_stride = sizeof(math::vec3);
    input.vertex_attributes = triangles.attributes[0].normal;
    input.vertex_attributes_stride = sizeof(cluster_vertex_attributes);
    input.attribute_weights = weights.data();
    input.attribute_count = weights.size();
    input.attribute_protect_mask = cluster_seam_attributes;

    std::vector<cluster_group> groups;
    std::vector<cluster_origin> origins;
    clodBuild(get_cluster_config(),
              input,
              [&](const clodGroup& group, const clodCluster* clusters, size_t cluster_count)
              {
                  groups.push_back({group.simplified, uint32_t(out.clusters.size()), uint32_t(cluster_count)});
                  for(const clodCluster& cluster : hpp::span<const clodCluster>(clusters, cluster_count))
                  {
                      cluster_record record;
                      record.bounds = make_sphere(cluster.bounds);
                      record.cone = make_cone(triangles, cluster);
                      const float own_error = cluster.refined >= 0 ? groups[size_t(cluster.refined)].simplified.error : 0.0f;
                      add_cluster_words(triangles, cluster, uint32_t(group.depth), own_error, record, out);
                      out.clusters.push_back(record);
                      const cluster_origin& origin = origins.emplace_back(cluster_origin{cluster.refined, get_area(triangles, cluster)});
                      if(origin.group >= 0)
                      {
                          groups[size_t(origin.group)].kept_area += origin.area;
                      }
                  }
                  return int(groups.size()) - 1;
              });
    raise_thinned_errors(groups, origins);
    set_cluster_groups(groups, origins, out);
    add_chunks(out);
    return out;
}

/// Adds @p submesh, the clusters of one submesh, to those of its mesh.
void append_submesh(const cluster_mesh& submesh, cluster_mesh& out)
{
    const auto first_cluster = uint32_t(out.clusters.size());
    const auto first_group = uint32_t(out.groups.size());
    const auto first_word = uint32_t(out.words.size());
    out.submeshes.push_back({uint32_t(out.chunks.size()), uint32_t(submesh.chunks.size())});
    for(cluster_chunk chunk : submesh.chunks)
    {
        chunk.first_cluster += first_cluster;
        out.chunks.push_back(chunk);
    }
    for(cluster_record cluster : submesh.clusters)
    {
        move_cluster(cluster, first_group, first_word);
        out.clusters.push_back(cluster);
    }
    out.groups.insert(out.groups.end(), submesh.groups.begin(), submesh.groups.end());
    out.words.insert(out.words.end(), submesh.words.begin(), submesh.words.end());
}

/// Calls @p visit with each of the arrays of @p clusters, in the order they lie in a file.
template<typename Clusters, typename Visit>
void for_each_file_array(Clusters& clusters, Visit&& visit)
{
    visit(clusters.submeshes);
    visit(clusters.chunks);
    visit(clusters.groups);
    visit(clusters.clusters);
    visit(clusters.words);
}

/// Each array is hashed on from the ones before it, so where one ends counts too.
auto hash_contents(const cluster_mesh& clusters) -> uint64_t
{
    uint64_t hash = cluster_file_version;
    for_each_file_array(clusters,
                        [&](const auto& items)
                        {
                            hash = XXH3_64bits_withSeed(items.data(), items.size() * sizeof(items[0]), hash);
                        });
    return hash;
}

auto hash_fingerprint(const std::string& fingerprint) -> uint64_t
{
    return XXH3_64bits(fingerprint.data(), fingerprint.size());
}

} // namespace

void move_cluster(cluster_record& cluster, uint32_t first_group, uint32_t first_word)
{
    cluster.own_group += first_group;
    cluster.coarser_group += first_group;
    cluster.first_word += first_word;
}

auto is_cluster_drawn(const cluster_view& view,
                      const cluster_placement& placement,
                      const cluster_mesh& clusters,
                      const cluster_record& cluster) -> bool
{
    const auto shows = [&](const cluster_group_record& group)
    {
        return view.shows_error(placement.get_center(group.bounds), group.bounds.radius * placement.scale, group.error * placement.scale);
    };
    return shows(clusters.groups[cluster.coarser_group]) && !shows(clusters.groups[cluster.own_group]) &&
           view.sees(placement.get_center(cluster.bounds), cluster.bounds.radius * placement.scale);
}

auto may_draw_chunk(const cluster_view& view, const cluster_placement& placement, const cluster_chunk& chunk, float most_coarsening)
    -> bool
{
    // No group of the chunk is nearer than the near side of what holds them, or farther than its far side.
    const float distance = view.get_distance(placement.get_center(chunk.groups));
    const float radius = chunk.groups.radius * placement.scale;
    const float most_error = chunk.most_coarser_error * placement.scale * cluster_chunk_error_slack;
    const float least_error = chunk.least_own_error * placement.scale / (cluster_chunk_error_slack * most_coarsening);
    return view.shows_error_at(distance - radius, most_error) && !view.shows_error_at(distance + radius, least_error) &&
           view.sees(placement.get_center(chunk.bounds), chunk.bounds.radius * placement.scale);
}

auto get_cluster_mesh_file(const std::string& compiled_mesh_path) -> std::string
{
    return compiled_mesh_path + cluster_mesh_extension;
}

auto build_cluster_mesh(mesh& source, bool is_parallel) -> cluster_mesh
{
    const auto submesh_count = uint32_t(source.get_submeshes_count(0));
    cluster_mesh out;
    if(source.get_system_vb() == nullptr || source.get_vertex_count() == 0)
    {
        out.submeshes.resize(submesh_count);
        return out;
    }
    std::vector<uint64_t> costs;
    for(uint32_t submesh = 0; submesh < submesh_count; ++submesh)
    {
        const mesh::submesh* info = source.get_submesh(submesh, 0);
        costs.push_back(info != nullptr ? info->face_count : 0u);
    }
    std::vector<cluster_mesh> built(submesh_count);
    const poolstl::background_scope background;
    poolstl::for_each_costliest_first_par_if(is_parallel,
                                             costs,
                                             [&](std::size_t submesh)
                                             {
                                                 built[submesh] = build_submesh_clusters(source, uint32_t(submesh));
                                             });
    // The words are by far the most, so they are not to grow by doubling. The one more is what the shaders read along with the
    // value before it.
    size_t word_count = 1;
    for(const cluster_mesh& submesh : built)
    {
        word_count += submesh.words.size();
    }
    out.words.reserve(word_count);
    for(cluster_mesh& submesh : built)
    {
        append_submesh(submesh, out);
        submesh = {};
    }
    out.words.push_back(0);
    return out;
}

auto read_cluster_mesh_file(const fs::path& file, const std::string& fingerprint) -> hpp::optional<cluster_mesh>
{
    fs::readable_file opened;
    cluster_file_start start;
    if(!opened.open(file) || !opened.read(0, reinterpret_cast<uint8_t*>(&start), sizeof(start)) ||
       start.version != cluster_file_version || start.fingerprint_hash != hash_fingerprint(fingerprint))
    {
        return {};
    }
    cluster_mesh read;
    size_t array = 0;
    uint64_t offset = sizeof(start);
    bool is_whole = true;
    for_each_file_array(read,
                        [&](auto& items)
                        {
                            using item = std::decay_t<decltype(items[0])>;
                            const uint64_t count = start.counts[array++];
                            is_whole = is_whole && count <= (opened.size() - offset) / sizeof(item);
                            if(is_whole)
                            {
                                items.resize(size_t(count));
                                is_whole = opened.read(offset, reinterpret_cast<uint8_t*>(items.data()), items.size() * sizeof(item));
                                offset += count * sizeof(item);
                            }
                        });
    if(!is_whole || offset != opened.size() || hash_contents(read) != start.content_hash)
    {
        return {};
    }
    return read;
}

auto write_cluster_mesh_file(const fs::path& file, const std::string& fingerprint, const cluster_mesh& built) -> bool
{
    cluster_file_start start;
    start.version = cluster_file_version;
    size_t array = 0;
    for_each_file_array(built,
                        [&](const auto& items)
                        {
                            start.counts[array++] = items.size();
                        });
    start.fingerprint_hash = hash_fingerprint(fingerprint);
    start.content_hash = hash_contents(built);
    fs::error_code ec;
    asset_writer::atomic_write_file(
        file,
        [&](const fs::path& temp)
        {
            std::ofstream stream(temp, std::ios::binary);
            stream.write(reinterpret_cast<const char*>(&start), sizeof(start));
            for_each_file_array(built,
                                [&](const auto& items)
                                {
                                    stream.write(reinterpret_cast<const char*>(items.data()),
                                                 std::streamsize(items.size() * sizeof(items[0])));
                                });
            if(!stream.good())
            {
                throw std::runtime_error("The clusters were not written whole.");
            }
        },
        ec);
    if(ec)
    {
        APPLOG_WARNING("The clusters of a mesh could not be saved in {0}, so they are built again the next time.", file.generic_string());
    }
    return !ec;
}

auto load_or_build_cluster_mesh(mesh& source, const fs::path& file) -> cluster_mesh
{
    if(file.empty())
    {
        return build_cluster_mesh(source);
    }
    const std::string fingerprint = get_mesh_triangles_fingerprint(source);
    if(auto kept = read_cluster_mesh_file(file, fingerprint))
    {
        return std::move(*kept);
    }
    cluster_mesh built = build_cluster_mesh(source);
    write_cluster_mesh_file(file, fingerprint, built);
    return built;
}

} // namespace unravel
