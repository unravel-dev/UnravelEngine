/*
 * Copyright 2011-2023 Branimir Karadzic. All rights reserved.
 * License: https://github.com/bkaradzic/bgfx/blob/master/LICENSE
 */

#ifndef IMGUI_H_HEADER_GUARD
#define IMGUI_H_HEADER_GUARD

#include <engine/rendering/render_window.h>

#include "fonts/icons/icons_material_design_icons.h"

#include "graphics/graphics.h"
#include <imgui_includes.h>

#include <engine/assets/asset_handle.h>
#include <engine/rendering/render_texture.h>
#include <graphics/texture.h>

inline uint32_t imguiRGBA(uint8_t _r, uint8_t _g, uint8_t _b, uint8_t _a = 255)
{
    return 0 | (uint32_t(_r) << 0) | (uint32_t(_g) << 8) | (uint32_t(_b) << 16) | (uint32_t(_a) << 24);
}

namespace bx
{
struct AllocatorI;
}

void imguiCreate(unravel::render_window* window, float _fontSize = 18.0f, bx::AllocatorI* _allocator = NULL);
/// Creates the image programs built from the editor's shader assets (cubemaps, sRGB textures).
void imguiCreateCubemapProgram();
void imguiDestroy();

void imguiProcessEvent(os::event& e);

void imguiBeginFrame(float dt);
void imguiEndFrame(bgfx::ViewId id);

namespace ImGui
{
#define IMGUI_FLAGS_NONE        UINT8_C(1 << 0)
#define IMGUI_FLAGS_ALPHA_BLEND UINT8_C(1 << 1)
#define IMGUI_FLAGS_CUBEMAP     UINT8_C(1 << 3)
/// Reads of the texture return linear light (is_read_as_light): the draw encodes its texels for display.
#define IMGUI_FLAGS_LINEAR_LIGHT UINT8_C(1 << 4)

/// A text field that edits @p value in place and grows it as it is typed, so a text of any length is kept whole.
/// @param hint Shown in the empty field; null for none.
/// @return True when the text changed this frame.
auto InputTextString(const char* label, std::string& value, ImGuiInputTextFlags flags = 0, const char* hint = nullptr) -> bool;
/// InputTextString over several lines.
auto InputTextStringMultiline(const char* label, std::string& value, ImVec2 size, ImGuiInputTextFlags flags = 0) -> bool;

struct Font
{
    enum Enum
    {
        Thin,
        ExtraLight,
        Light,
        Regular,
        Medium,
        SemiBold,
        Bold,
        ExtraBold,
        Black,

