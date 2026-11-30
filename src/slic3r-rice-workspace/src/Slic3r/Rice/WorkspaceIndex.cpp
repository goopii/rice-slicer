#include "Slic3r/Rice/WorkspaceIndex.hpp"
#include "Slic3r/Rice/Hashing.hpp"
#include "Slic3r/Rice/LineageCodec.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <set>
#include <system_error>
#include <unordered_set>

namespace Slic3r::Rice {

namespace fs = std::filesystem;

namespace {

struct StmtGuard
{
    sqlite3_stmt* stmt{nullptr};
    ~StmtGuard()
    {
        if (stmt) {
            sqlite3_finalize(stmt);
        }
    }
    operator sqlite3_stmt*() const { return stmt; }
};

std::string col_text(sqlite3_stmt* s, int idx)
{
    const unsigned char* txt = sqlite3_column_text(s, idx);
    return txt ? reinterpret_cast<const char*>(txt) : std::string{};
}

std::int64_t file_mtime_epoch(const fs::path& p)
{
    std::error_code ec;
    auto ftime = fs::last_write_time(p, ec);
    if (ec) {
        return 0;
    }
    return std::chrono::duration_cast<std::chrono::nanoseconds>(ftime.time_since_epoch()).count();
}

std::int64_t now_epoch()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch()
    )
        .count();
}

std::string display_name_for_rel(const std::string& rel_path)
{
    return fs::path(rel_path).filename().string();
}

} // namespace

WorkspaceIndex::WorkspaceIndex() = default;

WorkspaceIndex::~WorkspaceIndex()
{
    close();
}

bool WorkspaceIndex::open(const WorkspaceConfig& config, std::string* error_out)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_db) {
        sqlite3_close(m_db);
        m_db = nullptr;
    }

    if (!config.ensure_directories(error_out)) {
        return false;
    }
    m_config = config;

    const std::string db_file = m_config.db_path().string();
    if (sqlite3_open(db_file.c_str(), &m_db) != SQLITE_OK) {
        if (error_out) {
            *error_out = m_db ? sqlite3_errmsg(m_db) : "Failed to open SQLite database.";
        }
        if (m_db) {
            sqlite3_close(m_db);
            m_db = nullptr;
        }
        return false;
    }

    sqlite3_busy_timeout(m_db, 5000);
    if (!exec_sql("PRAGMA journal_mode=WAL; PRAGMA foreign_keys=ON;", error_out)) {
        sqlite3_close(m_db);
        m_db = nullptr;
        return false;
    }

    if (!init_schema(error_out)) {
        sqlite3_close(m_db);
        m_db = nullptr;
        return false;
    }

    return true;
}

void WorkspaceIndex::close()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_db) {
        sqlite3_close(m_db);
        m_db = nullptr;
    }
}

bool WorkspaceIndex::is_open() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_db != nullptr;
}

bool WorkspaceIndex::exec_sql(const char* sql, std::string* error_out) const
{
    char* errmsg = nullptr;
    int rc       = sqlite3_exec(m_db, sql, nullptr, nullptr, &errmsg);
    if (rc != SQLITE_OK) {
        if (error_out && errmsg) {
            *error_out = errmsg;
        }
        if (errmsg) {
            sqlite3_free(errmsg);
        }
        return false;
    }
    return true;
}

bool WorkspaceIndex::init_schema(std::string* error_out)
{
    static constexpr const char* kSchema = R"SQL(
        CREATE TABLE IF NOT EXISTS models (
            id                INTEGER PRIMARY KEY AUTOINCREMENT,
            rel_path          TEXT NOT NULL UNIQUE,
            current_sha256    TEXT NOT NULL DEFAULT '',
            current_mesh_hash TEXT NOT NULL DEFAULT '',
            current_version   INTEGER NOT NULL DEFAULT 1,
            vertex_count      INTEGER NOT NULL DEFAULT 0,
            triangle_count    INTEGER NOT NULL DEFAULT 0,
            bbox_x            REAL NOT NULL DEFAULT 0.0,
            bbox_y            REAL NOT NULL DEFAULT 0.0,
            bbox_z            REAL NOT NULL DEFAULT 0.0,
            file_size         INTEGER NOT NULL DEFAULT 0,
            mtime             INTEGER NOT NULL DEFAULT 0,
            missing           INTEGER NOT NULL DEFAULT 0,
            thumbnail_path    TEXT NOT NULL DEFAULT ''
        );

        CREATE TABLE IF NOT EXISTS model_versions (
            id                INTEGER PRIMARY KEY AUTOINCREMENT,
            model_id          INTEGER NOT NULL REFERENCES models(id) ON DELETE CASCADE,
            version_num       INTEGER NOT NULL,
            file_sha256       TEXT NOT NULL,
            mesh_hash         TEXT NOT NULL DEFAULT '',
            snapshot_rel_path TEXT NOT NULL,
            vertex_count      INTEGER NOT NULL DEFAULT 0,
            triangle_count    INTEGER NOT NULL DEFAULT 0,
            bbox_x            REAL NOT NULL DEFAULT 0.0,
            bbox_y            REAL NOT NULL DEFAULT 0.0,
            bbox_z            REAL NOT NULL DEFAULT 0.0,
            created_at        INTEGER NOT NULL DEFAULT 0,
            note              TEXT NOT NULL DEFAULT '',
            UNIQUE(model_id, version_num)
        );

        CREATE TABLE IF NOT EXISTS projects (
            id               INTEGER PRIMARY KEY AUTOINCREMENT,
            rel_path         TEXT NOT NULL UNIQUE,
            project_uuid     TEXT NOT NULL DEFAULT '',
            file_sha256      TEXT NOT NULL DEFAULT '',
            bed_count        INTEGER NOT NULL DEFAULT 1,
            printer_name     TEXT NOT NULL DEFAULT '',
            filament_summary TEXT NOT NULL DEFAULT '',
            thumbnail_path   TEXT NOT NULL DEFAULT '',
            file_size        INTEGER NOT NULL DEFAULT 0,
            mtime            INTEGER NOT NULL DEFAULT 0,
            missing          INTEGER NOT NULL DEFAULT 0
        );

        CREATE TABLE IF NOT EXISTS project_model_links (
            id                   INTEGER PRIMARY KEY AUTOINCREMENT,
            project_id           INTEGER NOT NULL REFERENCES projects(id) ON DELETE CASCADE,
            model_id             INTEGER REFERENCES models(id) ON DELETE SET NULL,
            object_id            INTEGER NOT NULL DEFAULT 0,
            volume_id            INTEGER NOT NULL DEFAULT 0,
            source_rel_path      TEXT NOT NULL DEFAULT '',
            imported_file_sha256 TEXT NOT NULL DEFAULT '',
            imported_mesh_hash   TEXT NOT NULL DEFAULT '',
            imported_version     INTEGER NOT NULL DEFAULT 0,
            is_outdated          INTEGER NOT NULL DEFAULT 0
        );

        CREATE TABLE IF NOT EXISTS slices (
            id             INTEGER PRIMARY KEY AUTOINCREMENT,
            rel_path       TEXT NOT NULL UNIQUE,
            file_sha256    TEXT NOT NULL DEFAULT '',
            format         TEXT NOT NULL DEFAULT '',
            project_id     INTEGER REFERENCES projects(id) ON DELETE SET NULL,
            project_uuid   TEXT NOT NULL DEFAULT '',
            print_time_str TEXT NOT NULL DEFAULT '',
            print_time_sec INTEGER NOT NULL DEFAULT 0,
            material       TEXT NOT NULL DEFAULT '',
            filament_grams REAL NOT NULL DEFAULT 0.0,
            layer_height   REAL NOT NULL DEFAULT 0.0,
            printer_model  TEXT NOT NULL DEFAULT '',
            thumbnail_path TEXT NOT NULL DEFAULT '',
            file_size      INTEGER NOT NULL DEFAULT 0,
            mtime          INTEGER NOT NULL DEFAULT 0,
            missing        INTEGER NOT NULL DEFAULT 0
        );

        CREATE TABLE IF NOT EXISTS slice_model_links (
            slice_id          INTEGER NOT NULL REFERENCES slices(id) ON DELETE CASCADE,
            model_id          INTEGER NOT NULL REFERENCES models(id) ON DELETE CASCADE,
            model_file_sha256 TEXT NOT NULL DEFAULT '',
            PRIMARY KEY (slice_id, model_id)
        );

        CREATE INDEX IF NOT EXISTS idx_models_mesh_hash ON models(current_mesh_hash);
        CREATE INDEX IF NOT EXISTS idx_models_sha256    ON models(current_sha256);
        CREATE INDEX IF NOT EXISTS idx_projects_uuid    ON projects(project_uuid);
        CREATE INDEX IF NOT EXISTS idx_pml_project      ON project_model_links(project_id);
        CREATE INDEX IF NOT EXISTS idx_pml_model        ON project_model_links(model_id);
        CREATE INDEX IF NOT EXISTS idx_slices_project   ON slices(project_id);
    )SQL";
    return exec_sql(kSchema, error_out);
}

