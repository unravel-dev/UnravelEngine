/*
 * Copyright 2014-2015 Daniel Collin. All rights reserved.
 * License: https://github.com/bkaradzic/bgfx/blob/master/LICENSE
 */
#include <engine/input/input.h>
#include "imgui.h"
#include "backend/imgui_impl_ospp.h"

#include <bgfx/embedded_shader.h>
#include <bx/allocator.h>
#include <bx/math.h>
#include <bx/timer.h>
#include <graphics/utils/bgfx_utils.h>
#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>
#include <set>
#include <cstdint>

#include "graphics/graphics.h"
#include "shaders/fs_imgui_image.bin.h"
#include "shaders/fs_ocornut_imgui.bin.h"
#include "shaders/vs_imgui_image.bin.h"
#include "shaders/vs_ocornut_imgui.bin.h"


#include "fonts/icons/icons_material_design_icons.ttf.h"

#include "fonts/roboto/roboto_regular.ttf.h"
#include "fonts/roboto/robotomono_regular.ttf.h"

#include "fonts/inter/inter_thin.ttf.h"
#include "fonts/inter/inter_light.ttf.h"
#include "fonts/inter/inter_extra_light.ttf.h"
#include "fonts/inter/inter_regular.ttf.h"
#include "fonts/inter/inter_medium.ttf.h"
#include "fonts/inter/inter_semi_bold.ttf.h"
#include "fonts/inter/inter_bold.ttf.h"
#include "fonts/inter/inter_extra_bold.ttf.h"
#include "fonts/inter/inter_black.ttf.h"


#include <engine/engine.h>
#include <engine/assets/asset_manager.h>
#include <graphics/shader.h>

static const bgfx::EmbeddedShader s_embeddedShaders[] = {BGFX_EMBEDDED_SHADER(vs_ocornut_imgui),
                                                         BGFX_EMBEDDED_SHADER(fs_ocornut_imgui),
                                                         BGFX_EMBEDDED_SHADER(vs_imgui_image),
                                                         BGFX_EMBEDDED_SHADER(fs_imgui_image),

                                                         BGFX_EMBEDDED_SHADER_END()};

struct FontRangeMerge
{
    const char* name;
    const void* data;
    size_t size;
    ImWchar ranges[3];
};

static FontRangeMerge s_fontRangeMerge[] = {
    {"MaterialDesignIcons", s_iconsMaterialDesignIconsTtf, sizeof(s_iconsMaterialDesignIconsTtf), {ICON_MIN_MDI, ICON_MAX_MDI, 0}},
};

static void* memAlloc(size_t _size, void* _userData);
static void memFree(void* _ptr, void* _userData);


static void ImGui_ImplGFX_DestroyTexture(ImTextureData* tex)
{
    auto tex_data = ImGui::FromId(tex->TexID);
    if (tex_data.s.handle.idx == bgfx::kInvalidHandle)
        return;
    bgfx::destroy(tex_data.s.handle);

    // Clear identifiers and mark as destroyed (in order to allow e.g. calling InvalidateDeviceObjects while running)
    tex->SetTexID(ImTextureID_Invalid);
    tex->SetStatus(ImTextureStatus_Destroyed);
}

void ImGui_ImplGFX_UpdateTexture(ImTextureData* tex)
{
    // ImGui_ImplOSPP_Data* bd = ImGui_ImplOSPP_GetBackendData();

    if (tex->Status == ImTextureStatus_WantCreate)
    {
        // Create and upload new texture to graphics system
        //IMGUI_DEBUG_LOG("UpdateTexture #%03d: WantCreate %dx%d\n", tex->UniqueID, tex->Width, tex->Height);
        IM_ASSERT(tex->TexID == ImTextureID_Invalid && tex->BackendUserData == nullptr);
        IM_ASSERT(tex->Format == ImTextureFormat_RGBA32);

        auto bpp = tex->BytesPerPixel;

        // Create texture
        // !Important. Do not provide a memory view, so the texture is not immutable.
        auto backend_texture = bgfx::createTexture2D((uint16_t)tex->Width,
                                           (uint16_t)tex->Height,
                                           false,
                                           1,
                                           bgfx::TextureFormat::RGBA8,
                                           0,
                                           nullptr);

        ImGui::ImTexture texture = ImGui::ToTex(backend_texture, 0, {bgfx::kInvalidHandle}, 0, IMGUI_FLAGS_ALPHA_BLEND);

        bgfx::updateTexture2D(backend_texture, 0, 0, 0, 0, tex->Width, tex->Height, bgfx::makeRef(tex->GetPixels(), tex->Width * tex->Height * bpp), tex->GetPitch());

        // Store identifiers
        tex->SetTexID(texture.id);
        tex->SetStatus(ImTextureStatus_OK);
    }
    else if (tex->Status == ImTextureStatus_WantUpdates)
    {
        // Update selected blocks. We only ever write to textures regions which have never been used before!
        // This backend choose to use tex->Updates[] but you can use tex->UpdateRect to upload a single region.

        {
            auto r = tex->UpdateRect;
            ImGui::ImTexture texture;
            texture.id = tex->TexID;
            auto data = tex->GetPixelsAt(r.x, r.y);
            auto bpp = tex->BytesPerPixel;
            // The rows keep the whole texture's pitch, so the source spans that pitch for every
            // row but the last. bgfx drops an update whose memory is smaller than that span.
            const int pitch = tex->GetPitch();
            const uint32_t size = uint32_t((r.h - 1) * pitch + r.w * bpp);
            bgfx::updateTexture2D(texture.s.handle, 0, 0, r.x, r.y, r.w, r.h, bgfx::makeRef(data, size), pitch);
        }


        tex->SetStatus(ImTextureStatus_OK);
    }
    else if (tex->Status == ImTextureStatus_WantDestroy)
    {
        ImGui_ImplGFX_DestroyTexture(tex);
    }
}

