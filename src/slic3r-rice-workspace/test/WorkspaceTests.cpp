#include <catch2/catch_test_macros.hpp>

#include "Slic3r/Rice/Hashing.hpp"
#include "Slic3r/Rice/LineageCodec.hpp"
#include "Slic3r/Rice/ThumbnailRenderer.hpp"
#include "Slic3r/Rice/WorkspaceConfig.hpp"
#include "Slic3r/Rice/WorkspaceIndex.hpp"
#include "Slic3r/Rice/WorkspaceWatcher.hpp"

#include "Slic3r/Biz/Algorithms/ZipArchive.hpp"

#include <LibBGCode/binarize/binarize.hpp>
#include <LibBGCode/core/core.hpp>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>

namespace fs = std::filesystem;
using namespace Slic3r::Rice;
using Slic3r::Biz::Algorithms::ZipArchive;

namespace {

struct TempDir
{
    fs::path path;
    TempDir()
    {
        auto nonce = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::temp_directory_path() / ("rice_slicer_test_" + std::to_string(nonce));
        fs::create_directories(path);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

void write_ascii_box_stl(const fs::path& p, float sx, float sy, float sz, float ox = 0.f)
{
    // Minimal 2-triangle + 1-tetrahedron (4 triangles) watertight simplex scaled by sx, sy, sz
    std::ofstream ofs(p);
    ofs << "solid box\n";
    auto emit = [&](std::array<float, 3> a, std::array<float, 3> b, std::array<float, 3> c) {
        ofs << "  facet normal 0 0 1\n    outer loop\n";
        ofs << "      vertex " << (a[0] + ox) << " " << a[1] << " " << a[2] << "\n";
        ofs << "      vertex " << (b[0] + ox) << " " << b[1] << " " << b[2] << "\n";
        ofs << "      vertex " << (c[0] + ox) << " " << c[1] << " " << c[2] << "\n";
        ofs << "    endloop\n  endfacet\n";
    };
    std::array<float, 3> p0{0.f, 0.f, 0.f};
    std::array<float, 3> p1{sx, 0.f, 0.f};
    std::array<float, 3> p2{0.f, sy, 0.f};
    std::array<float, 3> p3{0.f, 0.f, sz};
    emit(p0, p1, p2);
    emit(p0, p1, p3);
    emit(p1, p2, p3);
    emit(p2, p0, p3);
    ofs << "endsolid box\n";
}

void write_binary_simplex_stl(const fs::path& p, float sx, float sy, float sz)
{
    std::ofstream ofs(p, std::ios::binary);
    char header[80]{};
    std::strncpy(header, "binary simplex", sizeof(header) - 1);
    ofs.write(header, 80);
    std::uint32_t count = 4;
    ofs.write(reinterpret_cast<const char*>(&count), 4);

    auto emit = [&](std::array<float, 3> a, std::array<float, 3> b, std::array<float, 3> c) {
        float normal[3]{0.f, 0.f, 0.f};
        std::uint16_t attr = 0;
        ofs.write(reinterpret_cast<const char*>(normal), 12);
        ofs.write(reinterpret_cast<const char*>(a.data()), 12);
        ofs.write(reinterpret_cast<const char*>(b.data()), 12);
        ofs.write(reinterpret_cast<const char*>(c.data()), 12);
        ofs.write(reinterpret_cast<const char*>(&attr), 2);
    };
    std::array<float, 3> p0{0.f, 0.f, 0.f};
    std::array<float, 3> p1{sx, 0.f, 0.f};
    std::array<float, 3> p2{0.f, sy, 0.f};
    std::array<float, 3> p3{0.f, 0.f, sz};
    // Emit in reversed order to verify order-invariance of canonical mesh hash!
    emit(p2, p0, p3);
    emit(p1, p2, p3);
    emit(p0, p1, p3);
    emit(p0, p1, p2);
}

void write_minimal_3mf(
    const fs::path& p,
    float sx,
    float sy,
    float sz,
    const std::string& project_uuid,
    const std::string& source_filepath
)
{
    ZipArchive z = ZipArchive::open(p.string(), ZipArchive::Mode::Write);
    REQUIRE(z.is_open());

    const std::string model_xml =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<model unit=\"millimeter\" xmlns=\"http://schemas.microsoft.com/3dmanufacturing/core/2015/02\">\n"
        "  <resources>\n"
        "    <object id=\"1\" type=\"model\">\n"
        "      <mesh>\n"
        "        <vertices>\n"
        "          <vertex x=\"0\" y=\"0\" z=\"0\"/>\n"
        "          <vertex x=\"" + std::to_string(sx) + "\" y=\"0\" z=\"0\"/>\n"
        "          <vertex x=\"0\" y=\"" + std::to_string(sy) + "\" z=\"0\"/>\n"
        "          <vertex x=\"0\" y=\"0\" z=\"" + std::to_string(sz) + "\"/>\n"
        "        </vertices>\n"
        "        <triangles>\n"
        "          <triangle v1=\"0\" v2=\"1\" v3=\"2\"/>\n"
        "          <triangle v1=\"0\" v2=\"1\" v3=\"3\"/>\n"
        "          <triangle v1=\"1\" v2=\"2\" v3=\"3\"/>\n"
        "          <triangle v1=\"2\" v2=\"0\" v3=\"3\"/>\n"
        "        </triangles>\n"
        "      </mesh>\n"
        "    </object>\n"
        "  </resources>\n"
        "</model>\n";
    REQUIRE(z.add_entry("3D/3dmodel.model", model_xml.data(), model_xml.size()));

    const std::string ps3_json =
        "{\"project\":{\"id\":\"" + project_uuid + "\",\"version\":1},"
        "\"objects\":[{\"id\":1,\"volumes\":[{\"id\":1,\"type\":\"ModelPart\","
        "\"source\":{\"filepath\":\"" + source_filepath + "\",\"objectIdx\":0,\"volumeIdx\":0}}]}],"
        "\"config_containers\":[{\"beds\":[{}],\"preset\":{\"printer\":\"Prusa CORE One\"}}]}";
    REQUIRE(z.add_entry("Metadata/PrusaSlicer3_project.json", ps3_json.data(), ps3_json.size()));
    REQUIRE(z.close());
}

void write_minimal_bgcode(const fs::path& p)
{
    FILE* fp = std::fopen(p.c_str(), "wb");
    REQUIRE(fp != nullptr);

    bgcode::core::FileHeader fh(0x45444347, 1, static_cast<uint16_t>(bgcode::core::EChecksumType::CRC32));
    REQUIRE(fh.write(*fp) == bgcode::core::EResult::Success);

    bgcode::binarize::FileMetadataBlock fm;
    fm.encoding_type = static_cast<uint16_t>(bgcode::core::EMetadataEncodingType::INI);
    fm.raw_data.emplace_back("Producer", "PrusaSlicer 3.0.0-alpha15");
    REQUIRE(fm.write(*fp, bgcode::core::ECompressionType::None, bgcode::core::EChecksumType::CRC32) ==
            bgcode::core::EResult::Success);

    bgcode::binarize::PrinterMetadataBlock prm;
    prm.encoding_type = static_cast<uint16_t>(bgcode::core::EMetadataEncodingType::INI);
    prm.raw_data.emplace_back("printer_model", "COREONE");
    REQUIRE(prm.write(*fp, bgcode::core::ECompressionType::None, bgcode::core::EChecksumType::CRC32) ==
            bgcode::core::EResult::Success);

    bgcode::binarize::PrintMetadataBlock pm;
    pm.encoding_type = static_cast<uint16_t>(bgcode::core::EMetadataEncodingType::INI);
    pm.raw_data.emplace_back("estimated printing time (normal mode)", "1h 23m 45s");
    pm.raw_data.emplace_back("filament_type", "PETG");
    pm.raw_data.emplace_back("filament used [g]", "42.5");
    REQUIRE(pm.write(*fp, bgcode::core::ECompressionType::None, bgcode::core::EChecksumType::CRC32) ==
            bgcode::core::EResult::Success);

    bgcode::binarize::SlicerMetadataBlock sm;
    sm.encoding_type = static_cast<uint16_t>(bgcode::core::EMetadataEncodingType::INI);
    sm.raw_data.emplace_back("layer_height", "0.20");
    REQUIRE(sm.write(*fp, bgcode::core::ECompressionType::None, bgcode::core::EChecksumType::CRC32) ==
            bgcode::core::EResult::Success);

    bgcode::binarize::GCodeBlock gb;
    gb.encoding_type = static_cast<uint16_t>(bgcode::core::EGCodeEncodingType::None);
    gb.raw_data      = "G28\nG1 X10 Y10 Z0.2\n";
    REQUIRE(gb.write(*fp, bgcode::core::ECompressionType::None, bgcode::core::EChecksumType::CRC32) ==
            bgcode::core::EResult::Success);

    std::fclose(fp);
}

} // namespace

TEST_CASE("Canonical mesh hash is invariant across ASCII/binary/translation and sensitive to edits", "[rice]")
{
    TempDir tmp;
    fs::path ascii_p   = tmp.path / "a.stl";
    fs::path shifted_p = tmp.path / "shifted.stl";
    fs::path bin_p     = tmp.path / "b.stl";
    fs::path edited_p  = tmp.path / "edited.stl";

    write_ascii_box_stl(ascii_p, 20.f, 30.f, 10.f, 0.f);
    write_ascii_box_stl(shifted_p, 20.f, 30.f, 10.f, 55.f);
    write_binary_simplex_stl(bin_p, 20.f, 30.f, 10.f);
    write_ascii_box_stl(edited_p, 20.5f, 30.f, 10.f, 0.f);

    MeshSummary s_ascii   = analyze_mesh_file(ascii_p);
    MeshSummary s_shifted = analyze_mesh_file(shifted_p);
    MeshSummary s_bin     = analyze_mesh_file(bin_p);
    MeshSummary s_edited  = analyze_mesh_file(edited_p);

    REQUIRE(s_ascii.valid);
    REQUIRE(s_ascii.triangle_count == 4);
    REQUIRE(s_ascii.vertex_count == 4);
    REQUIRE(s_ascii.canonical_mesh_hash == s_shifted.canonical_mesh_hash);
    REQUIRE(s_ascii.canonical_mesh_hash == s_bin.canonical_mesh_hash);
    REQUIRE(s_ascii.canonical_mesh_hash != s_edited.canonical_mesh_hash);
}

TEST_CASE("WorkspaceIndex versions models, detects stale projects, restores versions, and links slices", "[rice]")
{
    TempDir tmp;
    WorkspaceConfig cfg(tmp.path / "3D printing");
    WorkspaceIndex idx;
    std::string err;
    REQUIRE(idx.open(cfg, &err));

    // Create external STL in Downloads-like folder and ingest it
    fs::path dl_stl = tmp.path / "widget.stl";
    write_ascii_box_stl(dl_stl, 20.f, 20.f, 10.f);

    auto m_v1 = idx.ingest_model(dl_stl, "", &err);
    REQUIRE(m_v1.has_value());
    REQUIRE(m_v1->rel_path == "models/widget.stl");
    REQUIRE(m_v1->current_version == 1);
    REQUIRE(m_v1->version_count == 1);

    // Save a .3mf project referencing v1 of widget.stl
    fs::path proj_path = cfg.projects_dir() / "widget_print.3mf";
    write_minimal_3mf(proj_path, 20.f, 20.f, 10.f, "proj-uuid-1234", m_v1->abs_path);

    RiceProjectLineage proj_lineage;
    proj_lineage.project_uuid = "proj-uuid-1234";
    LinkedModelRef ref;
    ref.object_id            = 1;
    ref.volume_id            = 1;
    ref.source_rel_path      = m_v1->rel_path;
    ref.imported_file_sha256 = m_v1->current_sha256;
    ref.imported_mesh_hash   = m_v1->current_mesh_hash;
    ref.imported_version     = 1;
    proj_lineage.models.push_back(ref);
    REQUIRE(idx.record_project_save(proj_path, proj_lineage));

    auto projects = idx.list_projects();
    REQUIRE(projects.size() == 1);
    REQUIRE(projects[0].outdated_model_count == 0);

    // Bidirectional highlight check: project <-> model
    auto rel_proj = idx.get_related_for_project(projects[0].id);
    REQUIRE(rel_proj.model_ids.size() == 1);
    REQUIRE(rel_proj.model_ids[0] == m_v1->id);
    REQUIRE(rel_proj.outdated_model_ids.empty());

    // Export a .bgcode slice linked to the project & model
    fs::path bgcode_path = cfg.sliced_dir() / "widget_0.2mm_PETG.bgcode";
    write_minimal_bgcode(bgcode_path);
    SliceLineage s_lineage;
    s_lineage.project_uuid       = "proj-uuid-1234";
    s_lineage.project_rel_path   = "projects/widget_print.3mf";
    s_lineage.model_rel_paths    = {m_v1->rel_path};
    s_lineage.model_file_sha256s = {m_v1->current_sha256};
    REQUIRE(idx.record_slice_export(bgcode_path, s_lineage));

    auto slices = idx.list_slices();
    REQUIRE(slices.size() == 1);
    REQUIRE(slices[0].format == "bgcode");
    REQUIRE(slices[0].material == "PETG");
    REQUIRE(slices[0].printer_model == "COREONE");
    REQUIRE(slices[0].print_time_sec == 3600 + 23 * 60 + 45);
    REQUIRE(slices[0].project_id == projects[0].id);

    auto rel_slice = idx.get_related_for_slice(slices[0].id);
    REQUIRE(rel_slice.project_ids.size() == 1);
    REQUIRE(rel_slice.project_ids[0] == projects[0].id);
    REQUIRE(rel_slice.model_ids.size() == 1);
    REQUIRE(rel_slice.model_ids[0] == m_v1->id);

    // Now simulate CAD re-export: update widget.stl to 25mm wide and re-ingest!
    write_ascii_box_stl(dl_stl, 25.f, 20.f, 10.f);
    auto m_v2 = idx.ingest_model(dl_stl, "", &err);
    REQUIRE(m_v2.has_value());
    REQUIRE(m_v2->id == m_v1->id);
    REQUIRE(m_v2->current_version == 2);
    REQUIRE(m_v2->version_count == 2);

    // Project must immediately be flagged as outdated!
    projects = idx.list_projects();
    REQUIRE(projects[0].outdated_model_count == 1);
    auto links = idx.get_project_model_links(projects[0].id);
    REQUIRE(links.size() == 1);
    REQUIRE(links[0].is_outdated == true);
    REQUIRE(links[0].imported_version == 1);
    REQUIRE(links[0].latest_version == 2);

    // Older version snapshot must still exist on disk
    auto versions = idx.get_model_versions(m_v1->id);
    REQUIRE(versions.size() == 2);
    REQUIRE(fs::exists(versions[0].snapshot_abs_path));
    REQUIRE(fs::exists(versions[1].snapshot_abs_path));

    // Restoring v1 brings project back into sync!
    REQUIRE(idx.restore_model_version(m_v1->id, 1, &err));
    projects = idx.list_projects();
    REQUIRE(projects[0].outdated_model_count == 0);
}

TEST_CASE("WorkspaceWatcher detects newly added model files", "[rice]")
{
    TempDir tmp;
    WorkspaceConfig cfg(tmp.path / "watch_ws");
    REQUIRE(cfg.ensure_directories());

    std::atomic<int> hits{0};
    WorkspaceWatcher watcher;
    REQUIRE(watcher.start(cfg, [&]() { hits.fetch_add(1); }, std::chrono::milliseconds{60}));

    std::this_thread::sleep_for(std::chrono::milliseconds{40});
    write_ascii_box_stl(cfg.models_dir() / "new_part.stl", 10.f, 10.f, 10.f);

    for (int i = 0; i < 40 && hits.load() == 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds{25});
    }
    watcher.stop();
    REQUIRE(hits.load() >= 1);
}

TEST_CASE("ThumbnailRenderer produces valid PNGs for single meshes and version diffs", "[rice]")
{
    TempDir tmp;
    fs::path v1_stl    = tmp.path / "part_v1.stl";
    fs::path v2_stl    = tmp.path / "part_v2.stl";
    fs::path thumb_png = tmp.path / "thumb.png";
    fs::path diff_png  = tmp.path / "diff.png";

    write_ascii_box_stl(v1_stl, 20.f, 20.f, 15.f);
    write_ascii_box_stl(v2_stl, 30.f, 20.f, 15.f);

    REQUIRE(render_mesh_thumbnail(v1_stl, thumb_png, 128, 128));
    REQUIRE(fs::exists(thumb_png));
    REQUIRE(fs::file_size(thumb_png) > 200);

    REQUIRE(render_version_diff_thumbnail(v1_stl, v2_stl, diff_png, 160, 160));
    REQUIRE(fs::exists(diff_png));
    REQUIRE(fs::file_size(diff_png) > 200);
}

TEST_CASE("Vanilla PrusaSlicer 3.0 3MF auto-links via mesh hash and plain G-code lineage works", "[rice]")
{
    TempDir tmp;
    WorkspaceConfig cfg(tmp.path / "vanilla_ws");
    WorkspaceIndex idx;
    REQUIRE(idx.open(cfg));

    // Place a model in models/
    fs::path model_path = cfg.models_dir() / "bracket.stl";
    write_ascii_box_stl(model_path, 40.f, 15.f, 12.f);

    // Place a vanilla PrusaSlicer 3.0 3MF (NO Metadata/rice_slicer.json, different source path!)
    fs::path proj_path = cfg.projects_dir() / "bracket_job.3mf";
    write_minimal_3mf(proj_path, 40.f, 15.f, 12.f, "vanilla-uuid-99", "/some/old/dir/renamed.stl");

    // Place a plain ASCII .gcode with PrusaSlicer comments
    fs::path gcode_path = cfg.sliced_dir() / "bracket_0.15mm_PLA.gcode";
    {
        std::ofstream ofs(gcode_path);
        ofs << "; generated by PrusaSlicer 3.0.0\n"
            << "; estimated printing time (normal mode) = 45m 10s\n"
            << "; filament used [g] = 12.4\n"
            << "G28\nG1 X10 Y10 Z0.15\n"
            << "; filament_type = PLA\n"
            << "; layer_height = 0.15\n"
            << "; printer_model = MK4\n";
    }

    idx.scan_workspace();

    // Auto-linked via canonical mesh hash despite different source filename!
    auto models   = idx.list_models();
    auto projects = idx.list_projects();
    REQUIRE(models.size() == 1);
    REQUIRE(projects.size() == 1);
    REQUIRE(projects[0].outdated_model_count == 0);
    auto rel = idx.get_related_for_project(projects[0].id);
    REQUIRE(rel.model_ids.size() == 1);
    REQUIRE(rel.model_ids[0] == models[0].id);

    // Embed lineage into plain .gcode and verify parsing + linking
    SliceLineage sl;
    sl.project_uuid       = "vanilla-uuid-99";
    sl.project_rel_path   = "projects/bracket_job.3mf";
    sl.model_rel_paths    = {models[0].rel_path};
    sl.model_file_sha256s = {models[0].current_sha256};
    REQUIRE(idx.record_slice_export(gcode_path, sl));

    auto slices = idx.list_slices();
    REQUIRE(slices.size() == 1);
    REQUIRE(slices[0].format == "gcode");
    REQUIRE(slices[0].material == "PLA");
    REQUIRE(slices[0].printer_model == "MK4");
    REQUIRE(slices[0].print_time_sec == 45 * 60 + 10);
    REQUIRE(slices[0].project_id == projects[0].id);

    // Modify bracket.stl geometry -> vanilla 3MF must flip outdated automatically!
    write_ascii_box_stl(model_path, 45.f, 15.f, 12.f);
    idx.scan_workspace();
    projects = idx.list_projects();
    REQUIRE(projects[0].outdated_model_count == 1);
}
