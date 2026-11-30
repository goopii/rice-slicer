#include "Slic3r/Rice/WorkspaceConfig.hpp"

#include <algorithm>
#include <cctype>
#include <system_error>

namespace Slic3r::Rice {

namespace fs = std::filesystem;

namespace {

std::string to_lower_ext(const fs::path& path)
{
    std::string ext = path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return ext;
}

} // namespace

WorkspaceConfig::WorkspaceConfig(fs::path root_dir)
{
    if (!root_dir.empty()) {
        std::error_code ec;
        auto canonical = fs::weakly_canonical(root_dir, ec);
        m_root_dir = ec ? root_dir.lexically_normal() : canonical;
    }
}

bool WorkspaceConfig::ensure_directories(std::string* error_out) const
{
    if (!is_configured()) {
        if (error_out) {
            *error_out = "Workspace root directory is not configured.";
        }
        return false;
    }

    const fs::path dirs[] = {
        m_root_dir,
        models_dir(),
        projects_dir(),
        sliced_dir(),
        meta_dir(),
        versions_dir(),
        thumbnails_dir(),
    };

    for (const auto& dir : dirs) {
        std::error_code ec;
        fs::create_directories(dir, ec);
        if (ec) {
            if (error_out) {
                *error_out = "Failed to create directory '" + dir.string() + "': " + ec.message();
            }
            return false;
        }
    }
    return true;
}

std::optional<std::string> WorkspaceConfig::to_relative_path(const fs::path& abs_path) const
{
    if (!is_configured() || abs_path.empty()) {
        return std::nullopt;
    }

    std::error_code ec;
    fs::path norm = fs::weakly_canonical(abs_path, ec);
    if (ec) {
        norm = abs_path.lexically_normal();
    }

    fs::path rel = norm.lexically_relative(m_root_dir);
    if (rel.empty()) {
        return std::nullopt;
    }

    std::string generic = rel.generic_string();
    if (generic.empty() || generic == "." || generic.rfind("..", 0) == 0) {
        return std::nullopt;
    }
    return generic;
}

std::optional<fs::path> WorkspaceConfig::resolve_relative_path(const std::string& rel_path) const
{
    if (!is_configured() || rel_path.empty()) {
        return std::nullopt;
    }

    fs::path candidate = (m_root_dir / fs::path(rel_path)).lexically_normal();
    fs::path back_rel  = candidate.lexically_relative(m_root_dir);
    std::string s      = back_rel.generic_string();
    if (s.empty() || s == "." || s.rfind("..", 0) == 0) {
        return std::nullopt;
    }
    return candidate;
}

bool WorkspaceConfig::is_model_extension(const fs::path& path)
{
    const std::string ext = to_lower_ext(path);
    return ext == ".stl" || ext == ".obj" || ext == ".step" || ext == ".stp" || ext == ".amf";
}

bool WorkspaceConfig::is_project_extension(const fs::path& path)
{
    return to_lower_ext(path) == ".3mf";
}

bool WorkspaceConfig::is_slice_extension(const fs::path& path)
{
    const std::string ext = to_lower_ext(path);
    return ext == ".bgcode" || ext == ".gcode" || ext == ".gco" || ext == ".g";
}

AssetKind WorkspaceConfig::classify_extension(const fs::path& path)
{
    if (is_model_extension(path)) {
        return AssetKind::Model;
    }
    if (is_project_extension(path)) {
        return AssetKind::Project;
    }
    if (is_slice_extension(path)) {
        return AssetKind::Slice;
    }
    return AssetKind::Unknown;
}

} // namespace Slic3r::Rice
