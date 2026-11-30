#include "Slic3r/App/Rice/WorkspaceService.hpp"

#include "Slic3r/App/AppConfig.hpp"
#include "Slic3r/App/AppServices.hpp"
#include "Slic3r/Domain/Model.hpp"
#include "Slic3r/Domain/ModelObject.hpp"
#include "Slic3r/Domain/ModelVolume.hpp"
#include "Slic3r/Domain/Project.hpp"
#include "Slic3r/Log.hpp"
#include "Slic3r/Rice/Hashing.hpp"
#include "Slic3r/Rice/LineageCodec.hpp"
#include "Slic3r/Rice/ThumbnailRenderer.hpp"

#include <cstdlib>
#include <unordered_set>

namespace Slic3r::App::Rice {

namespace fs = std::filesystem;

WorkspaceService::WorkspaceService()
{
    start_workers();
}

WorkspaceService::~WorkspaceService()
{
    m_watcher.stop();
    stop_workers();
    m_index.close();
}

void WorkspaceService::start_workers()
{
    m_worker_stop   = false;
    m_worker_thread = std::thread([this]() { worker_loop(); });
}

void WorkspaceService::stop_workers()
{
    {
        std::lock_guard<std::mutex> lock(m_worker_mutex);
        m_worker_stop = true;
    }
    m_worker_cv.notify_all();
    if (m_worker_thread.joinable()) {
        m_worker_thread.join();
    }
}

void WorkspaceService::init_from_config()
{
    try {
        auto& cfg = AppServices::instance().app_config();
        const std::string saved_dir = cfg.get<std::string>("rice_workspace_dir");
        m_ui_state.preview_height   = static_cast<float>(cfg.get<double>("rice_preview_panel_height"));
        if (!saved_dir.empty()) {
            std::string err;
            if (!set_workspace_root(fs::path(saved_dir), &err)) {
                SPDLOG_WARN("RiceSlicer: failed to open saved workspace '{}': {}", saved_dir, err);
            }
        }
    } catch (const std::exception& e) {
        SPDLOG_WARN("RiceSlicer: WorkspaceService init_from_config error: {}", e.what());
    }
}

bool WorkspaceService::set_workspace_root(const fs::path& root_dir, std::string* error_out)
{
    m_watcher.stop();
    {
        std::lock_guard<std::mutex> lock(m_worker_mutex);
        m_thumb_queue.clear();
        m_rescan_requested = false;
    }

    Slic3r::Rice::WorkspaceConfig new_cfg(root_dir);
    if (!m_index.open(new_cfg, error_out)) {
        return false;
    }

    m_config = new_cfg;
    m_ui_state.selected_id       = 0;
    m_ui_state.selected_kind     = Slic3r::Rice::AssetKind::Unknown;
    m_ui_state.current_subdir    = "";
    m_ui_state.compare_version_num = 0;
    m_ui_state.compare_diff_png.clear();

    try {
        auto& app_cfg = AppServices::instance().app_config();
        app_cfg.set<std::string>("rice_workspace_dir", m_config.root_dir().string());
        app_cfg.save();
    } catch (...) {
    }

    m_watcher.start(
        m_config,
        [this]() { request_rescan(); },
        std::chrono::milliseconds{300}
    );

    request_rescan();
    m_revision.fetch_add(1);
    return true;
}

bool WorkspaceService::is_configured() const
{
    return m_config.is_configured() && m_index.is_open();
}

const Slic3r::Rice::WorkspaceConfig& WorkspaceService::config() const
{
    return m_config;
}

void WorkspaceService::request_rescan()
{
    {
        std::lock_guard<std::mutex> lock(m_worker_mutex);
        m_rescan_requested = true;
    }
    m_worker_cv.notify_one();
}

Slic3r::Rice::ScanStats WorkspaceService::scan_now()
{
    if (!is_configured()) {
        return {};
    }
    auto stats = m_index.scan_workspace();
    queue_missing_model_thumbnails();
    m_revision.fetch_add(1);
    return stats;
}

std::optional<Slic3r::Rice::ModelRecord> WorkspaceService::ingest_model(
    const fs::path& external_path,
    const std::string& target_subdir,
    std::string* error_out
)
{
    if (!is_configured()) {
        if (error_out) {
            *error_out = "Workspace directory is not configured.";
        }
        return std::nullopt;
    }

    auto rec = m_index.ingest_model(external_path, target_subdir, error_out);
    if (rec.has_value()) {
        enqueue_model_thumbnail(*rec);
        m_revision.fetch_add(1);
    }
    return rec;
}

Slic3r::Rice::RiceProjectLineage WorkspaceService::build_project_lineage(
    const Domain::Project& project
) const
{
    Slic3r::Rice::RiceProjectLineage lineage;
    lineage.schema_version = 1;
    lineage.project_uuid   = project.metadata().id;

    for (const auto& obj : project.model().objects) {
        if (!obj) {
            continue;
        }
        for (const auto& vol : obj->volumes) {
            if (!vol || vol->source.input_file.empty()) {
                continue;
            }
            Slic3r::Rice::LinkedModelRef ref;
            ref.object_id         = static_cast<int>(obj->id().id);
            ref.volume_id         = static_cast<int>(vol->id().id);
            ref.original_filepath = vol->source.input_file;

            if (is_configured()) {
                if (auto rel = m_config.to_relative_path(fs::path(vol->source.input_file))) {
                    ref.source_rel_path = *rel;
                    if (auto m = m_index.find_model_by_rel_path(*rel)) {
                        ref.imported_file_sha256 = m->current_sha256;
                        ref.imported_mesh_hash   = m->current_mesh_hash;
                        ref.imported_version     = m->current_version;
                    }
                }
            }
            if (ref.imported_file_sha256.empty()) {
                ref.imported_file_sha256 = Slic3r::Rice::sha256_file(fs::path(vol->source.input_file));
            }
            lineage.models.push_back(std::move(ref));
        }
    }
    return lineage;
}

void WorkspaceService::on_project_saved(
    const fs::path& project_path,
    const Domain::Project& project
)
{
    if (!is_configured()) {
        return;
    }
    auto lineage = build_project_lineage(project);
    if (m_index.record_project_save(project_path, lineage)) {
        m_revision.fetch_add(1);
    } else {
        request_rescan();
    }
}

Slic3r::Rice::SliceLineage WorkspaceService::build_slice_lineage(
    const Domain::Project& project
) const
{
    Slic3r::Rice::SliceLineage lineage;
    lineage.schema_version = 1;
    lineage.project_uuid   = project.metadata().id;

    if (is_configured() && !project.loaded_file_path().empty()) {
        if (auto rel = m_config.to_relative_path(fs::path(project.loaded_file_path().string()))) {
            lineage.project_rel_path = *rel;
        }
    }

    std::unordered_set<std::string> seen;
    for (const auto& obj : project.model().objects) {
        if (!obj) {
            continue;
        }
        for (const auto& vol : obj->volumes) {
            if (!vol || vol->source.input_file.empty() || !is_configured()) {
                continue;
            }
            if (auto rel = m_config.to_relative_path(fs::path(vol->source.input_file))) {
                if (seen.insert(*rel).second) {
                    lineage.model_rel_paths.push_back(*rel);
                    if (auto m = m_index.find_model_by_rel_path(*rel)) {
                        lineage.model_file_sha256s.push_back(m->current_sha256);
                    } else {
                        lineage.model_file_sha256s.push_back(
                            Slic3r::Rice::sha256_file(fs::path(vol->source.input_file))
                        );
                    }
                }
            }
        }
    }
    return lineage;
}

void WorkspaceService::register_pending_slice_export(
    const fs::path& dest_path,
    const Domain::Project& project
)
{
    if (!is_configured()) {
        return;
    }
    auto lineage = build_slice_lineage(project);
    std::lock_guard<std::mutex> lock(m_pending_slice_mutex);
    m_pending_slice_lineage[dest_path.lexically_normal().string()] = std::move(lineage);
}

void WorkspaceService::finalize_pending_slice_export(
    const fs::path& source_path,
    const fs::path& dest_path
)
{
    std::optional<Slic3r::Rice::SliceLineage> lineage;
    {
        std::lock_guard<std::mutex> lock(m_pending_slice_mutex);
        auto key = dest_path.lexically_normal().string();
        auto it  = m_pending_slice_lineage.find(key);
        if (it != m_pending_slice_lineage.end()) {
            lineage = std::move(it->second);
            m_pending_slice_lineage.erase(it);
        }
    }
    if (lineage.has_value()) {
        if (!Slic3r::Rice::embed_lineage_in_slice(source_path, *lineage)) {
            SPDLOG_WARN("RiceSlicer: failed to embed slice lineage into {}", source_path.string());
        }
    }
}

void WorkspaceService::enqueue_model_thumbnail(const Slic3r::Rice::ModelRecord& model)
{
    if (!is_configured() || model.current_sha256.empty()) {
        return;
    }
    fs::path png_path = m_config.thumbnails_dir() / (model.current_sha256 + ".png");
    std::error_code ec;
    if (fs::exists(png_path, ec)) {
        if (model.thumbnail_path != png_path.string()) {
            m_index.set_model_thumbnail(model.id, png_path.string());
            m_revision.fetch_add(1);
        }
        return;
    }

    {
        std::lock_guard<std::mutex> lock(m_worker_mutex);
        m_thumb_queue.push_back(ThumbJob{model.id, fs::path(model.abs_path), png_path});
    }
    m_worker_cv.notify_one();
}

void WorkspaceService::queue_missing_model_thumbnails()
{
    if (!is_configured()) {
        return;
    }
    auto models = m_index.list_models(false);
    for (const auto& m : models) {
        std::error_code ec;
        if (m.thumbnail_path.empty() || !fs::exists(m.thumbnail_path, ec)) {
            enqueue_model_thumbnail(m);
        }
    }
}

std::string WorkspaceService::ensure_version_diff_thumbnail(
    std::int64_t model_id,
    int old_version_num,
    int new_version_num
)
{
    if (!is_configured()) {
        return {};
    }
    auto versions = m_index.get_model_versions(model_id);
    std::optional<Slic3r::Rice::ModelVersionRecord> v_old, v_new;
    for (const auto& v : versions) {
        if (v.version_num == old_version_num) {
            v_old = v;
        }
        if (v.version_num == new_version_num) {
            v_new = v;
        }
    }
    if (!v_old || !v_new) {
        return {};
    }

    const fs::path out_png = m_config.thumbnails_dir() /
        ("diff_" + v_old->file_sha256.substr(0, 12) + "_" + v_new->file_sha256.substr(0, 12) + ".png");
    std::error_code ec;
    if (!fs::exists(out_png, ec)) {
        if (!Slic3r::Rice::render_version_diff_thumbnail(
                fs::path(v_old->snapshot_abs_path), fs::path(v_new->snapshot_abs_path), out_png, 320, 320
            ))
        {
            return {};
        }
    }
    return out_png.string();
}

void WorkspaceService::set_last_sidebar_rect(const SidebarRect& rect)
{
    std::lock_guard<std::mutex> lock(m_rect_mutex);
    m_last_sidebar_rect = rect;
}

SidebarRect WorkspaceService::last_sidebar_rect() const
{
    std::lock_guard<std::mutex> lock(m_rect_mutex);
    return m_last_sidebar_rect;
}

std::string WorkspaceService::suggested_default_workspace_dir()
{
    if (const char* home = std::getenv("HOME"); home && *home) {
        fs::path candidate = fs::path(home) / "3D printing";
        std::error_code ec;
        if (fs::exists(candidate, ec) && fs::is_directory(candidate, ec)) {
            return candidate.string();
        }
        return candidate.string();
    }
    return {};
}

void WorkspaceService::worker_loop()
{
    while (true) {
        bool do_rescan = false;
        std::optional<ThumbJob> job;

        {
            std::unique_lock<std::mutex> lock(m_worker_mutex);
            m_worker_cv.wait(lock, [this]() {
                return m_worker_stop || m_rescan_requested || !m_thumb_queue.empty();
            });
            if (m_worker_stop) {
                break;
            }
            if (m_rescan_requested) {
                m_rescan_requested = false;
                do_rescan          = true;
            } else if (!m_thumb_queue.empty()) {
                job = std::move(m_thumb_queue.front());
                m_thumb_queue.pop_front();
            }
        }

        if (do_rescan && is_configured()) {
            m_index.scan_workspace();
            queue_missing_model_thumbnails();
            m_revision.fetch_add(1);
        } else if (job.has_value() && is_configured()) {
            std::error_code ec;
            bool ok = fs::exists(job->png_path, ec);
            if (!ok) {
                ok = Slic3r::Rice::render_mesh_thumbnail(job->mesh_path, job->png_path, 256, 256);
            }
            if (ok) {
                m_index.set_model_thumbnail(job->model_id, job->png_path.string());
                m_revision.fetch_add(1);
            }
        }
    }
}

} // namespace Slic3r::App::Rice
