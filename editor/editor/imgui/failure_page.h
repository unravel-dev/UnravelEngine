#pragma once

#include <engine/loading_screen.h>

#include <chrono>
#include <string>

namespace unravel
{
/**
 * @brief The screen the editor shows when its start fails: what went wrong, what the failed module found,
 *        and the numbered steps of the fix.
 *
 * Each command and web page sits in a read-only field whose text can be selected and copied, beside a button
 * that copies the command or opens the page, and the footer copies the whole failure as text or quits.
 */
class failure_page
{
public:
    failure_page(std::string module, loading_screen::failure reason);

    /// Draws the whole screen. Called between the begin and the end of an ImGui frame.
    void draw();
    /// Ends the page, as its Quit button does.
    void close();
    auto is_closed() const -> bool;

private:
    void draw_content();
    void draw_findings();
    void draw_steps();
    void draw_step(size_t index, const loading_screen::fix_step& step);
    /// A read-only field of mono text with a button beside it; true when the button is pressed.
    auto draw_text_box(const char* id, const std::string& text, const char* button_label) -> bool;
    void draw_footer();
    /// The label of a copy button: "Copied" for a moment after it copied.
    auto get_copy_label(const std::string& id) const -> const char*;
    void copy(const std::string& id, const std::string& text);

    std::string module_;
    loading_screen::failure reason_;
    /// The height the content took on the frame before: the card is sized by it.
    float content_height_{};
    std::string copied_id_;
    std::chrono::steady_clock::time_point copied_at_{};
    bool is_closed_{};
};
} // namespace unravel
