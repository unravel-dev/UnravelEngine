#include "stroke_step.h"

#include <editor/editing/editing_manager.h>

#include <memory>
#include <utility>

namespace unravel
{

void record_stroke_step(rtti::context& ctx, const std::string& name, std::function<void(bool use_after)> apply)
{
    auto shared = std::make_shared<const std::function<void(bool)>>(std::move(apply));
    auto& em = ctx.get_cached<editing_manager>();
    editing_manager::undo_scope scope(&em);
    em.do_action(
        name,
        [shared]()
        {
            (*shared)(true);
        },
        [shared]()
        {
            (*shared)(false);
        });
}

} // namespace unravel
