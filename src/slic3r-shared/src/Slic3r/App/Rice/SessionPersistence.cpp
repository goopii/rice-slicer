#include "Slic3r/App/Rice/SessionPersistence.hpp"

#include "Slic3r/Biz/Format/3mf.hpp"
#include "Slic3r/Biz/ObservableProjectList.hpp"
#include "Slic3r/Biz/ProjectInteractor.hpp"
#include "Slic3r/Directories.hpp"
#include "Slic3r/Domain/Project.hpp"
#include "Slic3r/Log.hpp"

#include <boost/filesystem/operations.hpp>
#include <boost/nowide/fstream.hpp>
#include <chrono>
#include <fmt/format.h>
#include <nlohmann/json.hpp>
#include <optional>
#include <random>
#include <unordered_set>
#include <vector>

namespace Slic3r::App::Rice {

namespace fs = boost::filesystem;

namespace {

constexpr int kSessionSchemaVersion = 1;
constexpr const char* kManifestFilename = "session.json";

std::string generate_session_generation_id()
{
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch()
                        )
                            .count();
    thread_local std::mt19937_64 rng{std::random_device{}()};
    const std::uint32_t rand_bits = static_cast<std::uint32_t>(rng() & 0xFFFFFFFFu);
    return fmt::format("{}_{:08x}", now_ms, rand_bits);
}

bool replace_file_atomically(const fs::path& src, const fs::path& dst, boost::system::error_code& ec)
{
    ec.clear();
#ifdef _WIN32
    if (fs::exists(dst, ec)) {
        fs::remove(dst, ec);
    }
    ec.clear();
#endif
    fs::rename(src, dst, ec);
    return !ec;
}

} // namespace

fs::path SessionPersistence::default_session_dir()
{
    return fs::path(Slic3r::data_dir()) / "session";
}

