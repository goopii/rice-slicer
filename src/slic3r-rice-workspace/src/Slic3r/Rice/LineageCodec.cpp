#include "Slic3r/Rice/LineageCodec.hpp"
#include "Slic3r/Rice/Hashing.hpp"

#include "Slic3r/Biz/Algorithms/ZipArchive.hpp"

#include <LibBGCode/binarize/binarize.hpp>
#include <LibBGCode/core/core.hpp>
#include <nlohmann/json.hpp>
#include <pugixml.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <regex>
#include <sstream>
#include <unordered_map>

namespace Slic3r::Rice {

namespace fs = std::filesystem;
using nlohmann::json;
using Slic3r::Biz::Algorithms::ZipArchive;

namespace {

constexpr const char* kRiceLineageEntry   = "Metadata/rice_slicer.json";
constexpr const char* kPrusa3ProjectEntry = "Metadata/PrusaSlicer3_project.json";
constexpr const char* kLegacyModelConfig  = "Metadata/Slic3r_PE_model.config";
constexpr const char* kThumbnailEntry     = "Metadata/thumbnail.png";
constexpr const char* kModel3mfEntry      = "3D/3dmodel.model";
constexpr const char* kGCodeLineagePrefix = "; rice_slicer_lineage = ";
constexpr const char* kBGCodeLineageKey   = "rice_slicer_lineage";

std::string trim(std::string_view sv)
{
    std::size_t start = 0;
    while (start < sv.size() && std::isspace(static_cast<unsigned char>(sv[start]))) {
        ++start;
    }
    std::size_t end = sv.size();
    while (end > start && std::isspace(static_cast<unsigned char>(sv[end - 1]))) {
        --end;
    }
    return std::string(sv.substr(start, end - start));
}

bool read_zip_entry_string(ZipArchive& archive, const std::string& entry_name, std::string& out)
{
    int idx = archive.locate_file(entry_name);
    if (idx < 0) {
        return false;
    }
    mz_zip_archive_file_stat st{};
    if (!archive.stat_file(idx, st)) {
        return false;
    }
    out.resize(static_cast<std::size_t>(st.m_uncomp_size));
    if (st.m_uncomp_size == 0) {
        return true;
    }
    return archive.extract_entry_to(static_cast<mz_uint>(idx), out.data(), out.size());
}

std::vector<unsigned char> base64_decode(std::string_view in)
{
    static constexpr int kTable[256] = {
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,62,-1,-1,-1,63,
        52,53,54,55,56,57,58,59,60,61,-1,-1,-1,-1,-1,-1,
        -1, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9,10,11,12,13,14,
        15,16,17,18,19,20,21,22,23,24,25,-1,-1,-1,-1,-1,
        -1,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,
        41,42,43,44,45,46,47,48,49,50,51,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,
        -1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1,-1
    };

    std::vector<unsigned char> out;
    out.reserve((in.size() * 3) / 4);
    int val  = 0;
    int valb = -8;
    for (unsigned char c : in) {
        int d = kTable[c];
        if (d == -1) {
            if (c == '=') {
                break;
            }
            continue;
        }
        val = (val << 6) + d;
        valb += 6;
        if (valb >= 0) {
            out.push_back(static_cast<unsigned char>((val >> valb) & 0xFF));
            valb -= 8;
        }
    }
    return out;
}

std::unordered_map<int, std::string> compute_3mf_object_mesh_hashes(const std::string& xml_data)
{
    std::unordered_map<int, std::string> hashes;
    pugi::xml_document doc;
    if (!doc.load_buffer(xml_data.data(), xml_data.size())) {
        return hashes;
    }

    pugi::xml_node model_node     = doc.child("model");
    pugi::xml_node resources_node = model_node.child("resources");
    if (!resources_node) {
        return hashes;
    }

    for (pugi::xml_node obj : resources_node.children("object")) {
        int obj_id = obj.attribute("id").as_int(-1);
        if (obj_id < 0) {
            continue;
        }
        pugi::xml_node mesh_node = obj.child("mesh");
        if (!mesh_node) {
            continue;
        }

        std::vector<std::array<float, 3>> verts;
        for (pugi::xml_node v : mesh_node.child("vertices").children("vertex")) {
            verts.push_back({
                v.attribute("x").as_float(),
                v.attribute("y").as_float(),
                v.attribute("z").as_float(),
            });
        }

        std::vector<RawTriangle> tris;
        for (pugi::xml_node t : mesh_node.child("triangles").children("triangle")) {
            std::size_t i1 = static_cast<std::size_t>(t.attribute("v1").as_uint(0));
            std::size_t i2 = static_cast<std::size_t>(t.attribute("v2").as_uint(0));
            std::size_t i3 = static_cast<std::size_t>(t.attribute("v3").as_uint(0));
            if (i1 < verts.size() && i2 < verts.size() && i3 < verts.size()) {
                tris.push_back(RawTriangle{verts[i1], verts[i2], verts[i3]});
            }
        }

        MeshSummary summary = summarize_triangles(tris);
        if (summary.valid) {
            hashes[obj_id] = summary.canonical_mesh_hash;
        }
    }
    return hashes;
}

std::string cache_thumbnail_bytes(
    const fs::path& cache_dir,
    const std::string& file_sha256,
    const std::string& ext,
    const void* data,
    std::size_t size
)
{
    if (cache_dir.empty() || file_sha256.empty() || !data || size == 0) {
        return {};
    }
    std::error_code ec;
    fs::create_directories(cache_dir, ec);
    fs::path out_path = cache_dir / (file_sha256 + ext);
    if (!fs::exists(out_path, ec)) {
        std::ofstream ofs(out_path, std::ios::binary);
        if (!ofs.is_open()) {
            return {};
        }
        ofs.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
        if (!ofs.good()) {
            return {};
        }
    }
    return out_path.string();
}

void apply_kv_to_slice(const std::string& key, const std::string& val, InspectedSlice& out)
{
    if (key == "estimated printing time (normal mode)" || key == "estimated printing time") {
        if (out.print_time_str.empty()) {
            out.print_time_str = val;
            out.print_time_sec = parse_print_time_seconds(val);
        }
    } else if (key == "filament_type") {
        if (out.material.empty()) {
            out.material = val;
        }
    } else if (key == "total filament used [g]" || key == "filament used [g]") {
        if (out.filament_grams <= 0.0) {
            try {
                // Handle multi-extruder comma/semicolon lists by summing
                double total = 0.0;
                std::string cur;
                for (char c : val) {
                    if (c == ',' || c == ';') {
                        if (!cur.empty()) {
                            total += std::stod(trim(cur));
                            cur.clear();
                        }
                    } else {
                        cur.push_back(c);
                    }
                }
                if (!cur.empty()) {
                    total += std::stod(trim(cur));
                }
                out.filament_grams = total;
            } catch (...) {
            }
        }
    } else if (key == "layer_height") {
        if (out.layer_height <= 0.0) {
            try {
                out.layer_height = std::stod(val);
            } catch (...) {
            }
        }
    } else if (key == "printer_model" || key == "printer_settings_id") {
        if (out.printer_model.empty()) {
            out.printer_model = val;
        }
    } else if (key == kBGCodeLineageKey) {
        if (!out.lineage.has_value()) {
            out.lineage = deserialize_slice_lineage(val);
        }
    }
}

} // namespace

std::int64_t parse_print_time_seconds(const std::string& time_str)
{
    std::int64_t total = 0;
    std::regex re(R"((\d+)\s*([dhms]))");
    auto begin = std::sregex_iterator(time_str.begin(), time_str.end(), re);
    auto end   = std::sregex_iterator();
    for (auto it = begin; it != end; ++it) {
        std::int64_t val = std::stoll((*it)[1].str());
        char unit        = (*it)[2].str()[0];
        switch (unit) {
        case 'd': total += val * 86400; break;
        case 'h': total += val * 3600; break;
        case 'm': total += val * 60; break;
        case 's': total += val; break;
        default: break;
        }
    }
    return total;
}

std::string serialize_project_lineage(const RiceProjectLineage& lineage)
{
    json j;
    j["schema_version"] = lineage.schema_version;
    j["project_uuid"]   = lineage.project_uuid;
    json models         = json::array();
    for (const auto& m : lineage.models) {
        models.push_back({
            {"object_id", m.object_id},
            {"volume_id", m.volume_id},
            {"source_rel_path", m.source_rel_path},
            {"original_filepath", m.original_filepath},
            {"imported_file_sha256", m.imported_file_sha256},
            {"imported_mesh_hash", m.imported_mesh_hash},
            {"imported_version", m.imported_version},
        });
    }
    j["models"] = std::move(models);
    return j.dump(2);
}

std::optional<RiceProjectLineage> deserialize_project_lineage(const std::string& json_str)
{
    try {
        json j = json::parse(json_str);
        RiceProjectLineage out;
        out.schema_version = j.value("schema_version", 1);
        out.project_uuid   = j.value("project_uuid", "");
        if (j.contains("models") && j["models"].is_array()) {
            for (const auto& item : j["models"]) {
                LinkedModelRef ref;
                ref.object_id            = item.value("object_id", 0);
                ref.volume_id            = item.value("volume_id", 0);
                ref.source_rel_path      = item.value("source_rel_path", "");
                ref.original_filepath    = item.value("original_filepath", "");
                ref.imported_file_sha256 = item.value("imported_file_sha256", "");
                ref.imported_mesh_hash   = item.value("imported_mesh_hash", "");
                ref.imported_version     = item.value("imported_version", 0);
                out.models.push_back(std::move(ref));
            }
        }
        return out;
    } catch (...) {
        return std::nullopt;
    }
}

std::string serialize_slice_lineage(const SliceLineage& lineage)
{
    json j;
    j["schema_version"]     = lineage.schema_version;
    j["project_uuid"]       = lineage.project_uuid;
    j["project_rel_path"]   = lineage.project_rel_path;
    j["model_rel_paths"]    = lineage.model_rel_paths;
    j["model_file_sha256s"] = lineage.model_file_sha256s;
    return j.dump();
}

std::optional<SliceLineage> deserialize_slice_lineage(const std::string& json_str)
{
    try {
        json j = json::parse(json_str);
        SliceLineage out;
        out.schema_version   = j.value("schema_version", 1);
        out.project_uuid     = j.value("project_uuid", "");
        out.project_rel_path = j.value("project_rel_path", "");
        if (j.contains("model_rel_paths") && j["model_rel_paths"].is_array()) {
            out.model_rel_paths = j["model_rel_paths"].get<std::vector<std::string>>();
        }
        if (j.contains("model_file_sha256s") && j["model_file_sha256s"].is_array()) {
            out.model_file_sha256s = j["model_file_sha256s"].get<std::vector<std::string>>();
        }
        return out;
    } catch (...) {
        return std::nullopt;
    }
}

InspectedProject inspect_3mf(
    const fs::path& path,
    const fs::path& thumbnail_cache_dir,
    const std::string& file_sha256,
    bool compute_embedded_mesh_hashes
)
{
    InspectedProject result;
    ZipArchive archive = ZipArchive::open(path.string(), ZipArchive::Mode::Read);
    if (!archive.is_open()) {
        return result;
    }

    result.valid = true;

    // 1. Extract embedded thumbnail if present
    std::string thumb_bytes;
    if (read_zip_entry_string(archive, kThumbnailEntry, thumb_bytes) && !thumb_bytes.empty()) {
        result.thumbnail_path = cache_thumbnail_bytes(
            thumbnail_cache_dir, file_sha256, ".png", thumb_bytes.data(), thumb_bytes.size()
        );
    }

    // 2. Compute canonical mesh hashes for embedded objects (used for fallback & mismatch checks)
    std::unordered_map<int, std::string> mesh_hashes;
    if (compute_embedded_mesh_hashes) {
        std::string model_xml;
        if (read_zip_entry_string(archive, kModel3mfEntry, model_xml)) {
            mesh_hashes = compute_3mf_object_mesh_hashes(model_xml);
        }
    }

    // 3. Parse PrusaSlicer 3.0 JSON metadata (project UUID, beds, printer, source filepaths)
    std::string ps3_json_str;
    if (read_zip_entry_string(archive, kPrusa3ProjectEntry, ps3_json_str)) {
        try {
            json ps3 = json::parse(ps3_json_str);
            if (ps3.contains("project") && ps3["project"].is_object()) {
                result.project_uuid = ps3["project"].value("id", "");
            }
            if (ps3.contains("config_containers") && ps3["config_containers"].is_array()) {
                int beds = 0;
                for (const auto& cc : ps3["config_containers"]) {
                    if (cc.contains("beds") && cc["beds"].is_array()) {
                        beds += static_cast<int>(cc["beds"].size());
                    }
                    if (result.printer_name.empty() && cc.contains("preset") && cc["preset"].is_object()) {
                        const auto& pr = cc["preset"];
                        if (pr.contains("printer") && pr["printer"].is_string()) {
                            result.printer_name = pr["printer"].get<std::string>();
                        } else if (pr.contains("printer_preset") && pr["printer_preset"].is_string()) {
                            result.printer_name = pr["printer_preset"].get<std::string>();
                        }
                    }
                }
                if (beds > 0) {
                    result.bed_count = beds;
                }
            }
            if (ps3.contains("objects") && ps3["objects"].is_array()) {
                for (const auto& obj : ps3["objects"]) {
                    int obj_id = obj.value("id", 0);
                    if (!obj.contains("volumes") || !obj["volumes"].is_array()) {
                        continue;
                    }
                    for (const auto& vol : obj["volumes"]) {
                        LinkedModelRef ref;
                        ref.object_id = obj_id;
                        ref.volume_id = vol.value("id", 0);
                        if (vol.contains("source") && vol["source"].is_object()) {
                            ref.original_filepath = vol["source"].value("filepath", "");
                        }
                        if (auto it = mesh_hashes.find(ref.volume_id); it != mesh_hashes.end()) {
                            ref.imported_mesh_hash = it->second;
                        } else if (auto it2 = mesh_hashes.find(obj_id); it2 != mesh_hashes.end()) {
                            ref.imported_mesh_hash = it2->second;
                        }
                        if (!ref.original_filepath.empty() || !ref.imported_mesh_hash.empty()) {
                            result.models.push_back(std::move(ref));
                        }
                    }
                }
            }
        } catch (...) {
        }
    } else {
        // 4. Legacy PrusaSlicer 2.x Metadata/Slic3r_PE_model.config fallback
        std::string legacy_xml;
        if (read_zip_entry_string(archive, kLegacyModelConfig, legacy_xml)) {
            pugi::xml_document doc;
            if (doc.load_buffer(legacy_xml.data(), legacy_xml.size())) {
                for (pugi::xml_node obj : doc.child("config").children("object")) {
                    int obj_id = obj.attribute("id").as_int(0);
                    int vol_idx = 0;
                    for (pugi::xml_node vol : obj.children("volume")) {
                        LinkedModelRef ref;
                        ref.object_id = obj_id;
                        ref.volume_id = vol_idx++;
                        for (pugi::xml_node meta : vol.children("metadata")) {
                            if (std::string_view(meta.attribute("key").value()) == "source_file") {
                                ref.original_filepath = meta.attribute("value").value();
                            }
                        }
                        if (auto it = mesh_hashes.find(obj_id); it != mesh_hashes.end()) {
                            ref.imported_mesh_hash = it->second;
                        }
                        if (!ref.original_filepath.empty() || !ref.imported_mesh_hash.empty()) {
                            result.models.push_back(std::move(ref));
                        }
                    }
                }
            }
        }
    }

    // 5. Override/enrich with explicit Metadata/rice_slicer.json if present
    std::string rice_json_str;
    if (read_zip_entry_string(archive, kRiceLineageEntry, rice_json_str)) {
        if (auto lineage = deserialize_project_lineage(rice_json_str)) {
            result.has_rice_lineage = true;
            if (!lineage->project_uuid.empty()) {
                result.project_uuid = lineage->project_uuid;
            }
            if (!lineage->models.empty()) {
                result.models = std::move(lineage->models);
                for (auto& ref : result.models) {
                    if (ref.imported_mesh_hash.empty()) {
                        if (auto it = mesh_hashes.find(ref.volume_id); it != mesh_hashes.end()) {
                            ref.imported_mesh_hash = it->second;
                        } else if (auto it2 = mesh_hashes.find(ref.object_id); it2 != mesh_hashes.end()) {
                            ref.imported_mesh_hash = it2->second;
                        }
                    }
                }
            }
        }
    }

    // If no metadata entries listed objects, still expose raw mesh hashes for geometry matching
    if (result.models.empty() && !mesh_hashes.empty()) {
        for (const auto& [obj_id, hash] : mesh_hashes) {
            LinkedModelRef ref;
            ref.object_id          = obj_id;
            ref.imported_mesh_hash = hash;
            result.models.push_back(std::move(ref));
        }
    }

    return result;
}

bool write_rice_lineage_to_3mf(const fs::path& path, const RiceProjectLineage& lineage)
{
    ZipArchive reader = ZipArchive::open(path.string(), ZipArchive::Mode::Read);
    if (!reader.is_open()) {
        return false;
    }

    fs::path tmp_path = path;
    tmp_path += ".rice_tmp";

    {
        ZipArchive writer = ZipArchive::open(tmp_path.string(), ZipArchive::Mode::Write);
        if (!writer.is_open()) {
            return false;
        }

        const int count = reader.get_num_files();
        for (int i = 0; i < count; ++i) {
            std::string entry_name;
            if (!reader.get_filename(i, entry_name)) {
                return false;
            }
            if (entry_name == kRiceLineageEntry) {
                continue;
            }
            mz_zip_archive_file_stat st{};
            if (!reader.stat_file(i, st)) {
                return false;
            }
            std::string content;
            content.resize(static_cast<std::size_t>(st.m_uncomp_size));
            if (st.m_uncomp_size > 0 &&
                !reader.extract_entry_to(static_cast<mz_uint>(i), content.data(), content.size()))
            {
                return false;
            }
            if (!writer.add_entry(entry_name, content.data(), content.size())) {
                return false;
            }
        }

        const std::string rice_payload = serialize_project_lineage(lineage);
        if (!writer.add_entry(kRiceLineageEntry, rice_payload.data(), rice_payload.size())) {
            return false;
        }
        if (!writer.close()) {
            return false;
        }
    }

    reader.close();
    std::error_code ec;
    fs::rename(tmp_path, path, ec);
    if (ec) {
        fs::remove(tmp_path, ec);
        return false;
    }
    return true;
}

InspectedSlice inspect_slice(
    const fs::path& path,
    const fs::path& thumbnail_cache_dir,
    const std::string& file_sha256
)
{
    InspectedSlice result;

    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) {
        return result;
    }