        Mono,
        BigIcons,
        Count
    };
};

uint64_t GetDrawCalls();

void PushFont(Font::Enum _font);
ImFont* GetFont(Font::Enum _font);
void PushWindowFontSize(int size);
void PopWindowFontSize();
void PushWindowFontScale(float scale);
void PopWindowFontScale();

void KeepAliveOneFrame(const gfx::texture::ptr& tex);

union ImTexture
{
    struct
    {
        bgfx::TextureHandle handle;
        bgfx::ProgramHandle phandle;
        uint8_t flags;
        uint8_t mip;
        uint8_t index;
    } s;
    ImTextureID id;
};

inline ImTexture ToTex(bgfx::TextureHandle _handle,
                       uint8_t _index,
                       bgfx::ProgramHandle _phandle,
                       uint8_t _mip = 0,
                       uint8_t _flags = IMGUI_FLAGS_ALPHA_BLEND)
{
    ImTexture tex;
    tex.s.handle = _handle;
    tex.s.phandle = _phandle;
    tex.s.flags = _flags;
    tex.s.mip = _mip;
    tex.s.index = _index;
    return tex;
}
///
inline ImTextureID ToId(bgfx::TextureHandle _handle, uint8_t _mip = 0, uint8_t _flags = IMGUI_FLAGS_ALPHA_BLEND)
{
    ImTexture tex = ToTex(_handle, 0, {bgfx::kInvalidHandle}, _mip, _flags);
    return tex.id;
}

inline ImTexture FromId(ImTextureID _id)
{
    ImTexture tex;
    tex.id = _id;
    return tex;
}

inline ImTextureID ToId(const gfx::texture& _handle, uint8_t _mip = 0, uint8_t _flags = IMGUI_FLAGS_ALPHA_BLEND)
{
    if(_handle.info.cubeMap)
    {
        _flags |= IMGUI_FLAGS_CUBEMAP;
    }
    if(unravel::is_read_as_light(_handle))
    {
        _flags |= IMGUI_FLAGS_LINEAR_LIGHT;
    }

    return ToId(_handle.native_handle(), _mip, _flags);
}

inline ImTextureID ToId(const gfx::texture::ptr& _handle, uint8_t _mip = 0, uint8_t _flags = IMGUI_FLAGS_ALPHA_BLEND)
{
    if(!_handle)
    {
        return {};
    }

    KeepAliveOneFrame(_handle);
    return ToId(*_handle, _mip, _flags);
}

inline ImTextureID ToId(const asset_handle<gfx::texture>& _handle,
                        uint8_t _mip = 0,
                        uint8_t _flags = IMGUI_FLAGS_ALPHA_BLEND)
{
    return ToId(_handle.get(), _mip, _flags);
}

inline ImVec2 GetSize(const gfx::texture& tex, const ImVec2& fallback = {})
{
    return ImVec2{float(tex.info.width * (tex.info.cubeMap ? 4 : 1)), float(tex.info.height * (tex.info.cubeMap ? 3 : 1))};
}

inline ImVec2 GetSize(const gfx::texture::ptr& tex, const ImVec2& fallback = {})
{
    if(tex)
    {
        return GetSize(*tex, fallback);
    }

    return fallback;
}

inline ImVec2 GetSize(const asset_handle<gfx::texture>& _handle, const ImVec2& fallback = {})
{
    if(_handle.is_ready())
    {
        return GetSize(_handle.get(), fallback);
    }

    return fallback;
}

// Helper function for passing bgfx::TextureHandle to ImGui::Image.
inline void Image(bgfx::TextureHandle _handle,
                  uint8_t _mip,
                  uint8_t _flags,
                  const ImVec2& _size,
                  const ImVec2& _uv0 = ImVec2(0.0f, 0.0f),
                  const ImVec2& _uv1 = ImVec2(1.0f, 1.0f))
{
    Image(ToId(_handle, _mip, _flags), _size, _uv0, _uv1);
}

// Helper function for passing bgfx::TextureHandle to ImGui::Image.
inline void Image(bgfx::TextureHandle _handle,
                  const ImVec2& _size,
                  const ImVec2& _uv0 = ImVec2(0.0f, 0.0f),
                  const ImVec2& _uv1 = ImVec2(1.0f, 1.0f))
{
    Image(_handle, 0, IMGUI_FLAGS_ALPHA_BLEND, _size, _uv0, _uv1);
}

// Helper function for passing bgfx::TextureHandle to ImGui::ImageButton.
inline bool ImageButton(bgfx::TextureHandle _handle,
                        uint8_t _mip,
                        uint8_t _flags,
                        const ImVec2& _size,
                        const ImVec2& _uv0 = ImVec2(0.0f, 0.0f),
                        const ImVec2& _uv1 = ImVec2(1.0f, 1.0f),
                        const ImVec4& _bgCol = ImVec4(0.0f, 0.0f, 0.0f, 0.0f),
                        const ImVec4& _tintCol = ImVec4(1.0f, 1.0f, 1.0f, 1.0f))
{
    return ImageButton("image", ToId(_handle, _mip, _flags), _size, _uv0, _uv1, _bgCol, _tintCol);
}

// Helper function for passing bgfx::TextureHandle to ImGui::ImageButton.
inline bool ImageButton(bgfx::TextureHandle _handle,
                        const ImVec2& _size,
                        const ImVec2& _uv0 = ImVec2(0.0f, 0.0f),
                        const ImVec2& _uv1 = ImVec2(1.0f, 1.0f),
                        const ImVec4& _bgCol = ImVec4(0.0f, 0.0f, 0.0f, 0.0f),
                        const ImVec4& _tintCol = ImVec4(1.0f, 1.0f, 1.0f, 1.0f))
{
    return ImageButton(_handle, 0, IMGUI_FLAGS_ALPHA_BLEND, _size, _uv0, _uv1, _bgCol, _tintCol);
}

///
inline void NextLine()
{
    SetCursorPosY(GetCursorPosY() + GetTextLineHeightWithSpacing());
}

///
inline bool MouseOverArea()
{
    return false || ImGui::IsAnyItemActive() || ImGui::IsAnyItemHovered() ||
           ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow) || ImGuizmo::IsOver();
}

bool IsReadonly();

/// Draws an icon so that its drawn shape, not its text box, is centered on the point. The icon
/// font sits lower in the line than the text fonts, so a centered text box leaves icons off center.
void RenderIconCentered(ImDrawList* draw_list, const ImVec2& center, const char* icon, ImU32 color);
/// A square button of the frame's height with @p icon centered on it, saying @p tooltip on hover.
/// @return True when clicked.
bool IconButton(const char* id, const char* icon, const char* tooltip, bool is_enabled = true);
/// Opens a scope whose values are shown and not edited: sliders, drags and text inputs take no edit, and text is
/// drawn muted. A scope inside a read-only one is read only whatever it asks for.
void PushReadonly(bool _enabled);

///
void PopReadonly();

/// Inside a read-only scope, opens one whose widgets work and draw as outside it: for what a read-only view still
/// lets the user do, such as opening the object somewhere, playing it or choosing what of it to look at.
void PushReadonlyExempt();

///
void PopReadonlyExempt();
///
void PushEnabled(bool _enabled);

///
void PopEnabled();

} // namespace ImGui

#endif // IMGUI_H_HEADER_GUARD
