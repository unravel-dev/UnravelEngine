/*
 * Validation suite for texture descs, gfx::render_view's texture access, its transient entries
 * and the shared transient pool.
 *
 * Runs inside the unravel-tests runner:
 *   cmake --build <build-dir> --target tests
 *   <build-dir>/bin/unravel-tests --suite "render view"
 *
 * The suite brings up bgfx on the Noop renderer for its own duration: texture handles are
 * real, nothing reaches a device.
 *
 * What it pins:
 *   - a texture built from a desc reports that desc back, and the size-based constructors
 *     build the same textures through it (2D array, 3D, cube);
 *   - desc comparison is exact where bgfx's own info is not: a 1x1 texture asked for with mips
 *     has one level but still matches its desc, and a one-slice volume stays a volume;
 *   - tex_acquire(id, desc) builds once, rebuilds only when the desc changes, and runs its
 *     creation callback only on a (re)build; tex_find() sees what it built;
 *   - a texture stored in a slot is found and kept by an equal desc; framebuffers are found, and
 *     their attachment check catches a texture rebuilt at the same size;
 *   - a transient entry is found by name until its view's run ends, a repeat acquire returns the
 *     same texture, and a desc change borrows another without lending the first again in the run;
 *   - a texture another view's run holds is not lent; once that run ends any view gets it back;
 *   - a publication is found by name until the run ends and leaves the published texture alone;
 *   - a transient frame buffer comes back from the cache for the same attachments, and the cache
 *     does not keep its textures from being lent;
 *   - a transient frame buffer held past its run keeps its texture from being lent until dropped;
 *   - a reflection probe's capture cube stays its own for the bake cycle and is lent to the next
 *     probe once the cycle ends;
 *   - free pool textures and frame buffers expire after the idle window, held ones never do, and
 *     an expiring frame buffer lets its textures expire in the same call;
 *   - a run scope marks a run as recording while it lives, nested scopes included;
 *   - work a run can go without gets render pass ids only while a run's own 512 stay free;
 *   - a run starts with the frame submitted first when fewer render pass ids are left than the
 *     largest run of this frame and the last took, and with the frame as it is when enough are
 *     left; a nested run never submits it, and a large run stops counting two frames later.
 */

#include "../tests.h"

#include <graphics/graphics.h>
#include <graphics/render_pass.h>
#include <graphics/render_view.h>
#include <graphics/texture_pool.h>

#include <engine/rendering/ecs/components/reflection_probe_component.h>

#include <cstdio>
#include <memory>
#include <string>

using namespace unravel::test;

using namespace unravel;

