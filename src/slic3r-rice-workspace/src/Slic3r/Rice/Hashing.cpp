#include "Slic3r/Rice/Hashing.hpp"

#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <memory>
#include <sstream>

namespace Slic3r::Rice {

namespace fs = std::filesystem;

namespace {

struct EvpMdCtxDeleter
{
    void operator()(EVP_MD_CTX* ctx) const
    {
        if (ctx) {
            EVP_MD_CTX_free(ctx);
        }
    }
};

using EvpMdCtxPtr = std::unique_ptr<EVP_MD_CTX, EvpMdCtxDeleter>;

std::string hex_encode(const unsigned char* digest, unsigned int len)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.resize(len * 2);
    for (unsigned int i = 0; i < len; ++i) {
        out[2 * i]     = kHex[(digest[i] >> 4) & 0x0F];
        out[2 * i + 1] = kHex[digest[i] & 0x0F];
    }
    return out;
}

std::string to_lower_ext(const fs::path& p)
{
    std::string ext = p.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return ext;
}

using QuantVertex = std::array<std::int64_t, 3>;
using QuantTri    = std::array<QuantVertex, 3>;

inline QuantVertex quantize_vertex(const std::array<float, 3>& v)
{
    // 0.01 mm quantization absorbs STL float / 3MF decimal serialization jitter
    // while catching any real CAD geometry change.
    return {
        static_cast<std::int64_t>(std::llround(static_cast<double>(v[0]) * 100.0)),
        static_cast<std::int64_t>(std::llround(static_cast<double>(v[1]) * 100.0)),
        static_cast<std::int64_t>(std::llround(static_cast<double>(v[2]) * 100.0)),
    };
}

} // namespace

std::string sha256_bytes(const void* data, std::size_t size)
{
    EvpMdCtxPtr ctx(EVP_MD_CTX_new());
    if (!ctx) {
        return {};
    }
    if (EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1) {
        return {};
    }
    if (size > 0 && EVP_DigestUpdate(ctx.get(), data, size) != 1) {
        return {};
    }
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digest_len = 0;
    if (EVP_DigestFinal_ex(ctx.get(), digest, &digest_len) != 1) {
        return {};
    }
    return hex_encode(digest, digest_len);
}

std::string sha256_file(const fs::path& path)
{
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        return {};
    }

    EvpMdCtxPtr ctx(EVP_MD_CTX_new());
    if (!ctx || EVP_DigestInit_ex(ctx.get(), EVP_sha256(), nullptr) != 1) {
        return {};
    }

    std::array<char, 65536> buf{};
    while (ifs.good()) {
        ifs.read(buf.data(), static_cast<std::streamsize>(buf.size()));
        const std::streamsize got = ifs.gcount();
        if (got > 0) {
            if (EVP_DigestUpdate(ctx.get(), buf.data(), static_cast<std::size_t>(got)) != 1) {
                return {};
            }
        }
    }

    if (ifs.bad()) {
        return {};
    }

    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digest_len = 0;
    if (EVP_DigestFinal_ex(ctx.get(), digest, &digest_len) != 1) {
        return {};
    }
    return hex_encode(digest, digest_len);
}

MeshSummary summarize_triangles(const std::vector<RawTriangle>& triangles)
{
    MeshSummary summary;
    if (triangles.empty()) {
        return summary;
    }

    double min_x = std::numeric_limits<double>::infinity();
    double min_y = std::numeric_limits<double>::infinity();
    double min_z = std::numeric_limits<double>::infinity();
    double max_x = -std::numeric_limits<double>::infinity();
    double max_y = -std::numeric_limits<double>::infinity();
    double max_z = -std::numeric_limits<double>::infinity();

    std::vector<QuantTri> qtris;
    qtris.reserve(triangles.size());

    std::vector<QuantVertex> all_verts;
    all_verts.reserve(triangles.size() * 3);

    for (const auto& t : triangles) {
        const std::array<float, 3> vs[3] = {t.v0, t.v1, t.v2};
        QuantTri qt;
        for (int i = 0; i < 3; ++i) {
            const double x = vs[i][0];
            const double y = vs[i][1];
            const double z = vs[i][2];
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
                continue;
            }
            min_x = std::min(min_x, x);
            min_y = std::min(min_y, y);
            min_z = std::min(min_z, z);
            max_x = std::max(max_x, x);
            max_y = std::max(max_y, y);
            max_z = std::max(max_z, z);
            qt[i] = quantize_vertex(vs[i]);
            all_verts.push_back(qt[i]);
        }
        std::sort(qt.begin(), qt.end());
        qtris.push_back(qt);
    }

    if (!std::isfinite(min_x)) {
        return summary;
    }

    // Shift quantized coordinates so translation (e.g. centering on bed inside 3MF)
    // does not change the canonical geometry hash!
    const auto origin_x = static_cast<std::int64_t>(std::llround(min_x * 100.0));
    const auto origin_y = static_cast<std::int64_t>(std::llround(min_y * 100.0));
    const auto origin_z = static_cast<std::int64_t>(std::llround(min_z * 100.0));

    for (auto& qt : qtris) {
        for (auto& v : qt) {
            v[0] -= origin_x;
            v[1] -= origin_y;
            v[2] -= origin_z;
        }
        std::sort(qt.begin(), qt.end());
    }
    std::sort(qtris.begin(), qtris.end());

    std::sort(all_verts.begin(), all_verts.end());
    all_verts.erase(std::unique(all_verts.begin(), all_verts.end()), all_verts.end());

    summary.valid          = true;
    summary.triangle_count = triangles.size();
    summary.vertex_count   = all_verts.size();
    summary.bbox_x         = std::max(0.0, max_x - min_x);
    summary.bbox_y         = std::max(0.0, max_y - min_y);
    summary.bbox_z         = std::max(0.0, max_z - min_z);
    summary.canonical_mesh_hash =
        sha256_bytes(qtris.data(), qtris.size() * sizeof(QuantTri));
    return summary;
}

