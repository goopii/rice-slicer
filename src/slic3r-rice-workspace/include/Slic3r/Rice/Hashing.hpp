#pragma once

#include "Slic3r/Rice/WorkspaceTypes.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace Slic3r::Rice {

struct RawTriangle
{
    std::array<float, 3> v0;
    std::array<float, 3> v1;
    std::array<float, 3> v2;
};

/// Compute lowercase hex SHA-256 of an in-memory buffer.
std::string sha256_bytes(const void* data, std::size_t size);

/// Compute lowercase hex SHA-256 of a file on disk. Returns empty string on error.
std::string sha256_file(const std::filesystem::path& path);

/// Compute an order-independent, quantized (0.01 mm) canonical geometry summary & hash.
/// Works identically whether triangles came from STL, OBJ, or a 3MF's 3D/3dmodel.model.
MeshSummary summarize_triangles(const std::vector<RawTriangle>& triangles);

/// Analyze an STL (binary or ASCII) or OBJ file and compute its MeshSummary.
MeshSummary analyze_mesh_file(const std::filesystem::path& path);

/// Fast binary or ASCII STL parser returning raw triangles.
bool load_stl_triangles(const std::filesystem::path& path, std::vector<RawTriangle>& out_triangles);

/// Fast Wavefront OBJ parser returning triangulated raw triangles.
bool load_obj_triangles(const std::filesystem::path& path, std::vector<RawTriangle>& out_triangles);

} // namespace Slic3r::Rice
