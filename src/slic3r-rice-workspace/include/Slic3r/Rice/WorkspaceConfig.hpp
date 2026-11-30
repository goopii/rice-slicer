#pragma once

#include "Slic3r/Rice/WorkspaceTypes.hpp"

#include <filesystem>
#include <optional>
#include <string>

namespace Slic3r::Rice {

class WorkspaceConfig
{
public:
    WorkspaceConfig() = default;
    explicit WorkspaceConfig(std::filesystem::path root_dir);

    bool is_configured() const { return !m_root_dir.empty(); }
    const std::filesystem::path& root_dir() const { return m_root_dir; }

    std::filesystem::path models_dir() const { return m_root_dir / "models"; }
    std::filesystem::path projects_dir() const { return m_root_dir / "projects"; }
    std::filesystem::path sliced_dir() const { return m_root_dir / "sliced"; }
    std::filesystem::path meta_dir() const { return m_root_dir / ".rice-slicer"; }
    std::filesystem::path versions_dir() const { return meta_dir() / "versions"; }
    std::filesystem::path thumbnails_dir() const { return meta_dir() / "thumbnails"; }
    std::filesystem::path db_path() const { return meta_dir() / "index.sqlite"; }

    /// Create models/, projects/, sliced/, and .rice-slicer/{versions,thumbnails} if missing.
    bool ensure_directories(std::string* error_out = nullptr) const;

    /// Convert an absolute path inside the workspace into a forward-slash relative path.
    std::optional<std::string> to_relative_path(const std::filesystem::path& abs_path) const;

    /// Resolve a workspace-relative path safely (preventing path traversal outside root).
    std::optional<std::filesystem::path> resolve_relative_path(const std::string& rel_path) const;

    static AssetKind classify_extension(const std::filesystem::path& path);
    static bool is_model_extension(const std::filesystem::path& path);
    static bool is_project_extension(const std::filesystem::path& path);
    static bool is_slice_extension(const std::filesystem::path& path);

private:
    std::filesystem::path m_root_dir;
};

} // namespace Slic3r::Rice
