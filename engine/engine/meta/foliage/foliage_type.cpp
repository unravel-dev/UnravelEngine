#include "foliage_type.hpp"

#include <engine/meta/assets/asset_handle.hpp>
#include <engine/meta/core/common/basetypes.hpp>
#include <engine/meta/core/compiled_file.hpp>
#include <engine/meta/core/math/transform.hpp>
#include <engine/meta/core/math/vector.hpp>
#include <engine/rendering/material.h>
#include <engine/rendering/material_graph/material_graph.h>
#include <engine/rendering/mesh.h>
#include <graphics/texture.h>

#include <filesystem/file_istream.h>
#include <serialization/associative_archive.h>
#include <serialization/binary_archive.h>
#include <serialization/types/packed.hpp>
#include <serialization/types/vector.hpp>

#include <fstream>

namespace unravel
{

REFLECT(foliage_collision)
{
    entt::meta_factory<foliage_collision>{}
        .type("foliage_collision"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "foliage_collision"},
            entt::attribute{"pretty_name", "Collision"},
        })
        .data<foliage_collision::automatic>("automatic"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "automatic"},
            entt::attribute{"pretty_name", "Auto"},
            entt::attribute{"tooltip", "The plants collide as the plant suits. A plant, which leans in the wind, has leaf cards or draws a material with the Foliage shading model, collides by its trunk from 3 m tall, so trees do and grass and shrubs do not, and so does anything that tall standing on a narrow trunk. Anything else, such as a rock, a stump or a log, collides by its convex hull from 0.25 m tall."},
        })
        .data<foliage_collision::none>("none"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "none"},
            entt::attribute{"pretty_name", "None"},
            entt::attribute{"tooltip", "Bodies and characters pass through the plants. Use it for grass, flowers and small shrubs."},
        })
        .data<foliage_collision::trunk>("trunk"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "trunk"},
            entt::attribute{"pretty_name", "Trunk"},
            entt::attribute{"tooltip", "The plants' trunks collide: a capsule where the mesh's trunk stands, up to half the plant's height, or to where its canopy starts if that is higher. Use it for trees."},
        })
        .data<foliage_collision::convex>("convex"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "convex"},
            entt::attribute{"pretty_name", "Convex"},
            entt::attribute{"tooltip", "The plants collide by the convex hull of their mesh. Use it for rocks, stumps and logs."},
        });
}

REFLECT(foliage_interaction_mode)
{
    entt::meta_factory<foliage_interaction_mode>{}
        .type("foliage_interaction_mode"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "foliage_interaction_mode"},
            entt::attribute{"pretty_name", "Interaction"},
        })
        .data<foliage_interaction_mode::automatic>("automatic"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "automatic"},
            entt::attribute{"pretty_name", "Auto"},
            entt::attribute{"tooltip", "Plants that lean in the wind lay over in full up to 1 m tall, less up to 3 m, and trees and rocks not at all."},
        })
        .data<foliage_interaction_mode::custom>("custom"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "custom"},
            entt::attribute{"pretty_name", "Custom"},
            entt::attribute{"tooltip", "The plants lay over as far as Interaction Amount says."},
        });
}

