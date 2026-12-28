#pragma once

#include <hpp/small_vector.hpp>

namespace unravel
{

/**
 * @brief A list of @p T for each submesh of a model: one for each place the submesh is drawn at.
 *
 * Every model holds several of these, so they hold inline only what most models have: a few submeshes in one place each.
 */
template<typename T>
using submesh_lists = hpp::small_vector<hpp::small_vector<T, 1>, 4>;

} // namespace unravel