struct OcornutImguiContext
{
    void renderData(bgfx::ViewId id, ImDrawData* _drawData)
    {
            // Catch up with texture updates. Most of the times, the list will have 1 element with an OK status, aka nothing to do.
        // (This almost always points to ImGui::GetPlatformIO().Textures[] but is part of ImDrawData to allow overriding or disabling texture updates).
        if (_drawData->Textures != nullptr)
        {
            for (ImTextureData* tex : *_drawData->Textures)
            if (tex->Status != ImTextureStatus_OK)
                ImGui_ImplGFX_UpdateTexture(tex);
        }
        

        // Avoid rendering when minimized, scale coordinates for retina displays (screen coordinates !=
        // framebuffer coordinates)
        int fb_width = (int)(_drawData->DisplaySize.x * _drawData->FramebufferScale.x);
        int fb_height = (int)(_drawData->DisplaySize.y * _drawData->FramebufferScale.y);
        if(fb_width <= 0 || fb_height <= 0)
            return;

        bgfx::setViewMode(id, bgfx::ViewMode::Sequential);

        const bgfx::Caps* caps = bgfx::getCaps();
        {
            float ortho[16];
            float x = _drawData->DisplayPos.x;
            float y = _drawData->DisplayPos.y;
            float width = _drawData->DisplaySize.x;
            float height = _drawData->DisplaySize.y;

            bx::mtxOrtho(ortho, x, x + width, y + height, y, 0.0f, 1000.0f, 0.0f, false);
            bgfx::setViewTransform(id, nullptr, ortho);
            bgfx::setViewRect(id, 0, 0, uint16_t(fb_width), uint16_t(fb_height));
        }

        // (0,0) unless using multi-viewports
        const ImVec2 clipPos = _drawData->DisplayPos;

        // (1,1) unless using retina display which are often (2,2)
        const ImVec2 clipScale = _drawData->FramebufferScale;

        // Render command lists
        for(int32_t ii = 0, num = _drawData->CmdLists.Size; ii < num; ++ii)
        {
            bgfx::TransientVertexBuffer tvb;
            bgfx::TransientIndexBuffer tib;

            const ImDrawList* drawList = _drawData->CmdLists[ii];
            uint32_t numVertices = (uint32_t)drawList->VtxBuffer.size();
            uint32_t numIndices = (uint32_t)drawList->IdxBuffer.size();

            if(!checkAvailTransientBuffers(numVertices, m_layout, numIndices))
            {
                // not enough space in transient buffer just quit drawing the rest...
                break;
            }

            bgfx::allocTransientVertexBuffer(&tvb, numVertices, m_layout);
            bgfx::allocTransientIndexBuffer(&tib, numIndices, sizeof(ImDrawIdx) == 4);

            ImDrawVert* verts = (ImDrawVert*)tvb.data;
            bx::memCopy(verts, drawList->VtxBuffer.begin(), numVertices * sizeof(ImDrawVert));

            ImDrawIdx* indices = (ImDrawIdx*)tib.data;
            bx::memCopy(indices, drawList->IdxBuffer.begin(), numIndices * sizeof(ImDrawIdx));

            bgfx::Encoder* encoder = bgfx::begin();

            for(const ImDrawCmd *cmd = drawList->CmdBuffer.begin(), *cmdEnd = drawList->CmdBuffer.end(); cmd != cmdEnd;
                ++cmd)
            {
                m_drawCalls++;
                if(cmd->UserCallback)
                {
                    cmd->UserCallback(drawList, cmd);
                }
                else if(0 != cmd->ElemCount)
                {
                    uint64_t state = 0 | BGFX_STATE_WRITE_RGB | BGFX_STATE_WRITE_A | BGFX_STATE_MSAA;

                    uint8_t tex_index = 0;
                    // bgfx::TextureHandle th = m_texture;
                    bgfx::ProgramHandle program = m_program;


                    ImGui::ImTexture texture;

                    if(ImTextureID_Invalid != cmd->GetTexID())
                    {
                        texture.id = cmd->GetTexID();


                        state |= 0 != (IMGUI_FLAGS_ALPHA_BLEND & texture.s.flags)
                                     ? BGFX_STATE_BLEND_FUNC(BGFX_STATE_BLEND_SRC_ALPHA, BGFX_STATE_BLEND_INV_SRC_ALPHA)
                                     : BGFX_STATE_NONE;
                        //th = texture.s.handle;
                        tex_index = texture.s.index;
                        if(0 != texture.s.mip)
                        {
                            const float lodEnabled[4] = {float(texture.s.mip), 1.0f, 0.0f, 0.0f};
                            bgfx::setUniform(u_imageLodEnabled, lodEnabled);

                            program = m_imageProgram;
                        }

                        // A texture of linear light holds one level (a Render Texture): its texels encode for display,
                        // with the vertex color as any image takes it.
                        if(0 != (IMGUI_FLAGS_LINEAR_LIGHT & texture.s.flags) && m_srgbImageProgram.idx != bgfx::kInvalidHandle)
                        {
                            program = m_srgbImageProgram;
                        }

                        if(0 != (IMGUI_FLAGS_CUBEMAP & texture.s.flags))
                        {
                            const float lodEnabled[4] = {float(texture.s.mip), 1.0f, 0.0f, 0.0f};
                            bgfx::setUniform(u_imageLodEnabled, lodEnabled);
                            program = (m_cubemapImageProgram.idx != bgfx::kInvalidHandle)
                                          ? m_cubemapImageProgram
                                          : m_imageProgram;
                        }

                        if(texture.s.phandle.idx != bgfx::kInvalidHandle)
                        {
                            program = texture.s.phandle;
                        }
                    }
                    else
                    {
                        state |= BGFX_STATE_BLEND_FUNC(BGFX_STATE_BLEND_SRC_ALPHA, BGFX_STATE_BLEND_INV_SRC_ALPHA);
                    }

                    // Project scissor/clipping rectangles into framebuffer space
                    ImVec4 clipRect;
                    clipRect.x = (cmd->ClipRect.x - clipPos.x) * clipScale.x;
                    clipRect.y = (cmd->ClipRect.y - clipPos.y) * clipScale.y;
                    clipRect.z = (cmd->ClipRect.z - clipPos.x) * clipScale.x;
                    clipRect.w = (cmd->ClipRect.w - clipPos.y) * clipScale.y;

                    if(clipRect.x < fb_width && clipRect.y < fb_height && clipRect.z >= 0.0f && clipRect.w >= 0.0f)
                    {
                        const uint16_t xx = uint16_t(bx::max(clipRect.x, 0.0f));
                        const uint16_t yy = uint16_t(bx::max(clipRect.y, 0.0f));
                        encoder->setScissor(xx,
                                            yy,
                                            uint16_t(bx::min(clipRect.z, 65535.0f) - xx),
                                            uint16_t(bx::min(clipRect.w, 65535.0f) - yy));

                        encoder->setState(state);
                        encoder->setTexture(tex_index, s_tex, texture.s.handle);
                        encoder->setVertexBuffer(0, &tvb, cmd->VtxOffset, numVertices);
                        encoder->setIndexBuffer(&tib, cmd->IdxOffset, cmd->ElemCount);
                        encoder->submit(id, program);
                    }


                }
            }

            bgfx::end(encoder);
        }
    }

