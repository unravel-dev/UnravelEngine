#include "audit_catalog.h"

#include <deploy/profile.h>

#include <algorithm>

namespace unravel::audit
{
namespace
{

constexpr std::int64_t MIB = 1024 * 1024;

auto make_rules() -> std::vector<rule>
{
    std::vector<rule> list;

    // Content: what the game loads and what keeps a profile from deploying.
    list.push_back({rules::MISSING_ASSET,
                    "Missing Asset Reference",
                    severity::error,
                    area::correctness | area::quality,
                    rule_source::scenes,
                    "A scene, prefab, material or animation controller refers to an asset that is not in the project. "
                    "When the document loads, the field is empty: a model draws without its material, a sound does "
                    "not play.",
                    "Choose another asset for the field, or bring the asset back together with its .meta file, which "
                    "keeps its id.",
                    {},
                    false});
    list.push_back({rules::UNREADABLE_DOCUMENT,
                    "Unreadable Scene or Prefab",
                    severity::error,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "A scene or prefab this engine cannot load: a newer engine wrote it, it is empty, or it is not a "
                    "valid document.",
                    "Open it in the engine version that wrote it, or restore it from version control.",
                    {},
                    false});
    list.push_back({rules::INVALID_CONTROLLER,
                    "Invalid Animation Controller",
                    severity::error,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "An animation controller has a mistake its player cannot work around, such as two parameters of "
                    "one name or a transition to a state that does not exist.",
                    "Open the controller in the Animation Controller window and correct what the issue names.",
                    {},
                    false});
    list.push_back({rules::CLIP_OVERRIDE_UNUSED,
                    "Clip Override Changes Nothing",
                    severity::warning,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "An Animation component's Clip Overrides replace a clip its controller does not play, or replace "
                    "one clip twice: the character plays the controller's clip or the first replacement.",
                    "Select the entity and pick a clip of the controller for the override, or remove the override.",
                    {},
                    false});
    list.push_back({rules::JOINT_PROBLEM,
                    "Joint Cannot Be Made",
                    severity::error,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "A joint whose bodies are missing or the same: play mode and the built game do not make it, so "
                    "what it holds together falls apart.",
                    "Select the entity and set the joint's bodies as the issue says.",
                    {},
                    false});
    list.push_back({rules::BODY_WITHOUT_SHAPE,
                    "Body Has No Shape",
                    severity::warning,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "A Physics component without a shape, or with a Mesh shape that names no mesh: nothing collides with "
                    "it, so what should rest on it falls through.",
                    "Select the entity and press Fit to Model on its Shapes, or add a shape there. Remove the Physics "
                    "component when nothing should collide with the entity.",
                    {},
                    false});
    list.push_back({rules::VIDEO_SILENT_AUDIO_SOURCE,
                    "Video Player Audio Source Without Sound",
                    severity::warning,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "A Video Player whose Audio Source names an entity with no Audio Source component: its video "
                    "plays without sound.",
                    "Add an Audio Source to that entity, set Audio Source to an entity that has one, or clear it.",
                    {},
                    false});
    list.push_back({rules::FEATURE_OFF,
                    "Component Turned Off by Profile",
                    severity::info,
                    to_mask(area::quality),
                    rule_source::scenes,
                    "A component asks for a rendering feature that a profile's Graphics > Allowed Features turn off, so "
                    "it has no effect in that profile's builds. The editor draws it as the project's settings allow, so the "
                    "difference shows only in a build or a profile preview.",
                    "Keep it when the profile turns the feature off on purpose. Otherwise allow the feature in the "
                    "profile's Graphics > Allowed Features, or give that platform another way to show the effect.",
                    {},
                    true});
    list.push_back({rules::SCENE_COLOR_OFF,
                    "Scene Read Turned Off by Profile",
                    severity::info,
                    to_mask(area::quality),
                    rule_source::scenes,
                    "A see-through material reads the lit scene behind it, to bend its view (Refraction) or to show it "
                    "(Scene Texture's Scene Color), and a profile's Graphics > Allowed Features > Translucency Scene Color "
                    "is off. In that profile's builds the material refracts nothing and reads the scene as black.",
                    "Keep it when the profile turns the copy off on purpose and the material still looks right. Otherwise "
                    "allow Translucency Scene Color in the profile, or make the material look right without the scene "
                    "behind it (a Quality Switch can leave the read out on Low).",
                    {},
                    true});
    list.push_back({rules::EMITTER_MATERIAL,
                    "Emitter Material Cannot Draw Particles",
                    severity::warning,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "A Particle Emitter's Material is one its sprites, trails and ribbons cannot draw: its output has "
                    "Particle Use off, or it is no Surface material of the translucency pass. The particles draw the "
                    "engine's plain particle material in its place.",
                    "Open the material in the Material Graph window, give its Surface Output the Blend Mode Translucent, "
                    "Premultiplied, Additive or Modulate and turn Particle Use on. Or pick another material for the "
                    "emitter.",
                    {},
                    false});
    list.push_back({rules::LOCAL_SPACE_COLLISION,
                    "Collision on a Local Space Emitter",
                    severity::warning,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "A Particle Emitter has a Collision mode and simulates its particles in Local space. Particles "
                    "collide in World space only, so they pass through the planes and the colliders.",
                    "Set the emitter's Simulation Space to World, or set its Collision to None.",
                    {},
                    false});
    list.push_back({rules::TERRAIN_LAYER_READS,
                    "Terrain Layers Read Twice at Low Quality",
                    severity::info,
                    to_mask(area::gpu),
                    rule_source::scenes,
                    "A terrain's layers break up their tiling or change their size far from the camera, so they read "
                    "their textures twice where they are painted, and a profile's Material Quality is Low, which phones "
                    "and the browser start at to keep each pixel's reads down.",
                    "Turn Break Up Tiling and Far Size off on the layers that do not need them, and keep them on the few "
                    "layers that cover the most ground.",
                    {},
                    true});
    list.push_back({rules::COLLISION_CASTS,
                    "Particle Collisions Past the Cast Limit",
                    severity::warning,
                    to_mask(area::cpu) | to_mask(area::correctness),
                    rule_source::scenes,
                    "The Particle Emitters of a scene or prefab that collide with physics colliders need more casts a "
                    "frame than a profile's Graphics > Particles > Max Collision Casts allows. The casts past the limit "
                    "wait for later frames, so particles bounce or stop late, after they passed their surface.",
                    "Lower the emitters' rate, lifetime or Max Particles, set their Collision Quality to Low, let only "
                    "the emitters that need it collide with Physics Colliders, or raise the profile's Max Collision "
                    "Casts.",
                    {},
                    true});
    list.push_back({rules::SCENE_CONTACT_UNREPORTED,
                    "Scene Surface Contacts Nothing Is Told Of",
                    severity::warning,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "A Particle Emitter collides with Scene Surfaces and also asks for something only a contact with a "
                    "plane or a physics collider gives: a sub-emitter on Collision or on Death, death events for "
                    "scripts, particle lights, or mesh particles. Contacts with scene surfaces are found on the "
                    "graphics processor, which tells the game nothing: no contact fires anything, and what the game "
                    "does with a particle afterwards follows the path it would take without the contact. Mesh "
                    "particles do not touch scene surfaces at all.",
                    "Set the emitter's Collide With to Planes or Physics Colliders, or remove what waits for its "
                    "contacts.",
                    {},
                    false});
    list.push_back({rules::SCENE_COLLISION_OFF,
                    "Scene Surface Collisions a Profile Does Not Run",
                    severity::info,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "Particle Emitters of a scene or prefab collide with Scene Surfaces, and a profile does not run "
                    "that collision: its Graphics > Particles > Scene Collision is Off, or its builds can run on "
                    "WebGL 2, which has no compute shaders. There the particles pass through every surface.",
                    "Keep it when the profile turns the collision off on purpose. Otherwise set the profile's Scene "
                    "Collision to Depth Buffer, ship WebGPU alone on the web, or let the emitters collide with Planes "
                    "or Physics Colliders where the effect must not pass through.",
                    {},
                    true});
    list.push_back({rules::GI_AMBIENT_NOT_TAKEN,
                    "Ambient Light the Material Cannot Take",
                    severity::warning,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "A Particle Emitter's Ambient Light is Global Illumination, and its Material reads more than two "
                    "textures or the Scene Color. The Global Illumination's light takes the place of the material's "
                    "third and fourth texture in a particle draw, so these particles keep the sky's light in every "
                    "view.",
                    "Give the emitter a material that reads at most two textures and no Scene Color, or set its "
                    "Ambient Light to Sky.",
                    {},
                    false});
    list.push_back({rules::COLOR_NOT_SHOWN,
                    "Colour the Material Does Not Show",
                    severity::info,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "A Line's or a Trail's Color Over Length is set, and the material it draws with has no Vertex Color "
                    "node. The colour is written to the geometry and changes nothing on screen.",
                    "Multiply the material's colour by a Vertex Color node in the Material Graph window, or draw with the "
                    "engine's strip material. When the material's own colour is what you want, reset the component's "
                    "Color Over Length to white.",
                    {},
                    false});
    list.push_back({rules::STRIP_MATERIAL,
                    "Line or Trail Material Is No Surface Material",
                    severity::warning,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "A Line's or a Trail's Material is a Decal or a Post Process material. A strip draws Surface "
                    "materials alone, so it draws the engine's strip material in its place.",
                    "Pick a Surface material for the component, or clear its Material to draw the engine's strip "
                    "material.",
                    {},
                    false});
    list.push_back({rules::STEREO_SPATIAL,
                    "Stereo Clip on 3D Sources Only",
                    severity::info,
                    to_mask(area::memory),
                    rule_source::scenes,
                    "A stereo clip that only spatial (3D) audio sources play. A spatial source places the sound at "
                    "one point in the world, and the clip's second channel doubles its memory.",
                    "Turn on Force To Mono in the clip's import settings, unless a script also plays it as 2D sound.",
                    {},
                    false});
    list.push_back({rules::CAMERA_DEPTH_RANGE,
                    "Camera Depth Range Too Wide for WebGL 2",
                    severity::warning,
                    to_mask(area::quality),
                    rule_source::scenes,
                    "A perspective camera whose far clip is many times its near clip, in a profile that ships WebGL 2 "
                    "shaders. WebGL 2 keeps depth with less precision than the other backends, so where a browser runs "
                    "the game on it, distant surfaces that lie close together flicker through each other.",
                    "Raise the camera's Near Clip or lower its Far Clip, or choose WebGPU alone in the profile's "
                    "graphics.",
                    {{thresholds::MAX_FAR_TO_NEAR,
                      "Far to near ratio",
                      "times",
                      "Cameras whose far clip divided by their near clip is over this are reported.",
                      {100000, 100000, 100000}}},
                    true});
    list.push_back({rules::CAMERA_TARGET_EVERY_FRAME,
                    "Render Texture Camera Renders Every Frame With GI or SSR",
                    severity::info,
                    to_mask(area::gpu),
                    rule_source::scenes,
                    "A camera with a Target renders into its Render Texture every frame, and its scene has Global "
                    "Illumination or Screen Space Reflections, which the profile and the camera allow. Each such "
                    "camera runs the whole pipeline once more each frame, with those passes, beside the screen's "
                    "camera.",
                    "Raise the camera's Render Every, so it renders every few frames, or turn on its Limit Features "
                    "and leave Global Illumination and Screen Space Reflections out of its Allowed Features. A "
                    "picture that changes only on events can use Render Every 0 and a script's Render() call.",
                    {},
                    true});
    list.push_back({rules::CAMERA_TRANSPARENT_SCENE_LIGHT,
                    "Transparent Camera Into a Scene Light Texture",
                    severity::warning,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "A camera's Background is Transparent and its Target is a Render Texture whose Image is Scene "
                    "Light. A Scene Light texture keeps no alpha, so what lies behind the scene never shows and the "
                    "background is black.",
                    "Set the Render Texture's Image to Final to keep the background transparent, or set the camera's "
                    "Background to Color when a material reads the texture as light.",
                    {},
                    false});
    list.push_back({rules::CAMERA_OVERLAY_EVERY_FRAME,
                    "Screen Camera Over Another Renders With GI or SSR",
                    severity::info,
                    to_mask(area::gpu),
                    rule_source::scenes,
                    "A camera without a Target draws over part of another camera's image on the screen, as a minimap, "
                    "a mirror or a picture in picture does, and its scene has Global Illumination or Screen Space "
                    "Reflections, which the profile and the camera allow. Each camera on the screen runs the whole "
                    "pipeline every frame, with those passes. Cameras that split the screen without overlapping are "
                    "not reported.",
                    "Turn on the camera's Limit Features and leave Global Illumination and Screen Space Reflections "
                    "out of its Allowed Features. A view that may change less often than every frame can render into "
                    "a Render Texture with Render Every above 1, shown through the UI.",
                    {},
                    true});
    list.push_back({rules::SHADOW_LIGHTS_WITHOUT_DISTANCE,
                    "Many Shadow Lights Without a Draw Distance",
                    severity::info,
                    to_mask(area::gpu),
                    rule_source::scenes,
                    "A scene or prefab holds many point and spot lights that cast shadows and have no Max Draw "
                    "Distance. Each one in view lights its reach and draws its shadow maps however far from the camera "
                    "it is, and where few pixels show the difference.",
                    "Give the lights a Max Draw Distance: past it a light is off and costs nothing to draw, and it "
                    "fades out over the Draw Distance Fade before it. Small lights can also turn Casts Shadows off.",
                    {{thresholds::MAX_SHADOW_LIGHTS,
                      "Most shadow lights without a draw distance",
                      "lights",
                      "Scenes and prefabs with more point and spot lights than this that cast shadows at any distance "
                      "are reported; 0 reports none.",
                      {32, 8, 8}}},
                    true});
    list.push_back({rules::FAR_FROM_ORIGIN,
                    "Content Far from the World Origin",
                    severity::warning,
                    to_mask(area::quality),
                    rule_source::scenes,
                    "A scene or prefab places an entity far from the world origin along an axis. Positions are floats, "
                    "whose steps grow with the coordinate: about half a millimeter at 8 km, a millimeter at 16 km "
                    "and 8 millimeters at 100 km. Objects there jitter up close, and physics, animation and shadows "
                    "lose precision.",
                    "Keep the playable area within 8 km of the world origin on each axis: center a large world on "
                    "the origin.",
                    {{thresholds::MAX_COORDINATE,
                      "Largest coordinate",
                      "meters",
                      "Entities with an x, y or z coordinate farther than this from 0 are reported.",
                      {8000, 8000, 8000}}},
                    true});
    list.push_back({rules::DEPLOY_PROBLEM,
                    "Profile Cannot Deploy",
                    severity::error,
                    to_mask(area::correctness),
                    rule_source::content,
                    "Something keeps the profile from deploying, as the Deploy window reports it. It is an error for "
                    "the profile the editor deploys and a warning for the others.",
                    "Correct what the issue names, in the Deploy window or the profile's settings.",
                    {},
                    true});
    list.push_back({rules::MISSING_SCENE,
                    "Deploy Scene Missing",
                    severity::error,
                    to_mask(area::correctness),
                    rule_source::content,
                    "The profile's list of scenes to deploy names a scene that is no longer in the project.",
                    "Remove it from the profile's scenes in the Deploy window, or bring the scene back.",
                    {},
                    true});
    list.push_back({rules::EXCLUDED_BUT_USED,
                    "Used Asset Left Out",
                    severity::warning,
                    to_mask(area::correctness),
                    rule_source::content,
                    "An exclude rule leaves out an asset that the deploy's scenes use, so the built game finds "
                    "nothing where it loads it.",
                    "Remove the exclude rule in the Deploy window's Content tab, or stop using the asset.",
                    {},
                    true});
    list.push_back({rules::ORPHAN_RULE,
                    "Content Rule Names Nothing",
                    severity::info,
                    to_mask(area::correctness),
                    rule_source::content,
                    "An include or exclude rule names no asset or folder of the project, usually one that was moved or "
                    "deleted.",
                    "Remove the rule, or point it at the asset's new place.",
                    {},
                    true});
    list.push_back({rules::NAMED_FOLDER,
                    "Scripts Load From a Folder at Run Time",
                    severity::info,
                    to_mask(area::correctness),
                    rule_source::content,
                    "Scripts build asset paths in this folder at run time. The deploy cannot follow such a path, so "
                    "what the scripts load from the folder ships only when something else uses it.",
                    "Add an include rule for the folder in the Deploy window's Content tab, so everything in it ships.",
                    {},
                    true});
    list.push_back({rules::BUILD_GREW,
                    "Build Grew",
                    severity::info,
                    to_mask(area::download),
                    rule_source::content,
                    "The profile's last deploy is larger than the one before it. The issue names the kinds of content "
                    "and the files that grew most, from the deploy reports the profile's cache keeps.",
                    "Check that the growth is what the change meant: an asset left uncompressed, a texture imported "
                    "larger, or content a scene now uses by mistake.",
                    {{thresholds::MIN_GROWTH_BYTES,
                      "Smallest reported growth",
                      "bytes",
                      "Builds that grew less than this are not reported.",
                      {MIB, MIB, MIB}}},
                    true});
    list.push_back({rules::COMPILE_ERROR,
                    "Script Compile Error",
                    severity::error,
                    to_mask(area::correctness),
                    rule_source::scripts,
                    "The project's scripts do not compile: play mode and deploys use the last build that did.",
                    "Correct the error at the file and line the issue names.",
                    {},
                    false});
    list.push_back({rules::COMPILE_WARNING,
                    "Script Compile Warning",
                    severity::warning,
                    to_mask(area::correctness),
                    rule_source::scripts,
                    "The C# compiler warns about the code at this line: it compiles, but it often does not do what "
                    "it seems to.",
                    "Read the compiler's message and change the code, or ignore the issue with the reason it is fine.",
                    {},
                    false});
    list.push_back({rules::NATIVE_LIBRARY_MISSING,
                    "Native Library Missing for a Platform",
                    severity::warning,
                    to_mask(area::correctness),
                    rule_source::scripts,
                    "The project has a native library for some platforms, and none of its files is for the platform a "
                    "profile builds for. A script that calls into it there fails with a DllNotFoundException.",
                    "Add the library's file for that platform to the project, or keep the scripts from calling it there. "
                    "A browser game loads no native library.",
                    {},
                    true});

    // Assets, judged with each profile's settings.
    list.push_back({rules::TEXTURE_UNCOMPRESSED,
                    "Uncompressed Texture",
                    severity::warning,
                    area::memory | area::download,
                    rule_source::assets,
                    "A texture stored uncompressed in a profile's build. Compressed formats keep it in a quarter to an "
                    "eighth of the memory and the download, or less.",
                    "Set the texture's Compression to Normal for that platform; keep None only for textures whose "
                    "exact pixels matter, such as pixel art or lookup tables.",
                    {{thresholds::MIN_BYTES,
                      "Smallest reported size",
                      "bytes",
                      "Uncompressed textures smaller than this in memory, mipmaps included, are not reported.",
                      {4 * MIB, 1 * MIB, 1 * MIB}}},
                    true});
    list.push_back({rules::TEXTURE_OVERSIZED,
                    "Texture Larger Than the Platform Guideline",
                    severity::info,
                    area::memory | area::download | area::load_time,
                    rule_source::assets,
                    "A texture whose largest side in a profile's build is over the platform's guideline. Memory, "
                    "download and load time grow with the square of the side.",
                    "Lower the texture's Max Size for that platform, unless it covers much of the screen up close.",
                    {{thresholds::MAX_SIDE,
                      "Largest side",
                      "pixels",
                      "Textures whose largest side in the build is over this are reported.",
                      {4096, 2048, 2048}}},
                    true});
    list.push_back({rules::RENDER_TEXTURE_OVERSIZED,
                    "Render Texture Larger Than the Platform Guideline",
                    severity::info,
                    area::memory | area::gpu,
                    rule_source::assets,
                    "A Render Texture whose largest side is over the platform's guideline. Each camera that renders "
                    "into it runs the whole pipeline at its size, and keeps targets of that size in memory, so its "
                    "cost grows with the square of the side.",
                    "Lower the Render Texture's Width and Height: a minimap or a monitor rarely needs more pixels than "
                    "it covers on the screen.",
                    {{thresholds::MAX_SIDE,
                      "Largest side",
                      "pixels",
                      "Render Textures whose largest side is over this are reported.",
                      {2048, 1024, 1024}}},
                    true});
    list.push_back({rules::TEXTURE_NO_MIPS,
                    "Material Texture Without Mipmaps",
                    severity::info,
                    area::quality | area::gpu,
                    rule_source::assets,
                    "A texture that a material samples, imported without mipmaps. Drawn smaller than its size it "
                    "shimmers, and the graphics processor reads more memory for each pixel.",
                    "Turn on Generate Mipmaps in its import settings, unless the material draws it at its own size.",
                    {},
                    false});
    list.push_back({rules::NORMAL_MAP_GREEN_DOWN,
                    "Normal Map Green Channel Inverted",
                    severity::warning,
                    to_mask(area::quality),
                    rule_source::assets,
                    "A normal map whose green channel points down the image as the game reads it. The engine reads "
                    "normal maps with green pointing up, as OpenGL and glTF define them, and compiles a map made for "
                    "DirectX turned over. Normal Y in the import settings says which the file is: Auto reads it from "
                    "the file's name (wall_nor_gl.png, Wall_NormalDX.jpg) or its texels, Up and Down state it. A map "
                    "that still reads green down once compiled has a Normal Y that states the wrong direction, or is "
                    "one Auto could not tell from the file. Read the wrong way, the surface is lit as if its bumps "
                    "were dents along one direction. A map is reported only when its texels leave little doubt.",
                    "Set Normal Y in the texture's import settings as the issue says. Ignore the issue when the "
                    "surface is lit correctly in the scene: a map put together from several sources can read either "
                    "way.",
                    {},
                    false});
    list.push_back({rules::AUDIO_LARGE_DECODED,
                    "Large Decoded Audio Clip",
                    severity::warning,
                    area::memory | area::load_time,
                    rule_source::assets,
                    "An audio clip whose decoded sound is large. The engine decodes a clip whole into 16-bit samples "
                    "when it loads, so its memory is its length times its sample rate times its channels times two "
                    "bytes, whatever its compression.",
                    "Turn on Force To Mono when the clip need not be stereo, lower the source's sample rate, or "
                    "shorten the clip, such as music cut into a loop.",
                    {{thresholds::MAX_DECODED_BYTES,
                      "Largest decoded size",
                      "bytes",
                      "Clips whose decoded sound is larger than this are reported.",
                      {64 * MIB, 16 * MIB, 16 * MIB}}},
                    true});
    list.push_back({rules::AUDIO_UNCOMPRESSED,
                    "Uncompressed Audio Clip",
                    severity::info,
                    to_mask(area::download),
                    rule_source::assets,
                    "A lossless clip (WAV or FLAC) that a profile ships as its own bytes. Ogg Vorbis at Normal "
                    "quality is usually about a tenth of a WAV's size.",
                    "Set the clip's Compression to Normal for that platform.",
                    {{thresholds::MIN_FILE_BYTES,
                      "Smallest reported file",
                      "bytes",
                      "Uncompressed clips whose file is smaller than this are not reported.",
                      {4 * MIB, 1 * MIB, 1 * MIB}}},
                    true});
    list.push_back({rules::VIDEO_NO_DECODER,
                    "Video Clip in a Game Without a Video Decoder",
                    severity::warning,
                    to_mask(area::correctness),
                    rule_source::assets,
                    "A Video Clip that a profile ships to a game that decodes no video: a desktop build that starts "
                    "on OpenGL alone. Its Video Players show no picture there.",
                    "Leave the clip out of that profile's content, or ship Direct3D, Vulkan or Metal with the desktop "
                    "build.",
                    {},
                    true});
    list.push_back({rules::VIDEO_LIMITED_DECODE,
                    "Video Clip Many Devices Do Not Decode",
                    severity::warning,
                    to_mask(area::correctness),
                    rule_source::assets,
                    "A Video Clip in a format that many or all devices of a platform do not decode, where its Video "
                    "Players show no picture. The game decodes video on the graphics processor only with 4:2:0 "
                    "chroma, H.264 at 8 bits and H.265, VP9 and AV1 at 8 or 10 bits. Only devices of the last few "
                    "years decode AV1. Most browsers play H.264 only at 8 bits with 4:2:0 chroma, and only some play "
                    "H.265 and VP9.",
                    "Export the video as 8-bit 4:2:0 H.264, which nearly every device and browser decodes, or as H.265 "
                    "for a smaller file on the devices of the last few years.",
                    {},
                    true});
    list.push_back({rules::VIDEO_LARGE_PICTURE,
                    "Video Larger Than the Platform Guideline",
                    severity::info,
                    area::memory | area::gpu,
                    rule_source::assets,
                    "A Video Clip whose pictures' largest side is over the platform's guideline. Its decoder keeps the "
                    "pictures later ones refer to in graphics memory, up to 16 of them, and takes longer for each "
                    "picture, so its cost grows with the pictures' area. Some phones do not decode 4K pictures.",
                    "Export the video at the size its screen shows it: a screen in a scene rarely needs more pixels "
                    "than it covers.",
                    {{thresholds::MAX_SIDE,
                      "Largest side",
                      "pixels",
                      "Clips whose pictures' largest side is over this are reported.",
                      {3840, 1920, 1920}}},
                    true});
    list.push_back({rules::VIDEO_LARGE_FILE,
                    "Large Video Clip",
                    severity::warning,
                    area::download | area::memory | area::load_time,
                    rule_source::assets,
                    "A Video Clip whose compiled files are large. A game reads a clip's pictures from its file as "
                    "they play, so the file adds to the download, not to memory; a browser game downloads the file "
                    "before it starts and keeps it in memory while the page is open.",
                    "Export the video at a lower bit rate or a smaller size, or cut it into shorter clips that play "
                    "one after another.",
                    {{thresholds::MAX_FILE_BYTES,
                      "Largest file",
                      "bytes",
                      "Clips whose compiled files are larger than this are reported.",
                      {512 * MIB, 128 * MIB, 128 * MIB}}},
                    true});
    list.push_back({rules::MESH_NO_LODS,
                    "Detailed Mesh Without LODs",
                    severity::info,
                    to_mask(area::gpu),
                    rule_source::assets,
                    "A mesh over the platform's triangle guideline, imported without generated LODs: it draws every "
                    "triangle however small it is on screen.",
                    "Turn on Generate LODs in the model's import settings, so distant copies draw simpler meshes.",
                    {{thresholds::TRIANGLES,
                      "Triangles",
                      "triangles",
                      "Meshes with more triangles than this and no LODs are reported.",
                      {100000, 20000, 20000}}},
                    true});
    list.push_back({rules::MESH_FOLIAGE_AREA,
                    "Foliage Mesh Without Preserve Area",
                    severity::info,
                    to_mask(area::gpu),
                    rule_source::scenes,
                    "A mesh that a Foliage Type draws, imported without Preserve Area. Its lower levels keep every "
                    "leaf card and needle, since dropping them would thin the canopy out, so distant plants draw "
                    "nearly all their triangles.",
                    "Turn on Preserve Area in the model's import settings, so lower levels thin out the leaf cards and "
                    "grow the ones that stay.",
                    {},
                    false});
    list.push_back({rules::TEXTURE_ALPHA_COVERAGE,
                    "Alpha-Tested Texture Thins Out at a Distance",
                    severity::info,
                    to_mask(area::quality),
                    rule_source::scenes,
                    "A masked material clips by this texture's alpha, and its mips average the alpha down without "
                    "keeping the share of texels that pass the test. Leaves, grass and fences then lose texels with "
                    "every mip and thin out, or vanish, at a distance.",
                    "Turn on Keep Alpha Coverage in the texture's import settings, with the Alpha Cutoff the materials "
                    "clip at.",
                    {},
                    false});
    list.push_back({rules::TEXTURE_COLOR_READ_AS_DATA,
                    "Color Texture Is Read as Data",
                    severity::warning,
                    to_mask(area::quality),
                    rule_source::scenes,
                    "A material or a terrain layer reads this texture as a color, and its Color Space is Automatic, which reads the stored "
                    "values as they are. An image is stored in sRGB, so its colors look pale and washed out.",
                    "Set Color Space to sRGB in the texture's import settings. Set it to Linear when the texture does hold "
                    "linear values.",
                    {},
                    false});
    list.push_back({rules::FOLIAGE_RULE_PLACES_NOTHING,
                    "Foliage Placement Rule Places Nothing",
                    severity::warning,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "A Foliage component's placement rule cannot place a plant: it has no Foliage Type, neither its "
                    "entity nor a parent has a Terrain to grow on, or its Layer is past the terrain's layers (a layer "
                    "was removed). The plants it should grow are missing.",
                    "Select the entity and fix the rule as the issue says: give it a type, put the Foliage component on "
                    "a terrain or a child of one, or pick a Layer the terrain has (its Layers list counts from 0).",
                    {},
                    false});
    list.push_back({rules::FOLIAGE_GENERATED_STALE,
                    "Generated Plants Out Of Date",
                    severity::warning,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "A Foliage component's Generated rules, the placement settings of their types, its terrain or where "
                    "the terrain lies changed since its plants were generated. The game draws the plants the last "
                    "Generate placed: they can float over ground sculpted since, or miss the rules' changes.",
                    "Select the entity and press Generate on its Foliage component, then save the scene.",
                    {},
                    false});
    list.push_back({rules::NAV_STALE,
                    "Navigation Out Of Date",
                    severity::info,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "A Nav Mesh Volume's saved build is not what its scene builds now: the scene changed since it was "
                    "saved, or the volume was never built. A deploy builds it as the scene stands, which makes the "
                    "deploy slower; a volume never built ships no navigation at all.",
                    "Open the scene in the editor, let the volume build, and save the scene.",
                    {},
                    false});
    list.push_back({rules::NAV_AGENT_WITHOUT_MESH,
                    "Nav Agent Without A Mesh",
                    severity::warning,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "A Nav Agent walks an agent type that no Nav Mesh Volume of its scene builds. Unless a scene loaded "
                    "beside it builds that agent type, the agent finds no mesh when the game plays: it stays where it "
                    "is, off the mesh, and every destination it is given fails.",
                    "Add the agent type to a Nav Mesh Volume of the scene, or give the agent an agent type a volume "
                    "builds.",
                    {},
                    false});
    list.push_back({rules::NAV_VOLUME_OVERLAP,
                    "Nav Mesh Volumes Overlap",
                    severity::warning,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "Two Nav Mesh Volumes of a scene cover the same tiles for the same agent type. Each tile of the "
                    "world has one owner: the volume that put it in first keeps it, and which one that is can change "
                    "from one run to the next.",
                    "Move or resize the volumes so that they meet at a tile border, or make one volume that covers both.",
                    {},
                    false});
    list.push_back({rules::NAV_MEMORY,
                    "Navigation Takes Much Memory",
                    severity::warning,
                    to_mask(area::memory),
                    rule_source::scenes,
                    "A Nav Mesh Volume's mesh and voxel cache take more memory than the platform's limit. The voxel "
                    "cache, which Runtime Updates keeps to change tiles in play, is often most of it, and Fine detail "
                    "makes both larger.",
                    "Set Runtime Updates to Off when nothing changes the volume's ground in play, or set Detail to "
                    "Standard or Coarse, or split the level into scenes whose volumes load one at a time.",
                    {{thresholds::MAX_NAV_MEMORY,
                      "Most navigation memory",
                      "MiB",
                      "Volumes whose mesh and voxel cache take more than this are reported; 0 reports none.",
                      {256, 32, 48}}},
                    true});
    list.push_back({rules::NAV_RUNTIME_GEOMETRY,
                    "Navigation Reads Colliders Over A Large Area",
                    severity::warning,
                    to_mask(area::cpu),
                    rule_source::scenes,
                    "A Nav Mesh Volume with Runtime Updates set to Geometry reads the colliders under every one of its "
                    "tiles twice a second while the game plays, to rebuild the tiles whose colliders changed. Over "
                    "many tiles that read takes a share of the frame it runs in, whether anything changed or not.",
                    "Set Runtime Updates to Obstacles and give what moves in play a Nav Obstacle, or cover only the "
                    "part of the level whose static colliders change with a smaller volume set to Geometry.",
                    {{thresholds::MAX_NAV_GEOMETRY_TILES,
                      "Most tiles read for Geometry updates",
                      "tiles",
                      "Volumes set to Geometry with more tiles than this, counted per agent type, are reported; 0 "
                      "reports none.",
                      {1024, 256, 256}}},
                    true});
    list.push_back({rules::WIND_MORE_THAN_ONE,
                    "More Than One Wind",
                    severity::warning,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "A scene has more than one active Wind component. The first one found blows and the others do "
                    "nothing, and which is first can change as entities are added or loaded.",
                    "Keep one active Wind in the scene, and turn the others off or remove them. A script that changes "
                    "the weather sets that one Wind's values.",
                    {},
                    false});
    list.push_back({rules::FOLIAGE_CAMERA_RULES_COST,
                    "Foliage Grows Many Plants Around the Camera",
                    severity::info,
                    to_mask(area::gpu) | to_mask(area::memory),
                    rule_source::scenes,
                    "A Foliage component's Around Camera rules grow many plants around each view's camera: their "
                    "densities over the disc their types reach, at the profile's foliage density and distance scales. "
                    "Every plant is generated, kept in memory, culled and drawn, and a phone or a browser has less time "
                    "and memory for them than a desktop. The count takes each rule's layer as covering all the ground, "
                    "so it is the most the rules can grow.",
                    "Lower the rules' Density, give their types a shorter Max Distance (grass rarely shows past 40 "
                    "metres), or lower the profile's foliage density scale.",
                    {{thresholds::MAX_CAMERA_PLANTS,
                      "Most plants around the camera",
                      "thousand plants",
                      "Foliage components whose Around Camera rules can grow more plants than this around one camera are "
                      "reported; 0 reports none.",
                      {1000, 250, 500}}},
                    true});
    list.push_back({rules::FOLIAGE_THINNING_EDGE,
                    "Thinning Ground Cover Ends in an Edge",
                    severity::info,
                    to_mask(area::quality),
                    rule_source::scenes,
                    "A Foliage Type thins out with distance (Thinning Screen Size) but takes on none of the ground's "
                    "colour (Ground Blend 0): its last plants keep their own colour, so where they stop a line shows "
                    "against the terrain beyond.",
                    "Raise the type's Ground Blend (about 0.8 for grass), so its last plants take on the terrain's "
                    "colour, normal and roughness.",
                    {},
                    false});
    list.push_back({rules::FOLIAGE_IMPOSTOR_STALE,
                    "Foliage Impostor Not Baked",
                    severity::warning,
                    to_mask(area::gpu) | to_mask(area::quality),
                    rule_source::scenes,
                    "A Foliage Type has Impostor on, but its impostor's atlases are missing or show what it drew before "
                    "its mesh, materials or frame settings changed. Its far plants draw the coarsest LOD instead, which "
                    "costs far more, and a stale bake shows the old plant.",
                    "Bake the impostor: the type inspector's Bake Impostor button, or saving the type in the editor.",
                    {},
                    false});
    list.push_back({rules::FOLIAGE_NO_FAR_IMPOSTOR,
                    "Impostor Without Its Far Form",
                    severity::info,
                    to_mask(area::gpu),
                    rule_source::scenes,
                    "A Foliage Type draws its impostor down to its cull size without the far form: its Far Impostor "
                    "Screen Size is 0, or not between its Cull Screen Size and its Impostor Screen Size, or its mesh's "
                    "levels leave no level for it. Its smallest plants blend three frames of the impostor, three times "
                    "the texture reads of the far form, where the blend no longer shows.",
                    "Set the type's Far Impostor Screen Size between its Cull Screen Size and its Impostor Screen Size: "
                    "0.02 suits most plants.",
                    {},
                    false});
    list.push_back({rules::FOLIAGE_FAR_CANOPY_NO_COLOUR,
                    "Far Canopy Without Its Colour",
                    severity::info,
                    to_mask(area::quality),
                    rule_source::scenes,
                    "A Foliage Type with leaf cards has Far Canopy on, but its impostor was baked before the bake gave "
                    "the far canopy its colour. Past where its plants stop drawing, the terrain shows bare instead of "
                    "the forest.",
                    "Bake the impostor again: the type inspector's Bake Impostor button, or saving the type in the editor.",
                    {},
                    false});
    list.push_back({rules::FOLIAGE_COLLISION_NO_SHAPE,
                    "Collision Without Its Shape",
                    severity::warning,
                    to_mask(area::correctness),
                    rule_source::scenes,
                    "A Foliage Type collides by its trunk or its convex hull, but its mesh's compile measured neither: "
                    "it measures none for a mesh with bones or morph targets, and no hull for a flat mesh. Bodies and "
                    "characters pass through its plants.",
                    "Give the type a mesh without bones or morph targets, a Convex type a mesh with volume, or set its "
                    "Collision to None.",
                    {},
                    false});
    list.push_back({rules::FOLIAGE_DISTANCE_SCALE,
                    "Foliage Drawn Farther Than Its Types Ask",
                    severity::info,
                    to_mask(area::gpu),
                    rule_source::scenes,
                    "A Foliage component's Distance Scale draws its plants farther than their types ask: every level "
                    "of detail and the Cull Screen Size move out with it, so the far field holds more plants at finer "
                    "levels. A phone or a browser has less time for each plant than a desktop.",
                    "Bring the component's Distance Scale down to 1, and let the Foliage Types whose plants must "
                    "reach farther say so with a smaller Cull Screen Size of their own.",
                    {{thresholds::MAX_DISTANCE_SCALE,
                      "Largest Distance Scale",
                      "percent",
                      "Foliage components whose Distance Scale is above this share of 1 are reported; 0 reports none.",
                      {0, 100, 100}}},
                    true});
    list.push_back({rules::FOLIAGE_CULL_SIZE,
                    "Foliage Type Drawn Down to a Small Size",
                    severity::info,
                    to_mask(area::gpu),
                    rule_source::scenes,
                    "A Foliage Type has no Max Distance and a Cull Screen Size below what the platform allows, so its "
                    "plants are drawn until they cover very little of the screen. Each far plant costs an instance, "
                    "its vertices and its shadow while it shows as a few pixels.",
                    "Raise the type's Cull Screen Size, or give it a Max Distance.",
                    {{thresholds::MIN_CULL_SIZE,
                      "Smallest Cull Screen Size",
                      "thousandths of the screen's height",
                      "Foliage Types without a Max Distance whose Cull Screen Size is below this are reported; 0 "
                      "reports none.",
                      {0, 10, 5}}},
                    true});
    list.push_back({rules::MESH_HEAVY_MORPHS,
"Heavy Morph Targets",
                    severity::info,
                    to_mask(area::memory) | to_mask(area::cpu),
                    rule_source::assets,
                    "A mesh whose morph targets hold more delta data than the platform's guideline, or move more "
                    "vertices than the web's guideline. Without compute shaders (WebGL 2) the CPU deforms them, and "
                    "every frame a weight changes it rebuilds and uploads every vertex they move.",
                    "Raise Morph Threshold in the model's import settings, remove the targets nothing uses in the "
                    "modelling tool, or keep the morphed part (a head) a mesh of its own so fewer vertices morph.",
                    {{thresholds::MORPH_BYTES,
                      "Morph data",
                      "bytes",
                      "Meshes whose morph targets hold more delta data than this are reported.",
                      {32 * MIB, 4 * MIB, 4 * MIB}},
                     {thresholds::MORPHED_VERTICES,
                      "Morphed vertices",
                      "vertices",
                      "Meshes whose morph targets move more vertices than this are reported. At 0 none are.",
                      {0, 0, 15000}}},
                    true});
    list.push_back({rules::MESH_MISSING_TEXTURE,
                    "Model With Missing Textures",
                    severity::warning,
                    to_mask(area::quality) | to_mask(area::correctness),
                    rule_source::assets,
                    "A model whose materials name textures its import did not find, at their paths or by their names in the "
                    "model's folder and the texture folders above it. The materials draw without them.",
                    "Put the textures beside the model or in a Textures folder above it and Reimport the model. Ignore the "
                    "issue when the model's materials were given their textures by hand.",
                    {},
                    true});
    list.push_back({rules::DESTRUCTIBLE_MANY_PIECES,
                    "Destructible Cut Into Many Pieces",
                    severity::info,
                    area::memory | area::cpu | area::load_time,
                    rule_source::assets,
                    "A destructible a build cuts into more pieces than the platform's guideline. Every piece keeps a "
                    "collision hull and its bonds in memory and loads with the asset, the broken object's mesh moves a "
                    "bone for each piece, and each part that breaks off is a body the physics steps, up to Physics > "
                    "Max Debris Bodies across the scene. A phone's or a browser's processor has less time for them than "
                    "a desktop's.",
                    "Lower Pieces in the asset's recipe (Rings and Sectors for the Radial pattern, Slices for Slices, a "
                    "larger Brick Size for Bricks), or raise its Min Piece Volume so the smallest pieces join their "
                    "neighbours. A profile's Physics > Max Destructible Pieces has its deploy cut every destructible "
                    "into no more.",
                    {{thresholds::MAX_PIECES,
                      "Most pieces",
                      "pieces",
                      "Destructibles cut into more pieces than this are reported. At 0 none are.",
                      {2000, deployment::PHONE_MAX_DESTRUCTIBLE_PIECES, deployment::PHONE_MAX_DESTRUCTIBLE_PIECES}}},
                    true});
    list.push_back({rules::DESTRUCTIBLE_OPEN_MESH,
                    "Destructible Model With Holes",
                    severity::warning,
                    area::quality | area::correctness,
                    rule_source::assets,
                    "A destructible whose model has holes: edges with a face on one side only. Where the model is open "
                    "the cut cannot tell its inside from its outside, so pieces can lack faces and show through, and a "
                    "piece that is not closed takes its mass from its collision hull.",
                    "Close the model's holes in the modelling tool and import it again, or pick a closed model for the "
                    "recipe's Model.",
                    {},
                    false});
    list.push_back({rules::DUPLICATE_FILES,
                    "Duplicate Asset Files",
                    severity::info,
                    area::download | area::memory,
                    rule_source::assets,
                    "Asset files with the same bytes. Each copy is an asset of its own: each compiles, and each that "
                    "the game uses ships and loads on its own.",
                    "Keep one copy, point what uses the others at it, and delete the others.",
                    {{thresholds::MIN_FILE_BYTES,
                      "Smallest reported file",
                      "bytes",
                      "Duplicates smaller than this are not reported.",
                      {64 * 1024, 64 * 1024, 64 * 1024}}},
                    false});

    // Settings, judged per profile.
    list.push_back({rules::COSTLIER_THAN_START,
                    "Setting Costlier Than the Platform's Start",
                    severity::warning,
                    area::gpu | area::memory,
                    rule_source::settings,
                    "A profile allows a more expensive rendering setting than a new profile of its platform starts "
                    "with. The engine starts phone and browser profiles without the features those devices cannot "
                    "afford at frame rate.",
                    "Use the platform's starting value, unless the game needs the feature and measures fine on its "
                    "slowest target device.",
                    {},
                    true});
    list.push_back({rules::TEXTURE_DEFAULT_UNCOMPRESSED,
                    "Textures Uncompressed by Default",
                    severity::warning,
                    area::memory | area::download,
                    rule_source::settings,
                    "The profile's default texture compression is None, so every texture left on Project Default is "
                    "stored uncompressed.",
                    "Set Assets > Textures > Default Compression to Normal, and set None only on the textures that need "
                    "it.",
                    {},
                    true});
    list.push_back({rules::AUDIO_DEFAULT_UNCOMPRESSED,
                    "Audio Uncompressed by Default",
                    severity::info,
                    to_mask(area::download),
                    rule_source::settings,
                    "The profile's default audio compression is None, so every lossless clip left on Project Default "
                    "ships as its own bytes.",
                    "Set Assets > Audio > Default Compression to Normal.",
                    {},
                    true});
    list.push_back({rules::SMALL_MESHES_FROM_CLUSTERS,
                    "Small Meshes Drawn From Clusters",
                    severity::info,
                    area::cpu | area::gpu,
                    rule_source::settings,
                    "The project draws submeshes of fewer triangles from clusters than a new project does. Each copy of them "
                    "takes a draw call of its own then, while copies that draw LODs share one, so thousands of small props "
                    "can take twice the time.",
                    "Keep the lower value when most of the project's small models stand in a scene once or a few times. "
                    "Otherwise set Assets > Meshes > Default Min Cluster Triangles back to 4096, and lower Min Cluster "
                    "Triangles in the import settings of the models that gain from it.",
                    {},
                    true});
    list.push_back({rules::PHYSICS_RATE,
                    "High Physics Rate",
                    severity::info,
                    to_mask(area::cpu),
                    rule_source::settings,
                    "The physics steps more often than the guideline. Each step simulates every body again, so at 60 "
                    "frames a second a 240 Hz rate costs four steps a frame.",
                    "Raise Physics > Fixed Timestep (0.02 s steps 50 times a second), unless fast bodies tunnel at it.",
                    {{thresholds::MAX_RATE,
                      "Steps a second",
                      "Hz",
                      "Fixed timesteps that step more often than this are reported.",
                      {120, 120, 120}}},
                    true});
    list.push_back({rules::PHYSICS_SLOW_MOTION,
                    "Physics Slows Down With the Frame Rate",
                    severity::info,
                    to_mask(area::correctness),
                    rule_source::settings,
                    "One frame runs at most Physics > Max Fixed Steps physics steps. A frame longer than they cover drops "
                    "the rest of its time, so physics and OnFixedUpdate run in slow motion while the frame rate is low.",
                    "Raise Physics > Max Fixed Steps. 8 steps of 0.02 s keep up down to about 6 frames a second.",
                    {{thresholds::FRAME_RATE,
                      "Frame rate",
                      "FPS",
                      "Profiles whose physics already slows down above this frame rate are reported.",
                      {15, 15, 15}}},
                    true});
    list.push_back({rules::AUDIO_VOICES,
                    "Many Sounds at Once",
                    severity::info,
                    to_mask(area::cpu),
                    rule_source::settings,
                    "The project lets more sounds play at once than the guideline. Each one is resampled, placed and "
                    "mixed all the time it plays.",
                    "Lower Audio > Max Voices. The sounds that matter least, by priority and then by loudness, go "
                    "unheard first.",
                    {{thresholds::MAX_VOICES,
                      "Voices",
                      "",
                      "Profiles that let more sounds play at once are reported.",
                      {256, 64, 64}}},
                    true});
    list.push_back({rules::WEB_PHONES_RUN_PROFILE,
                    "Phones Run a Web Profile's Own Settings",
                    severity::info,
                    to_mask(area::gpu),
                    rule_source::settings,
                    "The web profile runs its own settings in the browsers of phones and tablets too, whose graphics "
                    "processors draw a computer's frame several times slower.",
                    "Turn on Lower Settings On Phones in the profile's Deploy settings, unless the game measures fine on "
                    "the slowest phone it targets.",
                    {},
                    true});

    // Scripts: what code reachable from the update methods does every time it runs.
    // What every script rule's finding means and does not: static analysis sees what code can run, not how often.
    const std::string reach_note =
        " The analysis follows the project's own calls from the update methods and the coroutines. It leaves out "
        "error paths (code that throws, a catch, or a branch that reports with Log.Warning or Log.Error) and the "
        "one-time setup of a field that starts empty. It cannot tell how often a call runs: code behind a "
        "condition, such as a level-up, may run rarely.";
    const auto code_rule = [&list, &reach_note](const char* id,
                                                const char* title,
                                                severity level,
                                                area_mask areas,
                                                const char* description,
                                                const char* advice)
    {
        list.push_back({id, title, level, areas, rule_source::code, description + reach_note, advice, {}, false});
    };
    code_rule(rules::CODE_FIND_ENTITY,
              "Entity Search in Update",
              severity::warning,
              area::cpu | area::memory,
              "Code reachable from an update method finds entities by name, tag or component (Scene.FindEntityByName, "
              "FindEntitiesByTag, FindEntitiesWithComponent). Each call walks every entity of the scene, and the forms "
              "that return several allocate an array.",
              "Find the entity once in OnStart and keep it in a field.");
    code_rule(rules::CODE_CAST_ALL,
              "Allocating Physics Query in Update",
              severity::warning,
              area::memory | area::cpu,
              "Code reachable from an update method calls a physics query that returns every hit (RaycastAll, "
              "SphereCastAll, BoxCastAll, CapsuleCastAll) or every overlap. Each call allocates a new array, which "
              "the garbage collector must later free.",
              "Call its NonAlloc form with an array the script keeps: RaycastNonAlloc, SphereOverlapNonAlloc.");
    code_rule(rules::CODE_LINQ,
              "LINQ in Update",
              severity::warning,
              area::memory | area::cpu,
              "Code reachable from an update method uses LINQ (System.Linq). Its queries allocate enumerators and "
              "delegates on every call.",
              "Write the query as a loop, or compute it outside the update and keep the result.");
    code_rule(rules::CODE_CLOSURE,
              "Closure Allocation in Update",
              severity::info,
              to_mask(area::memory),
              "Code reachable from an update method creates a lambda or delegate that is not cached: each run "
              "allocates the delegate, and the object holding the variables it captures.",
              "Create the delegate once and keep it in a field, or pass what it needs as arguments.");
    code_rule(rules::CODE_BOXING,
              "Boxing in Update",
              severity::info,
              to_mask(area::memory),
              "Code reachable from an update method converts a value type (a number, a vector, a struct) to "
              "object or an interface, which allocates a box each time.",
              "Use a generic or typed overload, or convert the value once outside the update.");
    code_rule(rules::CODE_STRING,
              "String Building in Update",
              severity::info,
              to_mask(area::memory),
              "Code reachable from an update method builds strings (concatenation, interpolation, Format). Each "
              "result is a new string to collect.",
              "Build the string only when what it shows changes, and keep it.");
    code_rule(rules::CODE_ARRAY,
              "Array Allocation in Update",
              severity::info,
              to_mask(area::memory),
              "Code reachable from an update method allocates a new array each time it runs, including the array "
              "a params argument is passed in.",
              "Allocate the array once and reuse it.");
    code_rule(rules::CODE_OBJECT,
              "Object Allocation in Update",
              severity::info,
              to_mask(area::memory),
              "Code reachable from an update method creates a class instance (new) each time it runs; it becomes "
              "garbage to collect.",
              "Create it once and reuse it, or make it a struct when it is small and short-lived.");
    code_rule(rules::CODE_REFLECTION,
              "Reflection in Update",
              severity::warning,
              area::cpu | area::memory,
              "Code reachable from an update method uses reflection (System.Reflection, Type.GetMethod, "
              "Activator.CreateInstance). Each lookup searches metadata and allocates.",
              "Look the member up once and keep it, or call it directly.");
    code_rule(rules::CODE_LOG,
              "Logging in Update",
              severity::info,
              area::cpu | area::memory,
              "Code reachable from an update method writes routine lines to the log with Log.Trace or Log.Info. Each "
              "line formats a string and goes through the log's sinks, in the built game too. Log.Warning and "
              "Log.Error are not reported: they report problems, and their branches count as error paths.",
              "Log only when something changes, or remove the line once the code works.");
    code_rule(rules::CODE_ALLOCATING_CALL,
              "Allocating Engine Call in Update",
              severity::info,
              to_mask(area::memory),
              "Code reachable from an update method calls an engine member that makes a new object: a property that "
              "returns a new string or array (Entity.name, TransformComponent.children) or a method that returns its "
              "results in a new array (Entity.GetComponents). The analysis reads the engine's script library to tell, "
              "and says whether every call allocates or only calls that take some of its paths; what the engine "
              "makes once and keeps is not reported.",
              "Read the value once and keep it while it stays the same, or use a form that fills a list the script "
              "keeps.");
    code_rule(rules::CODE_INSTANTIATE,
              "Instantiation in Update",
              severity::info,
              area::cpu | area::memory,
              "Code reachable from an update method makes entities (Scene.Instantiate, CloneEntity, CreateEntity) "
              "or adds components (Entity.AddComponent). Each one creates components and scripts, loads what they "
              "reference, and later costs a destroy; done in bursts it shows as frame spikes.",
              "Make a pool of the entities ahead of time, in OnStart or a loading screen, and enable and disable "
              "them instead of making and destroying them.");
    code_rule(rules::CODE_ASSET_LOOKUP,
              "Asset Lookup by Key in Update",
              severity::warning,
              to_mask(area::cpu),
              "Code reachable from an update method looks up an asset by its key (Assets.GetAsset with a string). "
              "Each call finds the key in the asset database, and the first call may load the asset on the spot.",
              "Look the asset up once in OnStart, or make it a field the Inspector sets, and keep the handle.");
    code_rule(rules::CODE_INTERFACE_ENUMERATION,
              "Enumeration Through an Interface in Update",
              severity::info,
              to_mask(area::memory),
              "Code reachable from an update method loops over a collection through IEnumerable (a foreach over a "
              "parameter or field typed as an interface). The enumerator of a List or Dictionary is a struct when "
              "the loop sees the concrete type, but through the interface it is boxed: each loop allocates.",
              "Type the variable as the concrete collection (List, array), or loop with an index.");
    code_rule(rules::CODE_LOCAL_TIME,
              "Local Time in Update",
              severity::info,
              to_mask(area::cpu),
              "Code reachable from an update method reads DateTime.Now or DateTime.Today. Each read converts the "
              "clock to the local time zone, which costs far more than reading the clock.",
              "Use Time for game time, or DateTime.UtcNow for wall-clock time.");
    code_rule(rules::CODE_GC_COLLECT,
              "Forced Garbage Collection in Update",
              severity::warning,
              area::cpu | area::memory,
              "Code reachable from an update method calls GC.Collect. A full collection pauses the game while it "
              "walks every managed object, which is a frame spike each time it runs.",
              "Remove the call, or make it only at a loading screen or another moment a pause cannot be seen.");
    code_rule(rules::CODE_BLOCKING_WAIT,
              "Blocking Wait in Update",
              severity::warning,
              to_mask(area::cpu),
              "Code reachable from an update method waits on the main thread: Thread.Sleep, Thread.Join, Task.Wait "
              "or Task.Result. The frame cannot finish until the wait ends, so each one stalls the game.",
              "Await the task in an async method or a coroutine, or check IsCompleted each frame and read the "
              "result once it is done.");
    code_rule(rules::CODE_FILE_ACCESS,
              "File Access in Update",
              severity::warning,
              area::cpu | area::load_time,
              "Code reachable from an update method reads or writes files (System.IO.File, Directory, a FileStream "
              "or a stream reader or writer opened on a path). Each access waits on the storage device, which "
              "takes far longer on a phone than on a desktop.",
              "Read the file once when the scene loads and keep what it holds, and write saves at checkpoints or "
              "from a background task.");
    list.push_back({rules::CODE_EMPTY_UPDATE,
                    "Empty Update Method",
                    severity::info,
                    to_mask(area::cpu),
                    rule_source::code,
                    "A script overrides an update method with an empty body, or one that only calls the base method. "
                    "The engine calls every overridden update method once a frame for each enabled instance.",
                    "Delete the empty method.",
                    {},
                    false});
    return list;
}

} // namespace

auto get_rules() -> const std::vector<rule>&
{
    static const std::vector<rule> all = make_rules();
    return all;
}

auto find_rule(const std::string& id) -> const rule*
{
    const auto& all = get_rules();
    const auto found = std::find_if(all.begin(),
                                    all.end(),
                                    [&id](const rule& item)
                                    {
                                        return item.id == id;
                                    });
    return found != all.end() ? &*found : nullptr;
}

auto get_fix_label(const std::string& fix_id) -> const char*
{
    if(fix_id == fixes::COMPRESS_TEXTURE)
    {
        return "Compress the texture";
    }
    if(fix_id == fixes::LIMIT_TEXTURE_SIZE)
    {
        return "Lower the texture's Max Size";
    }
    if(fix_id == fixes::GENERATE_MIPS)
    {
        return "Generate mipmaps";
    }
    if(fix_id == fixes::SET_NORMAL_Y_DOWN)
    {
        return "Set Normal Y to Down";
    }
    if(fix_id == fixes::SET_NORMAL_Y_UP)
    {
        return "Set Normal Y to Up";
    }
    if(fix_id == fixes::COMPRESS_AUDIO)
    {
        return "Compress the clip";
    }
    if(fix_id == fixes::FORCE_MONO)
    {
        return "Force the clip to mono";
    }
    if(fix_id == fixes::GENERATE_LODS)
    {
        return "Generate LODs";
    }
    if(fix_id == fixes::USE_PRESERVE_AREA)
    {
        return "Turn on Preserve Area";
    }
    if(fix_id == fixes::KEEP_ALPHA_COVERAGE)
    {
        return "Keep Alpha Coverage";
    }
    if(fix_id == fixes::SET_COLOR_SPACE_SRGB)
    {
        return "Set Color Space to sRGB";
    }
    if(fix_id == fixes::BAKE_IMPOSTOR)
    {
        return "Bake the impostor";
    }
if(fix_id == fixes::USE_PLATFORM_START)
    {
        return "Use the platform's starting value";
    }
    if(fix_id == fixes::REMOVE_CONTENT_RULE)
    {
        return "Remove the rule";
    }
    return "";
}

} // namespace unravel::audit
