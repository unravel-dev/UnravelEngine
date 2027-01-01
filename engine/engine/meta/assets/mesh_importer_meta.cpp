#include "asset_importer_meta.hpp"

#include <engine/meta/animation/animation.hpp>

#include <engine/meta/core/common/basetypes.hpp>

#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>
#include <serialization/types/map.hpp>

namespace unravel
{

REFLECT(mesh_importer_meta)
{
    entt::meta_factory<mesh_importer_meta>{}
        .type("mesh_importer_meta"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "mesh_importer_meta"},
            entt::attribute{"pretty_name", "Mesh Importer Meta"},
        })
        .func<&mesh_importer_meta::get_meta_type>("get_meta_type"_hs)
        .func<&mesh_importer_meta::get_static_meta_type>("get_static_meta_type"_hs)
        .func<&mesh_importer_meta::as_derived>("as_derived"_hs);

    entt::meta_factory<mesh_importer_meta::model_meta::morph_normals>{}
        .type("morph_normals"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "morph_normals"},
            entt::attribute{"pretty_name", "Morph Normals"},
        })
        .data<mesh_importer_meta::model_meta::morph_normals::import>("import"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "import"},
            entt::attribute{"pretty_name", "Import"},
        })
        .data<mesh_importer_meta::model_meta::morph_normals::calculate>("calculate"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "calculate"},
            entt::attribute{"pretty_name", "Calculate"},
        })
        .data<mesh_importer_meta::model_meta::morph_normals::none>("none"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "none"},
            entt::attribute{"pretty_name", "None"},
        });

    entt::meta_factory<mesh_importer_meta::model_meta::cluster_triangles>{}
        .type("cluster_triangles"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cluster_triangles"},
            entt::attribute{"pretty_name", "Cluster Triangles"},
        })
        .data<mesh_importer_meta::model_meta::cluster_triangles::project_default>("project_default"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "project_default"},
            entt::attribute{"pretty_name", "Project Default"},
        })
        .data<mesh_importer_meta::model_meta::cluster_triangles::triangles_0>("triangles_0"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "triangles_0"},
            entt::attribute{"pretty_name", "0"},
        })
        .data<mesh_importer_meta::model_meta::cluster_triangles::triangles_256>("triangles_256"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "triangles_256"},
            entt::attribute{"pretty_name", "256"},
        })
        .data<mesh_importer_meta::model_meta::cluster_triangles::triangles_512>("triangles_512"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "triangles_512"},
            entt::attribute{"pretty_name", "512"},
        })
        .data<mesh_importer_meta::model_meta::cluster_triangles::triangles_1024>("triangles_1024"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "triangles_1024"},
            entt::attribute{"pretty_name", "1024"},
        })
        .data<mesh_importer_meta::model_meta::cluster_triangles::triangles_2048>("triangles_2048"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "triangles_2048"},
            entt::attribute{"pretty_name", "2048"},
        })
        .data<mesh_importer_meta::model_meta::cluster_triangles::triangles_4096>("triangles_4096"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "triangles_4096"},
            entt::attribute{"pretty_name", "4096"},
        })
        .data<mesh_importer_meta::model_meta::cluster_triangles::triangles_8192>("triangles_8192"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "triangles_8192"},
            entt::attribute{"pretty_name", "8192"},
        })
        .data<mesh_importer_meta::model_meta::cluster_triangles::triangles_16384>("triangles_16384"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "triangles_16384"},
            entt::attribute{"pretty_name", "16384"},
        });

    // The LOD settings only matter while LODs are generated.
    const auto generates_lods = entt::property_predicate<bool>(
        [](const entt::meta_any& object)
        {
            const auto* model = object.try_cast<mesh_importer_meta::model_meta>();
            return model != nullptr && model->generate_lods;
        });

    // Register mesh_importer_meta::model_meta with entt
    entt::meta_factory<mesh_importer_meta::model_meta>{}
        .type("model_meta"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "model_meta"},
            entt::attribute{"pretty_name", "Model Meta"},
        })

        .data<&mesh_importer_meta::model_meta::import_meshes>("import_meshes"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "import_meshes"},
            entt::attribute{"pretty_name", "Import Meshes"},
            entt::attribute{"tooltip",
                            "Imports the meshes of the file.\n"
                            "Turn it off to import only its animation clips and materials."},
        })
        .data<&mesh_importer_meta::model_meta::weld_vertices>("weld_vertices"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "weld_vertices"},
            entt::attribute{"pretty_name", "Weld Vertices"},
            entt::attribute{"tooltip",
                            "Identifies and joins identical vertex data sets within all imported meshes.\n"
                            "After this step is run, each mesh contains unique vertices,\n"
                            "so a vertex may be used by multiple faces. You usually want\n"
                            "to use this post processing step. If your application deals with\n"
                            "indexed geometry, this step is compulsory or you'll just waste rendering\n"
                            "time."},
        })
        .data<&mesh_importer_meta::model_meta::optimize_meshes>("optimize_meshes"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "optimize_meshes"},
            entt::attribute{"pretty_name", "Optimize Meshes"},
            entt::attribute{"tooltip",
                            "A post-processing step to reduce the number of meshes.\n"
                            "This will, in fact, reduce the number of draw calls."},
        })
        .data<&mesh_importer_meta::model_meta::split_large_meshes>("split_large_meshes"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "split_large_meshes"},
            entt::attribute{"pretty_name", "Split Large Meshes"},
        })
        .data<&mesh_importer_meta::model_meta::find_degenerates>("find_degenerates"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "find_degenerates"},
            entt::attribute{"pretty_name", "Find Degenerates"},
        })
        .data<&mesh_importer_meta::model_meta::find_invalid_data>("find_invalid_data"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "find_invalid_data"},
            entt::attribute{"pretty_name", "Find Invalid Data"},
            entt::attribute{
                "tooltip",
                "This step searches all meshes for invalid data, such as zeroed\n"
                "normal vectors or invalid UV coords and removes/fixes them. This is\n"
                "intended to get rid of some common exporter errors."},
        })
        .data<&mesh_importer_meta::model_meta::import_vertex_colors>("import_vertex_colors"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "import_vertex_colors"},
            entt::attribute{"pretty_name", "Import Vertex Colors"},
            entt::attribute{"tooltip",
                            "Import the file's first vertex colour set. Turn it off for a file whose stray colours "
                            "would tint a material that multiplies by them: every vertex is then white."},
        })
        .data<&mesh_importer_meta::model_meta::import_morph_targets>("import_morph_targets"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "import_morph_targets"},
            entt::attribute{"pretty_name", "Import Morph Targets"},
            entt::attribute{"tooltip",
                            "Import the file's morph targets (blend shapes) and the animation curves that move them. "
                            "While a file has them, Optimize Meshes and Split Large Meshes are skipped, as they would "
                            "lose them."},
        })
        .data<&mesh_importer_meta::model_meta::morph_normal_mode>("morph_normal_mode"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "morph_normal_mode"},
            entt::attribute{"pretty_name", "Morph Normals"},
            entt::attribute{"tooltip",
                            "Where a morph target's normals come from. Import takes the file's, and calculates them for "
                            "a target whose file stores none or none that turn. Calculate rebuilds them from the moved "
                            "positions over the mesh's own faces, keeping its hard edges. None keeps the rest shape's "
                            "lighting and costs the least."},
        })
        .data<&mesh_importer_meta::model_meta::morph_threshold>("morph_threshold"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "morph_threshold"},
            entt::attribute{"pretty_name", "Morph Threshold"},
            entt::attribute{"tooltip",
                            "A vertex a morph target moves less than this distance, in the mesh's units, without "
                            "turning its normal, is left out of the target. The default is a hundredth of a "
                            "millimetre in metres."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 0.01f},
            entt::attribute{"step", 0.000001f},
        })
        .data<&mesh_importer_meta::model_meta::generate_lods>("generate_lods"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "generate_lods"},
            entt::attribute{"pretty_name", "Generate LODs"},
            entt::attribute{"tooltip",
                            "Enable automatic Level of Detail (LOD) generation during mesh compilation.\n"
                            "LODs are simplified versions of the mesh with fewer triangles for better\n"
                            "performance at distance. If disabled, only the base mesh will be available."},
        })
        .data<&mesh_importer_meta::model_meta::lod_target_error>("lod_target_error"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "lod_target_error"},
            entt::attribute{"pretty_name", "LOD Target Error"},
            entt::attribute{"tooltip", "Target error for LOD generation (lower = higher quality, higher = more aggressive)."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.001f},
            entt::attribute{"predicate", generates_lods},
        })
        .data<&mesh_importer_meta::model_meta::lod_preserve_area>("lod_preserve_area"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "lod_preserve_area"},
            entt::attribute{"pretty_name", "Preserve Area"},
            entt::attribute{"tooltip",
                            "Lower LODs keep the area of a submesh made of many small separate pieces, such as leaf "
                            "cards and needles. Each level drops part of the pieces and grows the ones that stay, so "
                            "a tree keeps its canopy at a distance instead of thinning out. A Foliage Type turns it "
                            "on for the mesh it draws."},
            entt::attribute{"predicate", generates_lods},
        })
        .data<&mesh_importer_meta::model_meta::min_cluster_triangles>("min_cluster_triangles"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "min_cluster_triangles"},
            entt::attribute{"pretty_name", "Min Cluster Triangles"},
            entt::attribute{"tooltip",
                            "The fewest triangles a submesh needs to be drawn from clusters while the project's Clusters "
                            "setting is on. One with fewer draws its LODs. Lower it for a model made of many small "
                            "submeshes that stands in a scene once or a few times, such as a building: 0 draws all of "
                            "them from clusters. Keep it high for a model with many copies, since each copy drawn from "
                            "clusters takes a draw call of its own, while copies that draw LODs share one. Project "
                            "Default uses the project settings' value."},
        })
        .data<&mesh_importer_meta::model_meta::canopy_normals>("canopy_normals"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "canopy_normals"},
            entt::attribute{"pretty_name", "Canopy Normals"},
            entt::attribute{"tooltip",
                            "How far the normals of leaf cards and needles bend toward the rounded shape of the canopy "
                            "they fill, so a crown lights as one mass with a lit and a shaded side instead of as many "
                            "flat cards. The trunk and branches keep theirs, and a plant without separate leaf cards, "
                            "such as a shrub modelled as one mass, bends whole. At 1 every card takes the canopy's "
                            "normal where it lies, and at 0 the file's normals stay. Made for two-sided leaves. A mesh "
                            "with bones or morph targets keeps its normals."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
        });

    // Register mesh_importer_meta::sdf_meta with entt
    entt::meta_factory<mesh_importer_meta::sdf_meta>{}
        .type("sdf_meta"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "sdf_meta"},
            entt::attribute{"pretty_name", "Distance Field"},
        })
        .data<&mesh_importer_meta::sdf_meta::generate_sdf>("generate_sdf"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "generate_sdf"},
            entt::attribute{"pretty_name", "Generate Distance Field"},
            entt::attribute{"tooltip",
                            "Bake a signed distance field for this mesh at compile time.\n"
                            "The surface cache GI tracer needs it to see this mesh. Without one the\n"
                            "mesh neither occludes nor bounces indirect light."},
        })
        .data<&mesh_importer_meta::sdf_meta::target_voxel_size>("target_voxel_size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "target_voxel_size"},
            entt::attribute{"pretty_name", "Voxel Size"},
            entt::attribute{"tooltip",
                            "Edge length of one voxel, in local units. 0 = Auto (derive it from\n"
                            "Resolution, which is what every existing asset does).\n"
                            "\n"
                            "The setting worth reaching for, because everything else follows from it:\n"
                            "  detail  - the field resolves features about this size and cannot\n"
                            "            represent thinner geometry at all.\n"
                            "  range   - it can report a distance out to 4x this, and saturates\n"
                            "            past that, so finer is NOT simply better.\n"
                            "  cost    - a surface is 2D, so halving this costs about 4x, not 8x.\n"
                            "\n"
                            "Set it to the smallest feature you need this mesh to occlude with:\n"
                            "0.05 resolves 5 cm detail and reports distance out to 20 cm.\n"
                            "The limits below only ever coarsen, so a request can be refused but\n"
                            "never exceeded - the compile log says when one was."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.01f},
        })
        .data<&mesh_importer_meta::sdf_meta::resolution>("resolution"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "resolution"},
            entt::attribute{"pretty_name", "Resolution (Auto only)"},
            entt::attribute{"group", "Advanced"},
            entt::attribute{"tooltip",
                            "Used only when Voxel Size is 0 (Auto): target voxel count along the\n"
                            "longest BOUNDS axis.\n"
                            "A poor description of quality, because it is relative to the mesh rather\n"
                            "than to the world - a 10 m wall and a 1 m prop at 64 differ seventeenfold\n"
                            "in the size they actually resolve. Prefer setting Voxel Size."},
            entt::attribute{"min", 8},
            entt::attribute{"max", 256},
        })
        .data<&mesh_importer_meta::sdf_meta::min_voxel_size>("min_voxel_size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "min_voxel_size"},
            entt::attribute{"pretty_name", "Min Voxel Size"},
            entt::attribute{"group", "Advanced"},
            entt::attribute{"tooltip", "Lower clamp on the voxel size, in local units."},
            entt::attribute{"min", 0.001f},
            entt::attribute{"step", 0.001f},
        })
        .data<&mesh_importer_meta::sdf_meta::max_voxel_size>("max_voxel_size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "max_voxel_size"},
            entt::attribute{"pretty_name", "Max Voxel Size"},
            entt::attribute{"group", "Advanced"},
            entt::attribute{"tooltip", "Upper clamp on the voxel size, in local units."},
            entt::attribute{"min", 0.001f},
            entt::attribute{"step", 0.01f},
        })
        .data<&mesh_importer_meta::sdf_meta::max_total_voxels>("max_total_voxels"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "max_total_voxels"},
            entt::attribute{"group", "Advanced"},
            entt::attribute{"pretty_name", "Max Total Voxels"},
            entt::attribute{"tooltip",
                            "Ceiling on total grid voxels in ONE field, empty space included.\n"
                            "The dominant control on both bake time and atlas footprint: each\n"
                            "scales with voxel count, and voxel count is cubic in resolution, so\n"
                            "a per-axis limit alone still permits millions of voxels in a single\n"
                            "field. For a compact mesh it is usually this, not Resolution, that\n"
                            "settles the size.\n"
                            "Enforced by coarsening the voxel, so a field always covers its whole mesh.\n"
                            "Lower this on models split into very many submeshes."},
            entt::attribute{"min", 4096.0f},
            entt::attribute{"step", 4096.0f},
        })
        .data<&mesh_importer_meta::sdf_meta::lod_index>("lod_index"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "lod_index"},
            entt::attribute{"group", "Advanced"},
            entt::attribute{"pretty_name", "Bake From LOD"},
            entt::attribute{"tooltip",
                            "LOD the distance field is baked from. 0 is full detail.\n"
                            "A closest-point query costs roughly the SQUARE ROOT of the triangle\n"
                            "count, so simplified geometry is a real saving: 16x the triangles was\n"
                            "measured at 3.8x the bake time. The field is coarse enough that the\n"
                            "lost detail is usually below its own voxel size.\n"
                            "Raise this on dense models. Levels that were not generated fall back to 0.\n"
                            "Watch for a mesh becoming non-closed at higher levels: an open mesh bakes\n"
                            "as an unsigned shell, which loses interior solidity."},
            entt::attribute{"min", 0},
            entt::attribute{"max", 5},
        })
        .data<&mesh_importer_meta::sdf_meta::two_sided>("two_sided"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "two_sided"},
            entt::attribute{"pretty_name", "Two Sided"},
            entt::attribute{"tooltip",
                            "Bake an unsigned shell instead of a signed field.\n"
                            "Required for foliage cards and any other mesh that is not a closed\n"
                            "surface: inside/outside is undefined there, and a signed bake produces\n"
                            "randomly signed voxels that make the mesh flicker between solid and open."},
        })
        .data<&mesh_importer_meta::sdf_meta::max_component_spread>("max_component_spread"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "max_component_spread"},
            entt::attribute{"pretty_name", "Max Scatter"},
            entt::attribute{"group", "Advanced"},
            entt::attribute{"tooltip",
                            "Refuse a submesh whose bounds span more than this many times its\n"
                            "largest connected piece. 0 disables the check.\n"
                            "\n"
                            "A submesh grouped by MATERIAL rather than by location is scattered\n"
                            "across the whole model, so its field gets a voxel sized to the GAPS\n"
                            "between its parts and cannot resolve the parts at all. What it bakes\n"
                            "instead is a phantom the size of the spread, which occludes and steals\n"
                            "GI over a whole neighbourhood - and costs a full field of atlas doing it.\n"
                            "\n"
                            "The compile log prints 'spread NNNx' for every offending submesh: set\n"
                            "this below the values you see there. Refusing costs only the parts'\n"
                            "own contribution, which the voxel was too coarse to represent anyway."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 1.0f},
        })
        .data<&mesh_importer_meta::sdf_meta::two_sided_thickness>("two_sided_thickness"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "two_sided_thickness"},
            entt::attribute{"pretty_name", "Two Sided Thickness"},
            entt::attribute{"tooltip", "Local-space half thickness given to the shell when Two Sided is set."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.005f},
        });

    // Register mesh_importer_meta::cards_meta with entt
    entt::meta_factory<mesh_importer_meta::cards_meta>{}
        .type("cards_meta"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cards_meta"},
            entt::attribute{"pretty_name", "Surface Cache Cards"},
        })
        .data<&mesh_importer_meta::cards_meta::generate_cards>("generate_cards"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "generate_cards"},
            entt::attribute{"pretty_name", "Generate Cards"},
            entt::attribute{"tooltip",
                            "Build the surface cache cards at compile time, next to the distance field.\n"
                            "Cards are the oriented boxes the surface cache captures each submesh through: the\n"
                            "GI lights its distance field from them. Off: the mesh still occludes indirect\n"
                            "light, but reads unlit wherever a ray hits it."},
        })
        .data<&mesh_importer_meta::cards_meta::max_cards>("max_cards"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "max_cards"},
            entt::attribute{"pretty_name", "Max Cards"},
            entt::attribute{"tooltip",
                            "The most cards one submesh gets. More cards cover concave and layered shapes better,\n"
                            "and cost more to capture and to light each frame."},
            entt::attribute{"min", 1},
            entt::attribute{"max", 32},
        })
        .data<&mesh_importer_meta::cards_meta::lod_index>("lod_index"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "lod_index"},
            entt::attribute{"pretty_name", "Build From LOD"},
            entt::attribute{"tooltip",
                            "LOD the cards are built from. 0 is full detail. A card is a box fitted to the\n"
                            "surface, so LOD 1 usually gives the same cards from far fewer triangles, and the\n"
                            "build traces fewer of them. Levels that were not generated fall back to the\n"
                            "coarsest one available."},
            entt::attribute{"min", 0},
            entt::attribute{"max", 5},
        });

    // Register mesh_importer_meta::rig_meta with entt
    entt::meta_factory<mesh_importer_meta::rig_meta>{}
        .type("rig_meta"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "rig_meta"},
            entt::attribute{"pretty_name", "Rig Meta"},
        })
        .data<&mesh_importer_meta::rig_meta::humanoid_overrides>("humanoid_overrides"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "humanoid_overrides"},
            entt::attribute{"pretty_name", "Humanoid Overrides"},
            entt::attribute{"element_label", "Role"},
            entt::attribute{"tooltip", "Humanoid roles set by hand (role + bone name, where an empty name takes the role away) where the ones found from the skeleton's shape are wrong. They hold for this model and for every clip of the file."},
        });

    // Register mesh_importer_meta::animations_meta with entt
    entt::meta_factory<mesh_importer_meta::animations_meta>{}
        .type("animations_meta"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "animations_meta"},
            entt::attribute{"pretty_name", "Animations Meta"},
        })
        .data<&mesh_importer_meta::animations_meta::import_animations>("import_animations"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "import_animations"},
            entt::attribute{"pretty_name", "Import Animations"},
        });

    // Register mesh_importer_meta::materials_meta with entt
    entt::meta_factory<mesh_importer_meta::materials_meta>{}
        .type("materials_meta"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "materials_meta"},
            entt::attribute{"pretty_name", "Materials Meta"},
        })
        .data<&mesh_importer_meta::materials_meta::import_materials>("import_materials"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "import_materials"},
            entt::attribute{"pretty_name", "Import Materials"},
        })
        .data<&mesh_importer_meta::materials_meta::remove_redundant_materials>("remove_redundant_materials"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "remove_redundant_materials"},
            entt::attribute{"pretty_name", "Remove Redundant Materials"},
        });

    // Register mesh_importer_meta with entt
    entt::meta_factory<mesh_importer_meta>{}
        .type("mesh_importer_meta"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "mesh_importer_meta"},
            entt::attribute{"pretty_name", "Mesh Importer Meta"},
        })
        .data<&mesh_importer_meta::model>("model"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "model"},
            entt::attribute{"pretty_name", "Model"},
        })
        .data<&mesh_importer_meta::sdf>("sdf"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "sdf"},
            entt::attribute{"pretty_name", "Sdf"},
        })
        .data<&mesh_importer_meta::cards>("cards"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cards"},
            entt::attribute{"pretty_name", "Cards"},
        })
        .data<&mesh_importer_meta::rig>("rig"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "rig"},
            entt::attribute{"pretty_name", "Rig"},
        })
        .data<&mesh_importer_meta::animations>("animations"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "animations"},
            entt::attribute{"pretty_name", "Animations"},
        })
        .data<&mesh_importer_meta::materials>("materials"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "materials"},
            entt::attribute{"pretty_name", "Materials"},
        });
}

