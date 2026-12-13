#include "failure_page.h"
#include "integration/imgui.h"
#include "screen_card.h"

#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>
#include <ospp/url.h>

#include <utility>

namespace unravel
{
namespace failure_page_detail
{
namespace
{
using screen_card::to_pixels;

// Sizes are in units of the font size, see screen_card.
constexpr float FAILURE_PAGE_WIDTH = 46.0f;
// The card's height before the first frame has measured its content.
constexpr float FAILURE_PAGE_START_HEIGHT = 24.0f;
constexpr float FAILURE_PAGE_TITLE_SCALE = 1.45f;
constexpr float FAILURE_PAGE_HEADING_SCALE = 0.85f;
constexpr float FAILURE_PAGE_SECTION_GAP = 1.1f;
constexpr float FAILURE_PAGE_STEP_GAP = 0.7f;
constexpr float FAILURE_PAGE_NUMBER_RADIUS = 0.62f;
constexpr float FAILURE_PAGE_STEP_INDENT = 2.0f;
constexpr float FAILURE_PAGE_BOX_PADDING_X = 0.6f;
constexpr float FAILURE_PAGE_BOX_PADDING_Y = 0.45f;
constexpr float FAILURE_PAGE_BOX_ROUNDING = 0.3f;
constexpr float FAILURE_PAGE_MUTED_ALPHA = 0.6f;
// How long a copy button says "Copied".
constexpr auto FAILURE_PAGE_COPIED_TIME = std::chrono::milliseconds(1500);
constexpr ImU32 FAILURE_PAGE_ALERT_COLOR = IM_COL32(232, 112, 92, 255);
constexpr ImU32 FAILURE_PAGE_BOX_COLOR = IM_COL32(0, 0, 0, 90);
constexpr ImU32 FAILURE_PAGE_BOX_BORDER_COLOR = IM_COL32(255, 255, 255, 22);
constexpr const char* FAILURE_PAGE_COPY_LABEL = ICON_MDI_CONTENT_COPY " Copy";
constexpr const char* FAILURE_PAGE_COPY_ALL_LABEL = ICON_MDI_CONTENT_COPY " Copy All";
constexpr const char* FAILURE_PAGE_COPIED_LABEL = ICON_MDI_CHECK " Copied";
constexpr const char* FAILURE_PAGE_OPEN_LABEL = ICON_MDI_OPEN_IN_NEW " Open";
constexpr const char* FAILURE_PAGE_QUIT_LABEL = "Quit";
constexpr const char* FAILURE_PAGE_DEFAULT_TITLE = "The editor could not start";

auto get_muted_color() -> ImVec4
{
    ImVec4 color = ImGui::GetStyleColorVec4(ImGuiCol_Text);
    color.w *= FAILURE_PAGE_MUTED_ALPHA;
    return color;
}

/// A small muted line above a section.
void draw_heading(const char* text)
{
    ImGui::PushStyleColor(ImGuiCol_Text, get_muted_color());
    ImGui::PushWindowFontScale(FAILURE_PAGE_HEADING_SCALE);
    ImGui::TextUnformatted(text);
    ImGui::PopWindowFontScale();
    ImGui::PopStyleColor();
}

void draw_gap(float font_units)
{
    ImGui::Dummy(ImVec2(0.0f, to_pixels(font_units)));
}

/// The numbered disc a step starts with, centered on the step's first line.
void draw_step_number(ImDrawList* draw_list, const ImVec2& top_left, size_t number)
{
    const float radius = to_pixels(FAILURE_PAGE_NUMBER_RADIUS);
    const ImVec2 center(top_left.x + radius, top_left.y + ImGui::GetTextLineHeight() * 0.5f);
    draw_list->AddCircleFilled(center, radius, ImGui::GetColorU32(ImGuiCol_ButtonActive));
    const auto label = std::to_string(number);
    const ImVec2 size = ImGui::CalcTextSize(label.c_str());
    draw_list->AddText(ImVec2(ImFloor(center.x - size.x * 0.5f), ImFloor(center.y - size.y * 0.5f)),
                       ImGui::GetColorU32(ImGuiCol_Text),
                       label.c_str());
}

auto calc_button_width(const char* label) -> float
{
    return ImGui::CalcTextSize(label, nullptr, true).x + ImGui::GetStyle().FramePadding.x * 2.0f;
}

/// The lines a word-wrapped text field breaks @p text into at @p wrap_width, counted as the field counts them: it
/// keeps the blanks at a break on the line before.
auto count_wrapped_lines(const std::string& text, float wrap_width) -> int
{
    const char* end = text.c_str() + text.size();
    int lines = 0;
    for(const char* s = text.c_str(); s < end; s = *s == '\n' ? s + 1 : s)
    {
        ++lines;
        s = ImFontCalcWordWrapPositionEx(ImGui::GetFont(),
                                         ImGui::GetFontSize(),
                                         s,
                                         end,
                                         wrap_width,
                                         ImDrawTextFlags_WrapKeepBlanks);
    }
    // A text that ends with a line break ends with an empty line.
    if(!text.empty() && text.back() == '\n')
    {
        ++lines;
    }
    return ImMax(lines, 1);
}

/// The height that shows all of @p text in a word-wrapped text field @p width wide, in the current font and frame
/// style, without a scrollbar. The field wraps its text inside its left padding and the room it keeps for a
/// scrollbar.
auto calc_text_field_height(const std::string& text, float width) -> float
{
    const ImGuiStyle& style = ImGui::GetStyle();
    const float wrap_width = ImMax(1.0f, width - style.FramePadding.x - style.ScrollbarSize);
    const auto lines = static_cast<float>(count_wrapped_lines(text, wrap_width));
    return lines * ImGui::GetFontSize() + style.FramePadding.y * 2.0f + style.FrameBorderSize * 2.0f;
}

/// The failure as text for the clipboard, its title first.
auto make_copy_text(const loading_screen::failure& reason) -> std::string
{
    const auto text = to_text(reason);
    return reason.title.empty() ? text : reason.title + "\n\n" + text;
}
} // namespace
} // namespace failure_page_detail

failure_page::failure_page(std::string module, loading_screen::failure reason)
    : module_(std::move(module))
    , reason_(std::move(reason))
{
}

void failure_page::draw()
{
    namespace detail = failure_page_detail;
    screen_card::begin_backdrop("##failure_page");
    const float height = content_height_ > 0.0f ? content_height_ : detail::to_pixels(detail::FAILURE_PAGE_START_HEIGHT);
    screen_card::card_layout layout{};
    layout.size = screen_card::fit_to_viewport(ImVec2(detail::to_pixels(detail::FAILURE_PAGE_WIDTH), height));
    if(screen_card::begin_card(layout))
    {
        const ImGuiStyle& style = ImGui::GetStyle();
        // The gap above the footer's buttons, and the buttons.
        const float footer_height =
            detail::to_pixels(detail::FAILURE_PAGE_SECTION_GAP) + style.ItemSpacing.y + ImGui::GetFrameHeight();
        float measured = 0.0f;
        // Content taller than the window scrolls; the footer stays in view. The scroll area is the card's own
        // color, not a box inside it.
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        const bool is_content_visible =
            ImGui::BeginChild("##failure_content", ImVec2(0.0f, -(footer_height + style.ItemSpacing.y)));
        ImGui::PopStyleColor();
        if(is_content_visible)
        {
            draw_content();
            measured = ImGui::GetCursorPosY();
        }
        ImGui::EndChild();
        draw_footer();
        content_height_ = measured + footer_height + style.ItemSpacing.y + 2.0f * screen_card::get_padding().y;
    }
    screen_card::end();
}

void failure_page::close()
{
    is_closed_ = true;
}

auto failure_page::is_closed() const -> bool
{
    return is_closed_;
}

void failure_page::draw_content()
{
    namespace detail = failure_page_detail;
    detail::draw_heading(module_.c_str());

    ImGui::PushWindowFontScale(detail::FAILURE_PAGE_TITLE_SCALE);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::ColorConvertU32ToFloat4(detail::FAILURE_PAGE_ALERT_COLOR));
    ImGui::TextUnformatted(ICON_MDI_ALERT_CIRCLE_OUTLINE);
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::TextWrapped("%s", reason_.title.empty() ? detail::FAILURE_PAGE_DEFAULT_TITLE : reason_.title.c_str());
    ImGui::PopWindowFontScale();