    std::vector<std::byte> cs_buf(65536);
    const bool is_bgcode =
        bgcode::core::is_valid_binary_gcode(*fp, false, cs_buf.data(), cs_buf.size()) ==
        bgcode::core::EResult::Success;

    if (is_bgcode) {
        result.format = "bgcode";
        std::fseek(fp, 0, SEEK_SET);
        bgcode::core::FileHeader file_header;
        if (bgcode::core::read_header(*fp, file_header, nullptr) == bgcode::core::EResult::Success) {
            result.valid = true;
            std::vector<std::byte> best_thumb;
            std::string best_thumb_ext = ".png";
            uint32_t best_thumb_pixels = 0;

            bgcode::core::BlockHeader bh;
            while (bgcode::core::read_next_block_header(*fp, file_header, bh, nullptr, 0) ==
                   bgcode::core::EResult::Success)
            {
                auto advance_to_next_block = [&]() -> bool {
                    std::fseek(fp, bh.get_position(), SEEK_SET);
                    return bgcode::core::skip_block(*fp, file_header, bh) ==
                           bgcode::core::EResult::Success;
                };

                const auto btype = static_cast<bgcode::core::EBlockType>(bh.type);
                if (btype == bgcode::core::EBlockType::FileMetadata) {
                    bgcode::binarize::FileMetadataBlock blk;
                    if (blk.read_data(*fp, file_header, bh) == bgcode::core::EResult::Success) {
                        for (const auto& [k, v] : blk.raw_data) {
                            apply_kv_to_slice(k, v, result);
                        }
                    }
                } else if (btype == bgcode::core::EBlockType::PrinterMetadata) {
                    bgcode::binarize::PrinterMetadataBlock blk;
                    if (blk.read_data(*fp, file_header, bh) == bgcode::core::EResult::Success) {
                        for (const auto& [k, v] : blk.raw_data) {
                            apply_kv_to_slice(k, v, result);
                        }
                    }
                } else if (btype == bgcode::core::EBlockType::PrintMetadata) {
                    bgcode::binarize::PrintMetadataBlock blk;
                    if (blk.read_data(*fp, file_header, bh) == bgcode::core::EResult::Success) {
                        for (const auto& [k, v] : blk.raw_data) {
                            apply_kv_to_slice(k, v, result);
                        }
                    }
                } else if (btype == bgcode::core::EBlockType::SlicerMetadata) {
                    auto peek = bgcode::binarize::peek_slicer_metadata_block(*fp, bh);
                    if (peek == bgcode::binarize::EPeekSlicerMetadataResult::SlicerMetadataFound) {
                        bgcode::binarize::SlicerMetadataBlock blk;
                        if (blk.read_data(*fp, file_header, bh) == bgcode::core::EResult::Success) {
                            for (const auto& [k, v] : blk.raw_data) {
                                apply_kv_to_slice(k, v, result);
                            }
                        }
                    } else if (peek == bgcode::binarize::EPeekSlicerMetadataResult::Slicer3MetadataFound) {
                        bgcode::binarize::Slicer3MetadataBlock blk;
                        if (blk.read_data(*fp, file_header, bh) == bgcode::core::EResult::Success) {
                            try {
                                json j = json::parse(blk.json());
                                if (j.contains("layer_height") && j["layer_height"].is_number()) {
                                    result.layer_height = j["layer_height"].get<double>();
                                }
                                if (j.contains("printer_model") && j["printer_model"].is_string()) {
                                    result.printer_model = j["printer_model"].get<std::string>();
                                }
                                if (j.contains("filament_type") && j["filament_type"].is_string()) {
                                    result.material = j["filament_type"].get<std::string>();
                                }
                            } catch (...) {
                            }
                        }
                    }
                } else if (btype == bgcode::core::EBlockType::Thumbnail) {
                    bgcode::binarize::ThumbnailBlock blk;
                    if (blk.read_data(*fp, file_header, bh) == bgcode::core::EResult::Success) {
                        const auto fmt = static_cast<bgcode::core::EThumbnailFormat>(blk.params.format);
                        const uint32_t px =
                            static_cast<uint32_t>(blk.params.width) * blk.params.height;
                        if ((fmt == bgcode::core::EThumbnailFormat::PNG ||
                             fmt == bgcode::core::EThumbnailFormat::JPG) &&
                            px >= best_thumb_pixels && !blk.data.empty())
                        {
                            best_thumb_pixels = px;
                            best_thumb        = std::move(blk.data);
                            best_thumb_ext =
                                (fmt == bgcode::core::EThumbnailFormat::JPG) ? ".jpg" : ".png";
                        }
                    }
                }

                if (!advance_to_next_block()) {
                    break;
                }
            }

            if (!best_thumb.empty()) {
                result.thumbnail_path = cache_thumbnail_bytes(
                    thumbnail_cache_dir,
                    file_sha256,
                    best_thumb_ext,
                    best_thumb.data(),
                    best_thumb.size()
                );
            }
        }
        std::fclose(fp);
        return result;
    }

