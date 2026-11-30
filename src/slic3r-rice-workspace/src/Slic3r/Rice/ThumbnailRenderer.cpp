#include "Slic3r/Rice/ThumbnailRenderer.hpp"

#include "Slic3r/Biz/Algorithms/PNGReadWrite.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <system_error>

namespace Slic3r::Rice {

namespace fs = std::filesystem;

namespace {

struct Vec3
{
    float x{0.f}, y{0.f}, z{0.f};
};

inline Vec3 operator-(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator+(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator*(const Vec3& a, float s) { return {a.x * s, a.y * s, a.z * s}; }

inline float dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

inline Vec3 cross(const Vec3& a, const Vec3& b)
{
    return {
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x,
    };
}

inline Vec3 normalize(const Vec3& v)
{
    const float len = std::sqrt(dot(v, v));
    if (len <= 1e-8f) {
        return {0.f, 0.f, 1.f};
    }
    return {v.x / len, v.y / len, v.z / len};
}

inline uint8_t clamp_u8(float v)
{
    return static_cast<uint8_t>(std::clamp(v * 255.f, 0.f, 255.f));
}

bool load_triangles_any(const fs::path& mesh_path, std::vector<RawTriangle>& out)
{
    std::string ext = mesh_path.extension().string();
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (ext == ".stl") {
        return load_stl_triangles(mesh_path, out);
    }
    if (ext == ".obj") {
        return load_obj_triangles(mesh_path, out);
    }
    return false;
}

struct IsoCamera
{
    Vec3 right;
    Vec3 up;
    Vec3 forward;
    Vec3 center;
    float scale{1.f};
    int width{256};
    int height{256};

    static IsoCamera fit(const std::vector<const std::vector<RawTriangle>*>& mesh_list, int w, int h)
    {
        IsoCamera cam;
        cam.width  = w;
        cam.height = h;

        // Classic 3/4 isometric CAD angle (Z-up)
        constexpr float kAz = 0.68f; // ~39 deg
        constexpr float kEl = 0.48f; // ~27.5 deg
        const Vec3 eye_dir  = normalize(Vec3{
            std::cos(kEl) * std::cos(kAz),
            std::cos(kEl) * std::sin(kAz),
            std::sin(kEl),
        });
        cam.forward = eye_dir;
        cam.right   = normalize(cross(Vec3{0.f, 0.f, 1.f}, cam.forward));
        cam.up      = normalize(cross(cam.forward, cam.right));

        float min_u = std::numeric_limits<float>::infinity();
        float max_u = -std::numeric_limits<float>::infinity();
        float min_v = std::numeric_limits<float>::infinity();
        float max_v = -std::numeric_limits<float>::infinity();
        Vec3 bmin{1e30f, 1e30f, 1e30f};
        Vec3 bmax{-1e30f, -1e30f, -1e30f};

        for (const auto* tris : mesh_list) {
            if (!tris) {
                continue;
            }
            for (const auto& t : *tris) {
                const std::array<float, 3> vs[3] = {t.v0, t.v1, t.v2};
                for (const auto& a : vs) {
                    Vec3 p{a[0], a[1], a[2]};
                    bmin.x = std::min(bmin.x, p.x);
                    bmin.y = std::min(bmin.y, p.y);
                    bmin.z = std::min(bmin.z, p.z);
                    bmax.x = std::max(bmax.x, p.x);
                    bmax.y = std::max(bmax.y, p.y);
                    bmax.z = std::max(bmax.z, p.z);
                }
            }
        }

        cam.center = {(bmin.x + bmax.x) * 0.5f, (bmin.y + bmax.y) * 0.5f, (bmin.z + bmax.z) * 0.5f};

        for (const auto* tris : mesh_list) {
            if (!tris) {
                continue;
            }
            for (const auto& t : *tris) {
                const std::array<float, 3> vs[3] = {t.v0, t.v1, t.v2};
                for (const auto& a : vs) {
                    Vec3 d{a[0] - cam.center.x, a[1] - cam.center.y, a[2] - cam.center.z};
                    float u = dot(d, cam.right);
                    float v = dot(d, cam.up);
                    min_u   = std::min(min_u, u);
                    max_u   = std::max(max_u, u);
                    min_v   = std::min(min_v, v);
                    max_v   = std::max(max_v, v);
                }
            }
        }

        const float span_u = std::max(1e-4f, max_u - min_u);
        const float span_v = std::max(1e-4f, max_v - min_v);
        const float pad    = 0.80f;
        cam.scale = std::min((static_cast<float>(w) * pad) / span_u, (static_cast<float>(h) * pad) / span_v);
        return cam;
    }

    Vec3 project(const std::array<float, 3>& p) const
    {
        Vec3 d{p[0] - center.x, p[1] - center.y, p[2] - center.z};
        const float sx = dot(d, right) * scale + static_cast<float>(width) * 0.5f;
        const float sy = -dot(d, up) * scale + static_cast<float>(height) * 0.5f;
        const float sz = dot(d, forward); // larger = closer to camera
        return {sx, sy, sz};
    }
};

void fill_studio_background(std::vector<uint8_t>& rgb, int w, int h)
{
    rgb.resize(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 3);
    const float cx = static_cast<float>(w) * 0.5f;
    const float cy = static_cast<float>(h) * 0.45f;
    const float max_r = std::sqrt(cx * cx + cy * cy);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const float dx = static_cast<float>(x) - cx;
            const float dy = static_cast<float>(y) - cy;
            const float t  = std::clamp(std::sqrt(dx * dx + dy * dy) / max_r, 0.f, 1.f);
            // Subtle dark studio slate radial gradient (#2A2E38 center -> #191C22 edge)
            const float r = (0.165f * (1.f - t) + 0.098f * t);
            const float g = (0.180f * (1.f - t) + 0.110f * t);
            const float b = (0.220f * (1.f - t) + 0.135f * t);
            const std::size_t idx = (static_cast<std::size_t>(y) * w + x) * 3;
            rgb[idx + 0] = clamp_u8(r);
            rgb[idx + 1] = clamp_u8(g);
            rgb[idx + 2] = clamp_u8(b);
        }
    }
}

void rasterize_mesh(
    const std::vector<RawTriangle>& triangles,
    const IsoCamera& cam,
    const Vec3& base_color,
    float alpha,
    std::vector<uint8_t>& rgb,
    std::vector<float>& zbuf
)
{
    const int w = cam.width;
    const int h = cam.height;

    const Vec3 key_light  = normalize(Vec3{0.55f, 0.35f, 0.76f});
    const Vec3 fill_light = normalize(Vec3{-0.65f, 0.55f, 0.25f});
    const Vec3 rim_light  = normalize(Vec3{-0.20f, -0.80f, 0.55f});

    // Subsample gracefully if a mesh is gigantic (>250k tris) to keep thumbnails <20ms
    const std::size_t step = triangles.size() > 250000 ? (triangles.size() / 250000) : 1;

    for (std::size_t ti = 0; ti < triangles.size(); ti += step) {
        const auto& tri = triangles[ti];
        const Vec3 p0   = cam.project(tri.v0);
        const Vec3 p1   = cam.project(tri.v1);
        const Vec3 p2   = cam.project(tri.v2);

        const float area = (p1.x - p0.x) * (p2.y - p0.y) - (p2.x - p0.x) * (p1.y - p0.y);
        if (std::fabs(area) < 1e-4f) {
            continue;
        }

        const int min_x = std::max(0, static_cast<int>(std::floor(std::min({p0.x, p1.x, p2.x}))));
        const int max_x = std::min(w - 1, static_cast<int>(std::ceil(std::max({p0.x, p1.x, p2.x}))));
        const int min_y = std::max(0, static_cast<int>(std::floor(std::min({p0.y, p1.y, p2.y}))));
        const int max_y = std::min(h - 1, static_cast<int>(std::ceil(std::max({p0.y, p1.y, p2.y}))));
        if (min_x > max_x || min_y > max_y) {
            continue;
        }

        const Vec3 w0{tri.v0[0], tri.v0[1], tri.v0[2]};
        const Vec3 w1{tri.v1[0], tri.v1[1], tri.v1[2]};
        const Vec3 w2{tri.v2[0], tri.v2[1], tri.v2[2]};
        Vec3 n = normalize(cross(w1 - w0, w2 - w0));
        if (dot(n, cam.forward) < 0.f) {
            n = n * -1.f;
        }

        const float diff_key  = std::max(0.f, dot(n, key_light));
        const float diff_fill = std::max(0.f, dot(n, fill_light));
        const float diff_rim  = std::max(0.f, dot(n, rim_light));
        const Vec3 half_vec   = normalize(key_light + cam.forward);
        const float spec      = std::pow(std::max(0.f, dot(n, half_vec)), 24.f) * 0.22f;

        const float lit = 0.22f + 0.62f * diff_key + 0.22f * diff_fill + 0.14f * diff_rim;
        const float cr  = std::clamp(base_color.x * lit + spec, 0.f, 1.f);
        const float cg  = std::clamp(base_color.y * lit + spec, 0.f, 1.f);
        const float cb  = std::clamp(base_color.z * lit + spec, 0.f, 1.f);

        const float inv_area = 1.f / area;

        for (int y = min_y; y <= max_y; ++y) {
            const float py = static_cast<float>(y) + 0.5f;
            for (int x = min_x; x <= max_x; ++x) {
                const float px = static_cast<float>(x) + 0.5f;
                const float w_0 = ((p1.x - px) * (p2.y - py) - (p2.x - px) * (p1.y - py)) * inv_area;
                const float w_1 = ((p2.x - px) * (p0.y - py) - (p0.x - px) * (p2.y - py)) * inv_area;
                const float w_2 = 1.f - w_0 - w_1;
                if (w_0 < -1e-4f || w_1 < -1e-4f || w_2 < -1e-4f) {
                    continue;
                }
                const float z = w_0 * p0.z + w_1 * p1.z + w_2 * p2.z;
                const std::size_t pidx = static_cast<std::size_t>(y) * w + x;
                if (z > zbuf[pidx]) {
                    if (alpha >= 0.99f) {
                        zbuf[pidx] = z;
                        rgb[pidx * 3 + 0] = clamp_u8(cr);
                        rgb[pidx * 3 + 1] = clamp_u8(cg);
                        rgb[pidx * 3 + 2] = clamp_u8(cb);
                    } else {
                        const float inv_a = 1.f - alpha;
                        rgb[pidx * 3 + 0] = clamp_u8(cr * alpha + (rgb[pidx * 3 + 0] / 255.f) * inv_a);
                        rgb[pidx * 3 + 1] = clamp_u8(cg * alpha + (rgb[pidx * 3 + 1] / 255.f) * inv_a);
                        rgb[pidx * 3 + 2] = clamp_u8(cb * alpha + (rgb[pidx * 3 + 2] / 255.f) * inv_a);
                    }
                }
            }
        }
    }
}

} // namespace

bool render_mesh_thumbnail(
    const fs::path& mesh_path,
    const fs::path& out_png_path,
    int width,
    int height
)
{
    std::vector<RawTriangle> tris;
    if (!load_triangles_any(mesh_path, tris) || tris.empty()) {
        return false;
    }

    std::error_code ec;
    fs::create_directories(out_png_path.parent_path(), ec);

    const IsoCamera cam = IsoCamera::fit({&tris}, width, height);
    std::vector<uint8_t> rgb;
    fill_studio_background(rgb, width, height);
    std::vector<float> zbuf(
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height),
        -std::numeric_limits<float>::infinity()
    );