    detail::draw_gap(detail::FAILURE_PAGE_STEP_GAP);
    ImGui::TextWrapped("%s", reason_.message.c_str());
    draw_findings();
    draw_steps();
}

void failure_page::draw_findings()
{
    namespace detail = failure_page_detail;
    if(reason_.findings.empty())
    {
        return;
    }
    detail::draw_gap(detail::FAILURE_PAGE_SECTION_GAP);
    detail::draw_heading("Found");
    for(const auto& finding : reason_.findings)
    {
        ImGui::Bullet();
        ImGui::SameLine();
        ImGui::TextWrapped("%s", finding.c_str());
    }
}

void failure_page::draw_steps()
{
    namespace detail = failure_page_detail;
    if(reason_.steps.empty())
    {
        return;
    }
    detail::draw_gap(detail::FAILURE_PAGE_SECTION_GAP);
    detail::draw_heading("To fix it");
    for(size_t i = 0; i < reason_.steps.size(); ++i)
    {
        if(i > 0)
        {
            detail::draw_gap(detail::FAILURE_PAGE_STEP_GAP);
        }
        draw_step(i, reason_.steps[i]);
    }
}

void failure_page::draw_step(size_t index, const loading_screen::fix_step& step)
{
    namespace detail = failure_page_detail;
    ImGui::PushID(static_cast<int>(index));
    detail::draw_step_number(ImGui::GetWindowDrawList(), ImGui::GetCursorScreenPos(), index + 1);
    const float indent = detail::to_pixels(detail::FAILURE_PAGE_STEP_INDENT);
    ImGui::Indent(indent);
    ImGui::TextWrapped("%s", step.text.c_str());
    if(!step.command.empty())
    {
        const auto id = "command" + std::to_string(index);
        if(draw_text_box("##command", step.command, get_copy_label(id)))
        {
            copy(id, step.command);
        }
    }
    if(!step.link.empty() && draw_text_box("##link", step.link, detail::FAILURE_PAGE_OPEN_LABEL))
    {
        os::url::open(step.link);
    }
    ImGui::Unindent(indent);
    ImGui::PopID();
}

