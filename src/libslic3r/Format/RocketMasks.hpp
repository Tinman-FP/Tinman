#pragma once

#include <cstddef>
#include <string>

namespace Slic3r {

class Model;

// A Rocket Slicer project (.3mf) keeps the masks of its parts, the areas with settings of their own, outside
// the 3MF model. Adds each mask without fibre to the object loaded from the same file as a modifier with
// "No fiber" on. Does nothing for other files, and returns the number of modifiers added.
size_t add_rocket_no_fiber_masks(const std::string &path, Model &model);

} // namespace Slic3r