    std::fclose(fp);

    // Plain ASCII .gcode inspection (scan header + tail comments efficiently)
    result.format = "gcode";
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        return result;
    }
    result.valid = true;

    auto parse_comment_line = [&](const std::string& line) {
        if (line.empty() || line[0] != ';') {
            return;
        }
        if (line.rfind(kGCodeLineagePrefix, 0) == 0) {
            result.lineage = deserialize_slice_lineage(line.substr(std::strlen(kGCodeLineagePrefix)));
            return;
        }
        const auto eq = line.find('=');
        if (eq == std::string::npos) {
            return;
        }
        std::string key = trim(std::string_view(line).substr(1, eq - 1));
        std::string val = trim(std::string_view(line).substr(eq + 1));
        apply_kv_to_slice(key, val, result);
    };

    // Read first 4000 lines for header metadata + embedded thumbnails
    std::string line;
    bool in_thumb = false;
    std::string cur_thumb_b64;
    std::string best_thumb_b64;
    int line_count = 0;
    while (line_count < 4000 && std::getline(ifs, line)) {
        ++line_count;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.rfind("; thumbnail begin ", 0) == 0) {
            in_thumb = true;
            cur_thumb_b64.clear();
            continue;
        }
        if (in_thumb) {
            if (line.rfind("; thumbnail end", 0) == 0) {
                in_thumb = false;
                if (cur_thumb_b64.size() > best_thumb_b64.size()) {
                    best_thumb_b64 = std::move(cur_thumb_b64);
                }
                cur_thumb_b64.clear();
            } else if (!line.empty() && line[0] == ';') {
                cur_thumb_b64 += trim(std::string_view(line).substr(1));
            }
            continue;
        }
        parse_comment_line(line);
    }

    // Read last 256 KB for PrusaSlicer footer config & rice_slicer_lineage
    ifs.clear();
    ifs.seekg(0, std::ios::end);
    const std::streamoff total_size = ifs.tellg();
    const std::streamoff tail_start = std::max<std::streamoff>(0, total_size - 262144);
    ifs.seekg(tail_start, std::ios::beg);
    if (tail_start > 0) {
        std::getline(ifs, line); // discard partial line
    }
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        parse_comment_line(line);
    }

    if (!best_thumb_b64.empty()) {
        auto png_bytes = base64_decode(best_thumb_b64);
        if (!png_bytes.empty()) {
            result.thumbnail_path = cache_thumbnail_bytes(
                thumbnail_cache_dir, file_sha256, ".png", png_bytes.data(), png_bytes.size()
            );
        }
    }

    return result;
}