REFLECT(foliage_type)
{
    // The impostor rows only matter while the type draws one.
    const auto uses_impostor = entt::property_predicate<bool>(
        [](const entt::meta_any& object)
        {
            const auto* type = object.try_cast<foliage_type>();
            return type != nullptr && type->use_impostor;
        });
    // Thinning and Base Shade are for plants that draw no impostor (ground cover); Thinned To and Ground Blend only
    // matter while the type thins.
    const auto draws_no_impostor = entt::property_predicate<bool>(
        [](const entt::meta_any& object)
        {
            const auto* type = object.try_cast<foliage_type>();
            return type != nullptr && !type->use_impostor;
        });
    const auto thins = entt::property_predicate<bool>(
        [](const entt::meta_any& object)
        {
            const auto* type = object.try_cast<foliage_type>();
            return type != nullptr && !type->use_impostor && type->thinning_screen_size > 0.0f;
        });
    const auto sets_interaction = entt::property_predicate<bool>(
        [](const entt::meta_any& object)
        {
            const auto* type = object.try_cast<foliage_type>();
            return type != nullptr && type->interaction_mode == foliage_interaction_mode::custom;
        });
    // The bake writes the atlas rows; nobody types them.
    const auto is_baked = entt::property_predicate<bool>(
        [](const entt::meta_any& /*object*/)
        {
            return true;
        });

    entt::meta_factory<foliage_type>{}
        .type("foliage_type"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "foliage_type"},
            entt::attribute{"pretty_name", "Foliage Type"},
        })
        .data<&foliage_type::mesh_asset>("mesh"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "mesh"},
            entt::attribute{"pretty_name", "Mesh"},
            entt::attribute{"tooltip", "The mesh every plant of this type draws, with the levels of detail its import made."},
        })
        .data<&foliage_type::materials>("materials"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "materials"},
            entt::attribute{"pretty_name", "Materials"},
            entt::attribute{"tooltip", "One material per material slot of the mesh. A slot left empty draws the mesh's imported material."},
            entt::attribute{"element_label", "Slot"},
            entt::attribute{"material_domain", get_material_domain_key(material_domain::surface)},
        })
        .data<&foliage_type::lod_screen_sizes>("lod_screen_sizes"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "lod_screen_sizes"},
            entt::attribute{"pretty_name", "LOD Screen Sizes"},
            entt::attribute{"tooltip", "The share of the view's height at which each level of detail takes over from the one before, level 0 first. Empty takes the default sizes: 1.0, 0.3, then half of the one before, or larger ones where a level looks the same as full detail sooner."},
            entt::attribute{"element_label", "LOD"},
        })
        .data<&foliage_type::cull_screen_size>("cull_screen_size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "cull_screen_size"},
            entt::attribute{"pretty_name", "Cull Screen Size"},
            entt::attribute{"tooltip", "Below this share of the view's height a plant is not drawn and casts no shadow. It fades out just above it."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.001f},
        })
        .data<&foliage_type::fade_width>("fade_width"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "fade_width"},
            entt::attribute{"pretty_name", "Fade Width"},
            entt::attribute{"tooltip", "The share of a level's screen size over which it dithers into the next level, and of the Cull Screen Size over which a plant dithers out, so no change pops. 0 switches at once."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
        })
        .data<&foliage_type::max_distance>("max_distance"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "max_distance"},
            entt::attribute{"pretty_name", "Max Distance"},
            entt::attribute{"tooltip", "Metres from the camera past which a plant is not drawn, whatever its size on screen. 0 sets no limit."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 1.0f},
        })
        .data<&foliage_type::thinning_screen_size>("thinning_screen_size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "thinning_screen_size"},
            entt::attribute{"pretty_name", "Thinning Screen Size"},
            entt::attribute{"tooltip", "Below this share of the view's height the plants thin out on their way to the Cull Screen Size, and the ones left grow wider so the ground stays as covered: ground cover reaches further for the same cost. 0, or a size not above the Cull Screen Size, thins none, and so does a type that draws an impostor."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.001f},
            entt::attribute{"predicate", draws_no_impostor},
        })
        .data<&foliage_type::thinning_keep>("thinning_keep"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "thinning_keep"},
            entt::attribute{"pretty_name", "Thinned To"},
            entt::attribute{"tooltip", "The share of the plants left at the Cull Screen Size when they thin out. The ones left grow as wide as one over its square root: a quarter left are twice as wide."},
            entt::attribute{"min", FOLIAGE_MIN_THINNING_KEEP},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"predicate", thins},
        })
        .data<&foliage_type::ground_blend>("ground_blend"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "ground_blend"},
            entt::attribute{"pretty_name", "Ground Blend"},
            entt::attribute{"tooltip", "How much of the colour, normal and roughness of the ground under it a plant takes on while it thins out, this much at the Cull Screen Size, so the last plants match the terrain beyond them and the edge of the ground cover does not show. The ground is the scene's terrains as they draw from above."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"predicate", thins},
        })
        .data<&foliage_type::base_shade>("base_shade"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "base_shade"},
            entt::attribute{"pretty_name", "Base Shade"},
            entt::attribute{"tooltip", "How dark a plant is at its base, where the plants around it shade it. The light reaching it falls off from its top down as through an even canopy, and at its lowest point this share of it is lost. Its colour darkens so under every light, without a shadow pass, which suits grass that casts no shadow. Its highlights keep their strength. 0 leaves the plant as its material makes it."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", FOLIAGE_MAX_BASE_SHADE},
            entt::attribute{"step", 0.01f},
            entt::attribute{"predicate", draws_no_impostor},
        })
        .data<&foliage_type::canopy_occlusion>("canopy_occlusion"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "canopy_occlusion"},
            entt::attribute{"pretty_name", "Canopy Occlusion"},
            entt::attribute{"tooltip", "How much of the light from the sky and the surroundings the middle of the canopy loses, so the inner leaves of a crown and the branches among them are darker than the outer ones, up close and as an impostor. That light falls off from the canopy's surface inward as through an even canopy. The canopy is the rounded shape the mesh's leaf cards fill, or the whole mesh for a plant without separate leaf cards. It is the leaves' ambient occlusion, so their highlights and the sunlight they scatter dim with it too, while the sunlight falling on them is left to the shadows. 0 leaves the plant as its material makes it."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", FOLIAGE_MAX_CANOPY_OCCLUSION},
            entt::attribute{"step", 0.01f},
        })
        .data<&foliage_type::casts_shadows>("casts_shadows"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "casts_shadows"},
            entt::attribute{"pretty_name", "Casts Shadows"},
            entt::attribute{"tooltip", "Plants of this type cast shadows."},
        })
        .data<&foliage_type::shadow_distance>("shadow_distance"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "shadow_distance"},
            entt::attribute{"pretty_name", "Shadow Distance"},
            entt::attribute{"tooltip", "Metres from the camera within which a plant casts its shadow. 0 casts it as far as the plant is drawn."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 1.0f},
        })
        .data<&foliage_type::scale_range>("scale_range"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "scale_range"},
            entt::attribute{"pretty_name", "Scale Range"},
            entt::attribute{"tooltip", "The smallest and the largest scale a brush gives a new plant."},
            entt::attribute{"min", 0.01f},
            entt::attribute{"step", 0.01f},
        })
        .data<&foliage_type::random_yaw>("random_yaw"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "random_yaw"},
            entt::attribute{"pretty_name", "Random Yaw"},
            entt::attribute{"tooltip", "A brush turns each new plant to a random direction about its up axis."},
        })
        .data<&foliage_type::align_to_normal>("align_to_normal"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "align_to_normal"},
            entt::attribute{"pretty_name", "Align To Normal"},
            entt::attribute{"tooltip", "How far a new plant leans from straight up toward the ground's slope: 0 stands upright, 1 stands square to the ground."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
        })
        .data<&foliage_type::sink>("sink"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "sink"},
            entt::attribute{"pretty_name", "Sink"},
            entt::attribute{"tooltip", "Metres a new plant at a scale of 1 is set into the ground along its up axis: a plant twice as large sinks twice as far."},
            entt::attribute{"step", 0.01f},
        })
        .data<&foliage_type::base_radius>("base_radius"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "base_radius"},
            entt::attribute{"pretty_name", "Base Radius"},
            entt::attribute{"tooltip", "The radius of the plant's base in metres at a scale of 1: about half a rock's width, or a trunk's radius. On a slope a new plant sinks further, as far as the ground falls across its base, so its downhill side meets the ground, and it is not placed where the ground under its base is too uneven, such as a sharp ridge. At 0 it sinks by Sink alone."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.01f},
        })
        .data<&foliage_type::min_spacing>("min_spacing"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "min_spacing"},
            entt::attribute{"pretty_name", "Min Spacing"},
            entt::attribute{"tooltip", "The least distance in metres a brush keeps between two plants of this type. A brush Density above 1 packs them closer, by its square root, so they fit."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.1f},
        })
        .data<&foliage_type::density>("density"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "density"},
            entt::attribute{"pretty_name", "Density"},
            entt::attribute{"tooltip", "The plants a brush places on 100 square metres at a brush Density of 1."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"step", 0.1f},
        })
        .data<&foliage_type::max_slope>("max_slope"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "max_slope"},
            entt::attribute{"pretty_name", "Max Slope"},
            entt::attribute{"tooltip", "A brush places no plant on ground steeper than this many degrees."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 90.0f},
            entt::attribute{"step", 1.0f},
        })
        .data<&foliage_type::wind_bend>("wind_bend"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "wind_bend"},
            entt::attribute{"pretty_name", "Wind Bend"},
            entt::attribute{"tooltip", "How far the plant leans in the scene's Wind: grass about 1, shrubs 0.5, trees 0.2. 0 stands it still."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 2.0f},
            entt::attribute{"step", 0.01f},
        })
        .data<&foliage_type::wind_stiffness>("wind_stiffness"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "wind_stiffness"},
            entt::attribute{"pretty_name", "Wind Stiffness"},
            entt::attribute{"tooltip", "The share of the plant's height, from its base up, that does not lean in the wind or away from bodies: 0 bends it from the ground as grass, about 0.4 keeps a tree's trunk upright. Its branches still sway there with Branch Sway, and its leaves still flutter."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 0.95f},
            entt::attribute{"step", 0.01f},
        })
        .data<&foliage_type::wind_flutter>("wind_flutter"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "wind_flutter"},
            entt::attribute{"pretty_name", "Wind Flutter"},
            entt::attribute{"tooltip", "How much the plant's blades and leaves flutter in the wind, with the Wind's Turbulence."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
        })
        .data<&foliage_type::wind_branch>("wind_branch"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "wind_branch"},
            entt::attribute{"pretty_name", "Branch Sway"},
            entt::attribute{"tooltip", "How far the plant's branches and leaf clusters sway on their own in the wind, the more the farther they hang out from the trunk, those around the plant in turn."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
        })
        .data<&foliage_type::interaction_mode>("interaction_mode"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "interaction_mode"},
            entt::attribute{"pretty_name", "Interaction"},
            entt::attribute{"tooltip", "How far the plants lay over away from the characters and bodies that walk or roll through them while the game runs. Auto works it out from the plant: one that leans in the wind lays over in full up to 1 m tall, less up to 3 m, and trees and rocks not at all. Custom takes Interaction Amount. The plants stand up again over the project's Interaction Recovery, and a Foliage component with Bodies Bend Plants off lays none of its plants over."},
        })
        .data<&foliage_type::interaction_amount>("interaction_amount"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "interaction_amount"},
            entt::attribute{"pretty_name", "Interaction Amount"},
            entt::attribute{"tooltip", "How far the plants lay over: grass, ferns and low shrubs about 1, taller shrubs less, trees 0."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.01f},
            entt::attribute{"predicate", sets_interaction},
        })
        .data<&foliage_type::wind_distance>("wind_distance"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "wind_distance"},
            entt::attribute{"pretty_name", "Wind Distance"},
            entt::attribute{"tooltip", "Metres from the camera past which the plant stands still, fading out over the last fifth. Still far plants cost no motion draw and keep their shadows cached. 0 sways it as far as it is drawn."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 5000.0f},
            entt::attribute{"step", 1.0f},
        })
        .data<&foliage_type::use_impostor>("use_impostor"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "use_impostor"},
            entt::attribute{"pretty_name", "Impostor"},
            entt::attribute{"tooltip", "Far away a plant draws as an impostor: one quad showing the mesh baked from many directions, which costs a fraction of the coarsest LOD and dithers in from it. It is baked when the type is saved. A type that draws an impostor does not thin out and takes no Base Shade, because its impostor is baked from the plain mesh."},
        })
        .data<&foliage_type::impostor_screen_size>("impostor_screen_size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "impostor_screen_size"},
            entt::attribute{"pretty_name", "Impostor Screen Size"},
            entt::attribute{"tooltip", "Below this share of the view's height a plant draws as its impostor. The levels of detail that would draw only below it are skipped."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.001f},
            entt::attribute{"predicate", uses_impostor},
        })
        .data<&foliage_type::far_impostor_screen_size>("far_impostor_screen_size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "far_impostor_screen_size"},
            entt::attribute{"pretty_name", "Far Impostor Screen Size"},
            entt::attribute{"tooltip", "Below this share of the view's height the impostor draws its far form, which reads a third of the textures: the one of its frames nearest the view instead of a blend of three. At that size the blend does not show. 0, or a size not between the Cull Screen Size and the Impostor Screen Size, keeps the full impostor down to the cull size."},
            entt::attribute{"min", 0.0f},
            entt::attribute{"max", 1.0f},
            entt::attribute{"step", 0.001f},
            entt::attribute{"predicate", uses_impostor},
        })
        .data<&foliage_type::impostor_frames>("impostor_frames"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "impostor_frames"},
            entt::attribute{"pretty_name", "Impostor Frames"},
            entt::attribute{"tooltip", "Directions along each side of the impostor's atlases. More frames turn more smoothly as the camera moves around the plant, and each frame then has fewer pixels."},
            entt::attribute{"min", 2},
            entt::attribute{"max", 16},
            entt::attribute{"predicate", uses_impostor},
        })
        .data<&foliage_type::impostor_upper_half>("impostor_upper_half"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "impostor_upper_half"},
            entt::attribute{"pretty_name", "Impostor Upper Half"},
            entt::attribute{"tooltip", "The frames see the plant from above and from the side only, so they are finer for plants nobody looks at from below. Turn it off for a plant seen from below, as on a cliff."},
            entt::attribute{"predicate", uses_impostor},
        })
        .data<&foliage_type::impostor_frame_size>("impostor_frame_size"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "impostor_frame_size"},
            entt::attribute{"pretty_name", "Impostor Frame Size"},
            entt::attribute{"tooltip", "Pixels along each frame's side. The atlases are this times Impostor Frames wide, at most 4096, and a profile's texture size limits them further."},
            entt::attribute{"min", 16},
            entt::attribute{"max", 512},
            entt::attribute{"predicate", uses_impostor},
        })
        .data<&foliage_type::impostor_color>("impostor_color"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "impostor_color"},
            entt::attribute{"pretty_name", "Impostor Color"},
            entt::attribute{"tooltip", "The bake's base colour and coverage, a generated texture beside the type."},
            entt::attribute{"readonly_predicate", is_baked},
            entt::attribute{"predicate", uses_impostor},
        })
        .data<&foliage_type::impostor_normal>("impostor_normal"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "impostor_normal"},
            entt::attribute{"pretty_name", "Impostor Normal"},
            entt::attribute{"tooltip", "The bake's normal, depth and roughness, a generated texture beside the type."},
            entt::attribute{"readonly_predicate", is_baked},
            entt::attribute{"predicate", uses_impostor},
        })
        .data<&foliage_type::impostor_subsurface>("impostor_subsurface"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "impostor_subsurface"},
            entt::attribute{"pretty_name", "Impostor Subsurface"},
            entt::attribute{"tooltip", "The bake's subsurface colour and opacity, a generated texture beside the type."},
            entt::attribute{"readonly_predicate", is_baked},
            entt::attribute{"predicate", uses_impostor},
        })
        .data<&foliage_type::far_canopy>("far_canopy"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "far_canopy"},
            entt::attribute{"pretty_name", "Far Canopy"},
            entt::attribute{"tooltip", "Past where they stop drawing, the plants stand on as the far canopy: the terrain under them is lifted by their crowns and takes their colour, faded in as the plants fade out, so a forest stays in view without drawing its plants, up to about 4 km from the camera. It is for meshes with leaf cards, which a rock does not have, and takes its colour from the impostor's bake."},
            entt::attribute{"predicate", uses_impostor},
        })
        .data<&foliage_type::impostor_far_colour>("impostor_far_colour"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "impostor_far_colour"},
            entt::attribute{"pretty_name", "Impostor Far Colour"},
            entt::attribute{"tooltip", "The plant's colour seen from afar, which the far canopy shows: the impostor's colour weighed by its coverage, written by the bake."},
            entt::attribute{"readonly_predicate", is_baked},
            entt::attribute{"predicate", uses_impostor},
        })
        .data<&foliage_type::collision>("collision"_hs)
        .custom<entt::attributes>(entt::attributes{
            entt::attribute{"name", "collision"},
            entt::attribute{"pretty_name", "Collision"},
            entt::attribute{"tooltip", "How the plants collide while the physics runs. Their colliders are made only near bodies, characters and falling ragdolls, and released when those leave, so a forest costs the physics only where something moves through it. A ray cast far from them passes through the plants. Plants that Around Camera rules grow never collide, and neither do the plants of a Foliage component with Plants Collide off."},
        });
}

