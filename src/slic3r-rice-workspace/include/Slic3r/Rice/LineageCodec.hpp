#pragma once

#include "Slic3r/Rice/WorkspaceTypes.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r::Rice {

struct InspectedProject
{
    bool valid{false};
    std::string project_uuid;
    int bed_count{1};
    std::string printer_name;
    std::string filament_summary;
    std::string thumbnail_path;
    bool has_rice_lineage{false};
    std::vector<LinkedModelRef> models;
};

struct InspectedSlice
{
    bool valid{false};
    std::string format; // "bgcode" or "gcode"
    std::string print_time_str;
    std::int64_t print_time_sec{0};
    std::string material;
    double filament_grams{0.0};
    double layer_height{0.0};
    std::string printer_model;
    std::string thumbnail_path;
    std::optional<SliceLineage> lineage;
};

/// Serialization helpers for Metadata/rice_slicer.json inside .3mf archives.
std::string serialize_project_lineage(const RiceProjectLineage& lineage);
std::optional<RiceProjectLineage> deserialize_project_lineage(const std::string& json_str);

/// Serialization helpers for slice lineage metadata.
std::string serialize_slice_lineage(const SliceLineage& lineage);
std::optional<SliceLineage> deserialize_slice_lineage(const std::string& json_str);

/// Inspect a .3mf archive: parses Metadata/rice_slicer.json (if present),
/// Metadata/PrusaSlicer3_project.json, legacy Metadata/Slic3r_PE_model.config,
/// extracts Metadata/thumbnail.png into thumbnail_cache_dir, and optionally
/// hashes embedded meshes from 3D/3dmodel.model.
InspectedProject inspect_3mf(
    const std::filesystem::path& path,
    const std::filesystem::path& thumbnail_cache_dir,
    const std::string& file_sha256,
    bool compute_embedded_mesh_hashes = true
);

/// Embed or replace Metadata/rice_slicer.json inside an existing .3mf ZIP archive atomically.
bool write_rice_lineage_to_3mf(
    const std::filesystem::path& path,
    const RiceProjectLineage& lineage
);

/// Inspect a .bgcode or .gcode file, extracting print estimates, settings,
/// embedded thumbnail (cached into thumbnail_cache_dir), and rice lineage metadata.
InspectedSlice inspect_slice(
    const std::filesystem::path& path,
    const std::filesystem::path& thumbnail_cache_dir,
    const std::string& file_sha256
);

/// Embed rice_slicer lineage into a plain .gcode (comment footer) or .bgcode file.
bool embed_lineage_in_slice(
    const std::filesystem::path& path,
    const SliceLineage& lineage
);

/// Parse a PrusaSlicer human-readable time string (e.g. "2h 53m 12s") into seconds.
std::int64_t parse_print_time_seconds(const std::string& time_str);

} // namespace Slic3r::Rice
