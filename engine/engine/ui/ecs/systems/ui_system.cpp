#include "ui_system.h"
#include "../../rmlui/RmlUi_Backend_Engine.h"
#include "../../rmlui/RmlUi_SystemInterface.h"
#include "../../rmlui/RmlUi_FileInterface.h"
#include "../../rmlui/RmlUi_RenderInterface.h"
#include "../components/ui_document_component.h"
#include "../../ui_data_transforms.h"
#include "../../ui_element_handles.h"
#include <engine/defaults/engine_asset_keys.h>
#include "entt/entity/fwd.hpp"
#include "filesystem/filesystem.h"
#include "glm/ext/scalar_constants.hpp"
#include "glm/gtc/epsilon.hpp"
#include "hpp/small_vector.hpp"
#include "hpp/string_view.hpp"

#include <engine/events.h>
#include <engine/play_mode.h>
#include <engine/input/input.h>
#include <engine/rendering/renderer.h>
#include <engine/rendering/camera.h>
#include <engine/rendering/ecs/components/camera_component.h>
#include <engine/rendering/ecs/systems/rendering_system.h>
#include <engine/ecs/components/transform_component.h>

#include <logging/logging.h>

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/FileInterface.h>
#include <RmlUi/Core/StreamMemory.h>
#include <RmlUi/Core/StyleSheetContainer.h>
#include <RmlUi/Debugger/Debugger.h>
#include <RmlUi/Core.h>

#include <engine/ecs/ecs.h>
#include <engine/engine.h>
#include <engine/profiler/profiler.h>
#include <math/math.h>

#include <string_utils/utils.h>
#include <engine/assets/impl/asset_extensions.h>

#include <graphics/texture.h>
#include <graphics/graphics.h>

#include <algorithm>
#include <limits>
#include <vector>

namespace unravel
{
namespace
{
/// Size of a screen-space context created before any host has sized the game view.
constexpr int SCREEN_SPACE_PLACEHOLDER_WIDTH = 1024;
constexpr int SCREEN_SPACE_PLACEHOLDER_HEIGHT = 768;

    uint64_t next_context_id = 0;

    constexpr hpp::string_view DATA_MODEL_ATTRIBUTE = "data-model";
    constexpr const char* WHITESPACE = " \t\r\n";
    constexpr char APOSTROPHE = '\'';

    /// The names in the document's data-model attributes, read from its markup.
    auto collect_data_model_names(const std::string& rml) -> std::vector<std::string>
    {
        std::vector<std::string> names;
        const auto find_attribute = [&](size_t from)
        {
            return rml.find(DATA_MODEL_ATTRIBUTE.data(), from, DATA_MODEL_ATTRIBUTE.size());
        };
        for(auto pos = find_attribute(0); pos != std::string::npos; pos = find_attribute(pos + DATA_MODEL_ATTRIBUTE.size()))
        {
            auto cursor = rml.find_first_not_of(WHITESPACE, pos + DATA_MODEL_ATTRIBUTE.size());
            if(cursor == std::string::npos || rml[cursor] != '=')
            {
                continue;
            }
            cursor = rml.find_first_not_of(WHITESPACE, cursor + 1);
            if(cursor == std::string::npos || (rml[cursor] != '"' && rml[cursor] != APOSTROPHE))
            {
                continue;
            }
            const auto end = rml.find(rml[cursor], cursor + 1);
            if(end != std::string::npos && end > cursor + 1)
            {
                names.emplace_back(rml.substr(cursor + 1, end - cursor - 1));
            }
        }
        return names;
    }

    /// Creates the data models the document names, before it loads: its views bind to them while
    /// loading. Variables may be missing (scripts bind them later); views show defaults until then.
    void create_document_data_models(Rml::Context& context, const std::string& rml)
    {
        auto existing = context.GetDataModels();
        for(const auto& name : collect_data_model_names(rml))
        {
            // A name can appear more than once (a comment quoting the attribute): create it once.
            if(existing.find(name) == existing.end())
            {
                existing.emplace(name, context.CreateDataModel(name, nullptr, true));
            }
        }
    }