std::string WorkspaceIndex::ensure_version_snapshot(
    const fs::path& source_file,
    const std::string& sha256
) const
{
    if (sha256.empty()) {
        return {};
    }
    const std::string ext     = source_file.extension().string();
    const std::string rel     = "versions/" + sha256 + ext;
    const fs::path dst        = m_config.meta_dir() / rel;
    std::error_code ec;
    fs::create_directories(dst.parent_path(), ec);
    if (!fs::exists(dst, ec)) {
        fs::copy_file(source_file, dst, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            return {};
        }
    }
    return rel;
}

ScanStats WorkspaceIndex::scan_workspace()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    ScanStats stats;
    if (!m_db) {
        return stats;
    }

    exec_sql("BEGIN IMMEDIATE;");
    scan_models_locked(stats);
    scan_projects_locked(stats);
    scan_slices_locked(stats);
    recompute_outdated_flags_locked();
    exec_sql("COMMIT;");
    return stats;
}

void WorkspaceIndex::index_single_model_locked(
    const fs::path& abs_path,
    ScanStats& stats,
    bool force_rehash
)
{
    auto rel_opt = m_config.to_relative_path(abs_path);
    if (!rel_opt) {
        return;
    }
    const std::string& rel_path = *rel_opt;

    std::error_code ec;
    const std::uint64_t fsize = fs::file_size(abs_path, ec);
    if (ec) {
        return;
    }
    const std::int64_t mtime = file_mtime_epoch(abs_path);
    ++stats.models_scanned;

    // Check existing record
    std::int64_t existing_id = 0;
    std::string existing_sha;
    int existing_ver          = 0;
    std::uint64_t existing_sz = 0;
    std::int64_t existing_mt  = 0;
    int existing_missing      = 0;

    {
        StmtGuard st;
        sqlite3_prepare_v2(
            m_db,
            "SELECT id, current_sha256, current_version, file_size, mtime, missing "
            "FROM models WHERE rel_path = ?;",
            -1,
            &st.stmt,
            nullptr
        );
        sqlite3_bind_text(st, 1, rel_path.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_ROW) {
            existing_id      = sqlite3_column_int64(st, 0);
            existing_sha     = col_text(st, 1);
            existing_ver     = sqlite3_column_int(st, 2);
            existing_sz      = static_cast<std::uint64_t>(sqlite3_column_int64(st, 3));
            existing_mt      = sqlite3_column_int64(st, 4);
            existing_missing = sqlite3_column_int(st, 5);
        }
    }

    // Fast path: unchanged file size + mtime
    if (!force_rehash && existing_id > 0 && existing_sz == fsize && existing_mt == mtime &&
        existing_missing == 0)
    {
        return;
    }

    const std::string new_sha = sha256_file(abs_path);
    if (new_sha.empty()) {
        return;
    }

    // File touched/restored with identical content
    if (existing_id > 0 && existing_sha == new_sha) {
        StmtGuard st;
        sqlite3_prepare_v2(
            m_db,
            "UPDATE models SET file_size = ?, mtime = ?, missing = 0 WHERE id = ?;",
            -1,
            &st.stmt,
            nullptr
        );
        sqlite3_bind_int64(st, 1, static_cast<sqlite3_int64>(fsize));
        sqlite3_bind_int64(st, 2, mtime);
        sqlite3_bind_int64(st, 3, existing_id);
        sqlite3_step(st);
        return;
    }

    const MeshSummary mesh   = analyze_mesh_file(abs_path);
    const std::string snap   = ensure_version_snapshot(abs_path, new_sha);
    const std::int64_t stamp = now_epoch();

    if (existing_id == 0) {
        StmtGuard ins;
        sqlite3_prepare_v2(
            m_db,
            "INSERT INTO models (rel_path, current_sha256, current_mesh_hash, current_version, "
            "vertex_count, triangle_count, bbox_x, bbox_y, bbox_z, file_size, mtime, missing) "
            "VALUES (?, ?, ?, 1, ?, ?, ?, ?, ?, ?, ?, 0);",
            -1,
            &ins.stmt,
            nullptr
        );
        sqlite3_bind_text(ins, 1, rel_path.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 2, new_sha.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 3, mesh.canonical_mesh_hash.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(ins, 4, static_cast<sqlite3_int64>(mesh.vertex_count));
        sqlite3_bind_int64(ins, 5, static_cast<sqlite3_int64>(mesh.triangle_count));
        sqlite3_bind_double(ins, 6, mesh.bbox_x);
        sqlite3_bind_double(ins, 7, mesh.bbox_y);
        sqlite3_bind_double(ins, 8, mesh.bbox_z);
        sqlite3_bind_int64(ins, 9, static_cast<sqlite3_int64>(fsize));
        sqlite3_bind_int64(ins, 10, mtime);
        sqlite3_step(ins);

        const std::int64_t new_id = sqlite3_last_insert_rowid(m_db);

        StmtGuard ver;
        sqlite3_prepare_v2(
            m_db,
            "INSERT OR IGNORE INTO model_versions "
            "(model_id, version_num, file_sha256, mesh_hash, snapshot_rel_path, "
            "vertex_count, triangle_count, bbox_x, bbox_y, bbox_z, created_at, note) "
            "VALUES (?, 1, ?, ?, ?, ?, ?, ?, ?, ?, ?, '');",
            -1,
            &ver.stmt,
            nullptr
        );
        sqlite3_bind_int64(ver, 1, new_id);
        sqlite3_bind_text(ver, 2, new_sha.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ver, 3, mesh.canonical_mesh_hash.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ver, 4, snap.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(ver, 5, static_cast<sqlite3_int64>(mesh.vertex_count));
        sqlite3_bind_int64(ver, 6, static_cast<sqlite3_int64>(mesh.triangle_count));
        sqlite3_bind_double(ver, 7, mesh.bbox_x);
        sqlite3_bind_double(ver, 8, mesh.bbox_y);
        sqlite3_bind_double(ver, 9, mesh.bbox_z);
        sqlite3_bind_int64(ver, 10, stamp);
        sqlite3_step(ver);

        ++stats.models_updated;
        ++stats.versions_snapshotted;
    } else {
        // Content changed -> allocate next version number & snapshot new version
        int max_ver = existing_ver;
        {
            StmtGuard q;
            sqlite3_prepare_v2(
                m_db,
                "SELECT COALESCE(MAX(version_num), 0) FROM model_versions WHERE model_id = ?;",
                -1,
                &q.stmt,
                nullptr
            );
            sqlite3_bind_int64(q, 1, existing_id);
            if (sqlite3_step(q) == SQLITE_ROW) {
                max_ver = std::max(max_ver, sqlite3_column_int(q, 0));
            }
        }
        const int next_ver = max_ver + 1;

        {
            StmtGuard ver;
            sqlite3_prepare_v2(
                m_db,
                "INSERT INTO model_versions "
                "(model_id, version_num, file_sha256, mesh_hash, snapshot_rel_path, "
                "vertex_count, triangle_count, bbox_x, bbox_y, bbox_z, created_at, note) "
                "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, '');",
                -1,
                &ver.stmt,
                nullptr
            );
            sqlite3_bind_int64(ver, 1, existing_id);
            sqlite3_bind_int(ver, 2, next_ver);
            sqlite3_bind_text(ver, 3, new_sha.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(ver, 4, mesh.canonical_mesh_hash.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(ver, 5, snap.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(ver, 6, static_cast<sqlite3_int64>(mesh.vertex_count));
            sqlite3_bind_int64(ver, 7, static_cast<sqlite3_int64>(mesh.triangle_count));
            sqlite3_bind_double(ver, 8, mesh.bbox_x);
            sqlite3_bind_double(ver, 9, mesh.bbox_y);
            sqlite3_bind_double(ver, 10, mesh.bbox_z);
            sqlite3_bind_int64(ver, 11, stamp);
            sqlite3_step(ver);
        }

        {
            StmtGuard upd;
            sqlite3_prepare_v2(
                m_db,
                "UPDATE models SET current_sha256 = ?, current_mesh_hash = ?, current_version = ?, "
                "vertex_count = ?, triangle_count = ?, bbox_x = ?, bbox_y = ?, bbox_z = ?, "
                "file_size = ?, mtime = ?, missing = 0, thumbnail_path = '' WHERE id = ?;",
                -1,
                &upd.stmt,
                nullptr
            );
            sqlite3_bind_text(upd, 1, new_sha.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(upd, 2, mesh.canonical_mesh_hash.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(upd, 3, next_ver);
            sqlite3_bind_int64(upd, 4, static_cast<sqlite3_int64>(mesh.vertex_count));
            sqlite3_bind_int64(upd, 5, static_cast<sqlite3_int64>(mesh.triangle_count));
            sqlite3_bind_double(upd, 6, mesh.bbox_x);
            sqlite3_bind_double(upd, 7, mesh.bbox_y);
            sqlite3_bind_double(upd, 8, mesh.bbox_z);
            sqlite3_bind_int64(upd, 9, static_cast<sqlite3_int64>(fsize));
            sqlite3_bind_int64(upd, 10, mtime);
            sqlite3_bind_int64(upd, 11, existing_id);
            sqlite3_step(upd);
        }

        ++stats.models_updated;
        ++stats.versions_snapshotted;
    }
}

void WorkspaceIndex::scan_models_locked(ScanStats& stats)
{
    std::unordered_set<std::string> seen;
    std::error_code ec;
    const fs::path root = m_config.models_dir();
    if (fs::exists(root, ec)) {
        for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file(ec)) {
                continue;
            }
            const auto& p = it->path();
            if (!WorkspaceConfig::is_model_extension(p)) {
                continue;
            }
            if (auto rel = m_config.to_relative_path(p)) {
                seen.insert(*rel);
            }
            index_single_model_locked(p, stats);
        }
    }

    // Mark models no longer on disk as missing (keeping version history intact!)
    StmtGuard q;
    sqlite3_prepare_v2(m_db, "SELECT id, rel_path FROM models WHERE missing = 0;", -1, &q.stmt, nullptr);
    std::vector<std::int64_t> missing_ids;
    while (sqlite3_step(q) == SQLITE_ROW) {
        if (seen.find(col_text(q, 1)) == seen.end()) {
            missing_ids.push_back(sqlite3_column_int64(q, 0));
        }
    }
    for (auto id : missing_ids) {
        StmtGuard upd;
        sqlite3_prepare_v2(m_db, "UPDATE models SET missing = 1 WHERE id = ?;", -1, &upd.stmt, nullptr);
        sqlite3_bind_int64(upd, 1, id);
        sqlite3_step(upd);
    }
}

void WorkspaceIndex::index_single_project_locked(const fs::path& abs_path, ScanStats& stats)
{
    auto rel_opt = m_config.to_relative_path(abs_path);
    if (!rel_opt) {
        return;
    }
    const std::string& rel_path = *rel_opt;

    std::error_code ec;
    const std::uint64_t fsize = fs::file_size(abs_path, ec);
    if (ec) {
        return;
    }
    const std::int64_t mtime = file_mtime_epoch(abs_path);
    ++stats.projects_scanned;

    std::int64_t existing_id  = 0;
    std::uint64_t existing_sz = 0;
    std::int64_t existing_mt  = 0;
    int existing_missing      = 0;
    {
        StmtGuard st;
        sqlite3_prepare_v2(
            m_db,
            "SELECT id, file_size, mtime, missing FROM projects WHERE rel_path = ?;",
            -1,
            &st.stmt,
            nullptr
        );
        sqlite3_bind_text(st, 1, rel_path.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_ROW) {
            existing_id      = sqlite3_column_int64(st, 0);
            existing_sz      = static_cast<std::uint64_t>(sqlite3_column_int64(st, 1));
            existing_mt      = sqlite3_column_int64(st, 2);
            existing_missing = sqlite3_column_int(st, 3);
        }
    }

    if (existing_id > 0 && existing_sz == fsize && existing_mt == mtime && existing_missing == 0) {
        return;
    }

    const std::string sha = sha256_file(abs_path);
    if (sha.empty()) {
        return;
    }

    const InspectedProject info = inspect_3mf(abs_path, m_config.thumbnails_dir(), sha, true);
    if (!info.valid) {
        return;
    }

    std::int64_t project_id = existing_id;
    if (project_id == 0) {
        StmtGuard ins;
        sqlite3_prepare_v2(
            m_db,
            "INSERT INTO projects (rel_path, project_uuid, file_sha256, bed_count, printer_name, "
            "filament_summary, thumbnail_path, file_size, mtime, missing) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, 0);",
            -1,
            &ins.stmt,
            nullptr
        );
        sqlite3_bind_text(ins, 1, rel_path.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 2, info.project_uuid.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 3, sha.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(ins, 4, info.bed_count);
        sqlite3_bind_text(ins, 5, info.printer_name.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 6, info.filament_summary.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 7, info.thumbnail_path.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(ins, 8, static_cast<sqlite3_int64>(fsize));
        sqlite3_bind_int64(ins, 9, mtime);
        sqlite3_step(ins);
        project_id = sqlite3_last_insert_rowid(m_db);
    } else {
        StmtGuard upd;
        sqlite3_prepare_v2(
            m_db,
            "UPDATE projects SET project_uuid = ?, file_sha256 = ?, bed_count = ?, "
            "printer_name = ?, filament_summary = ?, thumbnail_path = ?, "
            "file_size = ?, mtime = ?, missing = 0 WHERE id = ?;",
            -1,
            &upd.stmt,
            nullptr
        );
        sqlite3_bind_text(upd, 1, info.project_uuid.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(upd, 2, sha.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(upd, 3, info.bed_count);
        sqlite3_bind_text(upd, 4, info.printer_name.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(upd, 5, info.filament_summary.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(upd, 6, info.thumbnail_path.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(upd, 7, static_cast<sqlite3_int64>(fsize));
        sqlite3_bind_int64(upd, 8, mtime);
        sqlite3_bind_int64(upd, 9, project_id);
        sqlite3_step(upd);
    }

    // Replace project_model_links for this project
    {
        StmtGuard del;
        sqlite3_prepare_v2(
            m_db, "DELETE FROM project_model_links WHERE project_id = ?;", -1, &del.stmt, nullptr
        );
        sqlite3_bind_int64(del, 1, project_id);
        sqlite3_step(del);
    }

    auto resolve_model_id = [&](const LinkedModelRef& ref, std::string& resolved_rel) -> std::int64_t {
        // 1. Exact workspace relative path match
        if (!ref.source_rel_path.empty()) {
            StmtGuard q;
            sqlite3_prepare_v2(m_db, "SELECT id, rel_path FROM models WHERE rel_path = ?;", -1, &q.stmt, nullptr);
            sqlite3_bind_text(q, 1, ref.source_rel_path.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(q) == SQLITE_ROW) {
                resolved_rel = col_text(q, 1);
                return sqlite3_column_int64(q, 0);
            }
        }
        // 2. Original filepath inside workspace or matching filename in models/
        if (!ref.original_filepath.empty()) {
            if (auto rel = m_config.to_relative_path(fs::path(ref.original_filepath))) {
                StmtGuard q;
                sqlite3_prepare_v2(m_db, "SELECT id, rel_path FROM models WHERE rel_path = ?;", -1, &q.stmt, nullptr);
                sqlite3_bind_text(q, 1, rel->c_str(), -1, SQLITE_TRANSIENT);
                if (sqlite3_step(q) == SQLITE_ROW) {
                    resolved_rel = col_text(q, 1);
                    return sqlite3_column_int64(q, 0);
                }
            }
            const std::string fname = fs::path(ref.original_filepath).filename().string();
            if (!fname.empty()) {
                StmtGuard q;
                sqlite3_prepare_v2(
                    m_db,
                    "SELECT id, rel_path FROM models WHERE rel_path = ? OR rel_path LIKE ? LIMIT 1;",
                    -1,
                    &q.stmt,
                    nullptr
                );
                const std::string exact = "models/" + fname;
                const std::string suff  = "%/" + fname;
                sqlite3_bind_text(q, 1, exact.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(q, 2, suff.c_str(), -1, SQLITE_TRANSIENT);
                if (sqlite3_step(q) == SQLITE_ROW) {
                    resolved_rel = col_text(q, 1);
                    return sqlite3_column_int64(q, 0);
                }
            }
        }
        // 3. Match by imported_file_sha256 in models or model_versions
        if (!ref.imported_file_sha256.empty()) {
            StmtGuard q;
            sqlite3_prepare_v2(
                m_db,
                "SELECT m.id, m.rel_path FROM models m "
                "LEFT JOIN model_versions v ON v.model_id = m.id "
                "WHERE m.current_sha256 = ? OR v.file_sha256 = ? LIMIT 1;",
                -1,
                &q.stmt,
                nullptr
            );
            sqlite3_bind_text(q, 1, ref.imported_file_sha256.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(q, 2, ref.imported_file_sha256.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(q) == SQLITE_ROW) {
                resolved_rel = col_text(q, 1);
                return sqlite3_column_int64(q, 0);
            }
        }
        // 4. Match by canonical mesh hash in models or model_versions (handles renames & vanilla 3MF!)
        if (!ref.imported_mesh_hash.empty()) {
            StmtGuard q;
            sqlite3_prepare_v2(
                m_db,
                "SELECT m.id, m.rel_path FROM models m "
                "LEFT JOIN model_versions v ON v.model_id = m.id "
                "WHERE m.current_mesh_hash = ? OR v.mesh_hash = ? LIMIT 1;",
                -1,
                &q.stmt,
                nullptr
            );
            sqlite3_bind_text(q, 1, ref.imported_mesh_hash.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(q, 2, ref.imported_mesh_hash.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(q) == SQLITE_ROW) {
                resolved_rel = col_text(q, 1);
                return sqlite3_column_int64(q, 0);
            }
        }
        return 0;
    };

    for (const auto& ref : info.models) {
        std::string resolved_rel = !ref.source_rel_path.empty() ? ref.source_rel_path : ref.original_filepath;
        const std::int64_t model_id = resolve_model_id(ref, resolved_rel);

        StmtGuard ins;
        sqlite3_prepare_v2(
            m_db,
            "INSERT INTO project_model_links "
            "(project_id, model_id, object_id, volume_id, source_rel_path, "
            "imported_file_sha256, imported_mesh_hash, imported_version, is_outdated) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, 0);",
            -1,
            &ins.stmt,
            nullptr
        );
        sqlite3_bind_int64(ins, 1, project_id);
        if (model_id > 0) {
            sqlite3_bind_int64(ins, 2, model_id);
        } else {
            sqlite3_bind_null(ins, 2);
        }
        sqlite3_bind_int(ins, 3, ref.object_id);
        sqlite3_bind_int(ins, 4, ref.volume_id);
        sqlite3_bind_text(ins, 5, resolved_rel.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 6, ref.imported_file_sha256.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 7, ref.imported_mesh_hash.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(ins, 8, ref.imported_version);
        sqlite3_step(ins);
    }
}

void WorkspaceIndex::scan_projects_locked(ScanStats& stats)
{
    std::unordered_set<std::string> seen;
    std::error_code ec;
    const fs::path root = m_config.projects_dir();
    if (fs::exists(root, ec)) {
        for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file(ec)) {
                continue;
            }
            const auto& p = it->path();
            if (!WorkspaceConfig::is_project_extension(p)) {
                continue;
            }
            if (auto rel = m_config.to_relative_path(p)) {
                seen.insert(*rel);
            }
            index_single_project_locked(p, stats);
        }
    }

    StmtGuard q;
    sqlite3_prepare_v2(m_db, "SELECT id, rel_path FROM projects WHERE missing = 0;", -1, &q.stmt, nullptr);
    std::vector<std::int64_t> missing_ids;
    while (sqlite3_step(q) == SQLITE_ROW) {
        if (seen.find(col_text(q, 1)) == seen.end()) {
            missing_ids.push_back(sqlite3_column_int64(q, 0));
        }
    }
    for (auto id : missing_ids) {
        StmtGuard upd;
        sqlite3_prepare_v2(m_db, "UPDATE projects SET missing = 1 WHERE id = ?;", -1, &upd.stmt, nullptr);
        sqlite3_bind_int64(upd, 1, id);
        sqlite3_step(upd);
    }
}

void WorkspaceIndex::index_single_slice_locked(const fs::path& abs_path, ScanStats& stats)
{
    auto rel_opt = m_config.to_relative_path(abs_path);
    if (!rel_opt) {
        return;
    }
    const std::string& rel_path = *rel_opt;

    std::error_code ec;
    const std::uint64_t fsize = fs::file_size(abs_path, ec);
    if (ec) {
        return;
    }
    const std::int64_t mtime = file_mtime_epoch(abs_path);
    ++stats.slices_scanned;

    std::int64_t existing_id  = 0;
    std::uint64_t existing_sz = 0;
    std::int64_t existing_mt  = 0;
    int existing_missing      = 0;
    {
        StmtGuard st;
        sqlite3_prepare_v2(
            m_db,
            "SELECT id, file_size, mtime, missing FROM slices WHERE rel_path = ?;",
            -1,
            &st.stmt,
            nullptr
        );
        sqlite3_bind_text(st, 1, rel_path.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(st) == SQLITE_ROW) {
            existing_id      = sqlite3_column_int64(st, 0);
            existing_sz      = static_cast<std::uint64_t>(sqlite3_column_int64(st, 1));
            existing_mt      = sqlite3_column_int64(st, 2);
            existing_missing = sqlite3_column_int(st, 3);
        }
    }

    if (existing_id > 0 && existing_sz == fsize && existing_mt == mtime && existing_missing == 0) {
        return;
    }

    const std::string sha = sha256_file(abs_path);
    if (sha.empty()) {
        return;
    }

    const InspectedSlice info = inspect_slice(abs_path, m_config.thumbnails_dir(), sha);
    if (!info.valid) {
        return;
    }

    std::string proj_uuid;
    std::int64_t matched_project_id = 0;
    if (info.lineage.has_value()) {
        proj_uuid = info.lineage->project_uuid;
        if (!proj_uuid.empty()) {
            StmtGuard q;
            sqlite3_prepare_v2(m_db, "SELECT id FROM projects WHERE project_uuid = ? LIMIT 1;", -1, &q.stmt, nullptr);
            sqlite3_bind_text(q, 1, proj_uuid.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(q) == SQLITE_ROW) {
                matched_project_id = sqlite3_column_int64(q, 0);
            }
        }
        if (matched_project_id == 0 && !info.lineage->project_rel_path.empty()) {
            StmtGuard q;
            sqlite3_prepare_v2(m_db, "SELECT id FROM projects WHERE rel_path = ? LIMIT 1;", -1, &q.stmt, nullptr);
            sqlite3_bind_text(q, 1, info.lineage->project_rel_path.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(q) == SQLITE_ROW) {
                matched_project_id = sqlite3_column_int64(q, 0);
            }
        }
    }

    std::int64_t slice_id = existing_id;
    if (slice_id == 0) {
        StmtGuard ins;
        sqlite3_prepare_v2(
            m_db,
            "INSERT INTO slices (rel_path, file_sha256, format, project_id, project_uuid, "
            "print_time_str, print_time_sec, material, filament_grams, layer_height, "
            "printer_model, thumbnail_path, file_size, mtime, missing) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 0);",
            -1,
            &ins.stmt,
            nullptr
        );
        sqlite3_bind_text(ins, 1, rel_path.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 2, sha.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 3, info.format.c_str(), -1, SQLITE_TRANSIENT);
        if (matched_project_id > 0) {
            sqlite3_bind_int64(ins, 4, matched_project_id);
        } else {
            sqlite3_bind_null(ins, 4);
        }
        sqlite3_bind_text(ins, 5, proj_uuid.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 6, info.print_time_str.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(ins, 7, info.print_time_sec);
        sqlite3_bind_text(ins, 8, info.material.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_double(ins, 9, info.filament_grams);
        sqlite3_bind_double(ins, 10, info.layer_height);
        sqlite3_bind_text(ins, 11, info.printer_model.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(ins, 12, info.thumbnail_path.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(ins, 13, static_cast<sqlite3_int64>(fsize));
        sqlite3_bind_int64(ins, 14, mtime);
        sqlite3_step(ins);
        slice_id = sqlite3_last_insert_rowid(m_db);
    } else {
        StmtGuard upd;
        sqlite3_prepare_v2(
            m_db,
            "UPDATE slices SET file_sha256 = ?, format = ?, project_id = ?, project_uuid = ?, "
            "print_time_str = ?, print_time_sec = ?, material = ?, filament_grams = ?, "
            "layer_height = ?, printer_model = ?, thumbnail_path = ?, file_size = ?, "
            "mtime = ?, missing = 0 WHERE id = ?;",
            -1,
            &upd.stmt,
            nullptr
        );
        sqlite3_bind_text(upd, 1, sha.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(upd, 2, info.format.c_str(), -1, SQLITE_TRANSIENT);
        if (matched_project_id > 0) {
            sqlite3_bind_int64(upd, 3, matched_project_id);
        } else {
            sqlite3_bind_null(upd, 3);
        }
        sqlite3_bind_text(upd, 4, proj_uuid.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(upd, 5, info.print_time_str.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(upd, 6, info.print_time_sec);
        sqlite3_bind_text(upd, 7, info.material.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_double(upd, 8, info.filament_grams);
        sqlite3_bind_double(upd, 9, info.layer_height);
        sqlite3_bind_text(upd, 10, info.printer_model.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(upd, 11, info.thumbnail_path.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(upd, 12, static_cast<sqlite3_int64>(fsize));
        sqlite3_bind_int64(upd, 13, mtime);
        sqlite3_bind_int64(upd, 14, slice_id);
        sqlite3_step(upd);
    }

    // Rebuild slice_model_links
    {
        StmtGuard del;
        sqlite3_prepare_v2(m_db, "DELETE FROM slice_model_links WHERE slice_id = ?;", -1, &del.stmt, nullptr);
        sqlite3_bind_int64(del, 1, slice_id);
        sqlite3_step(del);
    }

    if (info.lineage.has_value()) {
        for (std::size_t i = 0; i < info.lineage->model_rel_paths.size(); ++i) {
            const std::string& mrel = info.lineage->model_rel_paths[i];
            const std::string msha =
                (i < info.lineage->model_file_sha256s.size()) ? info.lineage->model_file_sha256s[i] : "";
            StmtGuard q;
            sqlite3_prepare_v2(m_db, "SELECT id FROM models WHERE rel_path = ?;", -1, &q.stmt, nullptr);
            sqlite3_bind_text(q, 1, mrel.c_str(), -1, SQLITE_TRANSIENT);
            if (sqlite3_step(q) == SQLITE_ROW) {
                std::int64_t mid = sqlite3_column_int64(q, 0);
                StmtGuard ins;
                sqlite3_prepare_v2(
                    m_db,
                    "INSERT OR IGNORE INTO slice_model_links (slice_id, model_id, model_file_sha256) "
                    "VALUES (?, ?, ?);",
                    -1,
                    &ins.stmt,
                    nullptr
                );
                sqlite3_bind_int64(ins, 1, slice_id);
                sqlite3_bind_int64(ins, 2, mid);
                sqlite3_bind_text(ins, 3, msha.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_step(ins);
            }
        }
    }
}

void WorkspaceIndex::scan_slices_locked(ScanStats& stats)
{
    std::unordered_set<std::string> seen;
    std::error_code ec;
    const fs::path root = m_config.sliced_dir();
    if (fs::exists(root, ec)) {
        for (fs::recursive_directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file(ec)) {
                continue;
            }
            const auto& p = it->path();
            if (!WorkspaceConfig::is_slice_extension(p)) {
                continue;
            }
            if (auto rel = m_config.to_relative_path(p)) {
                seen.insert(*rel);
            }
            index_single_slice_locked(p, stats);
        }
    }

    StmtGuard q;
    sqlite3_prepare_v2(m_db, "SELECT id, rel_path FROM slices WHERE missing = 0;", -1, &q.stmt, nullptr);
    std::vector<std::int64_t> missing_ids;
    while (sqlite3_step(q) == SQLITE_ROW) {
        if (seen.find(col_text(q, 1)) == seen.end()) {
            missing_ids.push_back(sqlite3_column_int64(q, 0));
        }
    }
    for (auto id : missing_ids) {
        StmtGuard upd;
        sqlite3_prepare_v2(m_db, "UPDATE slices SET missing = 1 WHERE id = ?;", -1, &upd.stmt, nullptr);
        sqlite3_bind_int64(upd, 1, id);
        sqlite3_step(upd);
    }
}

void WorkspaceIndex::recompute_outdated_flags_locked()
{
    // A project_model_link is outdated if its linked model exists on disk and EITHER:
    // - imported_file_sha256 is non-empty and differs from model.current_sha256, OR
    // - imported_mesh_hash is non-empty and differs from model.current_mesh_hash.
    exec_sql(R"SQL(
        UPDATE project_model_links
        SET is_outdated = CASE
            WHEN model_id IS NULL THEN 0
            WHEN EXISTS (
                SELECT 1 FROM models m
                WHERE m.id = project_model_links.model_id
                  AND m.missing = 0
                  AND (
                      (project_model_links.imported_file_sha256 != '' AND m.current_sha256 != project_model_links.imported_file_sha256)
                      OR
                      (project_model_links.imported_mesh_hash != '' AND m.current_mesh_hash != '' AND m.current_mesh_hash != project_model_links.imported_mesh_hash)
                  )
            ) THEN 1
            ELSE 0
        END;
    )SQL");
}

std::optional<ModelRecord> WorkspaceIndex::ingest_model(
    const fs::path& external_path,
    const std::string& target_subdir,
    std::string* error_out
)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_db || !m_config.is_configured()) {
        if (error_out) {
            *error_out = "Workspace index is not open.";
        }
        return std::nullopt;
    }

    std::error_code ec;
    if (!fs::exists(external_path, ec) || !fs::is_regular_file(external_path, ec)) {
        if (error_out) {
            *error_out = "Source model file does not exist.";
        }
        return std::nullopt;
    }

    fs::path dst_dir = m_config.models_dir();
    if (!target_subdir.empty()) {
        dst_dir /= fs::path(target_subdir);
        fs::create_directories(dst_dir, ec);
    }
    fs::path dst_path = dst_dir / external_path.filename();

    // If source is already the exact destination path, just index it
    const bool same_file = fs::exists(dst_path, ec) && fs::equivalent(external_path, dst_path, ec);
    if (!same_file) {
        // Ensure existing destination file is indexed/snapshotted BEFORE overwriting
        if (fs::exists(dst_path, ec)) {
            ScanStats pre_stats;
            index_single_model_locked(dst_path, pre_stats);
        }
        fs::copy_file(external_path, dst_path, fs::copy_options::overwrite_existing, ec);
        if (ec) {
            if (error_out) {
                *error_out = "Failed to copy model into workspace: " + ec.message();
            }
            return std::nullopt;
        }
    }

    ScanStats stats;
    exec_sql("BEGIN IMMEDIATE;");
    index_single_model_locked(dst_path, stats, /*force_rehash=*/true);
    recompute_outdated_flags_locked();
    exec_sql("COMMIT;");

    auto rel = m_config.to_relative_path(dst_path);
    if (!rel) {
        return std::nullopt;
    }

    StmtGuard q;
    sqlite3_prepare_v2(
        m_db,
        "SELECT m.id, m.rel_path, m.current_sha256, m.current_mesh_hash, m.current_version, "
        "(SELECT COUNT(*) FROM model_versions v WHERE v.model_id = m.id), "
        "m.vertex_count, m.triangle_count, m.bbox_x, m.bbox_y, m.bbox_z, "
        "m.file_size, m.mtime, m.missing, m.thumbnail_path "
        "FROM models m WHERE m.rel_path = ?;",
        -1,
        &q.stmt,
        nullptr
    );
    sqlite3_bind_text(q, 1, rel->c_str(), -1, SQLITE_TRANSIENT);
    if (sqlite3_step(q) != SQLITE_ROW) {
        return std::nullopt;
    }

    ModelRecord rec;
    rec.id                = sqlite3_column_int64(q, 0);
    rec.rel_path          = col_text(q, 1);
    rec.abs_path          = dst_path.string();
    rec.display_name      = display_name_for_rel(rec.rel_path);
    rec.current_sha256    = col_text(q, 2);
    rec.current_mesh_hash = col_text(q, 3);
    rec.current_version   = sqlite3_column_int(q, 4);
    rec.version_count     = sqlite3_column_int(q, 5);
    rec.vertex_count      = static_cast<std::uint64_t>(sqlite3_column_int64(q, 6));
    rec.triangle_count    = static_cast<std::uint64_t>(sqlite3_column_int64(q, 7));
    rec.bbox_x            = sqlite3_column_double(q, 8);
    rec.bbox_y            = sqlite3_column_double(q, 9);
    rec.bbox_z            = sqlite3_column_double(q, 10);
    rec.file_size         = static_cast<std::uint64_t>(sqlite3_column_int64(q, 11));
    rec.mtime             = sqlite3_column_int64(q, 12);
    rec.missing           = sqlite3_column_int(q, 13) != 0;
    rec.thumbnail_path    = col_text(q, 14);
    return rec;
}

bool WorkspaceIndex::record_project_save(
    const fs::path& project_path,
    const RiceProjectLineage& lineage
)
{
    if (!write_rice_lineage_to_3mf(project_path, lineage)) {
        return false;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_db) {
        return false;
    }

    // Force re-index of this project by clearing its cached mtime first
    if (auto rel = m_config.to_relative_path(project_path)) {
        StmtGuard upd;
        sqlite3_prepare_v2(m_db, "UPDATE projects SET mtime = 0 WHERE rel_path = ?;", -1, &upd.stmt, nullptr);
        sqlite3_bind_text(upd, 1, rel->c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(upd);
    }

    ScanStats stats;
    exec_sql("BEGIN IMMEDIATE;");
    index_single_project_locked(project_path, stats);
    recompute_outdated_flags_locked();
    exec_sql("COMMIT;");
    return true;
}

bool WorkspaceIndex::record_slice_export(
    const fs::path& slice_path,
    const SliceLineage& lineage
)
{
    if (!embed_lineage_in_slice(slice_path, lineage)) {
        return false;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_db) {
        return false;
    }

    if (auto rel = m_config.to_relative_path(slice_path)) {
        StmtGuard upd;
        sqlite3_prepare_v2(m_db, "UPDATE slices SET mtime = 0 WHERE rel_path = ?;", -1, &upd.stmt, nullptr);
        sqlite3_bind_text(upd, 1, rel->c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_step(upd);
    }

    ScanStats stats;
    exec_sql("BEGIN IMMEDIATE;");
    index_single_slice_locked(slice_path, stats);
    exec_sql("COMMIT;");
    return true;
}

bool WorkspaceIndex::restore_model_version(
    std::int64_t model_id,
    int target_version_num,
    std::string* error_out
)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_db) {
        if (error_out) {
            *error_out = "Workspace index is not open.";
        }
        return false;
    }

    std::string model_rel;
    std::string snap_rel;
    std::string target_sha;
    std::string target_mesh_hash;
    std::uint64_t vcnt = 0;
    std::uint64_t tcnt = 0;
    double bx = 0.0, by = 0.0, bz = 0.0;

    {
        StmtGuard q;
        sqlite3_prepare_v2(
            m_db,
            "SELECT m.rel_path, v.snapshot_rel_path, v.file_sha256, v.mesh_hash, "
            "v.vertex_count, v.triangle_count, v.bbox_x, v.bbox_y, v.bbox_z "
            "FROM models m JOIN model_versions v ON v.model_id = m.id "
            "WHERE m.id = ? AND v.version_num = ?;",
            -1,
            &q.stmt,
            nullptr
        );
        sqlite3_bind_int64(q, 1, model_id);
        sqlite3_bind_int(q, 2, target_version_num);
        if (sqlite3_step(q) != SQLITE_ROW) {
            if (error_out) {
                *error_out = "Requested model version not found.";
            }
            return false;
        }
        model_rel        = col_text(q, 0);
        snap_rel         = col_text(q, 1);
        target_sha       = col_text(q, 2);
        target_mesh_hash = col_text(q, 3);
        vcnt             = static_cast<std::uint64_t>(sqlite3_column_int64(q, 4));
        tcnt             = static_cast<std::uint64_t>(sqlite3_column_int64(q, 5));
        bx               = sqlite3_column_double(q, 6);
        by               = sqlite3_column_double(q, 7);
        bz               = sqlite3_column_double(q, 8);
    }

    auto dst_opt = m_config.resolve_relative_path(model_rel);
    if (!dst_opt) {
        if (error_out) {
            *error_out = "Invalid model relative path.";
        }
        return false;
    }

    const fs::path snap_abs = m_config.meta_dir() / snap_rel;
    std::error_code ec;
    if (!fs::exists(snap_abs, ec)) {
        if (error_out) {
            *error_out = "Snapshot file missing on disk: " + snap_abs.string();
        }
        return false;
    }

    // Ensure current on-disk bytes are captured before restoring
    if (fs::exists(*dst_opt, ec)) {
        ScanStats pre_stats;
        index_single_model_locked(*dst_opt, pre_stats);
    }

    fs::create_directories(dst_opt->parent_path(), ec);
    fs::copy_file(snap_abs, *dst_opt, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        if (error_out) {
            *error_out = "Failed to copy snapshot into models/: " + ec.message();
        }
        return false;
    }

    const std::uint64_t fsize = fs::file_size(*dst_opt, ec);
    const std::int64_t mtime  = file_mtime_epoch(*dst_opt);

    exec_sql("BEGIN IMMEDIATE;");
    {
        StmtGuard upd;
        sqlite3_prepare_v2(
            m_db,
            "UPDATE models SET current_sha256 = ?, current_mesh_hash = ?, current_version = ?, "
            "vertex_count = ?, triangle_count = ?, bbox_x = ?, bbox_y = ?, bbox_z = ?, "
            "file_size = ?, mtime = ?, missing = 0, thumbnail_path = '' WHERE id = ?;",
            -1,
            &upd.stmt,
            nullptr
        );
        sqlite3_bind_text(upd, 1, target_sha.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(upd, 2, target_mesh_hash.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(upd, 3, target_version_num);
        sqlite3_bind_int64(upd, 4, static_cast<sqlite3_int64>(vcnt));
        sqlite3_bind_int64(upd, 5, static_cast<sqlite3_int64>(tcnt));
        sqlite3_bind_double(upd, 6, bx);
        sqlite3_bind_double(upd, 7, by);
        sqlite3_bind_double(upd, 8, bz);
        sqlite3_bind_int64(upd, 9, static_cast<sqlite3_int64>(fsize));
        sqlite3_bind_int64(upd, 10, mtime);
        sqlite3_bind_int64(upd, 11, model_id);
        sqlite3_step(upd);
    }
    recompute_outdated_flags_locked();
    exec_sql("COMMIT;");
    return true;
}

bool WorkspaceIndex::set_model_thumbnail(std::int64_t model_id, const std::string& thumbnail_path)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_db) {
        return false;
    }
    StmtGuard upd;
    sqlite3_prepare_v2(m_db, "UPDATE models SET thumbnail_path = ? WHERE id = ?;", -1, &upd.stmt, nullptr);
    sqlite3_bind_text(upd, 1, thumbnail_path.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(upd, 2, model_id);
    return sqlite3_step(upd) == SQLITE_DONE;
}

std::vector<ModelRecord> WorkspaceIndex::list_models(bool include_missing) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<ModelRecord> out;
    if (!m_db) {
        return out;
    }

    const char* sql = include_missing
        ? "SELECT m.id, m.rel_path, m.current_sha256, m.current_mesh_hash, m.current_version, "
          "(SELECT COUNT(*) FROM model_versions v WHERE v.model_id = m.id), "
          "m.vertex_count, m.triangle_count, m.bbox_x, m.bbox_y, m.bbox_z, "
          "m.file_size, m.mtime, m.missing, m.thumbnail_path "
          "FROM models m ORDER BY m.rel_path COLLATE NOCASE;"
        : "SELECT m.id, m.rel_path, m.current_sha256, m.current_mesh_hash, m.current_version, "
          "(SELECT COUNT(*) FROM model_versions v WHERE v.model_id = m.id), "
          "m.vertex_count, m.triangle_count, m.bbox_x, m.bbox_y, m.bbox_z, "
          "m.file_size, m.mtime, m.missing, m.thumbnail_path "
          "FROM models m WHERE m.missing = 0 ORDER BY m.rel_path COLLATE NOCASE;";

    StmtGuard q;
    sqlite3_prepare_v2(m_db, sql, -1, &q.stmt, nullptr);
    while (sqlite3_step(q) == SQLITE_ROW) {
        ModelRecord r;
        r.id                = sqlite3_column_int64(q, 0);
        r.rel_path          = col_text(q, 1);
        r.abs_path          = (m_config.root_dir() / r.rel_path).string();
        r.display_name      = display_name_for_rel(r.rel_path);
        r.current_sha256    = col_text(q, 2);
        r.current_mesh_hash = col_text(q, 3);
        r.current_version   = sqlite3_column_int(q, 4);
        r.version_count     = sqlite3_column_int(q, 5);
        r.vertex_count      = static_cast<std::uint64_t>(sqlite3_column_int64(q, 6));
        r.triangle_count    = static_cast<std::uint64_t>(sqlite3_column_int64(q, 7));
        r.bbox_x            = sqlite3_column_double(q, 8);
        r.bbox_y            = sqlite3_column_double(q, 9);
        r.bbox_z            = sqlite3_column_double(q, 10);
        r.file_size         = static_cast<std::uint64_t>(sqlite3_column_int64(q, 11));
        r.mtime             = sqlite3_column_int64(q, 12);
        r.missing           = sqlite3_column_int(q, 13) != 0;
        r.thumbnail_path    = col_text(q, 14);
        out.push_back(std::move(r));
    }
    return out;
}

std::vector<ProjectRecord> WorkspaceIndex::list_projects(bool include_missing) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<ProjectRecord> out;
    if (!m_db) {
        return out;
    }

    const char* sql = include_missing
        ? "SELECT p.id, p.rel_path, p.project_uuid, p.file_sha256, p.bed_count, "
          "p.printer_name, p.filament_summary, p.thumbnail_path, p.file_size, p.mtime, p.missing, "
          "(SELECT COUNT(*) FROM project_model_links l WHERE l.project_id = p.id AND l.is_outdated = 1) "
          "FROM projects p ORDER BY p.rel_path COLLATE NOCASE;"
        : "SELECT p.id, p.rel_path, p.project_uuid, p.file_sha256, p.bed_count, "
          "p.printer_name, p.filament_summary, p.thumbnail_path, p.file_size, p.mtime, p.missing, "
          "(SELECT COUNT(*) FROM project_model_links l WHERE l.project_id = p.id AND l.is_outdated = 1) "
          "FROM projects p WHERE p.missing = 0 ORDER BY p.rel_path COLLATE NOCASE;";

    StmtGuard q;
    sqlite3_prepare_v2(m_db, sql, -1, &q.stmt, nullptr);
    while (sqlite3_step(q) == SQLITE_ROW) {
        ProjectRecord r;
        r.id                   = sqlite3_column_int64(q, 0);
        r.rel_path             = col_text(q, 1);
        r.abs_path             = (m_config.root_dir() / r.rel_path).string();
        r.display_name         = display_name_for_rel(r.rel_path);
        r.project_uuid         = col_text(q, 2);
        r.file_sha256          = col_text(q, 3);
        r.bed_count            = sqlite3_column_int(q, 4);
        r.printer_name         = col_text(q, 5);
        r.filament_summary     = col_text(q, 6);
        r.thumbnail_path       = col_text(q, 7);
        r.file_size            = static_cast<std::uint64_t>(sqlite3_column_int64(q, 8));
        r.mtime                = sqlite3_column_int64(q, 9);
        r.missing              = sqlite3_column_int(q, 10) != 0;
        r.outdated_model_count = sqlite3_column_int(q, 11);
        out.push_back(std::move(r));
    }
    return out;
}

std::vector<SliceRecord> WorkspaceIndex::list_slices(bool include_missing) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<SliceRecord> out;
    if (!m_db) {
        return out;
    }

    const char* sql = include_missing
        ? "SELECT id, rel_path, file_sha256, format, COALESCE(project_id, 0), project_uuid, "
          "print_time_str, print_time_sec, material, filament_grams, layer_height, "
          "printer_model, thumbnail_path, file_size, mtime, missing "
          "FROM slices ORDER BY mtime DESC, rel_path COLLATE NOCASE;"
        : "SELECT id, rel_path, file_sha256, format, COALESCE(project_id, 0), project_uuid, "
          "print_time_str, print_time_sec, material, filament_grams, layer_height, "
          "printer_model, thumbnail_path, file_size, mtime, missing "
          "FROM slices WHERE missing = 0 ORDER BY mtime DESC, rel_path COLLATE NOCASE;";

    StmtGuard q;
    sqlite3_prepare_v2(m_db, sql, -1, &q.stmt, nullptr);
    while (sqlite3_step(q) == SQLITE_ROW) {
        SliceRecord r;
        r.id             = sqlite3_column_int64(q, 0);
        r.rel_path       = col_text(q, 1);
        r.abs_path       = (m_config.root_dir() / r.rel_path).string();
        r.display_name   = display_name_for_rel(r.rel_path);
        r.file_sha256    = col_text(q, 2);
        r.format         = col_text(q, 3);
        r.project_id     = sqlite3_column_int64(q, 4);
        r.project_uuid   = col_text(q, 5);
        r.print_time_str = col_text(q, 6);
        r.print_time_sec = sqlite3_column_int64(q, 7);
        r.material       = col_text(q, 8);
        r.filament_grams = sqlite3_column_double(q, 9);
        r.layer_height   = sqlite3_column_double(q, 10);
        r.printer_model  = col_text(q, 11);
        r.thumbnail_path = col_text(q, 12);
        r.file_size      = static_cast<std::uint64_t>(sqlite3_column_int64(q, 13));
        r.mtime          = sqlite3_column_int64(q, 14);
        r.missing        = sqlite3_column_int(q, 15) != 0;
        out.push_back(std::move(r));
    }
    return out;
}

std::optional<ModelRecord> WorkspaceIndex::find_model_by_id(std::int64_t id) const
{
    for (const auto& m : list_models(true)) {
        if (m.id == id) {
            return m;
        }
    }
    return std::nullopt;
}

std::optional<ModelRecord> WorkspaceIndex::find_model_by_rel_path(const std::string& rel_path) const
{
    for (const auto& m : list_models(true)) {
        if (m.rel_path == rel_path) {
            return m;
        }
    }
    return std::nullopt;
}

std::optional<ProjectRecord> WorkspaceIndex::find_project_by_id(std::int64_t id) const
{
    for (const auto& p : list_projects(true)) {
        if (p.id == id) {
            return p;
        }
    }
    return std::nullopt;
}

std::optional<ProjectRecord> WorkspaceIndex::find_project_by_rel_path(const std::string& rel_path) const
{
    for (const auto& p : list_projects(true)) {
        if (p.rel_path == rel_path) {
            return p;
        }
    }
    return std::nullopt;
}

std::optional<SliceRecord> WorkspaceIndex::find_slice_by_id(std::int64_t id) const
{
    for (const auto& s : list_slices(true)) {
        if (s.id == id) {
            return s;
        }
    }
    return std::nullopt;
}

std::vector<ModelVersionRecord> WorkspaceIndex::get_model_versions(std::int64_t model_id) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<ModelVersionRecord> out;
    if (!m_db) {
        return out;
    }

    StmtGuard q;
    sqlite3_prepare_v2(
        m_db,
        "SELECT id, model_id, version_num, file_sha256, mesh_hash, snapshot_rel_path, "
        "vertex_count, triangle_count, bbox_x, bbox_y, bbox_z, created_at, note "
        "FROM model_versions WHERE model_id = ? ORDER BY version_num DESC;",
        -1,
        &q.stmt,
        nullptr
    );
    sqlite3_bind_int64(q, 1, model_id);
    while (sqlite3_step(q) == SQLITE_ROW) {
        ModelVersionRecord v;
        v.id                = sqlite3_column_int64(q, 0);
        v.model_id          = sqlite3_column_int64(q, 1);
        v.version_num       = sqlite3_column_int(q, 2);
        v.file_sha256       = col_text(q, 3);
        v.mesh_hash         = col_text(q, 4);
        v.snapshot_rel_path = col_text(q, 5);
        v.snapshot_abs_path = (m_config.meta_dir() / v.snapshot_rel_path).string();
        v.vertex_count      = static_cast<std::uint64_t>(sqlite3_column_int64(q, 6));
        v.triangle_count    = static_cast<std::uint64_t>(sqlite3_column_int64(q, 7));
        v.bbox_x            = sqlite3_column_double(q, 8);
        v.bbox_y            = sqlite3_column_double(q, 9);
        v.bbox_z            = sqlite3_column_double(q, 10);
        v.created_at        = sqlite3_column_int64(q, 11);
        v.note              = col_text(q, 12);
        out.push_back(std::move(v));
    }
    return out;
}

std::vector<ProjectModelLink> WorkspaceIndex::get_project_model_links(std::int64_t project_id) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<ProjectModelLink> out;
    if (!m_db) {
        return out;
    }

    StmtGuard q;
    sqlite3_prepare_v2(
        m_db,
        "SELECT l.project_id, COALESCE(l.model_id, 0), l.object_id, l.volume_id, "
        "l.source_rel_path, l.imported_file_sha256, l.imported_mesh_hash, l.imported_version, "
        "COALESCE(m.current_version, 0), l.is_outdated "
        "FROM project_model_links l LEFT JOIN models m ON m.id = l.model_id "
        "WHERE l.project_id = ?;",
        -1,
        &q.stmt,
        nullptr
    );
    sqlite3_bind_int64(q, 1, project_id);
    while (sqlite3_step(q) == SQLITE_ROW) {
        ProjectModelLink l;
        l.project_id           = sqlite3_column_int64(q, 0);
        l.model_id             = sqlite3_column_int64(q, 1);
        l.object_id            = sqlite3_column_int(q, 2);
        l.volume_id            = sqlite3_column_int(q, 3);
        l.source_rel_path      = col_text(q, 4);
        l.imported_file_sha256 = col_text(q, 5);
        l.imported_mesh_hash   = col_text(q, 6);
        l.imported_version     = sqlite3_column_int(q, 7);
        l.latest_version       = sqlite3_column_int(q, 8);
        l.is_outdated          = sqlite3_column_int(q, 9) != 0;
        out.push_back(std::move(l));
    }
    return out;
}

RelatedAssets WorkspaceIndex::get_related_for_project(std::int64_t project_id) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    RelatedAssets out;
    if (!m_db) {
        return out;
    }

    std::set<std::int64_t> mids, outdated_mids, sids;
    {
        StmtGuard q;
        sqlite3_prepare_v2(
            m_db,
            "SELECT model_id, is_outdated FROM project_model_links "
            "WHERE project_id = ? AND model_id IS NOT NULL;",
            -1,
            &q.stmt,
            nullptr
        );
        sqlite3_bind_int64(q, 1, project_id);
        while (sqlite3_step(q) == SQLITE_ROW) {
            auto mid = sqlite3_column_int64(q, 0);
            mids.insert(mid);
            if (sqlite3_column_int(q, 1) != 0) {
                outdated_mids.insert(mid);
            }
        }
    }
    {
        StmtGuard q;
        sqlite3_prepare_v2(
            m_db, "SELECT id FROM slices WHERE project_id = ? AND missing = 0;", -1, &q.stmt, nullptr
        );
        sqlite3_bind_int64(q, 1, project_id);
        while (sqlite3_step(q) == SQLITE_ROW) {
            sids.insert(sqlite3_column_int64(q, 0));
        }
    }

    out.model_ids.assign(mids.begin(), mids.end());
    out.outdated_model_ids.assign(outdated_mids.begin(), outdated_mids.end());
    out.slice_ids.assign(sids.begin(), sids.end());
    return out;
}

RelatedAssets WorkspaceIndex::get_related_for_model(std::int64_t model_id) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    RelatedAssets out;
    if (!m_db) {
        return out;
    }

    std::set<std::int64_t> pids, outdated_pids, sids;
    {
        StmtGuard q;
        sqlite3_prepare_v2(
            m_db,
            "SELECT project_id, is_outdated FROM project_model_links WHERE model_id = ?;",
            -1,
            &q.stmt,
            nullptr
        );
        sqlite3_bind_int64(q, 1, model_id);
        while (sqlite3_step(q) == SQLITE_ROW) {
            auto pid = sqlite3_column_int64(q, 0);
            pids.insert(pid);
            if (sqlite3_column_int(q, 1) != 0) {
                outdated_pids.insert(pid);
            }
        }
    }
    {
        StmtGuard q;
        sqlite3_prepare_v2(
            m_db,
            "SELECT DISTINCT s.id FROM slices s "
            "LEFT JOIN slice_model_links sml ON sml.slice_id = s.id "
            "LEFT JOIN project_model_links pml ON pml.project_id = s.project_id "
            "WHERE s.missing = 0 AND (sml.model_id = ? OR pml.model_id = ?);",
            -1,
            &q.stmt,
            nullptr
        );
        sqlite3_bind_int64(q, 1, model_id);
        sqlite3_bind_int64(q, 2, model_id);
        while (sqlite3_step(q) == SQLITE_ROW) {
            sids.insert(sqlite3_column_int64(q, 0));
        }
    }

    out.project_ids.assign(pids.begin(), pids.end());
    out.outdated_project_ids.assign(outdated_pids.begin(), outdated_pids.end());
    out.slice_ids.assign(sids.begin(), sids.end());
    return out;
}

RelatedAssets WorkspaceIndex::get_related_for_slice(std::int64_t slice_id) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    RelatedAssets out;
    if (!m_db) {
        return out;
    }

    std::set<std::int64_t> pids, mids;
    {
        StmtGuard q;
        sqlite3_prepare_v2(
            m_db, "SELECT COALESCE(project_id, 0) FROM slices WHERE id = ?;", -1, &q.stmt, nullptr
        );
        sqlite3_bind_int64(q, 1, slice_id);
        if (sqlite3_step(q) == SQLITE_ROW) {
            auto pid = sqlite3_column_int64(q, 0);
            if (pid > 0) {
                pids.insert(pid);
            }
        }
    }
    {
        StmtGuard q;
        sqlite3_prepare_v2(
            m_db,
            "SELECT DISTINCT model_id FROM slice_model_links WHERE slice_id = ?;",
            -1,
            &q.stmt,
            nullptr
        );
        sqlite3_bind_int64(q, 1, slice_id);
        while (sqlite3_step(q) == SQLITE_ROW) {
            mids.insert(sqlite3_column_int64(q, 0));
        }
    }
    for (auto pid : pids) {
        StmtGuard q;
        sqlite3_prepare_v2(
            m_db,
            "SELECT DISTINCT model_id FROM project_model_links "
            "WHERE project_id = ? AND model_id IS NOT NULL;",
            -1,
            &q.stmt,
            nullptr
        );
        sqlite3_bind_int64(q, 1, pid);
        while (sqlite3_step(q) == SQLITE_ROW) {
            mids.insert(sqlite3_column_int64(q, 0));
        }
    }

    out.project_ids.assign(pids.begin(), pids.end());
    out.model_ids.assign(mids.begin(), mids.end());
    return out;
}

} // namespace Slic3r::Rice