namespace
{

/// Small enough to be cheap, large enough for a real mip chain.
constexpr std::uint32_t TEST_TEXTURE_SIZE = 64;

/// A plain compute target, the most common desc in the pipeline.
auto make_compute_desc() -> gfx::texture_desc
{
    return gfx::texture_desc{.size = {TEST_TEXTURE_SIZE, TEST_TEXTURE_SIZE},
                             .format = bgfx::TextureFormat::RGBA16F,
                             .flags = BGFX_TEXTURE_COMPUTE_WRITE};
}

void test_desc_round_trips_through_the_texture()
{
    const gfx::texture_desc desc{.size = {TEST_TEXTURE_SIZE, TEST_TEXTURE_SIZE / 2},
                                 .format = bgfx::TextureFormat::R16F,
                                 .flags = BGFX_TEXTURE_RT | BGFX_SAMPLER_U_CLAMP,
                                 .has_mips = true,
                                 .layers = 3};
    const gfx::texture tex(desc);
    check(tex.is_valid(), "desc texture: created");
    check(tex.get_desc() == desc, "desc texture: reports its desc");
    check(tex.info.width == TEST_TEXTURE_SIZE && tex.info.height == TEST_TEXTURE_SIZE / 2,
                      "desc texture: info size");
    check(tex.info.numLayers == 3 && tex.info.numMips > 1, "desc texture: info layers and mips");
    check(tex.info.format == bgfx::TextureFormat::R16F && tex.flags == desc.flags,
                      "desc texture: info format and flags");
}

void test_size_constructors_build_through_the_desc()
{
    const std::uint16_t size = TEST_TEXTURE_SIZE;
    const gfx::texture plane(size, size, false, 2, bgfx::TextureFormat::RGBA8, BGFX_TEXTURE_RT);
    const gfx::texture_desc plane_desc{.size = {size, size},
                                       .format = bgfx::TextureFormat::RGBA8,
                                       .flags = BGFX_TEXTURE_RT,
                                       .layers = 2};
    check(plane.get_desc() == plane_desc, "2D constructor: desc");
    const gfx::texture volume(size, size, 1, false, bgfx::TextureFormat::R8, BGFX_TEXTURE_COMPUTE_WRITE);
    check(volume.get_desc().kind == gfx::texture_kind::tex_3d, "3D constructor: one slice stays a volume");
    check(volume.get_desc().depth == 1 && volume.info.depth == 1, "3D constructor: depth");
    const gfx::texture cube(size, true, 1, bgfx::TextureFormat::RGBA16F, BGFX_TEXTURE_RT);
    check(cube.get_desc().kind == gfx::texture_kind::tex_cube, "cube constructor: kind");
    check(cube.get_desc().size == usize32_t(size, size), "cube constructor: square size");
    check(cube.info.cubeMap && cube.info.depth == 1, "cube constructor: info describes faces");
}

void test_desc_comparison_is_exact()
{
    const gfx::texture_desc single_texel{.size = {1, 1}, .format = bgfx::TextureFormat::RGBA32F, .has_mips = true};
    const auto tex = std::make_shared<gfx::texture>(single_texel);
    check(tex->info.numMips == 1, "1x1 with mips: bgfx gives one level");
    check(!gfx::needs_recreate(tex, single_texel), "1x1 with mips: still matches its desc");
    auto other_format = single_texel;
    other_format.format = bgfx::TextureFormat::RGBA16F;
    check(gfx::needs_recreate(tex, other_format), "needs_recreate: format change");
    auto other_flags = single_texel;
    other_flags.flags = BGFX_TEXTURE_COMPUTE_WRITE;
    check(gfx::needs_recreate(tex, other_flags), "needs_recreate: flags change");
    check(gfx::needs_recreate(nullptr, single_texel), "needs_recreate: missing texture");
}

void test_acquire_rebuilds_only_on_desc_change()
{
    gfx::render_view rview;
    int created = 0;
    const auto count_creation = [&](const gfx::texture::ptr& /*tex*/)
    {
        ++created;
    };
    const auto desc = make_compute_desc();
    check(rview.tex_find("TARGET") == nullptr, "tex_find: missing key is null");
    const gfx::texture::ptr first = rview.tex_acquire("TARGET", desc, count_creation);
    check(first && first->get_desc() == desc && created == 1, "tex_acquire: builds from the desc");
    const gfx::texture::ptr again = rview.tex_acquire("TARGET", desc, count_creation);
    check(again == first && created == 1, "tex_acquire: same desc keeps the texture");
    check(rview.tex_find("TARGET") == first, "tex_find: sees the acquired texture");
    auto resized = desc;
    resized.size = {TEST_TEXTURE_SIZE / 2, TEST_TEXTURE_SIZE / 2};
    const gfx::texture::ptr rebuilt = rview.tex_acquire("TARGET", resized, count_creation);
    check(rebuilt != first && rebuilt->get_desc() == resized, "tex_acquire: new desc rebuilds");
    check(created == 2, "tex_acquire: callback runs once per build");
    check(rview.tex_find("TARGET") == rebuilt, "tex_acquire: the slot holds the rebuilt texture");
}

void test_slots_and_lookups()
{
    gfx::render_view rview;
    const auto stored = std::make_shared<gfx::texture>(make_compute_desc());
    rview.tex_acquire("ALIAS") = stored;
    check(rview.tex_find("ALIAS") == stored && rview.tex_get("ALIAS") == stored,
                      "tex_find / tex_get: see a texture stored in the slot");
    check(rview.tex_acquire("ALIAS", make_compute_desc()) == stored,
                      "tex_acquire: a stored texture with an equal desc is kept");
    rview.tex_remove("ALIAS");
    check(rview.tex_find("ALIAS") == nullptr, "tex_remove: the name is gone");
    check(rview.fbo_find("MISSING") == nullptr, "fbo_find: missing key is null");
    auto target_desc = make_compute_desc();
    target_desc.flags = BGFX_TEXTURE_RT;
    const gfx::texture::ptr target = rview.tex_acquire("TARGET", target_desc);
    auto fbo = std::make_shared<gfx::frame_buffer>();
    fbo->populate({target});
    rview.fbo_acquire("TARGET") = fbo;
    check(rview.fbo_find("TARGET") == fbo && rview.fbo_get("TARGET") == fbo,
                      "fbo_find / fbo_get: see the stored framebuffer");
    check(!gfx::needs_recreate(fbo, {target}), "fbo attachments: same textures keep the fbo");
    target_desc.format = bgfx::TextureFormat::RGBA8;
    const gfx::texture::ptr rebuilt = rview.tex_acquire("TARGET", target_desc);
    check(gfx::needs_recreate(fbo, {rebuilt}), "fbo attachments: a same-size rebuild is caught");
    check(gfx::needs_recreate(nullptr, {rebuilt}), "fbo attachments: missing fbo");
}

/// A render target.
auto make_target_desc() -> gfx::texture_desc
{
    return gfx::texture_desc{.size = {TEST_TEXTURE_SIZE, TEST_TEXTURE_SIZE},
                             .format = bgfx::TextureFormat::RGBA8,
                             .flags = BGFX_TEXTURE_RT};
}

void test_transient_entries_end_with_the_run()
{
    // Identity is checked through raw pointers: a texture::ptr kept here would itself keep the pool from lending.
    gfx::render_view rview;
    const auto desc = make_compute_desc();
    const gfx::texture* first = rview.tex_acquire_transient("SCRATCH", desc).get();
    check(first && first->get_desc() == desc, "transient: built from the desc");
    check(rview.tex_acquire_transient("SCRATCH", desc).get() == first, "transient: a repeat acquire returns the same texture");
    check(rview.tex_find("SCRATCH").get() == first, "transient: found by name within the run");
    const gfx::texture* other = rview.tex_acquire_transient("OTHER", desc).get();
    check(other && other != first, "transient: two names in one run hold two textures");

    auto changed = desc;
    changed.format = bgfx::TextureFormat::R32F;
    const gfx::texture* replaced = rview.tex_acquire_transient("SCRATCH", changed).get();
    check(replaced != first && rview.tex_find("SCRATCH").get() == replaced,
          "transient: a desc change borrows another texture");
    check(rview.tex_acquire_transient("THIRD", desc).get() != first,
          "transient: a replaced texture is not lent again within the run");
    rview.tex_remove("OTHER");
    check(!rview.tex_find("OTHER"), "transient: a removed entry is not found");
    check(rview.tex_acquire_transient("FOURTH", desc).get() != other,
          "transient: a removed texture is not lent again within the run");

    const auto passes_before_target = gfx::render_pass::get_passes_left();
    const gfx::texture::ptr& target = rview.tex_acquire_transient("TARGET", make_target_desc());
    check(target && target->is_valid(), "transient: a borrowed render target is valid");
    check(gfx::render_pass::get_passes_left() == passes_before_target,
          "transient: borrowing a render target records no pass");

    rview.end_run();
    check(!rview.tex_find("SCRATCH") && !rview.tex_find("THIRD") && !rview.tex_find("TARGET"),
          "transient: entries end with the run");
}

void test_transient_textures_shared_across_views()
{
    const auto desc = make_compute_desc();
    gfx::render_view first_view;
    gfx::render_view second_view;
    const gfx::texture* lent = first_view.tex_acquire_transient("SCRATCH", desc).get();
    check(second_view.tex_acquire_transient("SCRATCH", desc).get() != lent,
          "shared pool: a texture another view's run holds is not lent");
    second_view.end_run();
    first_view.end_run();

    const gfx::texture* again = second_view.tex_acquire_transient("ELSEWHERE", desc).get();
    check(again == lent, "shared pool: once the run ends, another view gets the texture back");
    second_view.end_run();
}

void test_name_switches_between_kept_and_transient()
{
    // A target kept while a later reader asks for it (the scene's depth with an output depth) and transient otherwise.
    const auto desc = make_compute_desc();
    gfx::render_view rview;
    const gfx::texture* kept = rview.tex_acquire("SWITCH", desc).get();
    rview.end_run();
    check(rview.tex_find("SWITCH").get() == kept, "switch: a kept texture outlasts the run");

    rview.tex_remove("SWITCH");
    const gfx::texture* borrowed = rview.tex_acquire_transient("SWITCH", desc).get();
    check(borrowed && rview.tex_find("SWITCH").get() == borrowed, "switch: removed, the name is borrowed for the run");
    rview.end_run();
    check(!rview.tex_find("SWITCH"), "switch: the borrowed texture ends with the run");

    const gfx::texture* kept_again = rview.tex_acquire("SWITCH", desc).get();
    check(kept_again && rview.tex_find("SWITCH").get() == kept_again, "switch: the next run keeps the name again");
    rview.end_run();
    check(rview.tex_find("SWITCH").get() == kept_again, "switch: kept again, it outlasts the run");
}

void test_transient_publication()
{
    gfx::render_view rview;
    const gfx::texture::ptr& history = rview.tex_acquire("HISTORY", make_compute_desc());
    check(!rview.tex_find("RESULT"), "publish: nothing is found before a publication");
    rview.tex_publish("RESULT", history);
    check(rview.tex_find("RESULT") == history, "publish: the published texture is found by name");
    rview.tex_publish("RESULT", nullptr);
    check(!rview.tex_find("RESULT"), "publish: a null publication drops the name");
    rview.tex_publish("RESULT", history);
    rview.end_run();
    check(!rview.tex_find("RESULT"), "publish: a publication ends with the run");
    check(rview.tex_find("HISTORY") == history, "publish: the published kept texture stays");
}

void test_transient_frame_buffer_cache()
{
    const auto desc = make_target_desc();
    gfx::render_view rview;
    const gfx::texture* color = nullptr;
    const gfx::frame_buffer* fbo = nullptr;
    {
        const gfx::texture::ptr& tex = rview.tex_acquire_transient("COLOR", desc);
        const gfx::frame_buffer::ptr& made = rview.fbo_acquire_transient("COLOR", {tex});
        color = tex.get();
        fbo = made.get();
        check(made && made->is_valid() && made->get_texture() == tex, "transient fbo: attached to the textures");
        check(rview.fbo_find("COLOR").get() == fbo, "transient fbo: found by name within the run");
        check(rview.fbo_acquire_transient("COLOR", {tex}).get() == fbo, "transient fbo: a repeat acquire returns it");
    }
    rview.end_run();
    check(!rview.fbo_find("COLOR"), "transient fbo: ends with the run");

    gfx::render_view other_view;
    check(other_view.tex_acquire_transient("ELSEWHERE", desc).get() == color,
          "transient fbo: a cached frame buffer does not keep its texture from being lent");
    other_view.end_run();

    const gfx::texture::ptr& again = rview.tex_acquire_transient("COLOR", desc);
    check(rview.fbo_acquire_transient("COLOR", {again}).get() == fbo,
          "transient fbo: the next run gets the cached frame buffer back");
    rview.end_run();
}

void test_transient_held_past_the_run()
{
    // A probe face: its target outlives the face's run until the copy out of it is recorded.
    const auto desc = make_target_desc();
    gfx::render_view face_view;
    gfx::render_view other_view;
    const gfx::texture* face = nullptr;
    {
        const gfx::frame_buffer::ptr held =
            face_view.fbo_acquire_transient("FACE", {face_view.tex_acquire_transient("FACE", desc)});
        face = held->get_texture().get();
        face_view.end_run();
        check(!face_view.fbo_find("FACE") && !face_view.tex_find("FACE"), "held: the entries end with the run");
        check(other_view.tex_acquire_transient("NEXT", desc).get() != face,
              "held: a frame buffer held past the run keeps its texture from being lent");
        other_view.end_run();
    }
    check(other_view.tex_acquire_transient("NEXT", desc).get() == face, "held: once dropped, the texture is lent again");
    other_view.end_run();
}

void test_probe_capture_cube_lent_for_the_cycle()
{
    reflection_probe_component first;
    reflection_probe_component second;
    const gfx::texture* cube = first.acquire_capture_cube().get();
    check(cube && cube->get_desc().kind == gfx::texture_kind::tex_cube, "capture cube: borrowed as a cube");
    check(first.acquire_capture_cube().get() == cube, "capture cube: the same cube for the whole cycle");
    check(second.acquire_capture_cube().get() != cube, "capture cube: another probe's cycle does not get it");
    second.release_capture_cube();
    first.release_capture_cube();
    check(second.acquire_capture_cube().get() == cube, "capture cube: once the cycle ends, the next probe gets it");
    second.release_capture_cube();
}

void test_pool_expires_free_entries()
{
    gfx::texture_pool pool;
    const auto desc = make_target_desc();
    const std::uint32_t frame = gfx::get_render_frame();
    const auto window = gfx::texture_pool::default_max_idle_frames;
    gfx::texture::ptr held = pool.acquire(desc);
    gfx::texture::ptr attached = pool.acquire(desc);
    check(pool.get_entry_count() == 2, "pool: two entries");
    pool.acquire_frame_buffer({{.texture = attached}});
    check(pool.get_frame_buffer_count() == 1, "pool: the frame buffer is cached");
    attached.reset();
    pool.release_unused(frame + window);
    check(pool.get_entry_count() == 2 && pool.get_frame_buffer_count() == 1, "pool: free entries survive the window");
    pool.release_unused(frame + window + 1);
    check(pool.get_frame_buffer_count() == 0, "pool: a free frame buffer expires past the window");
    check(pool.get_entry_count() == 1, "pool: its texture expires in the same call");
    pool.release_unused(frame + window * 100);
    check(pool.get_entry_count() == 1, "pool: a held texture never expires");
    held.reset();
    pool.clear();
    check(pool.get_entry_count() == 0, "pool: clear drops every entry");
}

/// The ids a run takes in the run scope cases: more than half the frame's, so two cannot share a frame.
constexpr std::uint32_t LARGE_RUN_PASSES = 2200;

/// Hands out @p count render pass ids.
void take_render_pass_ids(std::uint32_t count)
{
    for(std::uint32_t i = 0; i < count; ++i)
    {
        const gfx::render_pass pass("Run Scope Test");
    }
}

void test_run_scope_marks_recording()
{
    gfx::render_pass::reset();
    check(!gfx::is_recording_run(), "run scope: nothing records before a run");
    {
        const gfx::render_pass::run_scope outer;
        check(gfx::is_recording_run(), "run scope: a run records");
        {
            const gfx::render_pass::run_scope inner;
            check(gfx::is_recording_run(), "run scope: a nested run records");
        }
        check(gfx::is_recording_run(), "run scope: the outer run still records after a nested one");
    }
    check(!gfx::is_recording_run(), "run scope: nothing records after the run");
}

void test_run_scope_submits_between_runs()
{
    gfx::render_pass::reset();
    {
        const gfx::render_pass::run_scope large;
        take_render_pass_ids(LARGE_RUN_PASSES);
    }
    const std::uint32_t frame_after_large = gfx::get_render_frame();
    {
        const gfx::render_pass::run_scope second;
        check(gfx::get_render_frame() != frame_after_large,
              "run scope: a run with fewer ids left than the largest run submits the frame first");
        check_eq(gfx::render_pass::get_pass_count(), 0, "run scope: the run starts from the first id");
        take_render_pass_ids(LARGE_RUN_PASSES);
        const std::uint32_t frame_before_nested = gfx::get_render_frame();
        {
            const gfx::render_pass::run_scope nested;
            check(gfx::get_render_frame() == frame_before_nested, "run scope: a nested run never submits the frame");
        }
    }

    gfx::render_pass::reset();
    const std::uint32_t frame_with_room = gfx::get_render_frame();
    {
        const gfx::render_pass::run_scope roomy;
        check(gfx::get_render_frame() == frame_with_room, "run scope: a run with ids enough leaves the frame");
    }

    // Two frames later the large runs no longer count: the estimate is back to its floor.
    gfx::render_pass::reset();
    gfx::render_pass::reset();
    take_render_pass_ids(LARGE_RUN_PASSES);
    const std::uint32_t frame_after_decay = gfx::get_render_frame();
    {
        const gfx::render_pass::run_scope after_decay;
        check(gfx::get_render_frame() == frame_after_decay,
              "run scope: a large run two frames back no longer makes a run submit the frame");
    }
    gfx::render_pass::reset();
}

void test_spare_passes_keep_a_runs_own()
{
    constexpr std::uint32_t RUN_PASSES = 512;
    constexpr std::uint32_t WANTED = 12;
    gfx::render_pass::reset();
    check(gfx::render_pass::can_spare_passes(WANTED), "spare passes: a fresh frame has them");
    take_render_pass_ids(gfx::render_pass::get_passes_left() - (RUN_PASSES + WANTED));
    check(gfx::render_pass::can_spare_passes(WANTED), "spare passes: the last ones above a run's own");
    take_render_pass_ids(1);
    check(!gfx::render_pass::can_spare_passes(WANTED), "spare passes: none once they would cut into a run's own");
    gfx::render_pass::reset();
}

} // namespace

