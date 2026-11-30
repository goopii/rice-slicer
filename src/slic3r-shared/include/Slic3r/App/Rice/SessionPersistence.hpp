#pragma once

#include <boost/filesystem/path.hpp>
#include <cstddef>
#include <string>

namespace Slic3r::Biz {
class ProjectInteractor;
} // namespace Slic3r::Biz

namespace Slic3r::App::Rice {

struct SessionTabRecord
{
    std::string loaded_file_path; // Original .3mf path on disk, if any
    std::string file_name;        // Display name (empty for untitled "New project")
    std::string snapshot_file;    // Relative filename inside session dir, or empty if clean saved file
    bool unsaved{false};
};

struct SessionRestoreResult
{
    bool has_saved_session{false};
    std::size_t restored_count{0};
    std::size_t failed_count{0};
};

/**
 * @brief Persists and restores all open project tabs (including unsaved and untitled tabs)
 * across application restarts.
 */
class SessionPersistence
{
public:
    static boost::filesystem::path default_session_dir();

    static bool save_session(
        Biz::ProjectInteractor& project_interactor,
        const boost::filesystem::path& session_dir = default_session_dir()
    );

    static SessionRestoreResult restore_session(
        Biz::ProjectInteractor& project_interactor,
        const boost::filesystem::path& session_dir = default_session_dir()
    );
};

} // namespace Slic3r::App::Rice