    void RenderCallback(unravel::render_window* window, ImGuiViewport* viewport, void*)
    {
        bool clear = !(viewport->Flags & ImGuiViewportFlags_NoRendererClear);

        auto& pass = window->begin_present_pass();

        if(clear)
        {
            pass.clear();
        }

        renderData(pass.id, viewport->DrawData);
    }

    void processEvent(os::event& e)
    {
        ImGui_ImplOSPP_ProcessEvent(e);
    }

    void create(unravel::render_window* window, float _fontSize, bx::AllocatorI* _allocator)
    {
        m_allocator = _allocator;

        if(nullptr == _allocator)
        {
            static bx::DefaultAllocator allocator;
            m_allocator = &allocator;
        }

        ImGui::SetAllocatorFunctions(memAlloc, memFree, nullptr);

        m_imgui = ImGui::CreateContext();
        ImGui::SetCurrentContext(m_imgui);

        ImGuiIO& io = ImGui::GetIO();

        io.DisplaySize = ImVec2(1280.0f, 720.0f);
        io.DeltaTime = 1.0f / 60.0f;
        // io.IniFilename = nullptr;

        io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasViewports; // We can create multi-viewports on the
                                                                   // Renderer side (optional)

        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;

        io.ConfigFlags |= ImGuiConfigFlags_ViewportsEnable;
        io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
        
        const bgfx::Caps* caps = bgfx::getCaps();
        ImGuiPlatformIO& platform_io = ImGui::GetPlatformIO();
        platform_io.Renderer_TextureMaxWidth = platform_io.Renderer_TextureMaxHeight = (int)caps->limits.maxTextureSize;
    


        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        io.ConfigWindowsMoveFromTitleBarOnly = true;
        //        io.ConfigViewportsNoTaskBarIcon = true;
        io.ConfigDockingTransparentPayload = true;
        io.ConfigDpiScaleFonts = true;
        io.ConfigDpiScaleViewports = false;
        
        auto type = bgfx::getRendererType();
        m_program = bgfx::createProgram(bgfx::createEmbeddedShader(s_embeddedShaders, type, "vs_ocornut_imgui"),
                                        bgfx::createEmbeddedShader(s_embeddedShaders, type, "fs_ocornut_imgui"),
                                        true);

        u_imageLodEnabled = bgfx::createUniform("u_imageLodEnabled", bgfx::UniformType::Vec4);
        m_imageProgram = bgfx::createProgram(bgfx::createEmbeddedShader(s_embeddedShaders, type, "vs_imgui_image"),
                                             bgfx::createEmbeddedShader(s_embeddedShaders, type, "fs_imgui_image"),
                                             true);
        m_cubemapImageProgram = {bgfx::kInvalidHandle};
        m_srgbImageProgram = {bgfx::kInvalidHandle};

        m_layout.begin()
            .add(bgfx::Attrib::Position, 2, bgfx::AttribType::Float)
            .add(bgfx::Attrib::TexCoord0, 2, bgfx::AttribType::Float)
            .add(bgfx::Attrib::Color0, 4, bgfx::AttribType::Uint8, true)
            .end();

        s_tex = bgfx::createUniform("s_tex", bgfx::UniformType::Sampler);

        uint8_t* data{};
        int32_t width{};
        int32_t height{};

        ImFontGlyphRangesBuilder exclude_ranges_builder;

        for(uint32_t ii = 0; ii < BX_COUNTOF(s_fontRangeMerge); ++ii)
        {
            const FontRangeMerge& frm = s_fontRangeMerge[ii];
            exclude_ranges_builder.AddRanges(frm.ranges);
        }

        ImVector<ImWchar> exclude_ranges;
        exclude_ranges_builder.BuildRanges(&exclude_ranges);

        {
            ImFontConfig config;
            config.FontDataOwnedByAtlas = false;
            config.MergeMode = false;
            config.GlyphExcludeRanges = exclude_ranges.Data;                                      

            //			config.MergeGlyphCenterV = true;

            const ImWchar* ranges = io.Fonts->GetGlyphRangesDefault();

            ImFormatString(config.Name, IM_ARRAYSIZE(config.Name), "Inter-Thin");
            m_font[ImGui::Font::Thin] = io.Fonts->AddFontFromMemoryTTF((void*)inter_thin_ttf,
                                                                          sizeof(inter_thin_ttf),
                                                                          _fontSize,
                                                                          &config,
                                                                          ranges);
            ImFormatString(config.Name, IM_ARRAYSIZE(config.Name), "Inter-ExtraLight");

            m_font[ImGui::Font::ExtraLight] = io.Fonts->AddFontFromMemoryTTF((void*)inter_extra_light_ttf,
                                                                          sizeof(inter_extra_light_ttf),
                                                                          _fontSize,
                                                                          &config,
                                                                          ranges);
            ImFormatString(config.Name, IM_ARRAYSIZE(config.Name), "Inter-Light");
            m_font[ImGui::Font::Light] = io.Fonts->AddFontFromMemoryTTF((void*)inter_light_ttf,
                                                                          sizeof(inter_light_ttf),
                                                                          _fontSize,
                                                                          &config,
                                                                          ranges);
            ImFormatString(config.Name, IM_ARRAYSIZE(config.Name), "Inter-Medium");
            m_font[ImGui::Font::Medium] = io.Fonts->AddFontFromMemoryTTF((void*)inter_medium_ttf,
                                                                          sizeof(inter_medium_ttf),
                                                                          _fontSize,
                                                                          &config,
                                                                          ranges);
            ImFormatString(config.Name, IM_ARRAYSIZE(config.Name), "Inter-SemiBold");
            m_font[ImGui::Font::SemiBold] = io.Fonts->AddFontFromMemoryTTF((void*)inter_semi_bold_ttf,
                                                                          sizeof(inter_semi_bold_ttf),
                                                                          _fontSize,
                                                                          &config,
                                                                          ranges);

            for(uint32_t ii = 0; ii < BX_COUNTOF(s_fontRangeMerge); ++ii)
            {
                const FontRangeMerge& frm = s_fontRangeMerge[ii];

                ImFontConfig merge_config;
                merge_config.FontDataOwnedByAtlas = false;
                merge_config.MergeMode = true;
                ImFormatString(merge_config.Name, IM_ARRAYSIZE(merge_config.Name), "%s", frm.name);

                io.Fonts->AddFontFromMemoryTTF((void*)frm.data, (int)frm.size, _fontSize, &merge_config, frm.ranges);
            }

            ImFormatString(config.Name, IM_ARRAYSIZE(config.Name), "Inter-ExtraBold");
            m_font[ImGui::Font::ExtraBold] = io.Fonts->AddFontFromMemoryTTF((void*)inter_extra_bold_ttf,
                                                                          sizeof(inter_extra_bold_ttf),
                                                                          _fontSize,
                                                                          &config,
                                                                          ranges);

            for(uint32_t ii = 0; ii < BX_COUNTOF(s_fontRangeMerge); ++ii)
            {
                const FontRangeMerge& frm = s_fontRangeMerge[ii];

                ImFontConfig merge_config;
                merge_config.FontDataOwnedByAtlas = false;
                merge_config.MergeMode = true;
                ImFormatString(merge_config.Name, IM_ARRAYSIZE(merge_config.Name), "%s", frm.name);

                io.Fonts->AddFontFromMemoryTTF((void*)frm.data, (int)frm.size, _fontSize, &merge_config, frm.ranges);
            }

            ImFormatString(config.Name, IM_ARRAYSIZE(config.Name), "Inter-Black");
            m_font[ImGui::Font::Black] = io.Fonts->AddFontFromMemoryTTF((void*)inter_black_ttf,
                                                                          sizeof(inter_black_ttf),
                                                                          _fontSize,
                                                                          &config,
                                                                          ranges);


            ImFormatString(config.Name, IM_ARRAYSIZE(config.Name), "RobotoMono-Regular");
            m_font[ImGui::Font::Mono] = io.Fonts->AddFontFromMemoryTTF((void*)s_robotoMonoRegularTtf,
                                                                       sizeof(s_robotoMonoRegularTtf),
                                                                       _fontSize,
                                                                       &config,
                                                                       ranges);



            ImFormatString(config.Name, IM_ARRAYSIZE(config.Name), "Inter-Regular");
            m_font[ImGui::Font::Regular] = io.Fonts->AddFontFromMemoryTTF((void*)inter_regular_ttf,
                                                                          sizeof(inter_regular_ttf),
                                                                          _fontSize,
                                                                          &config,
                                                                          ranges);
            

            for(uint32_t ii = 0; ii < BX_COUNTOF(s_fontRangeMerge); ++ii)
            {
                const FontRangeMerge& frm = s_fontRangeMerge[ii];
                ImFontConfig merge_config;
                merge_config.FontDataOwnedByAtlas = false;
                merge_config.MergeMode = true;
                ImFormatString(merge_config.Name, IM_ARRAYSIZE(merge_config.Name), "%s", frm.name);
                io.Fonts->AddFontFromMemoryTTF((void*)frm.data, (int)frm.size, _fontSize, &merge_config, frm.ranges);
            }

            m_font[ImGui::Font::Bold] = io.Fonts->AddFontFromMemoryTTF((void*)inter_bold_ttf,
                                                                          sizeof(inter_bold_ttf),
                                                                          _fontSize,
                                                                          &config,
                                                                          ranges);

            for(uint32_t ii = 0; ii < BX_COUNTOF(s_fontRangeMerge); ++ii)
            {
                const FontRangeMerge& frm = s_fontRangeMerge[ii];

                ImFontConfig merge_config;
                merge_config.FontDataOwnedByAtlas = false;
                merge_config.MergeMode = true;
                ImFormatString(merge_config.Name, IM_ARRAYSIZE(merge_config.Name), "%s", frm.name);

                io.Fonts->AddFontFromMemoryTTF((void*)frm.data, (int)frm.size, _fontSize, &merge_config, frm.ranges);
            }
        }

        auto render_callback = [this](unravel::render_window* window, ImGuiViewport* viewport, void* args)
        {
            RenderCallback(window, viewport, args);
        };

        auto swap_callback = [this](unravel::render_window* window, ImGuiViewport* viewport, void* args)
        {
        };

        ImGui_ImplOSPP_Init(window, render_callback, swap_callback);

        // Gameplay reads input through the input manager, so its virtual pointer is the one source:
        // while synthesized input drives it, the editor UI follows it too, as it follows a real cursor
        // over the Game panel.
        ImGui_ImplOSPP_SetMouseOverride(
            [](os::point& screen_position) -> bool
            {
                auto& ctx = unravel::engine::context();
                if(!ctx.has<unravel::input_system>())
                {
                    return false;
                }
                const auto& virtual_position = ctx.get_cached<unravel::input_system>().manager.get_virtual_mouse_position();
                if(!virtual_position)
                {
                    return false;
                }
                screen_position = {virtual_position->x, virtual_position->y};
                return true;
            });
    }