bool embed_lineage_in_slice(const fs::path& path, const SliceLineage& lineage)
{
    FILE* fp = std::fopen(path.c_str(), "rb");
    if (!fp) {
        return false;
    }

    std::vector<std::byte> cs_buf(65536);
    const bool is_bgcode =
        bgcode::core::is_valid_binary_gcode(*fp, false, cs_buf.data(), cs_buf.size()) ==
        bgcode::core::EResult::Success;

    if (!is_bgcode) {
        std::fclose(fp);
        std::ofstream ofs(path, std::ios::app | std::ios::binary);
        if (!ofs.is_open()) {
            return false;
        }
        ofs << "\n" << kGCodeLineagePrefix << serialize_slice_lineage(lineage) << "\n";
        return ofs.good();
    }

    // Binary G-code: rewrite FileMetadata block cleanly and copy remaining blocks verbatim
    std::fseek(fp, 0, SEEK_SET);
    bgcode::core::FileHeader file_header;
    if (bgcode::core::read_header(*fp, file_header, nullptr) != bgcode::core::EResult::Success) {
        std::fclose(fp);
        return false;
    }

    bgcode::binarize::FileMetadataBlock file_meta;
    file_meta.encoding_type =
        static_cast<uint16_t>(bgcode::core::EMetadataEncodingType::INI);
    bgcode::core::ECompressionType meta_comp = bgcode::core::ECompressionType::None;

    long rest_offset = std::ftell(fp);
    bgcode::core::BlockHeader first_bh;
    if (bgcode::core::read_next_block_header(*fp, file_header, first_bh, nullptr, 0) ==
        bgcode::core::EResult::Success)
    {
        if (static_cast<bgcode::core::EBlockType>(first_bh.type) ==
            bgcode::core::EBlockType::FileMetadata)
        {
            meta_comp = static_cast<bgcode::core::ECompressionType>(first_bh.compression);
            if (file_meta.read_data(*fp, file_header, first_bh) != bgcode::core::EResult::Success) {
                std::fclose(fp);
                return false;
            }
            // Advance cleanly to the exact next block header
            std::fseek(fp, first_bh.get_position(), SEEK_SET);
            if (bgcode::core::skip_block(*fp, file_header, first_bh) !=
                bgcode::core::EResult::Success)
            {
                std::fclose(fp);
                return false;
            }
            rest_offset = std::ftell(fp);
        }
    }

    // Update or append rice_slicer_lineage key
    const std::string payload = serialize_slice_lineage(lineage);
    bool replaced = false;
    for (auto& [k, v] : file_meta.raw_data) {
        if (k == kBGCodeLineageKey) {
            v        = payload;
            replaced = true;
            break;
        }
    }
    if (!replaced) {
        file_meta.raw_data.emplace_back(kBGCodeLineageKey, payload);
    }

    fs::path tmp_path = path;
    tmp_path += ".rice_tmp";
    FILE* out_fp = std::fopen(tmp_path.c_str(), "wb");
    if (!out_fp) {
        std::fclose(fp);
        return false;
    }

    bool ok = (file_header.write(*out_fp) == bgcode::core::EResult::Success) &&
              (file_meta.write(
                   *out_fp,
                   meta_comp,
                   static_cast<bgcode::core::EChecksumType>(file_header.checksum_type)
               ) == bgcode::core::EResult::Success);

    if (ok) {
        std::fseek(fp, rest_offset, SEEK_SET);
        std::array<char, 65536> copy_buf{};
        while (true) {
            std::size_t n = std::fread(copy_buf.data(), 1, copy_buf.size(), fp);
            if (n > 0) {
                if (std::fwrite(copy_buf.data(), 1, n, out_fp) != n) {
                    ok = false;
                    break;
                }
            }
            if (n < copy_buf.size()) {
                if (std::ferror(fp)) {
                    ok = false;
                }
                break;
            }
        }
    }

    std::fclose(out_fp);
    std::fclose(fp);

    if (!ok) {
        std::error_code ec;
        fs::remove(tmp_path, ec);
        return false;
    }

    std::error_code ec;
    fs::rename(tmp_path, path, ec);
    if (ec) {
        fs::remove(tmp_path, ec);
        return false;
    }
    return true;
}

} // namespace Slic3r::Rice