SAVE(foliage_type)
{
    try_save(ar, ser20::make_nvp("mesh", obj.mesh_asset));
    try_save(ar, ser20::make_nvp("materials", obj.materials));
    try_save(ar, ser20::make_nvp("lod_screen_sizes", obj.lod_screen_sizes));
    try_save(ar, ser20::make_nvp("cull_screen_size", obj.cull_screen_size));
    try_save(ar, ser20::make_nvp("fade_width", obj.fade_width));
    try_save(ar, ser20::make_nvp("max_distance", obj.max_distance));
    try_save(ar, ser20::make_nvp("casts_shadows", obj.casts_shadows));
    try_save(ar, ser20::make_nvp("shadow_distance", obj.shadow_distance));
    try_save(ar, ser20::make_nvp("scale_range", obj.scale_range));
    try_save(ar, ser20::make_nvp("random_yaw", obj.random_yaw));
    try_save(ar, ser20::make_nvp("align_to_normal", obj.align_to_normal));
    try_save(ar, ser20::make_nvp("sink", obj.sink));
    try_save(ar, ser20::make_nvp("base_radius", obj.base_radius));
    try_save(ar, ser20::make_nvp("min_spacing", obj.min_spacing));
    try_save(ar, ser20::make_nvp("density", obj.density));
    try_save(ar, ser20::make_nvp("max_slope", obj.max_slope));
    try_save(ar, ser20::make_nvp("use_impostor", obj.use_impostor));
    try_save(ar, ser20::make_nvp("impostor_screen_size", obj.impostor_screen_size));
    try_save(ar, ser20::make_nvp("far_impostor_screen_size", obj.far_impostor_screen_size));
    try_save(ar, ser20::make_nvp("impostor_frames", obj.impostor_frames));
    try_save(ar, ser20::make_nvp("impostor_upper_half", obj.impostor_upper_half));
    try_save(ar, ser20::make_nvp("impostor_frame_size", obj.impostor_frame_size));
    try_save(ar, ser20::make_nvp("impostor_color", obj.impostor_color));
    try_save(ar, ser20::make_nvp("impostor_normal", obj.impostor_normal));
    try_save(ar, ser20::make_nvp("impostor_subsurface", obj.impostor_subsurface));
    try_save(ar, ser20::make_nvp("impostor_source", obj.impostor_source));
    try_save(ar, ser20::make_nvp("wind_bend", obj.wind_bend));
    try_save(ar, ser20::make_nvp("wind_flutter", obj.wind_flutter));
    try_save(ar, ser20::make_nvp("wind_distance", obj.wind_distance));
    try_save(ar, ser20::make_nvp("thinning_screen_size", obj.thinning_screen_size));
    try_save(ar, ser20::make_nvp("thinning_keep", obj.thinning_keep));
    try_save(ar, ser20::make_nvp("ground_blend", obj.ground_blend));
    try_save(ar, ser20::make_nvp("base_shade", obj.base_shade));
    try_save(ar, ser20::make_nvp("canopy_occlusion", obj.canopy_occlusion));
    try_save(ar, ser20::make_nvp("far_canopy", obj.far_canopy));
    try_save(ar, ser20::make_nvp("impostor_far_colour", obj.impostor_far_colour));
    try_save(ar, ser20::make_nvp("collision", obj.collision));
    try_save(ar, ser20::make_nvp("wind_stiffness", obj.wind_stiffness));
    try_save(ar, ser20::make_nvp("wind_branch", obj.wind_branch));
    try_save(ar, ser20::make_nvp("interaction_mode", obj.interaction_mode));
    try_save(ar, ser20::make_nvp("interaction_amount", obj.interaction_amount));
    // Changes here should be reflected in ex::get_format_version<foliage_type>() in asset_extensions.h
}
SAVE_INSTANTIATE(foliage_type, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(foliage_type, ser20::oarchive_binary_t);

LOAD(foliage_type)
{
    try_load(ar, ser20::make_nvp("mesh", obj.mesh_asset));
    try_load(ar, ser20::make_nvp("materials", obj.materials));
    try_load(ar, ser20::make_nvp("lod_screen_sizes", obj.lod_screen_sizes));
    try_load(ar, ser20::make_nvp("cull_screen_size", obj.cull_screen_size));
    try_load(ar, ser20::make_nvp("fade_width", obj.fade_width));
    try_load(ar, ser20::make_nvp("max_distance", obj.max_distance));
    try_load(ar, ser20::make_nvp("casts_shadows", obj.casts_shadows));
    try_load(ar, ser20::make_nvp("shadow_distance", obj.shadow_distance));
    try_load(ar, ser20::make_nvp("scale_range", obj.scale_range));
    try_load(ar, ser20::make_nvp("random_yaw", obj.random_yaw));
    try_load(ar, ser20::make_nvp("align_to_normal", obj.align_to_normal));
    try_load(ar, ser20::make_nvp("sink", obj.sink));
    try_load(ar, ser20::make_nvp("base_radius", obj.base_radius));
    try_load(ar, ser20::make_nvp("min_spacing", obj.min_spacing));
    try_load(ar, ser20::make_nvp("density", obj.density));
    try_load(ar, ser20::make_nvp("max_slope", obj.max_slope));
    try_load(ar, ser20::make_nvp("use_impostor", obj.use_impostor));
    try_load(ar, ser20::make_nvp("impostor_screen_size", obj.impostor_screen_size));
    try_load(ar, ser20::make_nvp("far_impostor_screen_size", obj.far_impostor_screen_size));
    try_load(ar, ser20::make_nvp("impostor_frames", obj.impostor_frames));
    try_load(ar, ser20::make_nvp("impostor_upper_half", obj.impostor_upper_half));
    try_load(ar, ser20::make_nvp("impostor_frame_size", obj.impostor_frame_size));
    try_load(ar, ser20::make_nvp("impostor_color", obj.impostor_color));
    try_load(ar, ser20::make_nvp("impostor_normal", obj.impostor_normal));
    try_load(ar, ser20::make_nvp("impostor_subsurface", obj.impostor_subsurface));
    try_load(ar, ser20::make_nvp("impostor_source", obj.impostor_source));
    try_load(ar, ser20::make_nvp("wind_bend", obj.wind_bend));
    try_load(ar, ser20::make_nvp("wind_flutter", obj.wind_flutter));
    try_load(ar, ser20::make_nvp("wind_distance", obj.wind_distance));
    try_load(ar, ser20::make_nvp("thinning_screen_size", obj.thinning_screen_size));
    try_load(ar, ser20::make_nvp("thinning_keep", obj.thinning_keep));
    try_load(ar, ser20::make_nvp("ground_blend", obj.ground_blend));
    try_load(ar, ser20::make_nvp("base_shade", obj.base_shade));
    try_load(ar, ser20::make_nvp("canopy_occlusion", obj.canopy_occlusion));
    try_load(ar, ser20::make_nvp("far_canopy", obj.far_canopy));
    try_load(ar, ser20::make_nvp("impostor_far_colour", obj.impostor_far_colour));
    try_load(ar, ser20::make_nvp("collision", obj.collision));
    try_load(ar, ser20::make_nvp("wind_stiffness", obj.wind_stiffness));
    try_load(ar, ser20::make_nvp("wind_branch", obj.wind_branch));
    const bool has_mode = try_load(ar, ser20::make_nvp("interaction_mode", obj.interaction_mode));
    try_load(ar, ser20::make_nvp("interaction_amount", obj.interaction_amount));
    // "interaction" is the amount of a type saved without a mode: above 0 it is the type's Custom amount, and 0 leaves
    // it Auto.
    float interaction = 0.0f;
    if(!has_mode && try_load(ar, ser20::make_nvp("interaction", interaction)) && interaction > 0.0f)
    {
        obj.interaction_mode = foliage_interaction_mode::custom;
        obj.interaction_amount = interaction;
    }
}
LOAD_INSTANTIATE(foliage_type, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(foliage_type, ser20::iarchive_binary_t);

void save_to_file(const std::string& absolute_path, const foliage_type::sptr& obj)
{
    std::ofstream stream(absolute_path);
    if(stream.good())
    {
        auto ar = ser20::create_oarchive_associative(stream);
        try_save(ar, ser20::make_nvp("foliage_type", *obj));
    }
}

void save_to_file_bin(const std::string& absolute_path, const foliage_type::sptr& obj)
{
    write_compiled_file(absolute_path, "foliage_type", *obj);
}

void load_from_file(const std::string& absolute_path, foliage_type::sptr& obj)
{
    fs::file_istream input(absolute_path);
    if(!input.is_open())
    {
        return;
    }
    auto ar = ser20::create_iarchive_associative(input);
    try_load(ar, ser20::make_nvp("foliage_type", *obj));
}

auto load_from_file_bin(const std::string& absolute_path, foliage_type::sptr& obj) -> bool
{
    return load_compiled_file(absolute_path, "foliage_type", *obj);
}

// An instance is a row of its six words: the 24 bytes the GPU reads (foliage_instance.sh).
SAVE(foliage_instance)
{
    uint32_t words[6] = {};
    static_assert(sizeof(words) == sizeof(foliage_instance));
    std::memcpy(words, &obj, sizeof(words));
    try_save(ar, ser20::make_nvp("w0", words[0]));
    try_save(ar, ser20::make_nvp("w1", words[1]));
    try_save(ar, ser20::make_nvp("w2", words[2]));
    try_save(ar, ser20::make_nvp("w3", words[3]));
    try_save(ar, ser20::make_nvp("w4", words[4]));
    try_save(ar, ser20::make_nvp("w5", words[5]));
}
SAVE_INSTANTIATE(foliage_instance, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(foliage_instance, ser20::oarchive_binary_t);

LOAD(foliage_instance)
{
    uint32_t words[6] = {};
    std::memcpy(words, &obj, sizeof(words));
    try_load(ar, ser20::make_nvp("w0", words[0]));
    try_load(ar, ser20::make_nvp("w1", words[1]));
    try_load(ar, ser20::make_nvp("w2", words[2]));
    try_load(ar, ser20::make_nvp("w3", words[3]));
    try_load(ar, ser20::make_nvp("w4", words[4]));
    try_load(ar, ser20::make_nvp("w5", words[5]));
    std::memcpy(&obj, words, sizeof(words));
}
LOAD_INSTANTIATE(foliage_instance, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(foliage_instance, ser20::iarchive_binary_t);

SAVE(foliage_cell)
{
    try_save(ar, ser20::make_nvp("x", obj.x));
    try_save(ar, ser20::make_nvp("z", obj.z));
    try_save(ar, ser20::make_nvp("box_min", obj.box_min));
    try_save(ar, ser20::make_nvp("box_size", obj.box_size));
    try_save(ar, ser20::make_nvp("instances", serialization::packed(obj.instances)));
}
SAVE_INSTANTIATE(foliage_cell, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(foliage_cell, ser20::oarchive_binary_t);

LOAD(foliage_cell)
{
    try_load(ar, ser20::make_nvp("x", obj.x));
    try_load(ar, ser20::make_nvp("z", obj.z));
    try_load(ar, ser20::make_nvp("box_min", obj.box_min));
    try_load(ar, ser20::make_nvp("box_size", obj.box_size));
    try_load(ar, ser20::make_nvp("instances", serialization::packed(obj.instances)));
}
LOAD_INSTANTIATE(foliage_cell, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(foliage_cell, ser20::iarchive_binary_t);

SAVE(foliage_store)
{
    try_save(ar, ser20::make_nvp("cell_size", obj.get_cell_size()));
    try_save(ar, ser20::make_nvp("next_id", obj.get_next_id()));
    try_save(ar, ser20::make_nvp("cells", const_cast<foliage_store&>(obj).get_cells_for_serialization()));
    try_save(ar, ser20::make_nvp("thinned_max_scale", obj.get_thinned_max_scale()));
    try_save(ar, ser20::make_nvp("thinned_density", obj.get_thinned_density()));
    try_save(ar, ser20::make_nvp("erased_generated", serialization::packed(obj.get_erased_generated())));
    try_save(ar, ser20::make_nvp("generated_key", obj.get_generated_key()));
    try_save(ar, ser20::make_nvp("generated_placement", obj.get_generated_placement()));
    // Changes here should be reflected in ex::get_format_version<foliage_store>() in asset_extensions.h
}
SAVE_INSTANTIATE(foliage_store, ser20::oarchive_associative_t);
SAVE_INSTANTIATE(foliage_store, ser20::oarchive_binary_t);

LOAD(foliage_store)
{
    float cell_size = obj.get_cell_size();
    uint32_t next_id = obj.get_next_id();
    try_load(ar, ser20::make_nvp("cell_size", cell_size));
    try_load(ar, ser20::make_nvp("next_id", next_id));
    float thinned_max_scale = 0.0f;
    float thinned_density = 1.0f;
    try_load(ar, ser20::make_nvp("cells", obj.get_cells_for_serialization()));
    try_load(ar, ser20::make_nvp("thinned_max_scale", thinned_max_scale));
    try_load(ar, ser20::make_nvp("thinned_density", thinned_density));
    std::vector<uint32_t> erased_generated;
    try_load(ar, ser20::make_nvp("erased_generated", serialization::packed(erased_generated)));
    obj.set_erased_generated(std::move(erased_generated));
    uint64_t generated_key = 0;
    try_load(ar, ser20::make_nvp("generated_key", generated_key));
    obj.set_generated_key(generated_key);
    math::mat4 generated_placement(1.0f);
    try_load(ar, ser20::make_nvp("generated_placement", generated_placement));
    obj.set_generated_placement(generated_placement);
    obj.set_loaded_cell_size(cell_size > 0.0f ? cell_size : foliage_store::DEFAULT_CELL_SIZE);
    obj.set_next_id(next_id);
    obj.rebuild_index();
    obj.set_loaded_thinning(thinned_max_scale, thinned_density);
}
LOAD_INSTANTIATE(foliage_store, ser20::iarchive_associative_t);
LOAD_INSTANTIATE(foliage_store, ser20::iarchive_binary_t);

void save_to_file(const std::string& absolute_path, const foliage_store::sptr& obj)
{
    write_compiled_file(absolute_path, "foliage_store", *obj);
}

void save_to_file_bin(const std::string& absolute_path, const foliage_store::sptr& obj)
{
    write_compiled_file(absolute_path, "foliage_store", *obj);
}

auto load_from_file(const std::string& absolute_path, foliage_store::sptr& obj) -> bool
{
    return load_compiled_file(absolute_path, "foliage_store", *obj);
}

auto load_from_file_bin(const std::string& absolute_path, foliage_store::sptr& obj) -> bool
{
    return load_compiled_file(absolute_path, "foliage_store", *obj);
}

} // namespace unravel