    void createCubemapProgram()
    {
        auto& ctx = unravel::engine::context();
        auto& am = ctx.get_cached<unravel::asset_manager>();
        auto vs_imgui_cubemap_image = am.get_asset<gfx::shader>("editor:/data/shaders/imgui/vs_imgui_cubemap_image.eshader");
        auto fs_imgui_cubemap_image = am.get_asset<gfx::shader>("editor:/data/shaders/imgui/fs_imgui_cubemap_image.eshader");
        m_cubemapImageProgram = bgfx::createProgram(vs_imgui_cubemap_image.get()->native_handle(),
                                                    fs_imgui_cubemap_image.get()->native_handle(),
                                                    false);
        auto vs_imgui = am.get_asset<gfx::shader>("editor:/data/shaders/imgui/vs_ocornut_imgui.eshader");
        auto fs_imgui = am.get_asset<gfx::shader>("editor:/data/shaders/imgui/fs_ocornut_imgui.eshader");
        const gfx::shader* fs_imgui_srgb = fs_imgui.get()->find_variant("srgb");
        if(fs_imgui_srgb != nullptr)
        {
            m_srgbImageProgram = bgfx::createProgram(vs_imgui.get()->native_handle(), fs_imgui_srgb->native_handle(), false);
        }
    }

    void destroy()
    {
        for(auto tex : ImGui::GetIO().Fonts->TexList)
        {
            ImGui_ImplGFX_DestroyTexture(tex);
        }

        m_keepAlive.clear();
        ImGui_ImplOSPP_Shutdown();
        ImGui::DestroyContext(m_imgui);
        ImGui::SetCurrentContext(nullptr);

        bgfx::destroy(s_tex);

        bgfx::destroy(u_imageLodEnabled);
        bgfx::destroy(m_imageProgram);
        if(m_srgbImageProgram.idx != bgfx::kInvalidHandle)
        {
            bgfx::destroy(m_srgbImageProgram);
        }
        if(m_cubemapImageProgram.idx != bgfx::kInvalidHandle)
        {
            bgfx::destroy(m_cubemapImageProgram);
        }
        bgfx::destroy(m_program);

        m_allocator = nullptr;
    }