bool SessionPersistence::save_session(
    Biz::ProjectInteractor& project_interactor,
    const fs::path& session_dir
)
{
    const Biz::ObservableProjectList& open_tabs = project_interactor.observable_project_list();
    if (open_tabs.size() == 0) {
        return false;
    }

    boost::system::error_code ec;
    if (!fs::exists(session_dir, ec)) {
        if (!fs::create_directories(session_dir, ec) && ec) {
            SPDLOG_WARN(
                "RiceSlicer: failed to create session directory '{}': {}",
                session_dir.string(),
                ec.message()
            );
            return false;
        }
    }

    const std::string gen_id = generate_session_generation_id();
    const Domain::SelectionId selected_id = project_interactor.selected_project_id();

    std::vector<SessionTabRecord> tabs;
    tabs.reserve(open_tabs.size());
    std::unordered_set<std::string> keep_files;
    keep_files.insert(kManifestFilename);

    std::size_t active_tab_index = 0;

    for (std::size_t i = 0; i < open_tabs.size(); ++i) {
        const Domain::SelectionId project_id = open_tabs.at(i);
        if (!project_interactor.project_exists(project_id)) {
            continue;
        }

        if (project_id == selected_id) {
            active_tab_index = tabs.size();
        }

        const Domain::Project& project = project_interactor.project(project_id);
        const bool is_unsaved = project_interactor.backup_store().is_project_unsaved(project_id);
        const fs::path loaded_path = project.loaded_file_path();

        boost::system::error_code file_ec;
        const bool can_reopen_directly = !is_unsaved && !loaded_path.empty()
            && fs::is_regular_file(loaded_path, file_ec) && !file_ec;

        SessionTabRecord rec;
        rec.loaded_file_path = loaded_path.string();
        rec.file_name        = project.file_name();
        rec.unsaved          = is_unsaved;

        if (!can_reopen_directly) {
            const std::string snap_name = fmt::format("tab_{}_{}.3mf", gen_id, tabs.size());
            const fs::path snap_path    = session_dir / snap_name;
            const fs::path part_path    = session_dir / (snap_name + ".part");

            try {
                store_3mf(part_path.string(), project, {});
                boost::system::error_code rename_ec;
                if (replace_file_atomically(part_path, snap_path, rename_ec)) {
                    rec.snapshot_file = snap_name;
                    keep_files.insert(snap_name);
                } else {
                    SPDLOG_WARN(
                        "RiceSlicer: failed to finalize session snapshot '{}': {}",
                        snap_path.string(),
                        rename_ec.message()
                    );
                    fs::remove(part_path, rename_ec);
                }
            } catch (const std::exception& e) {
                SPDLOG_WARN(
                    "RiceSlicer: failed to snapshot project '{}' for session persistence: {}",
                    rec.file_name.empty() ? "New project" : rec.file_name,
                    e.what()
                );
                boost::system::error_code rm_ec;
                fs::remove(part_path, rm_ec);
            }
        }

        // Only record tabs that have either a valid snapshot or a file path on disk.
        if (!rec.snapshot_file.empty() || !rec.loaded_file_path.empty()) {
            tabs.push_back(std::move(rec));
        }
    }

    if (tabs.empty()) {
        return false;
    }

    if (active_tab_index >= tabs.size()) {
        active_tab_index = tabs.size() - 1;
    }

    nlohmann::json manifest;
    manifest["schema_version"]   = kSessionSchemaVersion;
    manifest["active_tab_index"] = active_tab_index;
    manifest["tabs"]             = nlohmann::json::array();

    for (const SessionTabRecord& tab : tabs) {
        manifest["tabs"].push_back(nlohmann::json{
            {"loaded_file_path", tab.loaded_file_path},
            {"file_name", tab.file_name},
            {"snapshot_file", tab.snapshot_file},
            {"unsaved", tab.unsaved}
        });
    }

    const fs::path manifest_path     = session_dir / kManifestFilename;
    const fs::path manifest_tmp_path = session_dir / (std::string(kManifestFilename) + ".tmp");

    try {
        boost::nowide::ofstream ofs(manifest_tmp_path.string(), std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            SPDLOG_WARN("RiceSlicer: could not open session manifest '{}'", manifest_tmp_path.string());
            return false;
        }
        ofs << manifest.dump(2) << '\n';
        ofs.flush();
        if (!ofs.good()) {
            SPDLOG_WARN("RiceSlicer: failed writing session manifest '{}'", manifest_tmp_path.string());
            return false;
        }
    } catch (const std::exception& e) {
        SPDLOG_WARN("RiceSlicer: exception writing session manifest: {}", e.what());
        return false;
    }

    boost::system::error_code rename_ec;
    if (!replace_file_atomically(manifest_tmp_path, manifest_path, rename_ec)) {
        SPDLOG_WARN(
            "RiceSlicer: failed to atomically replace '{}': {}",
            manifest_path.string(),
            rename_ec.message()
        );
        fs::remove(manifest_tmp_path, rename_ec);
        return false;
    }

    // Prune stale snapshots and leftover temp files from previous sessions.
    boost::system::error_code iter_ec;
    for (fs::directory_iterator it(session_dir, iter_ec), end; !iter_ec && it != end; it.increment(iter_ec)) {
        boost::system::error_code status_ec;
        if (!fs::is_regular_file(it->path(), status_ec) || status_ec) {
            continue;
        }
        const std::string filename = it->path().filename().string();
        if (keep_files.contains(filename)) {
            continue;
        }
        boost::system::error_code rm_ec;
        fs::remove(it->path(), rm_ec);
    }

    SPDLOG_INFO("RiceSlicer: saved session with {} tab(s) (active index {})", tabs.size(), active_tab_index);
    return true;
}

