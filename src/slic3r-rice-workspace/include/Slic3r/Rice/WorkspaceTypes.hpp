#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r::Rice {

enum class AssetKind
{
    Model,
    Project,
    Slice,
    Unknown
};

struct MeshSummary
{
    bool valid{false};
    std::uint64_t vertex_count{0};
    std::uint64_t triangle_count{0};
    double bbox_x{0.0};
    double bbox_y{0.0};
    double bbox_z{0.0};
    std::string canonical_mesh_hash;
};

struct ModelRecord
{
    std::int64_t id{0};
    std::string rel_path; // e.g. "models/body.stl" or "models/sub/part.stl"
    std::string abs_path;
    std::string display_name;
    std::string current_sha256;
    std::string current_mesh_hash;
    int current_version{1};
    int version_count{1};
    std::uint64_t vertex_count{0};
    std::uint64_t triangle_count{0};
    double bbox_x{0.0};
    double bbox_y{0.0};
    double bbox_z{0.0};
    std::uint64_t file_size{0};
    std::int64_t mtime{0};
    bool missing{false};
    std::string thumbnail_path;
};

struct ModelVersionRecord
{
    std::int64_t id{0};
    std::int64_t model_id{0};
    int version_num{1};
    std::string file_sha256;
    std::string mesh_hash;
    std::string snapshot_rel_path; // relative to .rice-slicer/
    std::string snapshot_abs_path;
    std::uint64_t vertex_count{0};
    std::uint64_t triangle_count{0};
    double bbox_x{0.0};
    double bbox_y{0.0};
    double bbox_z{0.0};
    std::int64_t created_at{0};
    std::string note;
};

struct LinkedModelRef
{
    int object_id{0};
    int volume_id{0};
    std::string source_rel_path;      // workspace-relative path e.g. "models/body.stl"
    std::string original_filepath;    // fallback from PrusaSlicer3_project.json if external/legacy
    std::string imported_file_sha256; // SHA-256 of model file at import/save time
    std::string imported_mesh_hash;   // canonical geometry hash of the embedded volume
    int imported_version{0};
};

struct RiceProjectLineage
{
    int schema_version{1};
    std::string project_uuid;
    std::vector<LinkedModelRef> models;
};

struct ProjectModelLink
{
    std::int64_t project_id{0};
    std::int64_t model_id{0}; // 0 if model not yet matched in workspace
    int object_id{0};
    int volume_id{0};
    std::string source_rel_path;
    std::string imported_file_sha256;
    std::string imported_mesh_hash;
    int imported_version{0};
    int latest_version{0};
    bool is_outdated{false};
};

struct ProjectRecord
{
    std::int64_t id{0};
    std::string rel_path; // e.g. "projects/toothpaste.3mf"
    std::string abs_path;
    std::string display_name;
    std::string project_uuid;
    std::string file_sha256;
    int bed_count{1};
    std::string printer_name;
    std::string filament_summary;
    std::string thumbnail_path;
    std::uint64_t file_size{0};
    std::int64_t mtime{0};
    bool missing{false};
    int outdated_model_count{0};
};

struct SliceLineage
{
    int schema_version{1};
    std::string project_uuid;
    std::string project_rel_path;
    std::vector<std::string> model_rel_paths;
    std::vector<std::string> model_file_sha256s;
};

struct SliceRecord
{
    std::int64_t id{0};
    std::string rel_path; // e.g. "sliced/toothpaste_0.2mm_PLA.bgcode"
    std::string abs_path;
    std::string display_name;
    std::string file_sha256;
    std::string format; // "bgcode" or "gcode"
    std::int64_t project_id{0};
    std::string project_uuid;
    std::string print_time_str;
    std::int64_t print_time_sec{0};
    std::string material;
    double filament_grams{0.0};
    double layer_height{0.0};
    std::string printer_model;
    std::string thumbnail_path;
    std::uint64_t file_size{0};
    std::int64_t mtime{0};
    bool missing{false};
};

struct RelatedAssets
{
    std::vector<std::int64_t> model_ids;
    std::vector<std::int64_t> project_ids;
    std::vector<std::int64_t> slice_ids;
    std::vector<std::int64_t> outdated_model_ids;
    std::vector<std::int64_t> outdated_project_ids;
};

} // namespace Slic3r::Rice