auto failure_page::draw_text_box(const char* id, const std::string& text, const char* button_label) -> bool
{
    namespace detail = failure_page_detail;
    ImGui::PushID(id);
    const ImGuiStyle& style = ImGui::GetStyle();
    const ImVec2 padding(detail::to_pixels(detail::FAILURE_PAGE_BOX_PADDING_X),
                         detail::to_pixels(detail::FAILURE_PAGE_BOX_PADDING_Y));
    // Wide enough for either label of a copy button, so the box keeps its width when it says "Copied".
    const float button_width = ImMax(detail::calc_button_width(button_label),
                                     detail::calc_button_width(detail::FAILURE_PAGE_COPIED_LABEL));
    const float box_width = ImMax(ImGui::GetContentRegionAvail().x - button_width - style.ItemSpacing.x,
                                  4.0f * padding.x);
    const ImVec2 box_min = ImGui::GetCursorScreenPos();

    // A read-only field, so the text can be selected and copied by hand as well as by the button.
    ImGui::PushFont(ImGui::Font::Mono);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, padding);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, detail::to_pixels(detail::FAILURE_PAGE_BOX_ROUNDING));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImGui::ColorConvertU32ToFloat4(detail::FAILURE_PAGE_BOX_COLOR));
    ImGui::PushStyleColor(ImGuiCol_Border, ImGui::ColorConvertU32ToFloat4(detail::FAILURE_PAGE_BOX_BORDER_COLOR));
    std::string field_text = text;
    ImGui::InputTextMultiline("##text",
                              field_text.data(),
                              field_text.size() + 1,
                              ImVec2(box_width, detail::calc_text_field_height(text, box_width)),
                              ImGuiInputTextFlags_ReadOnly | ImGuiInputTextFlags_WordWrap);
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
    ImGui::PopFont();
    const ImVec2 box_max = ImGui::GetItemRectMax();

    ImGui::SetCursorScreenPos(ImVec2(box_max.x + style.ItemSpacing.x, box_min.y));
    const bool is_pressed = ImGui::Button(button_label, ImVec2(button_width, 0.0f));
    const float bottom = ImMax(box_max.y, ImGui::GetItemRectMax().y);
    ImGui::SetCursorScreenPos(ImVec2(box_min.x, bottom));
    ImGui::Dummy(ImVec2(0.0f, 0.0f));
    ImGui::PopID();
    return is_pressed;
}

void failure_page::draw_footer()
{
    namespace detail = failure_page_detail;
    detail::draw_gap(detail::FAILURE_PAGE_SECTION_GAP);
    const float right_x = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    const char* copy_all_label = get_copy_label("all") == detail::FAILURE_PAGE_COPIED_LABEL
                                     ? detail::FAILURE_PAGE_COPIED_LABEL
                                     : detail::FAILURE_PAGE_COPY_ALL_LABEL;
    const float copy_all_width = ImMax(detail::calc_button_width(detail::FAILURE_PAGE_COPY_ALL_LABEL),
                                       detail::calc_button_width(detail::FAILURE_PAGE_COPIED_LABEL));
    ImGui::PushID("##copy_all");
    if(ImGui::Button(copy_all_label, ImVec2(copy_all_width, 0.0f)))
    {
        copy("all", detail::make_copy_text(reason_));
    }
    ImGui::PopID();
    ImGui::SetItemTooltipEx("%s", "Copy the problem, what was found and the steps as text.");

    const float quit_width = detail::calc_button_width(detail::FAILURE_PAGE_QUIT_LABEL);
    ImGui::SameLine(right_x - quit_width);
    if(ImGui::Button(detail::FAILURE_PAGE_QUIT_LABEL, ImVec2(quit_width, 0.0f)))
    {
        close();
    }
    ImGui::SetItemTooltipEx("%s", "Close the editor. Start it again once the steps are done.");
}

auto failure_page::get_copy_label(const std::string& id) const -> const char*
{
    namespace detail = failure_page_detail;
    const bool is_copied = copied_id_ == id && std::chrono::steady_clock::now() - copied_at_ < detail::FAILURE_PAGE_COPIED_TIME;
    return is_copied ? detail::FAILURE_PAGE_COPIED_LABEL : detail::FAILURE_PAGE_COPY_LABEL;
}

void failure_page::copy(const std::string& id, const std::string& text)
{
    ImGui::SetClipboardText(text.c_str());
    copied_id_ = id;
    copied_at_ = std::chrono::steady_clock::now();
}
} // namespace unravel