    auto remove_context(Rml::Context* context, Rml::Context*& debug_target_context) -> void
    {
        if(debug_target_context == context)
        {
            debug_target_context = nullptr;
            Rml::Debugger::SetContext(nullptr);
        }
        if(context)
        {
            Rml::RemoveContext(context->GetName());
            context = nullptr;
        }
    }
}

auto ui_system::init(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    // Connect to engine events (UI update/render is done in rendering_system::render_scene)
    auto& ev = ctx.get_cached<events>();
    ev.on_os_event.connect(sentinel_, 100, this, &ui_system::on_os_event);
    ev.on_frame_begin.connect(sentinel_, this, &ui_system::on_frame_begin);

    // Initialize RmlUi backend
    if(!RmlUi_Backend_Engine::initialize(ctx, "UnravelEngine UI"))
    {
        APPLOG_ERROR("Failed to initialize RmlUi backend");
        return false;
    }
    register_ui_element_handles();
    

    // Create main UI context
    // Get viewport size from renderer
    int width = 1024, height = 768;
    if(ctx.has<renderer>())
    {
        const auto& rend = ctx.get_cached<renderer>();
        const auto& window = rend.get_main_window();
        if(window)
        {
            auto size = window->get_window().get_size_in_pixels();
            width = static_cast<int>(size.w);
            height = static_cast<int>(size.h);
        }
    }
    bool is_deploy_mode = ctx.has<deploy>();

    if(!is_deploy_mode)
    {
        // Create debug context (empty, used for RmlUi debugger)
        debug_context_ = Rml::CreateContext("debug", Rml::Vector2i(width, height));
        if(!debug_context_)
        {
            APPLOG_ERROR("Failed to create RmlUi debug context");
            RmlUi_Backend_Engine::shutdown();
            return false;
        }
        Rml::Debugger::Initialise(debug_context_);
        debug_render_layer_stack_ = std::make_shared<RmlUi_RenderLayerStack>();

    }
    // Register component callbacks
    register_component_callbacks(ctx);

    // Load test UI document
    load_fonts();

    return true;
}

auto ui_system::deinit(rtti::context& ctx) -> bool
{
    APPLOG_TRACE("{}::{}", hpp::type_name_str(*this), __func__);

    auto& ecs_system = ctx.get_cached<ecs>();
    auto& scene = ecs_system.get_scene();
    auto& registry = *scene.registry;

    auto view = registry.view<ui_document_component>();
    for(auto entity : view)
    {
        auto& ui_comp = view.get<ui_document_component>(entity);
        if(ui_comp.context)
        {
            if(ui_comp.document)
            {
                ui_comp.document->Close();
                ui_comp.document = nullptr;
            }
            remove_context(ui_comp.context, debug_target_context_);
            ui_comp.context = nullptr;
        }
    }

    debug_target_context_ = nullptr;
    if(debug_context_)
    {
        remove_context(debug_context_, debug_target_context_);
        debug_context_ = nullptr;
    }
    Rml::Debugger::Shutdown();
    unregister_ui_element_handles();
    RmlUi_Backend_Engine::shutdown();
    APPLOG_INFO("UI system deinitialized successfully");
    return true;
}

void ui_system::update_ui_document_common(entt::handle handle, ui_document_component& ui_comp, bool is_playing)
{
    bool active = handle.all_of<active_component>();
    if(!is_playing && ui_comp.version != ui_comp.asset.version())
    {
        if(ui_comp.document)
        {
            ui_comp.document->Close();
            ui_comp.document = nullptr;
        }
        if(ui_comp.context)
        {
            remove_context(ui_comp.context, debug_target_context_);
            ui_comp.context = nullptr;
        }
    }
    if(!ui_comp.is_loaded() && !ui_comp.closed)
    {
        load_ui_document(handle, ui_comp, false);
    }
    if(!ui_comp.document || !ui_comp.context)
    {
        return;
    }

    bool active_and_enabled = active && ui_comp.is_enabled();
    if(active_and_enabled)
    {
        if(!ui_comp.document->IsVisible())
        {
            ui_comp.document->Show();
        }
    }
    else
    {
        if(ui_comp.document->IsVisible())
        {
            ui_comp.document->Hide();
        }
    }
}                                 


auto world_pointer::project_to_quad(const math::transform& quad,
                                    std::uint32_t width,
                                    std::uint32_t height,
                                    math::vec2& pixel) const -> bool
{
    for(const auto& view : views)
    {
        if(view.view_camera->project_to_quad(view.position, quad, width, height, pixel))
        {
            return true;
        }
    }
    pixel = math::vec2(-1.0f, -1.0f);
    return false;
}

void ui_system::update_world_space_document(rtti::context& ctx, entt::handle handle, ui_document_component& comp,
                                            const world_pointer& pointer, bool process_input, bool& hit_found)
{
    APP_SCOPE_PERF("UI/Update World Space Document");
    if(!process_input)
    {
        return;
    }
    auto& input = ctx.get_cached<input_system>();
    if(!input.manager.is_input_allowed())
    {
        return;
    }
    // Where no camera draws under the pointer, it is over no document.
    int px = -1;
    int py = -1;
    if(!hit_found)
    {
        auto& transform = handle.get<transform_component>();
        const auto quad_transform = comp.get_world_space_quad(transform.get_transform_global());
        math::vec2 pixel;
        if(pointer.project_to_quad(quad_transform, comp.size.width, comp.size.height, pixel))
        {
            px = static_cast<int>(pixel.x);
            py = static_cast<int>(pixel.y);
        }
    }
    if(process_mouse_move(comp.context, px, py))
    {
        hit_found = true;
    }
}

void ui_system::update_screen_space_document(rtti::context& ctx, Rml::Context* context, int viewport_width,
                                            int viewport_height, float dp_ratio, bool process_input, bool& hit_found)
{
    APP_SCOPE_PERF("UI/Update Screen Space Document");
    auto doc_size = Rml::Vector2i(viewport_width, viewport_height);
    context->SetDimensions(doc_size);
    context->SetDensityIndependentPixelRatio(dp_ratio);
    if(!process_input)
    {
        return;
    }
    auto& input = ctx.get_cached<input_system>();
    if(input.manager.is_input_allowed())
    {
        auto mouse_x = input.manager.get_mouse().get_position().x;
        auto mouse_y = input.manager.get_mouse().get_position().y;
        if(process_mouse_move(context, static_cast<int>(mouse_x), static_cast<int>(mouse_y)))
        {
            hit_found = true;
        }
    }
}

void ui_system::update_world_space(rtti::context& ctx, const screen_layout& screen, scene& scn, bool& process_input)
{
    APP_SCOPE_PERF("UI/Update World Space");
    auto& input = ctx.get_cached<input_system>();
    const auto mouse = input.manager.get_mouse().get_position();
    const auto pointer = make_world_pointer(screen, {float(mouse.x), float(mouse.y)});

    // world space ui does not depend on the viewport size, so we can use a fixed dp_ratio
    float dp_ratio = 1.0f;
   
    auto& play = ctx.get_cached<play_mode>();
    bool is_playing = play.is_active();

    
    /// State between update_world_space and render_world_space
    struct world_space_doc
    {
        entt::handle handle;
        ui_document_component* comp = nullptr;
        float distance = 0.0f;
        /// Whether a camera under the pointer sees it: one none sees is never under the pointer.
        bool is_seen = true;
    };
    std::vector<world_space_doc> world_space_visible;


    scn.registry->view<ui_document_component, active_component>().each(
        [&](entt::entity entity, ui_document_component& ui_comp, active_component& active)
        {
            if(ui_comp.render_mode != ui_render_mode::world_space)
            {
                return;
            }
            auto handle = scn.create_handle(entity);
            update_ui_document_common(handle, ui_comp, is_playing);
            if(!ui_comp.context || !ui_comp.document || !ui_comp.is_enabled())
            {
                return;
            }
            if(!ui_comp.document->IsVisible())
            {
                return;
            }
            // Every document keeps its pixels, whichever camera shows it.
            ui_comp.context->SetDimensions(
                Rml::Vector2i(static_cast<int>(ui_comp.size.width), static_cast<int>(ui_comp.size.height)));
            ui_comp.context->SetDensityIndependentPixelRatio(dp_ratio);
            // The pointer reaches the documents the cameras under it see, the nearest to the one that sees it first;
            // the others last, so the pointer leaves them.
            if(pointer.views.empty())
            {
                world_space_visible.push_back({handle, &ui_comp, 0.0f});
                return;
            }
            auto& transform_comp = handle.get<transform_component>();
            float dist = std::numeric_limits<float>::max();
            bool is_seen = false;
            for(const auto& view : pointer.views)
            {
                if(view.view_camera->test_obb(ui_comp.get_bounds(), transform_comp.get_transform_global()))
                {
                    dist = math::distance2(view.view_camera->get_position(), transform_comp.get_position_global());
                    is_seen = true;
                    break;
                }
            }
            world_space_visible.push_back({handle, &ui_comp, dist, is_seen});
        });
    std::sort(world_space_visible.begin(), world_space_visible.end(),
              [](const world_space_doc& a, const world_space_doc& b) { return a.distance < b.distance; });
    bool hit_found = false;
    for(const auto& entry : world_space_visible)
    {
        auto& ui_comp = *entry.comp;
        auto handle = entry.handle;
        update_world_space_document(ctx, handle, ui_comp, entry.is_seen ? pointer : world_pointer{}, process_input, hit_found);
    }

    if(process_input)
    {
        process_input = !hit_found;
    }
}

void ui_system::render_world_space(rtti::context& ctx, scene& scn, delta_t dt)
{
    APP_SCOPE_PERF("UI/Render World Space");
    (void)ctx;
    (void)dt;
    const auto current_frame = static_cast<uint64_t>(gfx::get_render_frame());


    scn.registry->view<ui_document_component, active_component>().each(
    [&](entt::entity entity, ui_document_component& ui_comp, active_component& active)
    {
        if(ui_comp.render_mode != ui_render_mode::world_space)
        {
            return;
        }
        if(!ui_comp.context || !ui_comp.document || !ui_comp.is_enabled())
        {
            return;
        }
        if(!ui_comp.document->IsVisible())
        {
            return;
        }
        if(ui_comp.last_render_frame == current_frame)
        {
            return;
        }
        ui_comp.last_render_frame = current_frame;
        if(ui_comp.draws_into_scene())
        {
            ui_comp.framebuffer.reset();
            ui_comp.context->Update();
            return;
        }
        ensure_document_framebuffer(ui_comp);
        if(!ui_comp.framebuffer || !ui_comp.framebuffer->is_valid())
        {
            return;
        }
        if(!ui_comp.render_layer_stack)
        {
            ui_comp.render_layer_stack = std::make_shared<RmlUi_RenderLayerStack>();
        }
        auto sz = ui_comp.framebuffer->get_size();
        RmlUi_FrameState frame_state;
        frame_state.viewport_width = static_cast<int>(sz.width);
        frame_state.viewport_height = static_cast<int>(sz.height);
        frame_state.framebuffer = ui_comp.framebuffer;
        frame_state.clear_to_transparent = true;
        frame_state.render_layers = ui_comp.render_layer_stack;
        RmlUi_Backend_Engine::begin_frame(frame_state);
        ui_comp.context->Update();
        ui_comp.context->Render();
        RmlUi_Backend_Engine::end_frame();
    });
}

void ui_system::render_world_space_into(ui_document_component& comp,
                                        const gfx::frame_buffer::ptr& output,
                                        const math::mat4& document_to_clip)
{
    APP_SCOPE_PERF("UI/Render World Space Into Scene");
    if(!comp.context || !comp.document)
    {
        return;
    }
    if(!comp.render_layer_stack)
    {
        comp.render_layer_stack = std::make_shared<RmlUi_RenderLayerStack>();
    }
    RmlUi_FrameState frame_state;
    frame_state.viewport_width = static_cast<int>(comp.size.width);
    frame_state.viewport_height = static_cast<int>(comp.size.height);
    frame_state.framebuffer = output;
    frame_state.render_layers = comp.render_layer_stack;
    frame_state.document_to_clip = Rml::Matrix4f::FromColumnMajor(math::value_ptr(document_to_clip));
    RmlUi_Backend_Engine::begin_frame(frame_state);
    comp.context->Render();
    RmlUi_Backend_Engine::end_frame();
    if(frame_state.needs_render_target)
    {
        comp.needs_render_target = true;
    }
}

auto ui_system::get_screen_dp_ratio(rtti::context& ctx) -> float
{
    using device_t = rendering_system::game_view_device;
    if(ctx.has<rendering_system>())
    {
        if(const auto& device = ctx.get_cached<rendering_system>().get_game_view_device())
        {
            return device->dpi / device_t::BASE_DPI;
        }
    }
    auto* window = ctx.has<renderer>() ? ctx.get_cached<renderer>().get_main_window() : nullptr;
    return window ? window->get_window().get_display_scale() : 1.0f;
}

void ui_system::update_screen_space(rtti::context& ctx, const usize32_t& screen_size, scene& scn, bool& process_input)
{
    APP_SCOPE_PERF("UI/Update Screen Space");
    auto& play = ctx.get_cached<play_mode>();
    bool is_playing = play.is_active();
    const float screen_space_dp_ratio = get_screen_dp_ratio(ctx);
    const int screen_space_viewport_width = static_cast<int>(screen_size.width);
    const int screen_space_viewport_height = static_cast<int>(screen_size.height);
    bool hit_found = false;
    scn.registry->view<ui_document_component>().each(
        [&](entt::entity entity, ui_document_component& ui_comp)
        {
            if(ui_comp.render_mode != ui_render_mode::screen_space_overlay)
            {
                return;
            }
            auto handle = scn.create_handle(entity);
            update_ui_document_common(handle, ui_comp, is_playing);
            // Hidden documents too: a script that sizes a document before showing it reads this ratio.
            if(ui_comp.context)
            {
                ui_comp.context->SetDensityIndependentPixelRatio(screen_space_dp_ratio);
            }
            if(!handle.all_of<active_component>())
            {
                return;
            }
            if(!ui_comp.context || !ui_comp.document || !ui_comp.is_enabled())
            {
                return;
            }
            if(!ui_comp.document->IsVisible())
            {
                return;
            }
            update_screen_space_document(ctx, ui_comp.context, screen_space_viewport_width,
                                        screen_space_viewport_height, screen_space_dp_ratio, process_input,
                                        hit_found);
        });
    if(debug_context_)
    {
        bool debug_hit_found = false;
        update_screen_space_document(ctx, debug_context_, screen_space_viewport_width,
                                    screen_space_viewport_height, screen_space_dp_ratio, process_input,
                                    debug_hit_found);
    }

    if(process_input)
    {
        process_input = !hit_found;
    }
}

void ui_system::render_screen_space(rtti::context& ctx, const gfx::frame_buffer::ptr& output, scene& scn, delta_t dt)
{
    if(!output)
    {
        return;
    }
    APP_SCOPE_PERF("UI/Render Screen Space");
    (void)ctx;
    (void)dt;
    get_documents_by_sort_order(*scn.registry, rendered_documents_);
    // The documents draw in sort order into one base layer, composited over the output once: a layer and a
    // full-size composite per document cost a full-screen pass each.
    if(!screen_render_layer_stack_)
    {
        screen_render_layer_stack_ = std::make_shared<RmlUi_RenderLayerStack>();
    }
    const auto sz = output->get_size();
    bool has_open_layers = false;
    for(const entt::entity entity : rendered_documents_)
    {
        // Updating a document may run script handlers that destroy the documents after it or remove them.
        if(!scn.registry->valid(entity) || !scn.registry->all_of<active_component, ui_document_component>(entity))
        {
            continue;
        }
        auto& ui_comp = scn.registry->get<ui_document_component>(entity);
        if(ui_comp.render_mode != ui_render_mode::screen_space_overlay)
        {
            continue;
        }
        if(!ui_comp.context || !ui_comp.document || !ui_comp.is_enabled())
        {
            continue;
        }
        if(!ui_comp.document->IsVisible())
        {
            continue;
        }

        RmlUi_FrameState frame_state;
        frame_state.viewport_width = static_cast<int>(sz.width);
        frame_state.viewport_height = static_cast<int>(sz.height);
        frame_state.framebuffer = output;
        frame_state.clear_to_transparent = false;
        frame_state.render_layers = screen_render_layer_stack_;
        frame_state.continues_layers = has_open_layers;
        frame_state.keeps_layers_open = true;
        RmlUi_Backend_Engine::begin_frame(frame_state);
        ui_comp.context->Update();
        ui_comp.context->Render();
        RmlUi_Backend_Engine::end_frame();
        has_open_layers = true;
    }
    if(has_open_layers)
    {
        RmlUi_FrameState frame_state;
        frame_state.framebuffer = output;
        frame_state.render_layers = screen_render_layer_stack_;
        RmlUi_Backend_Engine::finish_frame(frame_state);
    }
    if(debug_context_)
    {
        RmlUi_FrameState frame_state;
        frame_state.viewport_width = static_cast<int>(sz.width);
        frame_state.viewport_height = static_cast<int>(sz.height);
        frame_state.framebuffer = output;
        frame_state.clear_to_transparent = false;
        frame_state.render_layers = debug_render_layer_stack_;
        RmlUi_Backend_Engine::begin_frame(frame_state);
        debug_context_->Update();
        debug_context_->Render();
        RmlUi_Backend_Engine::end_frame();
    }
}

void ui_system::load_font(const std::string& path)
{
    const Rml::String font_path = fs::resolve_protocol(path).string();
    Rml::LoadFontFace(font_path, false);
    fonts_loaded_.insert(path);
}

void ui_system::load_fonts()
{
    for(const char* key : UI_FONT_KEYS)
    {
        load_font(key);
    }
}

void ui_system::on_create_component(entt::registry& r, entt::entity e)
{ 

    
}

void ui_system::on_load_component(entt::registry& r, entt::entity e)
{
    auto& component = r.get<ui_document_component>(e);
    if(!component.is_loaded())
    {
        auto& ctx = engine::context();
        auto& system = ctx.get_cached<ui_system>();
        auto handle = entt::handle(r, e);
        system.load_ui_document(handle, component, true);
    }
}

void ui_system::on_destroy_component(entt::registry& r, entt::entity e)
{
    auto& component = r.get<ui_document_component>(e);
    if(component.context)
    {
        if(component.document)
        {
            component.document->Close();
            component.document = nullptr;
        }
        Rml::Context* null_context = nullptr;
        remove_context(component.context, null_context);
        component.context = nullptr;
    }
    component.framebuffer.reset();
    component.render_layer_stack.reset();
}

void ui_system::register_component_callbacks(rtti::context& ctx)
{
    // This method would register ECS callbacks for ui_document_component
    // creation and destruction. Implementation depends on your ECS system's
    // callback mechanism. For now, this is a placeholder for the architecture.
    APPLOG_INFO("UI component callbacks registered");
}

void ui_system::release_resources()
{
    // Closing a project also runs when a host's start-up failed before RmlUi was initialised, or after it
    // was shut down; RmlUi's release functions dereference its core data unchecked.
    if(!RmlUi_Backend_Engine::is_initialized())
    {
        return;
    }
    // Render managers go last: RmlUi releases only managers no context uses, and a manager released
    // first would take its textures and geometry with it unreleased.
    Rml::ReleaseTextures();
    Rml::ReleaseCompiledGeometry();
    Rml::ReleaseFontResources();
    Rml::ReleaseRenderManagers();
}

void ui_system::on_frame_begin(rtti::context& ctx, const frame_times& times)
{
    refresh_changed_textures();
    // Documents change outside scripts too (the image refresh above, resizes): the first layout
    // read of each frame updates its document once.
    mark_ui_layout_stale();
}

void ui_system::refresh_changed_textures()
{
    if(!RmlUi_Backend_Engine::is_initialized())
    {
        return;
    }
    auto* render_interface = static_cast<RmlUi_RenderInterface*>(RmlUi_Backend_Engine::get_render_interface());
    const auto sources = render_interface->collect_changed_texture_sources();
    if(sources.empty())
    {
        return;
    }
    for(const auto& source : sources)
    {
        Rml::ReleaseTexture(source);
    }
    // An image element is laid out again only when something changes it: setting its source again
    // makes it load the released texture anew and take its new size.
    Rml::ElementList images;
    for(int context_index = 0; context_index < Rml::GetNumContexts(); ++context_index)
    {
        auto* context = Rml::GetContext(context_index);
        for(int document_index = 0; document_index < context->GetNumDocuments(); ++document_index)
        {
            images.clear();
            context->GetDocument(document_index)->GetElementsByTagName(images, "img");
            for(auto* image : images)
            {
                if(const auto* src = image->GetAttribute("src"))
                {
                    image->SetAttribute("src", src->Get<Rml::String>());
                }
            }
        }
    }
}

auto ui_system::is_debugger_enabled() const -> bool
{
    return Rml::Debugger::IsVisible();
}
void ui_system::set_debugger_enabled(bool enabled)
{
    Rml::Debugger::SetVisible(enabled);
}

void ui_system::update_ui_documents(rtti::context& ctx, scene& scn)
{
    APP_SCOPE_PERF("UI/Update UI Documents");

    scn.registry->view<ui_document_component>().each(
        [&](entt::entity entity, ui_document_component& ui_comp)
        {
            auto handle = scn.create_handle(entity);
            bool active = handle.all_of<active_component>();
            auto& play = ctx.get_cached<play_mode>();
            if(!play.is_simulation_running() && ui_comp.version != ui_comp.asset.version())
            {
                if(ui_comp.document)
                {
                    ui_comp.document->Close();
                    ui_comp.document = nullptr;
                }
                if(ui_comp.context)
                {
                    remove_context(ui_comp.context, debug_target_context_);
                    ui_comp.context = nullptr;
                }
            }
            if(!ui_comp.is_loaded() && !ui_comp.closed)
            {
                load_ui_document(handle, ui_comp, false);
            }
            if(!ui_comp.document || !ui_comp.context)
            {
                return;
            }

            bool active_and_enabled = active && ui_comp.is_enabled();
            if(active_and_enabled)
            {
                if(!ui_comp.document->IsVisible())
                {
                    ui_comp.document->Show();
                }
            }
            else
            {
                if(ui_comp.document->IsVisible())
                {
                    ui_comp.document->Hide();
                }
            }
        });
}

auto ui_system::load_ui_document(entt::handle handle, ui_document_component& component, bool log_error) -> bool
{
    APP_SCOPE_PERF("UI/Load UI Document");
    if(!component.asset)
    {
        if(log_error)
        {
            APPLOG_WARNING("Cannot load document: asset is empty");
        }
        return false;
    }
    auto asset = component.asset.get();
    if(!asset)
    {
        if(log_error)
        {
            APPLOG_WARNING("Cannot load document: document_path is empty");
        }
        return false;
    }

    if(!component.context)
    {
        component.context_generation = ++next_context_id;
        Rml::String context_name = "doc_" + std::to_string(component.context_generation);
        // A screen-space document starts at the size of the view the game is shown in, so scripts that measure
        // it as it loads see the size it renders at; the placeholder is only for a view no host has sized yet.
        int w = static_cast<int>(component.size.width);
        int h = static_cast<int>(component.size.height);
        if(component.render_mode == ui_render_mode::screen_space_overlay)
        {
            const auto& view_size = engine::context().get_cached<rendering_system>().get_game_view_size();
            const bool has_view = view_size.width > 0 && view_size.height > 0;
            w = has_view ? static_cast<int>(view_size.width) : SCREEN_SPACE_PLACEHOLDER_WIDTH;
            h = has_view ? static_cast<int>(view_size.height) : SCREEN_SPACE_PLACEHOLDER_HEIGHT;
        }
        component.context = Rml::CreateContext(context_name, Rml::Vector2i(w, h));
        if(!component.context)
        {
            if(log_error)
            {
                APPLOG_ERROR("Failed to create RmlUi context '{}' for document {}", context_name, component.asset.id());
            }
            return false;
        }
    }

    // Forward slashes: RmlUi resolves a relative src or href against this URL and splits it on '/'
    // only, so a Windows path would leave relative references without the document's folder.
    auto real = fs::resolve_protocol(component.asset.id());
    Rml::String url_safe_path = Rml::StringUtilities::Replace(real.generic_string(), ':', '|');

    create_document_data_models(*component.context, asset->content);
    for(const auto& transform : collect_ui_transform_names(asset->content))
    {
        ensure_ui_transform(*component.context, component.context_generation, handle.entity(), transform);
    }
    auto raw_document = component.context->LoadDocumentFromMemory(asset->content, url_safe_path);
    if(!raw_document)
    {
        if(log_error)
        {
            APPLOG_ERROR("Failed to load UI document: {}", component.asset.id());
        }
        return false;
    }

    raw_document->SetId("body");
    raw_document->ReloadStyleSheet();
    if(component.document)
    {
        component.document->Close();
    }
    component.document = raw_document;
    component.version = component.asset.version();
    // A changed document may draw straight into the scene again.
    component.needs_render_target = false;

    return true;
}

void ui_system::ensure_document_framebuffer(ui_document_component& comp)
{
    if(gfx::needs_recreate(comp.framebuffer, comp.size))
    {
        comp.framebuffer.reset();

        // The document is sampled on a world-space quad that is often much smaller on screen than
        // the document or seen at a grazing angle: without a mip chain and anisotropic filtering,
        // text strokes fall between samples and break up. The frame buffer regenerates the mips
        // after every render of the document.
        uint64_t texture_flags = BGFX_TEXTURE_RT | BGFX_TEXTURE_BLIT_DST | BGFX_SAMPLER_U_CLAMP | BGFX_SAMPLER_V_CLAMP |
                                 BGFX_SAMPLER_MIN_ANISOTROPIC | BGFX_SAMPLER_MAG_ANISOTROPIC;
        auto color_texture = std::make_shared<gfx::texture>(static_cast<uint16_t>(comp.size.width),
                                                            static_cast<uint16_t>(comp.size.height),
                                                            true,
                                                            1,
                                                            bgfx::TextureFormat::RGBA8,
                                                            texture_flags);

        if(!color_texture->is_valid())
        {
            APPLOG_ERROR("Failed to create UI document color texture");
            return;
        }

        std::vector<gfx::texture::ptr> textures;
        textures.push_back(color_texture);
        comp.framebuffer.reset();
        comp.framebuffer = std::make_shared<gfx::frame_buffer>(textures);
        if(!comp.framebuffer->is_valid())
        {
            APPLOG_ERROR("Failed to create UI document framebuffer");
            comp.framebuffer.reset();
        }
    }

}

} // namespace unravel