// ---------------------------------------------------------------------------------

void run_render_view_suite(rtti::context& /*ctx*/)
{
    bgfx::Init init;
    init.type = bgfx::RendererType::Noop;
    if(!gfx::init(init))
    {
        check(false, "bgfx initialises on the Noop renderer");
        gfx::shutdown();
        return;
    }
    RUN_CASE(test_desc_round_trips_through_the_texture());
    RUN_CASE(test_size_constructors_build_through_the_desc());
    RUN_CASE(test_desc_comparison_is_exact());
    RUN_CASE(test_acquire_rebuilds_only_on_desc_change());
    RUN_CASE(test_slots_and_lookups());
    RUN_CASE(test_transient_entries_end_with_the_run());
    RUN_CASE(test_transient_textures_shared_across_views());
    RUN_CASE(test_name_switches_between_kept_and_transient());
    RUN_CASE(test_transient_publication());
    RUN_CASE(test_transient_frame_buffer_cache());
    RUN_CASE(test_transient_held_past_the_run());
    RUN_CASE(test_probe_capture_cube_lent_for_the_cycle());
    RUN_CASE(test_pool_expires_free_entries());
    RUN_CASE(test_run_scope_marks_recording());
    RUN_CASE(test_run_scope_submits_between_runs());
    RUN_CASE(test_spare_passes_keep_a_runs_own());
    gfx::shutdown();
}

REGISTER_TEST_SUITE("render view", run_render_view_suite)