bool load_stl_triangles(const fs::path& path, std::vector<RawTriangle>& out_triangles)
{
    out_triangles.clear();

    std::error_code ec;
    const auto file_size = fs::file_size(path, ec);
    if (ec || file_size == 0) {
        return false;
    }

    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        return false;
    }

    // Standard binary STL check: exact size match (80-byte header + 4-byte count + N * 50 bytes)
    if (file_size >= 84) {
        char header[80];
        std::uint32_t tri_count = 0;
        ifs.read(header, 80);
        ifs.read(reinterpret_cast<char*>(&tri_count), sizeof(tri_count));
        const std::uint64_t expected_size = 84ULL + static_cast<std::uint64_t>(tri_count) * 50ULL;
        if (ifs.good() && expected_size == file_size && tri_count > 0) {
            out_triangles.reserve(tri_count);
            std::array<char, 50> rec{};
            for (std::uint32_t i = 0; i < tri_count; ++i) {
                ifs.read(rec.data(), 50);
                if (!ifs.good()) {
                    return false;
                }
                RawTriangle t{};
                // Skip 12-byte normal; copy 3 vertices (each 12 bytes)
                std::memcpy(t.v0.data(), rec.data() + 12, 12);
                std::memcpy(t.v1.data(), rec.data() + 24, 12);
                std::memcpy(t.v2.data(), rec.data() + 36, 12);
                out_triangles.push_back(t);
            }
            return true;
        }
    }

    // ASCII STL fallback
    ifs.clear();
    ifs.seekg(0, std::ios::beg);
    std::string line;
    std::array<float, 3> verts[3];
    int v_idx = 0;
    while (std::getline(ifs, line)) {
        std::istringstream iss(line);
        std::string token;
        if (!(iss >> token)) {
            continue;
        }
        if (token == "vertex") {
            float x = 0.0f, y = 0.0f, z = 0.0f;
            if (iss >> x >> y >> z) {
                verts[v_idx++] = {x, y, z};
                if (v_idx == 3) {
                    out_triangles.push_back(RawTriangle{verts[0], verts[1], verts[2]});
                    v_idx = 0;
                }
            }
        } else if (token == "endloop") {
            v_idx = 0;
        }
    }
    return !out_triangles.empty();
}

bool load_obj_triangles(const fs::path& path, std::vector<RawTriangle>& out_triangles)
{
    out_triangles.clear();
    std::ifstream ifs(path);
    if (!ifs.is_open()) {
        return false;
    }

    std::vector<std::array<float, 3>> vertices;
    std::string line;
    while (std::getline(ifs, line)) {
        std::istringstream iss(line);
        std::string tag;
        if (!(iss >> tag)) {
            continue;
        }
        if (tag == "v") {
            float x = 0.0f, y = 0.0f, z = 0.0f;
            if (iss >> x >> y >> z) {
                vertices.push_back({x, y, z});
            }
        } else if (tag == "f") {
            std::vector<std::size_t> face_indices;
            std::string tok;
            while (iss >> tok) {
                const auto slash = tok.find('/');
                const std::string idx_str =
                    (slash == std::string::npos) ? tok : tok.substr(0, slash);
                try {
                    long long idx = std::stoll(idx_str);
                    if (idx < 0) {
                        idx = static_cast<long long>(vertices.size()) + idx;
                    } else {
                        idx -= 1;
                    }
                    if (idx >= 0 && static_cast<std::size_t>(idx) < vertices.size()) {
                        face_indices.push_back(static_cast<std::size_t>(idx));
                    }
                } catch (...) {
                    // ignore malformed index token
                }
            }
            for (std::size_t i = 1; i + 1 < face_indices.size(); ++i) {
                out_triangles.push_back(RawTriangle{
                    vertices[face_indices[0]],
                    vertices[face_indices[i]],
                    vertices[face_indices[i + 1]],
                });
            }
        }
    }
    return !out_triangles.empty();
}

MeshSummary analyze_mesh_file(const fs::path& path)
{
    const std::string ext = to_lower_ext(path);
    std::vector<RawTriangle> triangles;
    if (ext == ".stl") {
        if (load_stl_triangles(path, triangles)) {
            return summarize_triangles(triangles);
        }
    } else if (ext == ".obj") {
        if (load_obj_triangles(path, triangles)) {
            return summarize_triangles(triangles);
        }
    }
    return {};
}

} // namespace Slic3r::Rice