    void beginFrame(float dt)
    {
        m_keepAlive.clear();

        ImGui_ImplOSPP_NewFrame(dt);

        ImGui::NewFrame();
        // A number typed into a field is applied with every key, like one that is dragged: a click that shows another
        // object leaves no later frame to apply it in.
        ImGui::PushItemFlag(ImGuiItemFlags_LiveEditOnInputScalar, true);

        ImGuizmo::BeginFrame();
    }

    void endFrame(bgfx::ViewId id)
    {
        m_drawCalls = 0;
        ImGui::PopItemFlag();
        ImGui::Render();
        ImGui_ImplOSPP_EndFrame();
        renderData(id, ImGui::GetDrawData());
    }

    ImGuiContext* m_imgui{};
    bx::AllocatorI* m_allocator{};
    bgfx::VertexLayout m_layout;
    bgfx::ProgramHandle m_program;
    bgfx::ProgramHandle m_imageProgram;
    bgfx::ProgramHandle m_cubemapImageProgram;
    /// fs_ocornut_imgui.eshader#srgb, for IMGUI_FLAGS_LINEAR_LIGHT textures.
    bgfx::ProgramHandle m_srgbImageProgram;
    // bgfx::TextureHandle m_texture;
    bgfx::UniformHandle s_tex;
    bgfx::UniformHandle u_imageLodEnabled;
    std::vector<gfx::texture::ptr> m_keepAlive;
    ImFont* m_font[ImGui::Font::Count];
    std::vector<float> m_fontScale{};
    uint64_t m_drawCalls{};
};

