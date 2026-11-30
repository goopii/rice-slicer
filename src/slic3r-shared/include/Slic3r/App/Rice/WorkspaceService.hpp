#pragma once

#include "Slic3r/Rice/WorkspaceConfig.hpp"
#include "Slic3r/Rice/WorkspaceIndex.hpp"
#include "Slic3r/Rice/WorkspaceTypes.hpp"
#include "Slic3r/Rice/WorkspaceWatcher.hpp"

#include <atomic>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace Slic3r::Domain {
class Project;
} // namespace Slic3r::Domain

namespace Slic3r::App::Rice {

struct SidebarRect
{
    float x{0.f};
    float y{0.f};
    float w{0.f};
    float h{0.f};
    bool visible{false};

    bool contains(float px, float py) const
    {
        return visible && w > 0.f && h > 0.f && px >= x && px <= (x + w) && py >= y && py <= (y + h);
    }
};

struct SidebarUiState
{
    Slic3r::Rice::AssetKind active_tab{Slic3r::Rice::AssetKind::Model};
    Slic3r::Rice::AssetKind selected_kind{Slic3r::Rice::AssetKind::Unknown};
    std::int64_t selected_id{0};
    int compare_version_num{0}; // 0 = no diff compare active
    std::string compare_diff_png;
    std::string search_filter;
    std::string current_subdir; // subdir relative to models/, projects/, or sliced/
    bool grid_view{true};
    float preview_height{260.f};
    std::string status_banner;
};

class WorkspaceService
{
public:
    WorkspaceService();
    ~WorkspaceService();

    WorkspaceService(const WorkspaceService&)            = delete;
    WorkspaceService& operator=(const WorkspaceService&) = delete;

    /// Initialize from AppConfig's "rice_workspace_dir" (if configured).
    void init_from_config();

    /// Switch to a new workspace root directory, persisting to AppConfig.
    bool set_workspace_root(const std::filesystem::path& root_dir, std::string* error_out = nullptr);

    bool is_configured() const;
    const Slic3r::Rice::WorkspaceConfig& config() const;
    Slic3r::Rice::WorkspaceIndex& index() { return m_index; }
    const Slic3r::Rice::WorkspaceIndex& index() const { return m_index; }

    /// Trigger an asynchronous workspace rescan (models, projects, slices).
    void request_rescan();

    /// Synchronous scan (used immediately after explicit save/ingest actions).
    Slic3r::Rice::ScanStats scan_now();

    /// Monotonically increasing revision bumped on every index/thumbnail change.
    std::uint64_t revision() const { return m_revision.load(); }

    /// Ingest an external model into <workspace>/models/<subdir>, auto-versioning on overwrite.
    std::optional<Slic3r::Rice::ModelRecord> ingest_model(
        const std::filesystem::path& external_path,
        const std::string& target_subdir = "",
        std::string* error_out = nullptr
    );

    /// Build RiceProjectLineage from an active Domain::Project's model objects/volumes.
    Slic3r::Rice::RiceProjectLineage build_project_lineage(const Domain::Project& project) const;

    /// Record project lineage into Metadata/rice_slicer.json and refresh SQLite index.
    void on_project_saved(const std::filesystem::path& project_path, const Domain::Project& project);

    /// Build SliceLineage for the currently exported project.
    Slic3r::Rice::SliceLineage build_slice_lineage(const Domain::Project& project) const;

    /// Remember pending SliceLineage keyed by destination path before async export finishes.
    void register_pending_slice_export(
        const std::filesystem::path& dest_path,
        const Domain::Project& project
    );

    /// Called right after ResultExportDataFinalizer writes source_path, before moving to dest_path.
    void finalize_pending_slice_export(
        const std::filesystem::path& source_path,
        const std::filesystem::path& dest_path
    );

    /// Request background rendering of a model's isometric studio thumbnail.
    void enqueue_model_thumbnail(const Slic3r::Rice::ModelRecord& model);

    /// Render (synchronously or cached) a visual diff PNG between two versions of a model.
    std::string ensure_version_diff_thumbnail(
        std::int64_t model_id,
        int old_version_num,
        int new_version_num
    );

    // Tracked sidebar screen geometry (in logical canvas pixels) for OS drop-zone routing
    void set_last_sidebar_rect(const SidebarRect& rect);
    SidebarRect last_sidebar_rect() const;

    // Shared UI state across Prepare <-> Preview layout switches
    SidebarUiState& ui_state() { return m_ui_state; }

    /// Suggest default directory (e.g., ~/3D printing if it exists on disk).
    static std::string suggested_default_workspace_dir();

private:
    void start_workers();
    void stop_workers();
    void worker_loop();
    void queue_missing_model_thumbnails();

private:
    Slic3r::Rice::WorkspaceConfig m_config;
    Slic3r::Rice::WorkspaceIndex m_index;
    Slic3r::Rice::WorkspaceWatcher m_watcher;

    std::atomic<std::uint64_t> m_revision{0};

    mutable std::mutex m_rect_mutex;
    SidebarRect m_last_sidebar_rect;

    mutable std::mutex m_pending_slice_mutex;
    std::unordered_map<std::string, Slic3r::Rice::SliceLineage> m_pending_slice_lineage;

    // Background worker for async rescans & thumbnail rendering
    struct ThumbJob
    {
        std::int64_t model_id{0};
        std::filesystem::path mesh_path;
        std::filesystem::path png_path;
    };
    std::mutex m_worker_mutex;
    std::condition_variable m_worker_cv;
    bool m_worker_stop{false};
    bool m_rescan_requested{false};
    std::deque<ThumbJob> m_thumb_queue;
    std::thread m_worker_thread;

    SidebarUiState m_ui_state;
};

} // namespace Slic3r::App::Rice
