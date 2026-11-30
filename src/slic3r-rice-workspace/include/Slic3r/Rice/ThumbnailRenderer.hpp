#pragma once

#include "Slic3r/Rice/Hashing.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace Slic3r::Rice {

/// Render a clean isometric, z-buffered, studio-shaded PNG thumbnail of a 3D mesh (.stl or .obj).
/// Thread-safe (pure CPU rasterizer, no OpenGL context required).
bool render_mesh_thumbnail(
    const std::filesystem::path& mesh_path,
    const std::filesystem::path& out_png_path,
    int width  = 256,
    int height = 256
);

/// Render a visual comparison PNG overlaying an older model version (cool blue-cyan)
/// against a newer model version (warm Prusa orange) in a shared isometric camera frame.
bool render_version_diff_thumbnail(
    const std::filesystem::path& old_mesh_path,
    const std::filesystem::path& new_mesh_path,
    const std::filesystem::path& out_png_path,
    int width  = 320,
    int height = 320
);

} // namespace Slic3r::Rice
