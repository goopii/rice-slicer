#pragma once

#include "Slic3r/Rice/WorkspaceConfig.hpp"
#include "Slic3r/Rice/WorkspaceTypes.hpp"

#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

struct sqlite3;

namespace Slic3r::Rice {

struct ScanStats
{
    int models_scanned{0};
    int models_updated{0};
    int versions_snapshotted{0};
    int projects_scanned{0};
    int slices_scanned{0};
};

class WorkspaceIndex
{
public:
    WorkspaceIndex();
    ~WorkspaceIndex();

    WorkspaceIndex(const WorkspaceIndex&)            = delete;
    WorkspaceIndex& operator=(const WorkspaceIndex&) = delete;

    /// Open (or create) the SQLite index under config.db_path() and ensure workspace dirs exist.
    bool open(const WorkspaceConfig& config, std::string* error_out = nullptr);
    void close();
    bool is_open() const;

    const WorkspaceConfig& config() const { return m_config; }

    /// Incrementally scan models/, projects/, and sliced/, snapshot changed models,
    /// resolve project->model and slice->project/model links, and update outdated flags.
    ScanStats scan_workspace();

    /// Copy an external model file (e.g. from ~/Downloads) into models/ (or models/<subdir>/).
    /// If a different file already exists at the destination, the previous file is automatically
    /// snapshotted into .rice-slicer/versions/ before overwriting.
    std::optional<ModelRecord> ingest_model(
        const std::filesystem::path& external_path,
        const std::string& target_subdir = "",
        std::string* error_out = nullptr
    );

    /// Record or update explicit project lineage when RiceSlicer saves a .3mf project.
    bool record_project_save(
        const std::filesystem::path& project_path,
        const RiceProjectLineage& lineage
    );

    /// Record explicit slice lineage when RiceSlicer exports a .bgcode/.gcode file.
    bool record_slice_export(
        const std::filesystem::path& slice_path,
        const SliceLineage& lineage
    );

    /// Restore an older version of a model into models/<rel_path>, safely snapshotting
    /// the current file first if it isn't already archived.
    bool restore_model_version(
        std::int64_t model_id,
        int target_version_num,
        std::string* error_out = nullptr
    );

    /// Update the cached thumbnail path for a model (used by the OpenGL thumbnail renderer).
    bool set_model_thumbnail(std::int64_t model_id, const std::string& thumbnail_path);

    // Query API (thread-safe)
    std::vector<ModelRecord> list_models(bool include_missing = false) const;
    std::vector<ProjectRecord> list_projects(bool include_missing = false) const;
    std::vector<SliceRecord> list_slices(bool include_missing = false) const;

    std::optional<ModelRecord> find_model_by_id(std::int64_t id) const;
    std::optional<ModelRecord> find_model_by_rel_path(const std::string& rel_path) const;
    std::optional<ProjectRecord> find_project_by_id(std::int64_t id) const;
    std::optional<ProjectRecord> find_project_by_rel_path(const std::string& rel_path) const;
    std::optional<SliceRecord> find_slice_by_id(std::int64_t id) const;

    std::vector<ModelVersionRecord> get_model_versions(std::int64_t model_id) const;
    std::vector<ProjectModelLink> get_project_model_links(std::int64_t project_id) const;

    RelatedAssets get_related_for_project(std::int64_t project_id) const;
    RelatedAssets get_related_for_model(std::int64_t model_id) const;
    RelatedAssets get_related_for_slice(std::int64_t slice_id) const;

private:
    bool init_schema(std::string* error_out);
    bool exec_sql(const char* sql, std::string* error_out = nullptr) const;
    std::string ensure_version_snapshot(
        const std::filesystem::path& source_file,
        const std::string& sha256
    ) const;
    void scan_models_locked(ScanStats& stats);
    void scan_projects_locked(ScanStats& stats);
    void scan_slices_locked(ScanStats& stats);
    void recompute_outdated_flags_locked();
    void index_single_model_locked(
        const std::filesystem::path& abs_path,
        ScanStats& stats,
        bool force_rehash = false
    );
    void index_single_project_locked(const std::filesystem::path& abs_path, ScanStats& stats);
    void index_single_slice_locked(const std::filesystem::path& abs_path, ScanStats& stats);

private:
    mutable std::mutex m_mutex;
    WorkspaceConfig m_config;
    sqlite3* m_db{nullptr};
};

} // namespace Slic3r::Rice
