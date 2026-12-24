/*
 * Mesh importer deduction heuristics, on synthetic Assimp data.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "mesh import heuristics"
 *
 * The importer infers a material's authoring workflow and where each map lives from the material
 * properties and texture slots Assimp reports, which differ per exporter. These pin, for the
 * exporter shapes the importer was tuned on, the workflow each is classified as and the slots
 * tried for each engine map, so a heuristic changes only on purpose:
 *   - glTF metallic-roughness, glTF KHR spec-gloss (dual-authored and not), FBX Phong,
 *     Bistro *_BaseColor / *_Specular pairs, *_spec packed maps,
 *     FBX maps parked in UNKNOWN;
 *   - glTF unlit and KHR_materials_specular materials, 3ds Max glossiness maps;
 *   - double-sided detection, file names made from material / clip names, repeated clip names;
 *   - animation channels kept for a node that moves a mesh through a parent, and root motion
 *     taken only from the skeleton;
 *   - skinned meshes under different transforms sharing one bind pose per bone;
 *   - faces and bone weights naming vertices a mesh does not have dropped, nodes listing no mesh that was not
 *     imported, and the Import Meshes setting saved with the import settings;
 *   - the KHR spec-gloss factors the specular workflow keeps;
 *   - embedded texture extraction names, the glossiness conversion, DDS alpha-mode headers and compiled-path to
 *     source-path mapping;
 *   - a texture missing from its authored path found by its name: the places searched and their order, which of several
 *     files wins, and what is never searched; the list of the textures found nowhere.
 */

#include "../tests.h"
#include "normal_map_fixture.h"

#include <asset_compiler/asset_compiler.h>
#include <engine/assets/asset_manager.h>
#include <engine/assets/impl/asset_extensions.h>
#include <engine/meta/assets/asset_importer_meta.hpp>
#include <asset_compiler/importers/mesh/mesh_import_animation.h>
#include <asset_compiler/importers/mesh/mesh_import_geometry.h>
#include <asset_compiler/importers/mesh/mesh_import_image.h>
#include <asset_compiler/importers/mesh/mesh_import_material_workflow.h>
#include <asset_compiler/importers/mesh/mesh_import_materials.h>
#include <asset_compiler/importers/mesh/mesh_import_paths.h>
#include <asset_compiler/importers/mesh/mesh_import_texture_jobs.h>
#include <asset_compiler/importers/mesh/mesh_texture_search.h>

#include <graphics/vertex_decl.h>
#include <serialization/associative_archive.h>

#include <assimp/GltfMaterial.h>
#include <assimp/scene.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

using namespace unravel::test;

using namespace unravel;
using namespace unravel::importer::mesh_import;