static OcornutImguiContext s_ctx;

static void* memAlloc(size_t _size, void* _userData)
{
    BX_UNUSED(_userData);
    return bx::alloc(s_ctx.m_allocator, _size);
}

static void memFree(void* _ptr, void* _userData)
{
    BX_UNUSED(_userData);
    // Static ImGui containers (text filters, splitters) release their memory during static destruction, after
    // imguiDestroy cleared the allocator; the process is exiting, so those blocks are left to it.
    if(s_ctx.m_allocator == nullptr)
    {
        return;
    }
    bx::free(s_ctx.m_allocator, _ptr);
}

void imguiCreate(unravel::render_window* window, float _fontSize, bx::AllocatorI* _allocator)
{
    s_ctx.create(window, _fontSize, _allocator);
}

void imguiCreateCubemapProgram()
{
    s_ctx.createCubemapProgram();
}

void imguiDestroy()
{
    s_ctx.destroy();
}

void imguiProcessEvent(os::event& e)
{
    s_ctx.processEvent(e);
}

void imguiBeginFrame(float dt)
{
    s_ctx.beginFrame(dt);
    ImGui::PushFont(ImGui::Font::Regular);
}

void imguiEndFrame(bgfx::ViewId id)
{
    ImGui::PopFont();
    s_ctx.endFrame(id);
}