    // Warm Prusa orange-coral filament look (#F27A30)
    rasterize_mesh(tris, cam, Vec3{0.95f, 0.48f, 0.19f}, 1.0f, rgb, zbuf);
    return Slic3r::png::write_rgb_to_file(out_png_path.string(), width, height, rgb);
}

bool render_version_diff_thumbnail(
    const fs::path& old_mesh_path,
    const fs::path& new_mesh_path,
    const fs::path& out_png_path,
    int width,
    int height
)
{
    std::vector<RawTriangle> old_tris, new_tris;
    if (!load_triangles_any(old_mesh_path, old_tris) || !load_triangles_any(new_mesh_path, new_tris)) {
        return false;
    }

    std::error_code ec;
    fs::create_directories(out_png_path.parent_path(), ec);

    const IsoCamera cam = IsoCamera::fit({&old_tris, &new_tris}, width, height);
    std::vector<uint8_t> rgb;
    fill_studio_background(rgb, width, height);
    std::vector<float> zbuf(
        static_cast<std::size_t>(width) * static_cast<std::size_t>(height),
        -std::numeric_limits<float>::infinity()
    );

    // Render newer mesh solid in warm orange, then overlay older mesh in translucent cyan-blue
    rasterize_mesh(new_tris, cam, Vec3{0.95f, 0.48f, 0.19f}, 1.0f, rgb, zbuf);
    rasterize_mesh(old_tris, cam, Vec3{0.25f, 0.72f, 0.96f}, 0.48f, rgb, zbuf);

    return Slic3r::png::write_rgb_to_file(out_png_path.string(), width, height, rgb);
}

} // namespace Slic3r::Rice