namespace
{

void add_texture(aiMaterial& material, aiTextureType type, const char* path)
{
    const aiString value(path);
    material.AddProperty(&value, AI_MATKEY_TEXTURE(type, 0));
}

void add_shading(aiMaterial& material, aiShadingMode mode)
{
    const int value = mode;
    material.AddProperty(&value, 1, AI_MATKEY_SHADING_MODEL);
}

void add_float(aiMaterial& material, float value, const char* key, unsigned int type, unsigned int index)
{
    material.AddProperty(&value, 1, key, type, index);
}

void add_name(aiMaterial& material, const char* name)
{
    const aiString value(name);
    material.AddProperty(&value, AI_MATKEY_NAME);
}

void add_gltf_alpha_mode(aiMaterial& material, const char* mode)
{
    const aiString value(mode);
    material.AddProperty(&value, AI_MATKEY_GLTF_ALPHAMODE);
}

void add_3ds_max_use_glossiness(aiMaterial& material, int value)
{
    material.AddProperty(&value, 1, "$raw.3dsMax|main|useGlossiness", aiTextureType_NONE, 0);
}

/// "TYPE:semantic" per candidate, for readable comparisons.
auto describe(const std::vector<texture_slot_candidate>& candidates) -> std::vector<std::string>
{
    std::vector<std::string> described;
    for(const auto& candidate : candidates)
    {
        described.push_back(std::string(aiTextureTypeToString(candidate.type)) + ":" + candidate.semantic);
    }
    return described;
}

void check_candidates(const aiMaterial& material,
                      texture_target target,
                      const std::vector<std::string>& expected,
                      const std::string& what)
{
    const auto actual = describe(get_texture_slot_candidates(&material, detect_material_workflow(&material), target));
    std::string joined;
    for(const auto& entry : actual)
    {
        joined += entry + " ";
    }
    check(actual == expected, what + " (got: " + joined + ")");
}

/// glTF 2.0 metallic-roughness as Assimp's glTF importer writes it.
auto make_gltf_metallic_roughness() -> std::unique_ptr<aiMaterial>
{
    auto material = std::make_unique<aiMaterial>();
    add_texture(*material, aiTextureType_DIFFUSE, "base.png");
    add_texture(*material, aiTextureType_BASE_COLOR, "base.png");
    add_texture(*material, aiTextureType_GLTF_METALLIC_ROUGHNESS, "orm.png");
    add_texture(*material, aiTextureType_METALNESS, "orm.png");
    add_texture(*material, aiTextureType_DIFFUSE_ROUGHNESS, "orm.png");
    add_float(*material, 1.0f, AI_MATKEY_METALLIC_FACTOR);
    add_float(*material, 1.0f, AI_MATKEY_ROUGHNESS_FACTOR);
    add_float(*material, 0.0f, AI_MATKEY_SHININESS);
    add_shading(*material, aiShadingMode_PBR_BRDF);
    return material;
}

/// glTF KHR_materials_pbrSpecularGlossiness: DIFFUSE / SPECULAR carry the extension maps.
auto make_gltf_spec_gloss(const char* base_color_path) -> std::unique_ptr<aiMaterial>
{
    auto material = std::make_unique<aiMaterial>();
    add_texture(*material, aiTextureType_BASE_COLOR, base_color_path);
    add_texture(*material, aiTextureType_DIFFUSE, "sg_diffuse.png");
    add_texture(*material, aiTextureType_SPECULAR, "sg_specular_gloss.png");
    add_float(*material, 0.8f, AI_MATKEY_GLOSSINESS_FACTOR);
    add_shading(*material, aiShadingMode_PBR_BRDF);
    return material;
}

/// FBX Phong with a specular color map and a shininess exponent.
auto make_fbx_phong() -> std::unique_ptr<aiMaterial>
{
    auto material = std::make_unique<aiMaterial>();
    add_texture(*material, aiTextureType_DIFFUSE, "wood_albedo.png");
    add_texture(*material, aiTextureType_SPECULAR, "wood_specular_color.png");
    add_float(*material, 32.0f, AI_MATKEY_SHININESS);
    add_shading(*material, aiShadingMode_Phong);
    return material;
}

void test_material_workflows()
{
    const auto gltf_mr = make_gltf_metallic_roughness();
    check(detect_material_workflow(gltf_mr.get()) == material_workflow::metallic_roughness, "glTF MR -> metallic_roughness");
    check_candidates(*gltf_mr, texture_target::base_color, {"BaseColor:BaseColor", "Diffuse:BaseColor"}, "glTF MR base color slots");
    check_candidates(*gltf_mr,
                     texture_target::metallic,
                     {"glTFMetallicRoughness:MetallicRoughness", "Metalness:Metallic", "Unknown:MetallicRoughness"},
                     "glTF MR metallic slots");
    const auto khr_dual = make_gltf_spec_gloss("mr_fallback_base.png");
    check(detect_material_workflow(khr_dual.get()) == material_workflow::khr_specular_glossiness, "KHR spec-gloss -> khr");
    check_candidates(*khr_dual, texture_target::base_color, {"Diffuse:BaseColor"}, "KHR albedo comes from DIFFUSE");
    check_candidates(*khr_dual, texture_target::metallic, {}, "KHR ignores MR fallback maps");
    const auto factors = gather_spec_gloss_factors(khr_dual.get());
    check(factors.glossiness == 0.8f && factors.specular_r == 1.0f && factors.diffuse_r == 1.0f,
          "KHR keeps its glossiness factor, and the extension's default specular and diffuse");
    const auto phong = make_fbx_phong();
    check(detect_material_workflow(phong.get()) == material_workflow::phong_specular_gloss, "FBX Phong -> phong");
    check_candidates(*phong, texture_target::base_color, {"Diffuse:BaseColor"}, "Phong albedo comes from DIFFUSE");
    check_candidates(*phong,
                     texture_target::roughness,
                     {"glTFMetallicRoughness:MetallicRoughness", "DiffuseRoughness:Roughness", "Shininess:ShininessToRoughness"},
                     "Phong roughness falls back to a converted shininess map");
    auto unknown = std::make_unique<aiMaterial>();
    check(detect_material_workflow(unknown.get()) == material_workflow::unknown, "no signals -> unknown");
    auto unlit = make_gltf_metallic_roughness();
    add_shading(*unlit, aiShadingMode_Unlit);
    check(detect_material_workflow(unlit.get()) == material_workflow::metallic_roughness,
          "glTF unlit (with its roughness-derived shininess) -> metallic_roughness, not phong");
}

void test_glossiness_maps()
{
    auto max_metal_rough = std::make_unique<aiMaterial>();
    add_texture(*max_metal_rough, aiTextureType_DIFFUSE, "albedo.png");
    add_texture(*max_metal_rough, aiTextureType_METALNESS, "metal.png");
    add_texture(*max_metal_rough, aiTextureType_SHININESS, "gloss.png");
    add_3ds_max_use_glossiness(*max_metal_rough, 1);
    check(detect_material_workflow(max_metal_rough.get()) == material_workflow::metallic_roughness,
          "3ds Max metal/rough with a glossiness map -> metallic_roughness");
    check_candidates(*max_metal_rough,
                     texture_target::roughness,
                     {"glTFMetallicRoughness:MetallicRoughness", "DiffuseRoughness:Roughness",
                      "Shininess:GlossinessToRoughness", "Unknown:MetallicRoughness"},
                     "3ds Max glossiness map in SHININESS is read as 1 - gloss");
    auto max_spec_gloss = make_fbx_phong();
    add_texture(*max_spec_gloss, aiTextureType_SHININESS, "gloss.png");
    add_3ds_max_use_glossiness(*max_spec_gloss, 1);
    check_candidates(*max_spec_gloss,
                     texture_target::roughness,
                     {"glTFMetallicRoughness:MetallicRoughness", "DiffuseRoughness:Roughness",
                      "Shininess:GlossinessToRoughness"},
                     "Phong with a 3ds Max glossiness map does not treat it as a shininess exponent");
    std::array<uint8_t, 8> texels{255, 255, 255, 255, 0, 0, 0, 255};
    bimg::ImageContainer image{};
    image.m_data = texels.data();
    image.m_size = static_cast<uint32_t>(texels.size());
    image.m_width = 2;
    image.m_height = 1;
    image.m_format = bimg::TextureFormat::RGBA8;
    image.m_numMips = 1;
    check(is_pixel_conversion("GlossinessToRoughness", false), "glossiness conversion rewrites texels");
    apply_texture_conversion(&image, "GlossinessToRoughness", false);
    check(texels[0] == 0 && texels[4] == 255, "full gloss -> zero roughness, no gloss -> full roughness");
}

void test_packed_metallic_roughness()
{
    auto bistro = std::make_unique<aiMaterial>();
    add_texture(*bistro, aiTextureType_DIFFUSE, "Textures/Paris_Wall_BaseColor.dds");
    add_texture(*bistro, aiTextureType_SPECULAR, "Textures/Paris_Wall_Specular.dds");
    add_shading(*bistro, aiShadingMode_Phong);
    add_float(*bistro, 20.0f, AI_MATKEY_SHININESS);
    check(material_has_packed_mr_in_specular_slot(bistro.get()), "Bistro *_BaseColor + *_Specular pair is packed MR");
    check(detect_material_workflow(bistro.get()) == material_workflow::metallic_roughness, "Bistro pair -> metallic_roughness");
    check_candidates(*bistro,
                     texture_target::roughness,
                     {"glTFMetallicRoughness:MetallicRoughness", "DiffuseRoughness:Roughness", "Unknown:MetallicRoughness",
                      "Specular:MetallicRoughness"},
                     "Bistro roughness reads the packed SPECULAR map");
    auto cryengine = std::make_unique<aiMaterial>();
    add_texture(*cryengine, aiTextureType_DIFFUSE, "wall_diff.dds");
    add_texture(*cryengine, aiTextureType_SPECULAR, "wall_spec.dds");
    check(material_has_packed_mr_in_specular_slot(cryengine.get()), "CryEngine *_spec is packed MR");
    auto mismatched_pair = std::make_unique<aiMaterial>();
    add_texture(*mismatched_pair, aiTextureType_DIFFUSE, "Door_BaseColor.dds");
    add_texture(*mismatched_pair, aiTextureType_SPECULAR, "Wall_Specular.dds");
    check(!material_has_packed_mr_in_specular_slot(mismatched_pair.get()), "*_BaseColor / *_Specular of different stems is not a pair");
    const auto phong = make_fbx_phong();
    check(!material_has_packed_mr_in_specular_slot(phong.get()), "Phong specular color map is not packed MR");
    auto with_shininess_map = std::make_unique<aiMaterial>();
    add_texture(*with_shininess_map, aiTextureType_DIFFUSE, "wall_diff.dds");
    add_texture(*with_shininess_map, aiTextureType_SPECULAR, "wall_spec.dds");
    add_texture(*with_shininess_map, aiTextureType_SHININESS, "wall_gloss.dds");
    check(!material_has_packed_mr_in_specular_slot(with_shininess_map.get()), "a shininess map rules out packed MR");
    auto unknown_slot = std::make_unique<aiMaterial>();
    add_texture(*unknown_slot, aiTextureType_DIFFUSE, "albedo.png");
    add_texture(*unknown_slot, aiTextureType_UNKNOWN, "combined_mr.png");
    add_shading(*unknown_slot, aiShadingMode_PBR_BRDF);
    check(detect_material_workflow(unknown_slot.get()) == material_workflow::metallic_roughness,
          "PBR material with a map in UNKNOWN -> metallic_roughness");
    auto gltf_specular = make_gltf_metallic_roughness();
    add_gltf_alpha_mode(*gltf_specular, "OPAQUE");
    add_texture(*gltf_specular, aiTextureType_SPECULAR, "panel_spec.png");
    check(!material_has_packed_mr_in_specular_slot(gltf_specular.get()),
          "glTF KHR_materials_specular map named *_spec is not packed MR");
}

void test_material_properties()
{
    auto flagged = std::make_unique<aiMaterial>();
    const int two_sided = 1;
    flagged->AddProperty(&two_sided, 1, AI_MATKEY_TWOSIDED);
    check(is_material_two_sided(flagged.get()), "AI_MATKEY_TWOSIDED is two sided");
    auto named = std::make_unique<aiMaterial>();
    add_name(*named, "Leaves_DoubleSided");
    check(is_material_two_sided(named.get()), "double-sided marker in the name is two sided");
    auto plain = std::make_unique<aiMaterial>();
    add_name(*plain, "Leaves");
    check(!is_material_two_sided(plain.get()), "plain material is one sided");
    check(replace_invalid_file_name_characters("Armature|Walk") == "Armature_Walk", "Blender clip name");
    check(replace_invalid_file_name_characters("[0] rig:skin") == "[0] rig_skin", "Maya namespace material name");
    check(replace_invalid_file_name_characters("a/b\\c<d>e\"f?g*h") == "a_b_c_d_e_f_g_h", "path and wildcard characters");
    check(replace_invalid_file_name_characters("Take 001") == "Take 001", "valid name unchanged");
}

auto make_animation(const char* name, unsigned int channel_count) -> aiAnimation*
{
    auto* animation = new aiAnimation();
    animation->mName = aiString(name);
    animation->mDuration = 10.0;
    animation->mTicksPerSecond = 10.0;
    animation->mNumChannels = channel_count;
    animation->mChannels = channel_count > 0 ? new aiNodeAnim*[channel_count] : nullptr;
    return animation;
}

/// Two keys of the given kinds, ten ticks apart.
auto make_channel(const char* node, bool is_translated, bool is_rotated) -> aiNodeAnim*
{
    auto* channel = new aiNodeAnim();
    channel->mNodeName = aiString(node);
    if(is_rotated)
    {
        channel->mNumRotationKeys = 2;
        channel->mRotationKeys = new aiQuatKey[2];
        channel->mRotationKeys[1].mTime = 10.0;
    }
    if(is_translated)
    {
        channel->mNumPositionKeys = 2;
        channel->mPositionKeys = new aiVectorKey[2];
        channel->mPositionKeys[1].mTime = 10.0;
        channel->mPositionKeys[1].mValue = aiVector3D(0.0f, 0.0f, 1.0f);
    }
    return channel;
}

/**
 * @brief root -> Camera (animated, moves nothing) and root -> Pivot (rotates, no mesh) -> Door (mesh
 * "Cube.003"); clips "Open" and two unnamed ones.
 */
auto make_rigid_hierarchy_scene() -> std::unique_ptr<aiScene>
{
    auto scene = std::make_unique<aiScene>();
    auto* root = new aiNode("Root");
    auto* pivot = new aiNode("Pivot");
    auto* door = new aiNode("Door");
    auto* camera = new aiNode("Camera");
    root->addChildren(1, &camera);
    root->addChildren(1, &pivot);
    pivot->addChildren(1, &door);
    door->mNumMeshes = 1;
    door->mMeshes = new unsigned int[1]{0};
    scene->mRootNode = root;
    scene->mNumMeshes = 1;
    scene->mMeshes = new aiMesh*[1]{new aiMesh()};
    scene->mMeshes[0]->mName = aiString("Cube.003");
    auto* open = make_animation("Open", 2);
    open->mChannels[0] = make_channel("Pivot", false, true);
    open->mChannels[1] = make_channel("Camera", true, true);
    scene->mNumAnimations = 3;
    scene->mAnimations = new aiAnimation*[3]{open, make_animation("", 0), make_animation("", 0)};
    return scene;
}

void test_animation_relevance()
{
    const auto scene = make_rigid_hierarchy_scene();
    auto node_indices = assign_node_indices(scene.get());
    std::vector<animation_clip> clips;
    process_animations(scene.get(), fs::path("door"), node_indices, clips);
    check(clips.size() == 3, "one clip per animation");
    if(clips.size() != 3)
    {
        return;
    }
    const auto has_channel = [&](const char* node)
    {
        return std::any_of(clips[0].channels.begin(),
                           clips[0].channels.end(),
                           [&](const animation_channel& channel)
                           {
                               return channel.node_name == node;
                           });
    };
    check(clips[0].name == "door_Open", "clip named <file>_<animation>");
    check(has_channel("Pivot"), "a pivot moving a mesh node keeps its channel");
    check(!has_channel("Camera"), "a node moving no mesh or bone is dropped");
    check(clips[0].root_motion.position_node_name.empty() && clips[0].root_motion.rotation_node_name.empty(),
          "a rigid hierarchy (no skeleton) has no root motion: its pivot and camera never move the entity");
    check(clips[1].name == "door_" && clips[2].name == "door__2", "repeated clip names stay apart");
}

/**
 * @brief An animation-only file (no meshes, so no bones listed): Root -> Armature -> Hips -> (Thigh,
 * Spine), and beside the armature a Prop rig with one node. Clip "Walk" moves the hips and the prop.
 */
auto make_meshless_scene() -> std::unique_ptr<aiScene>
{
    auto scene = std::make_unique<aiScene>();
    auto* root = new aiNode("Root");
    auto* armature = new aiNode("Armature");
    auto* hips = new aiNode("Hips");
    auto* thigh = new aiNode("Thigh");
    auto* spine = new aiNode("Spine");
    auto* prop = new aiNode("Prop");
    root->addChildren(1, &prop);
    root->addChildren(1, &armature);
    armature->addChildren(1, &hips);
    hips->addChildren(1, &thigh);
    hips->addChildren(1, &spine);
    scene->mRootNode = root;
    auto* walk = make_animation("Walk", 4);
    walk->mChannels[0] = make_channel("Hips", true, true);
    walk->mChannels[1] = make_channel("Thigh", false, true);
    walk->mChannels[2] = make_channel("Spine", false, true);
    walk->mChannels[3] = make_channel("Prop", true, true);
    scene->mNumAnimations = 1;
    scene->mAnimations = new aiAnimation*[1]{walk};
    return scene;
}

void test_meshless_animation()
{
    const auto scene = make_meshless_scene();
    auto node_indices = assign_node_indices(scene.get());
    std::vector<animation_clip> clips;
    process_animations(scene.get(), fs::path("walk"), node_indices, clips);
    check(clips.size() == 1 && clips.front().channels.size() == 4, "a file without meshes keeps every animated channel");
    if(clips.size() != 1)
    {
        return;
    }
    // The trunk follows the larger rig under the root, so the prop does not take the root motion.
    check(clips.front().root_motion.position_node_name == "Hips", "the hips carry the travel");
    check(clips.front().root_motion.rotation_node_name == "Hips", "and the turn");
}

auto make_bone(const char* name, const aiMatrix4x4& offset) -> aiBone*
{
    auto* bone = new aiBone();
    bone->mName = aiString(name);
    bone->mOffsetMatrix = offset;
    bone->mNumWeights = 1;
    bone->mWeights = new aiVertexWeight[1]{aiVertexWeight(0, 1.0f)};
    return bone;
}

auto make_skinned_mesh(const char* name, const aiVector3D& vertex, const aiMatrix4x4& offset) -> aiMesh*
{
    auto* mesh = new aiMesh();
    mesh->mName = aiString(name);
    mesh->mNumVertices = 1;
    mesh->mVertices = new aiVector3D[1]{vertex};
    mesh->mNumBones = 1;
    mesh->mBones = new aiBone*[1]{make_bone("Arm", offset)};
    return mesh;
}

/**
 * Bone "Arm" binds at x = 1. Mesh A sits at the origin, mesh B under a node raised by 2, so Assimp gives
 * B the offset inverse(bind) * raise. Both meshes hold the vertex that sits on the bone at bind time.
 */
void test_shared_bind_space()
{
    aiMatrix4x4 inverse_bind;
    aiMatrix4x4::Translation(aiVector3D(-1.0f, 0.0f, 0.0f), inverse_bind);
    aiMatrix4x4 raise;
    aiMatrix4x4::Translation(aiVector3D(0.0f, 2.0f, 0.0f), raise);
    auto scene = std::make_unique<aiScene>();
    scene->mRootNode = new aiNode("Root");
    scene->mNumMeshes = 2;
    scene->mMeshes = new aiMesh*[2]{make_skinned_mesh("A", aiVector3D(1.0f, 0.0f, 0.0f), inverse_bind),
                                    make_skinned_mesh("B", aiVector3D(1.0f, -2.0f, 0.0f), inverse_bind * raise)};
    mesh::load_data data;
    data.vertex_format = gfx::mesh_vertex::get_layout();
    const auto placements = process_meshes(scene.get(), data);
    check(data.skin_data.get_bones().size() == 1, "the meshes share one bone");
    check(!placements[0].has_value() && placements[1].has_value(), "only the raised mesh is re-expressed");
    float position[4] = {};
    bgfx::vertexUnpack(position, bgfx::Attrib::Position, data.vertex_format, data.vertex_data.data(), 1);
    const math::vec3 bound = data.skin_data.get_bones()[0].bind_pose_transform.transform_coord(
        math::vec3(position[0], position[1], position[2]));
    check(math::length(bound) < 1e-4f, "the raised mesh's vertex lands on the bone through the shared bind pose");
}

/**
 * @brief Three vertices, a second face naming vertex 7 and a bone weighting vertices 1 and 9: what a malformed file
 * gives, as Assimp does not validate the scene.
 */
auto make_malformed_mesh() -> aiMesh*
{
    auto* mesh = new aiMesh();
    mesh->mName = aiString("Broken");
    mesh->mNumVertices = 3;
    mesh->mVertices = new aiVector3D[3]{aiVector3D(0.0f, 0.0f, 0.0f), aiVector3D(1.0f, 0.0f, 0.0f),
                                        aiVector3D(0.0f, 1.0f, 0.0f)};
    mesh->mNumFaces = 2;
    mesh->mFaces = new aiFace[2];
    mesh->mFaces[0].mNumIndices = 3;
    mesh->mFaces[0].mIndices = new unsigned int[3]{0, 1, 2};
    mesh->mFaces[1].mNumIndices = 3;
    mesh->mFaces[1].mIndices = new unsigned int[3]{0, 1, 7};
    auto* bone = new aiBone();
    bone->mName = aiString("Arm");
    bone->mNumWeights = 2;
    bone->mWeights = new aiVertexWeight[2]{aiVertexWeight(1, 1.0f), aiVertexWeight(9, 1.0f)};
    mesh->mNumBones = 1;
    mesh->mBones = new aiBone*[1]{bone};
    return mesh;
}

void test_malformed_indices_are_dropped()
{
    auto scene = std::make_unique<aiScene>();
    scene->mRootNode = new aiNode("Root");
    scene->mNumMeshes = 1;
    scene->mMeshes = new aiMesh*[1]{make_malformed_mesh()};
    mesh::load_data data;
    data.vertex_format = gfx::mesh_vertex::get_layout();
    process_meshes(scene.get(), data);
    check(data.triangle_count == 1 && data.triangle_data.size() == 1 && data.submeshes.size() == 1 &&
              data.submeshes[0].face_count == 1,
          "a face with a corner past the vertices is dropped");
    check(data.skin_data.get_bones().size() == 1 && data.skin_data.get_bones()[0].influences.size() == 1,
          "a weight on a vertex past the vertices is dropped");
}

/// What Import Meshes off leaves: Assimp deletes the meshes, and the node still lists mesh 0.
void test_removed_meshes_leave_nodes_empty()
{
    auto scene = std::make_unique<aiScene>();
    auto* root = new aiNode("Root");
    auto* body = new aiNode("Body");
    body->mNumMeshes = 1;
    body->mMeshes = new unsigned int[1]{0};
    root->addChildren(1, &body);
    scene->mRootNode = root;
    mesh::load_data data;
    data.vertex_format = gfx::mesh_vertex::get_layout();
    const auto placements = process_meshes(scene.get(), data);
    auto node_indices = assign_node_indices(scene.get());
    process_nodes(scene.get(), data, placements, node_indices);
    check(data.root_node != nullptr && data.root_node->children.size() == 1 &&
              data.root_node->children[0]->submeshes.empty(),
          "a node lists no mesh that was not imported");
}

void test_import_meshes_setting_is_saved()
{
    mesh_importer_meta meta;
    meta.model.import_meshes = false;
    std::stringstream stream;
    {
        auto archive = ser20::create_oarchive_associative(stream);
        try_save(archive, ser20::make_nvp("meta", meta));
    }
    mesh_importer_meta restored;
    auto archive = ser20::create_iarchive_associative(stream);
    try_load(archive, ser20::make_nvp("meta", restored));
    check(!restored.model.import_meshes, "Import Meshes off survives a save and a load");
}

void test_texture_files()
{
    aiTexture jpg;
    std::strcpy(jpg.achFormatHint, "jpg");
    check(get_texture_extension(&jpg, false) == ".jpg", "an embedded JPG is extracted as itself");
    check(get_texture_extension(&jpg, true) == ".png", "converted texels are written as PNG");
    aiTexture webp;
    std::strcpy(webp.achFormatHint, "webp");
    check(get_texture_extension(&webp, false) == ".png", "a format the texture compiler cannot read becomes PNG");
    aiTexture raw;
    raw.mHeight = 4;
    std::strcpy(raw.achFormatHint, "rgba8888");
    check(get_texture_extension(&raw, false) == ".png", "raw texel data is written as PNG");

    const fs::path dir = temp_path("unravel_mesh_import_heuristics");
    fs::error_code err;
    fs::create_directories(dir, err);
    const auto write_dds = [&](const char* name, const char* fourcc, uint32_t alpha_mode)
    {
        std::array<char, 148> header{};
        std::memcpy(header.data(), "DDS ", 4);
        std::memcpy(header.data() + 84, fourcc, 4);
        std::memcpy(header.data() + 144, &alpha_mode, sizeof(alpha_mode));
        std::ofstream(dir / name, std::ios::binary).write(header.data(), header.size());
        return dir / name;
    };
    check(dds_header_declares_alpha(write_dds("straight.dds", "DX10", 1)), "DX10 straight alpha is declared alpha");
    check(dds_header_declares_alpha(write_dds("premultiplied.dds", "DX10", 2)), "DX10 premultiplied alpha is declared alpha");
    check(!dds_header_declares_alpha(write_dds("opaque.dds", "DX10", 3)), "DX10 opaque declares no alpha");
    check(!dds_header_declares_alpha(write_dds("legacy.dds", "DXT1", 1)), "a legacy header has no alpha mode");

    check(ex::get_source_path_from_compiled("c/Models/Torso01.001_baseColor.png.asset")
              == fs::path("c/Models/Torso01.001_baseColor.png"),
          "a dotted source name survives the compiled-path mapping");
    check(ex::get_source_path_from_compiled("c/x.eshader.asset.dxbc") == fs::path("c/x.eshader"), "shader variant suffix dropped");
    check(ex::get_source_path_from_compiled("c/my.asset.png.asset") == fs::path("c/my.asset.png"),
          "only the trailing compiled suffix is dropped");
}

/// Writes an empty file at each of @p files under @p root.
void write_files(const fs::path& root, const std::vector<std::string>& files)
{
    for(const auto& file : files)
    {
        fs::error_code err;
        fs::create_directories((root / file).parent_path(), err);
        std::ofstream(root / file) << "image";
    }
}

/// What a model in @p model_dir finds for @p authored, relative to @p root; "none" for nothing.
auto find_from(const fs::path& root, const fs::path& model_dir, const std::string& authored) -> std::string
{
    texture_search search(model_dir, "warrior.fbx");
    const auto found = search.find(normalize_assimp_path(authored));
    return found ? (model_dir / *found).lexically_normal().lexically_relative(root.lexically_normal()).generic_string() : "none";
}

void test_texture_search()
{
    const fs::path root = fs::resolve_protocol("app:/data");
    const fs::path project = root / "texture_search";
    fs::error_code err;
    fs::remove_all(project, err);
    const fs::path model_dir = project / "Models" / "Hero";
    write_files(project,
                {"Models/Hero/skins/Body_D.PNG",
                 "Models/Hero/skins/red/cloth.png",
                 "Models/Hero/skins/blue/cloth.png",
                 "Models/Hero/deep/er/shared.png",
                 "Models/Hero/shared.tga",
                 "Models/Textures/shared.png",
                 "Models/Textures/metal.png",
                 "Models/Other/lonely.png",
                 "Textures/metal.png",
                 "Textures/walls/brick.dds",
                 "Models/Hero/notes.txt"});
    const auto find = [&](const std::string& authored)
    {
        return find_from(project, model_dir, authored);
    };
    check_eq(find("C:\\Users\\artist\\hero\\body_d.png"), std::string("Models/Hero/skins/Body_D.PNG"),
             "an artist's own path is found by its name, in any letter case, under the model's folder");
    check_eq(find("D:/work/blue/cloth.png"), std::string("Models/Hero/skins/blue/cloth.png"),
             "of two files with the name, the one whose folder the authored path names too wins");
    check_eq(find("shared.png"), std::string("Models/Hero/deep/er/shared.png"), "the authored extension wins over another");
    check_eq(find("metal.png"), std::string("Models/Textures/metal.png"), "the nearest texture folder above wins");
    check_eq(find("brick.png"), std::string("Textures/walls/brick.dds"),
             "a texture folder is searched with its folders, for other image formats too");
    check_eq(find("lonely.png"), std::string("none"), "a folder beside the model that holds no textures by name is not searched");
    check_eq(find("notes.png"), std::string("none"), "a file that is no image is not taken");

    // One search answers for every texture of a model, whichever place holds each.
    texture_search search(model_dir, "warrior.fbx");
    const auto brick = search.find("brick.png");
    const auto metal = search.find("metal.png");
    check(brick && metal && metal->generic_string() == "../Textures/metal.png",
          "a texture found far away does not hide a nearer one looked for after it");

    // A name every model has: only the folders tell whose map it is.
    write_files(project,
                {"Models/Textures/Orc/diffuse.png",
                 "Models/Textures/Warrior/base_color.png",
                 "Models/Textures/normal_0.png",
                 "Models/Hero/textures/maps/roughness.png",
                 "Models/Textures/Orc/orc_diffuse.png"});
    check_eq(find("C:/art/hero/diffuse.png"), std::string("none"), "another model's diffuse map is not taken");
    check_eq(find("C:/art/orc/diffuse.png"), std::string("Models/Textures/Orc/diffuse.png"),
             "it is taken when the authored path names its folder");
    check_eq(find("base_color.png"), std::string("Models/Textures/Warrior/base_color.png"),
             "or when its folder has the model's name");
    check_eq(find("normal_0.png"), std::string("Models/Textures/normal_0.png"),
             "a map right in a texture folder is taken");
    check_eq(find("roughness.png"), std::string("Models/Hero/textures/maps/roughness.png"),
             "texture folders may lie in each other");
    check_eq(find("orc_diffuse.png"), std::string("Models/Textures/Orc/orc_diffuse.png"),
             "a name that says whose map it is counts anywhere");

    // A model that lies directly in the data folder never searches the whole project.
    write_files(root, {"Textures/texture_search_floor.png"});
    check_eq(find_from(root, root, "x/texture_search_floor.png"), std::string("Textures/texture_search_floor.png"),
             "a model in the data folder looks in the texture folders there");
    check_eq(find_from(root, root, "lonely.png"), std::string("none"), "and nowhere else in the project");
    fs::remove(root / "Textures/texture_search_floor.png", err);
    fs::remove(root / "Textures", err);
    fs::remove_all(project, err);

    // Outside every protocol only the model's own folder is searched.
    const fs::path outside = temp_path("unravel_texture_search");
    write_files(outside, {"model/tex/wood.png", "textures/stone.png"});
    check_eq(find_from(outside, outside / "model", "wood.jpg"), std::string("model/tex/wood.png"), "a folder outside the project is searched");
    check_eq(find_from(outside, outside / "model", "stone.png"), std::string("none"), "but none above it");
    fs::remove_all(outside, err);
}

void test_missing_textures(rtti::context& ctx)
{
    const fs::path folder = fs::resolve_protocol("app:/data/missing_textures");
    fs::error_code err;
    fs::remove_all(folder, err);
    // A real image: the import reads a normal map's texels.
    constexpr std::uint32_t side = 4;
    std::vector<std::uint8_t> flat_normals;
    for(std::uint32_t i = 0; i < side * side; ++i)
    {
        flat_normals.insert(flat_normals.end(), {128, 128, 255, 255});
    }
    check(write_rgba_png(folder / "textures/found.png", flat_normals, side, side), "the normal map is written");

    aiScene scene;
    const char* maps[] = {"C:/art/gone.png", "found.png", "C:/art/gone.png", "lost.tga"};
    scene.mNumMaterials = static_cast<unsigned int>(std::size(maps));
    scene.mMaterials = new aiMaterial*[scene.mNumMaterials];
    for(unsigned int i = 0; i < scene.mNumMaterials; ++i)
    {
        scene.mMaterials[i] = new aiMaterial();
        const aiString path(maps[i]);
        scene.mMaterials[i]->AddProperty(&path, AI_MATKEY_TEXTURE(aiTextureType_NORMALS, 0));
    }
    std::vector<unravel::importer::imported_material> materials;
    std::vector<unravel::importer::imported_texture> textures;
    std::vector<std::string> missing{"left from another import"};
    process_materials(ctx.get_cached<asset_manager>(), "model.fbx", folder, &scene, materials, textures, &missing);
    check(missing == std::vector<std::string>{"C:/art/gone.png", "lost.tga"},
          "each texture found nowhere is listed once, as the model names it");
    check(std::any_of(textures.begin(),
                      textures.end(),
                      [](const auto& texture)
                      {
                          return texture.name == "textures/found.png" && texture.is_found_by_name;
                      }),
          "a texture found by its name is among the import's, marked as such");
    fs::remove_all(folder, err);

    const auto compiled = temp_path("unravel_missing_model.fbx.asset");
    check(asset_compiler::read_missing_textures(compiled.string()).empty(), "a model without the list found them all");
    const fs::path list = asset_compiler::get_missing_textures_file(compiled.string());
    std::ofstream(list) << "C:/art/gone.png\nlost.tga\n";
    check(asset_compiler::read_missing_textures(compiled.string()) == missing, "the list beside a compiled model reads back");
    check(asset_compiler::is_editor_only_compiled_file(list) && !asset_compiler::is_editor_only_compiled_file(compiled),
          "a deploy leaves the list out, not the model");
    fs::remove(list, err);
}

void run_mesh_import_heuristics(rtti::context& ctx)
{
    RUN_CASE(test_material_workflows());
    RUN_CASE(test_glossiness_maps());
    RUN_CASE(test_packed_metallic_roughness());
    RUN_CASE(test_material_properties());
    RUN_CASE(test_animation_relevance());
    RUN_CASE(test_meshless_animation());
    RUN_CASE(test_shared_bind_space());
    RUN_CASE(test_malformed_indices_are_dropped());
    RUN_CASE(test_removed_meshes_leave_nodes_empty());
    RUN_CASE(test_import_meshes_setting_is_saved());
    RUN_CASE(test_texture_files());
    RUN_CASE(test_texture_search());
    RUN_CASE(test_missing_textures(ctx));
}

} // namespace

REGISTER_TEST_SUITE("mesh import heuristics", run_mesh_import_heuristics)