namespace ImGui
{
namespace input_text_detail
{
/// Grows the string ImGui edits in place.
auto resize_edited_string(ImGuiInputTextCallbackData* data) -> int
{
    if(data->EventFlag == ImGuiInputTextFlags_CallbackResize)
    {
        auto* value = static_cast<std::string*>(data->UserData);
        value->resize(size_t(data->BufTextLen));
        data->Buf = value->data();
    }
    return 0;
}
} // namespace input_text_detail

auto InputTextString(const char* label, std::string& value, ImGuiInputTextFlags flags, const char* hint) -> bool
{
    flags |= ImGuiInputTextFlags_CallbackResize;
    const auto resize = input_text_detail::resize_edited_string;
    if(hint != nullptr)
    {
        return InputTextWithHint(label, hint, value.data(), value.capacity() + 1, flags, resize, &value);
    }
    return InputText(label, value.data(), value.capacity() + 1, flags, resize, &value);
}

auto InputTextStringMultiline(const char* label, std::string& value, ImVec2 size, ImGuiInputTextFlags flags) -> bool
{
    return InputTextMultiline(label,
                              value.data(),
                              value.capacity() + 1,
                              size,
                              flags | ImGuiInputTextFlags_CallbackResize,
                              input_text_detail::resize_edited_string,
                              &value);
}

void PushFont(Font::Enum _font)
{
    auto font = GetFont(_font);
    PushFont(font, font->LegacySize);
}

ImFont* GetFont(Font::Enum _font)
{
    return s_ctx.m_font[_font];
}

void PushEnabled(bool _enabled)
{
    extern void PushItemFlag(int option, bool enabled);
    PushItemFlag(ImGuiItemFlags_Disabled, !_enabled);
    PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * (_enabled ? 1.0f : 0.5f));
}

void PopEnabled()
{
    extern void PopItemFlag();
    PopItemFlag();
    PopStyleVar();
}


bool IsReadonly()
{
    auto ctx = GetCurrentContext();
    return (ctx->CurrentItemFlags & ImGuiItemFlags_ReadOnly) != 0;
}

void RenderIconCentered(ImDrawList* draw_list, const ImVec2& center, const char* icon, ImU32 color)
{
    ImFont* font = GetFont();
    const float font_size = GetFontSize();
    unsigned int codepoint = 0;
    ImTextCharFromUtf8(&codepoint, icon, nullptr);
    const ImFontGlyph* glyph = font->GetFontBaked(font_size)->FindGlyph(static_cast<ImWchar>(codepoint));
    if(glyph == nullptr)
    {
        return;
    }
    // The glyph box is relative to where the text starts.
    const ImVec2 ink_center((glyph->X0 + glyph->X1) * 0.5f, (glyph->Y0 + glyph->Y1) * 0.5f);
    draw_list->AddText(font, font_size, ImFloor(center - ink_center), color, icon);
}