SAVE(mesh_importer_meta::model_meta)
{
    try_save(ar, ser20::make_nvp("weld_vertices", obj.weld_vertices));
    try_save(ar, ser20::make_nvp("optimize_meshes", obj.optimize_meshes));
    try_save(ar, ser20::make_nvp("split_large_meshes", obj.split_large_meshes));
    try_save(ar, ser20::make_nvp("find_degenerates", obj.find_degenerates));
    try_save(ar, ser20::make_nvp("find_invalid_data", obj.find_invalid_data));
    try_save(ar, ser20::make_nvp("import_vertex_colors", obj.import_vertex_colors));
    try_save(ar, ser20::make_nvp("import_morph_targets", obj.import_morph_targets));
    try_save(ar, ser20::make_nvp("morph_normal_mode", obj.morph_normal_mode));
    try_save(ar, ser20::make_nvp("morph_threshold", obj.morph_threshold));
    try_save(ar, ser20::make_nvp("generate_lods", obj.generate_lods));
    try_save(ar, ser20::make_nvp("lod_target_error", obj.lod_target_error));
    try_save(ar, ser20::make_nvp("lod_preserve_area", obj.lod_preserve_area));
    try_save(ar, ser20::make_nvp("min_cluster_triangles", obj.min_cluster_triangles));
    try_save(ar, ser20::make_nvp("canopy_normals", obj.canopy_normals));
    try_save(ar, ser20::make_nvp("import_meshes", obj.import_meshes));
}
SAVE_INSTANTIATE(mesh_importer_meta::model_meta, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(mesh_importer_meta::model_meta, ser20::oarchive_binary_t);

LOAD(mesh_importer_meta::model_meta)
{
    try_load(ar, ser20::make_nvp("weld_vertices", obj.weld_vertices));
    try_load(ar, ser20::make_nvp("optimize_meshes", obj.optimize_meshes));
    try_load(ar, ser20::make_nvp("split_large_meshes", obj.split_large_meshes));
    try_load(ar, ser20::make_nvp("find_degenerates", obj.find_degenerates));
    try_load(ar, ser20::make_nvp("find_invalid_data", obj.find_invalid_data));
    try_load(ar, ser20::make_nvp("import_vertex_colors", obj.import_vertex_colors));
    try_load(ar, ser20::make_nvp("import_morph_targets", obj.import_morph_targets));
    try_load(ar, ser20::make_nvp("morph_normal_mode", obj.morph_normal_mode));
    try_load(ar, ser20::make_nvp("morph_threshold", obj.morph_threshold));
    try_load(ar, ser20::make_nvp("generate_lods", obj.generate_lods));
    try_load(ar, ser20::make_nvp("lod_target_error", obj.lod_target_error));
    try_load(ar, ser20::make_nvp("lod_preserve_area", obj.lod_preserve_area));
    try_load(ar, ser20::make_nvp("min_cluster_triangles", obj.min_cluster_triangles));
    try_load(ar, ser20::make_nvp("canopy_normals", obj.canopy_normals));
    try_load(ar, ser20::make_nvp("import_meshes", obj.import_meshes));
}
LOAD_INSTANTIATE(mesh_importer_meta::model_meta, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(mesh_importer_meta::model_meta, ser20::iarchive_binary_t);

SAVE(mesh_importer_meta::sdf_meta)
{
    try_save(ar, ser20::make_nvp("generate_sdf", obj.generate_sdf));
    try_save(ar, ser20::make_nvp("target_voxel_size", obj.target_voxel_size));
    try_save(ar, ser20::make_nvp("resolution", obj.resolution));
    try_save(ar, ser20::make_nvp("min_voxel_size", obj.min_voxel_size));
    try_save(ar, ser20::make_nvp("max_voxel_size", obj.max_voxel_size));
    try_save(ar, ser20::make_nvp("max_total_voxels", obj.max_total_voxels));
    try_save(ar, ser20::make_nvp("lod_index", obj.lod_index));
    try_save(ar, ser20::make_nvp("two_sided", obj.two_sided));
    try_save(ar, ser20::make_nvp("two_sided_thickness", obj.two_sided_thickness));
    try_save(ar, ser20::make_nvp("max_component_spread", obj.max_component_spread));
}
SAVE_INSTANTIATE(mesh_importer_meta::sdf_meta, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(mesh_importer_meta::sdf_meta, ser20::oarchive_binary_t);

LOAD(mesh_importer_meta::sdf_meta)
{
    try_load(ar, ser20::make_nvp("generate_sdf", obj.generate_sdf));
    try_load(ar, ser20::make_nvp("target_voxel_size", obj.target_voxel_size));
    try_load(ar, ser20::make_nvp("resolution", obj.resolution));
    try_load(ar, ser20::make_nvp("min_voxel_size", obj.min_voxel_size));
    try_load(ar, ser20::make_nvp("max_voxel_size", obj.max_voxel_size));
    try_load(ar, ser20::make_nvp("max_total_voxels", obj.max_total_voxels));
    try_load(ar, ser20::make_nvp("lod_index", obj.lod_index));
    try_load(ar, ser20::make_nvp("two_sided", obj.two_sided));
    try_load(ar, ser20::make_nvp("two_sided_thickness", obj.two_sided_thickness));
    try_load(ar, ser20::make_nvp("max_component_spread", obj.max_component_spread));
}
LOAD_INSTANTIATE(mesh_importer_meta::sdf_meta, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(mesh_importer_meta::sdf_meta, ser20::iarchive_binary_t);

SAVE(mesh_importer_meta::cards_meta)
{
    try_save(ar, ser20::make_nvp("generate_cards", obj.generate_cards));
    try_save(ar, ser20::make_nvp("max_cards", obj.max_cards));
    try_save(ar, ser20::make_nvp("lod_index", obj.lod_index));
}
SAVE_INSTANTIATE(mesh_importer_meta::cards_meta, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(mesh_importer_meta::cards_meta, ser20::oarchive_binary_t);

LOAD(mesh_importer_meta::cards_meta)
{
    try_load(ar, ser20::make_nvp("generate_cards", obj.generate_cards));
    try_load(ar, ser20::make_nvp("max_cards", obj.max_cards));
    try_load(ar, ser20::make_nvp("lod_index", obj.lod_index));
}
LOAD_INSTANTIATE(mesh_importer_meta::cards_meta, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(mesh_importer_meta::cards_meta, ser20::iarchive_binary_t);

SAVE(mesh_importer_meta::rig_meta)
{
    try_save(ar, ser20::make_nvp("humanoid_overrides", obj.humanoid_overrides));
}
SAVE_INSTANTIATE(mesh_importer_meta::rig_meta, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(mesh_importer_meta::rig_meta, ser20::oarchive_binary_t);

LOAD(mesh_importer_meta::rig_meta)
{
    try_load(ar, ser20::make_nvp("humanoid_overrides", obj.humanoid_overrides));
}
LOAD_INSTANTIATE(mesh_importer_meta::rig_meta, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(mesh_importer_meta::rig_meta, ser20::iarchive_binary_t);

SAVE(mesh_importer_meta::animations_meta)
{
    try_save(ar, ser20::make_nvp("import_animations", obj.import_animations));
}
SAVE_INSTANTIATE(mesh_importer_meta::animations_meta, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(mesh_importer_meta::animations_meta, ser20::oarchive_binary_t);

LOAD(mesh_importer_meta::animations_meta)
{
    try_load(ar, ser20::make_nvp("import_animations", obj.import_animations));
}
LOAD_INSTANTIATE(mesh_importer_meta::animations_meta, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(mesh_importer_meta::animations_meta, ser20::iarchive_binary_t);

SAVE(mesh_importer_meta::materials_meta)
{
    try_save(ar, ser20::make_nvp("import_materials", obj.import_materials));
    try_save(ar, ser20::make_nvp("remove_redundant_materials", obj.remove_redundant_materials));
}
SAVE_INSTANTIATE(mesh_importer_meta::materials_meta, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(mesh_importer_meta::materials_meta, ser20::oarchive_binary_t);

LOAD(mesh_importer_meta::materials_meta)
{
    try_load(ar, ser20::make_nvp("import_materials", obj.import_materials));
    try_load(ar, ser20::make_nvp("remove_redundant_materials", obj.remove_redundant_materials));
}
LOAD_INSTANTIATE(mesh_importer_meta::materials_meta, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(mesh_importer_meta::materials_meta, ser20::iarchive_binary_t);

SAVE(mesh_importer_meta)
{
    try_save(ar, ser20::make_nvp("base_type", ser20::base_class<asset_importer_meta>(&obj)));
    try_save(ar, ser20::make_nvp("model", obj.model));
    try_save(ar, ser20::make_nvp("sdf", obj.sdf));
    try_save(ar, ser20::make_nvp("cards", obj.cards));
    try_save(ar, ser20::make_nvp("rig", obj.rig));
    try_save(ar, ser20::make_nvp("animations", obj.animations));
    try_save(ar, ser20::make_nvp("materials", obj.materials));
}
SAVE_INSTANTIATE(mesh_importer_meta, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(mesh_importer_meta, ser20::oarchive_binary_t);

LOAD(mesh_importer_meta)
{
    try_load(ar, ser20::make_nvp("base_type", ser20::base_class<asset_importer_meta>(&obj)));
    try_load(ar, ser20::make_nvp("model", obj.model));
    try_load(ar, ser20::make_nvp("sdf", obj.sdf));
    try_load(ar, ser20::make_nvp("cards", obj.cards));
    try_load(ar, ser20::make_nvp("rig", obj.rig));
    try_load(ar, ser20::make_nvp("animations", obj.animations));
    try_load(ar, ser20::make_nvp("materials", obj.materials));
}
LOAD_INSTANTIATE(mesh_importer_meta, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(mesh_importer_meta, ser20::iarchive_binary_t);

} // namespace unravel