SessionRestoreResult SessionPersistence::restore_session(
    Biz::ProjectInteractor& project_interactor,
    const fs::path& session_dir
)
{
    SessionRestoreResult result;
    const fs::path manifest_path = session_dir / kManifestFilename;

    boost::system::error_code ec;
    if (!fs::is_regular_file(manifest_path, ec) || ec) {
        return result;
    }

    nlohmann::json manifest;
    try {
        boost::nowide::ifstream ifs(manifest_path.string(), std::ios::binary);
        if (!ifs.is_open()) {
            return result;
        }
        ifs >> manifest;
    } catch (const std::exception& e) {
        SPDLOG_WARN("RiceSlicer: failed to parse session manifest '{}': {}", manifest_path.string(), e.what());
        return result;
    }

    if (!manifest.is_object() || !manifest.contains("tabs") || !manifest["tabs"].is_array()) {
        return result;
    }

    const auto& tabs_json = manifest["tabs"];
    if (tabs_json.empty()) {
        return result;
    }

    result.has_saved_session = true;
    const std::size_t active_tab_index = manifest.value<std::size_t>("active_tab_index", 0);

    // Record any pre-existing projects (normally empty during startup).
    std::unordered_set<Domain::SelectionId> preexisting_ids;
    const Biz::ObservableProjectList& open_tabs = project_interactor.observable_project_list();
    for (std::size_t i = 0; i < open_tabs.size(); ++i) {
        preexisting_ids.insert(open_tabs.at(i));
    }

    std::vector<Domain::SelectionId> restored_ids;
    std::unordered_set<Domain::SelectionId> restored_id_set;
    std::optional<Domain::SelectionId> active_restored_id;

    for (std::size_t i = 0; i < tabs_json.size(); ++i) {
        const auto& entry = tabs_json[i];
        if (!entry.is_object()) {
            ++result.failed_count;
            continue;
        }

        const std::string loaded_file_path = entry.value<std::string>("loaded_file_path", "");
        const std::string file_name        = entry.value<std::string>("file_name", "");
        const std::string snapshot_file    = entry.value<std::string>("snapshot_file", "");
        const bool is_unsaved              = entry.value<bool>("unsaved", false);

        fs::path source_path;
        boost::system::error_code file_ec;
        if (!snapshot_file.empty()) {
            // Prevent path traversal; snapshots always live directly inside session_dir.
            const fs::path candidate = session_dir / fs::path(snapshot_file).filename();
            if (fs::is_regular_file(candidate, file_ec) && !file_ec) {
                source_path = candidate;
            }
        }
        if (source_path.empty() && !loaded_file_path.empty()) {
            const fs::path candidate(loaded_file_path);
            file_ec.clear();
            if (fs::is_regular_file(candidate, file_ec) && !file_ec) {
                source_path = candidate;
            }
        }

        if (source_path.empty()) {
            SPDLOG_WARN(
                "RiceSlicer: skipping missing session tab '{}' (path='{}', snapshot='{}')",
                file_name,
                loaded_file_path,
                snapshot_file
            );
            ++result.failed_count;
            continue;
        }

        const auto loaded = project_interactor.restore_session_project_sync(
            source_path,
            loaded_file_path.empty() ? fs::path{} : fs::path(loaded_file_path),
            file_name,
            is_unsaved
        );

        if (loaded.has_value()) {
            restored_ids.push_back(*loaded);
            restored_id_set.insert(*loaded);
            ++result.restored_count;
            if (i == active_tab_index) {
                active_restored_id = *loaded;
            }
        } else {
            SPDLOG_WARN(
                "RiceSlicer: failed to restore session tab '{}' from '{}': {}",
                file_name,
                source_path.string(),
                loaded.error()
            );
            ++result.failed_count;
        }
    }

    // If an earlier failed restore triggered remove_project() -> new_project() fallback, clean up
    // any stray placeholder tab once real session tabs are present.
    if (!restored_ids.empty()) {
        std::vector<Domain::SelectionId> stray_ids;
        for (std::size_t i = 0; i < open_tabs.size(); ++i) {
            const Domain::SelectionId pid = open_tabs.at(i);
            if (!restored_id_set.contains(pid) && !preexisting_ids.contains(pid)) {
                stray_ids.push_back(pid);
            }
        }
        for (Domain::SelectionId pid : stray_ids) {
            if (project_interactor.project_exists(pid)) {
                project_interactor.remove_project(pid);
            }
        }

        const Domain::SelectionId target_active =
            active_restored_id.value_or(restored_ids.back());
        if (project_interactor.project_exists(target_active)
            && project_interactor.selected_project_id() != target_active)
        {
            project_interactor.select_project(target_active);
        }
    }

    SPDLOG_INFO(
        "RiceSlicer: restored {} session tab(s) ({} failed)",
        result.restored_count,
        result.failed_count
    );
    return result;
}

} // namespace Slic3r::App::Rice
