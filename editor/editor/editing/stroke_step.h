#pragma once

#include <context/context.hpp>

#include <functional>
#include <string>

namespace unravel
{

/**
 * @brief Records a brush stroke that already changed the scene's data as one undo step: @p apply(true) puts the
 * stroke's result back and @p apply(false) what was there before it. The Scene view's brushes (terrain, foliage)
 * stroke outside any action, so each stroke's end records its step through this. Recording runs @p apply(true) once,
 * which is where a stroke writes its files.
 */
void record_stroke_step(rtti::context& ctx, const std::string& name, std::function<void(bool use_after)> apply);

} // namespace unravel