bool IconButton(const char* id, const char* icon, const char* tooltip, bool is_enabled)
{
    const float side = GetFrameHeight();
    BeginDisabled(!is_enabled);
    const bool is_pressed = Button(id, ImVec2(side, side));
    const ImRect rect(GetItemRectMin(), GetItemRectMax());
    RenderIconCentered(GetWindowDrawList(), rect.GetCenter(), icon, GetColorU32(ImGuiCol_Text));
    EndDisabled();
    SetItemTooltipEx("%s", tooltip);
    return is_pressed;
}

namespace
{
/// An open PushReadonly scope: the text color where it opened, and whether it is the one that made its values read
/// only (a scope inside a read-only one changes nothing).
struct readonly_scope
{
    ImVec4 text_color{};
    bool turns_readonly_on{};
};
ImVector<readonly_scope> g_readonly_scopes;
} // namespace

void PushReadonly(bool _enabled)
{
    g_readonly_scopes.push_back({GetStyleColorVec4(ImGuiCol_Text), _enabled && !IsReadonly()});
    _enabled |= IsReadonly();
    extern void PushItemFlag(int option, bool enabled);
    PushItemFlag(ImGuiItemFlags_ReadOnly, _enabled);
    //PushStyleVar(ImGuiStyleVar_Alpha, ImGui::GetStyle().Alpha * (_enabled ? 0.8f : 1.8f));
    PushStyleColor(ImGuiCol_Text, _enabled ? GetStyleColorVec4(ImGuiCol_TextDisabled) : GetStyleColorVec4(ImGuiCol_Text));
}

void PopReadonly()
{
    extern void PopItemFlag();
    PopItemFlag();
    PopStyleColor();
    //PopStyleVar();
    g_readonly_scopes.pop_back();
}

void PushReadonlyExempt()
{
    // The text color from before the scope that made the values around read only.
    ImVec4 text = GetStyleColorVec4(ImGuiCol_Text);
    for(int index = g_readonly_scopes.Size - 1; index >= 0 && IsReadonly(); --index)
    {
        if(g_readonly_scopes[index].turns_readonly_on)
        {
            text = g_readonly_scopes[index].text_color;
            break;
        }
    }
    extern void PushItemFlag(int option, bool enabled);
    PushItemFlag(ImGuiItemFlags_ReadOnly, false);
    PushStyleColor(ImGuiCol_Text, text);
}

void PopReadonlyExempt()
{
    extern void PopItemFlag();
    PopItemFlag();
    PopStyleColor();
}

void PushWindowFontSize(int size)
{
    auto font = ImGui::GetFont();
    PushFont(font, size);
    // auto ctx = GetCurrentContext();
    // ImGuiWindow* window = ctx->CurrentWindow;
    // IM_ASSERT(window);
    // auto currentScale = window->FontWindowScale;
    // s_ctx.m_fontScale.emplace_back(currentScale);

    // auto currentSize = GetFontSize();
    // float scale = float(size) / currentSize;

    // ImGui::SetWindowFontScale(scale);
}

void PopWindowFontSize()
{
    PopFont();
    // IM_ASSERT(!s_ctx.m_fontScale.empty());
    // auto scale = s_ctx.m_fontScale.back();
    // s_ctx.m_fontScale.pop_back();
    // ImGui::SetWindowFontScale(scale);

}

void PushWindowFontScale(float scale)
{
    auto font = ImGui::GetFont();
    PushFont(font, font->LegacySize * scale);
    // auto ctx = GetCurrentContext();
    // ImGuiWindow* window = ctx->CurrentWindow;
    // IM_ASSERT(window);
    // auto currentScale = window->FontWindowScale;
    // s_ctx.m_fontScale.emplace_back(currentScale);

    // ImGui::SetWindowFontScale(scale);
}

void PopWindowFontScale()
{
    PopFont();
    // IM_ASSERT(!s_ctx.m_fontScale.empty());
    // auto scale = s_ctx.m_fontScale.back();
    // s_ctx.m_fontScale.pop_back();
    // ImGui::SetWindowFontScale(scale);

}

uint64_t GetDrawCalls()
{
    return s_ctx.m_drawCalls;
}

void KeepAliveOneFrame(const gfx::texture::ptr& tex)
{
    s_ctx.m_keepAlive.emplace_back(tex);
}


} // namespace ImGui
