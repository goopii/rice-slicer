#include "Slic3r/App/Rice/RiceWorkspaceSidebar.hpp"

#include "Slic3r/App/AppConfig.hpp"
#include "Slic3r/App/AppServices.hpp"
#include "Slic3r/App/IDialogManager.hpp"
#include "Slic3r/App/Navigator.hpp"
#include "Slic3r/App/Platform/IFileExplorerHandler.hpp"
#include "Slic3r/App/ProjectSaver.hpp"
#include "Slic3r/App/Render/ImguiRender.hpp"
#include "Slic3r/Biz/ProjectInteractor.hpp"
#include "Slic3r/Biz/VolumeReloadLogic.hpp"
#include "Slic3r/Domain/Model.hpp"
#include "Slic3r/Domain/ModelObject.hpp"
#include "Slic3r/Domain/ModelVolume.hpp"
#include "Slic3r/Domain/Project.hpp"
#include "Slic3r/Log.hpp"

#include <boost/filesystem/path.hpp>
#include <fmt/format.h>
#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <set>

namespace Slic3r::App::Rice {

namespace fs = std::filesystem;
using Slic3r::Rice::AssetKind;

namespace {

std::string to_lower_copy(std::string_view sv)
{
    std::string out(sv);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

std::string format_bytes(std::uint64_t bytes)
{
    if (bytes < 1024) {
        return fmt::format("{} B", bytes);
    }
    if (bytes < 1024ULL * 1024ULL) {
        return fmt::format("{:.1f} KB", static_cast<double>(bytes) / 1024.0);
    }
    return fmt::format("{:.2f} MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
}

std::string format_count(std::uint64_t n)
{
    if (n >= 1000000) {
        return fmt::format("{:.2f}M", static_cast<double>(n) / 1e6);
    }
    if (n >= 1000) {
        return fmt::format("{:.1f}k", static_cast<double>(n) / 1e3);
    }
    return std::to_string(n);
}

std::string truncate_label(const std::string& s, std::size_t max_chars)
{
    if (s.size() <= max_chars) {
        return s;
    }
    return s.substr(0, max_chars - 3) + "...";
}

/// Extract subdir relative to category prefix ("models/", "projects/", "sliced/").
std::string category_prefix(AssetKind kind)
{
    switch (kind) {
    case AssetKind::Model:   return "models/";
    case AssetKind::Project: return "projects/";
    case AssetKind::Slice:   return "sliced/";
    default:                 return "";
    }
}

std::string strip_category_prefix(const std::string& rel_path, AssetKind kind)
{
    const std::string pfx = category_prefix(kind);
    if (rel_path.rfind(pfx, 0) == 0) {
        return rel_path.substr(pfx.size());
    }
    return rel_path;
}

} // namespace

RiceWorkspaceSidebar::RiceWorkspaceSidebar(
    Biz::ProjectInteractor& project_interactor,
    Navigator& navigator,
    ProjectSaver& project_saver
) :
    Yoga::Window("RiceWorkspaceSidebar"),
    m_project_interactor(project_interactor),
    m_navigator(navigator),
    m_project_saver(project_saver)
{
    set_object_name("RiceWorkspaceSidebar");
    set_padding(6.f);
    set_rounding(6.f);
    set_flex_grow(1.f);

    auto& ws = AppServices::instance().rice_workspace();
    const std::string init_dir = ws.is_configured()
        ? ws.config().root_dir().string()
        : WorkspaceService::suggested_default_workspace_dir();
    std::strncpy(m_path_input_buf, init_dir.c_str(), sizeof(m_path_input_buf) - 1);
    std::strncpy(m_search_buf, ws.ui_state().search_filter.c_str(), sizeof(m_search_buf) - 1);
}

RiceWorkspaceSidebar::~RiceWorkspaceSidebar()
{
    m_tex_cache.clear();
    AppServices::instance().rice_workspace().set_last_sidebar_rect({});
}

void RiceWorkspaceSidebar::sync_cache_if_needed()
{
    auto& ws = AppServices::instance().rice_workspace();
    if (!ws.is_configured()) {
        m_models.clear();
        m_projects.clear();
        m_slices.clear();
        return;
    }

    const std::uint64_t rev = ws.revision();
    if (rev == m_cached_revision && (!m_models.empty() || !m_projects.empty() || !m_slices.empty())) {
        return;
    }
    m_cached_revision = rev;
    m_models          = ws.index().list_models(false);
    m_projects        = ws.index().list_projects(false);
    m_slices          = ws.index().list_slices(false);
    refresh_highlights();
}

void RiceWorkspaceSidebar::refresh_highlights()
{
    m_highlight_models.clear();
    m_highlight_projects.clear();
    m_highlight_slices.clear();
    m_outdated_highlight_models.clear();
    m_outdated_highlight_projects.clear();

    auto& ws    = AppServices::instance().rice_workspace();
    auto& state = ws.ui_state();
    if (!ws.is_configured() || state.selected_id == 0) {
        return;
    }

    Slic3r::Rice::RelatedAssets rel;
    switch (state.selected_kind) {
    case AssetKind::Project:
        rel = ws.index().get_related_for_project(state.selected_id);
        break;
    case AssetKind::Model:
        rel = ws.index().get_related_for_model(state.selected_id);
        break;
    case AssetKind::Slice:
        rel = ws.index().get_related_for_slice(state.selected_id);
        break;
    default:
        break;
    }

    for (auto id : rel.model_ids) {
        m_highlight_models.insert(id);
    }
    for (auto id : rel.project_ids) {
        m_highlight_projects.insert(id);
    }
    for (auto id : rel.slice_ids) {
        m_highlight_slices.insert(id);
    }
    for (auto id : rel.outdated_model_ids) {
        m_outdated_highlight_models.insert(id);
    }
    for (auto id : rel.outdated_project_ids) {
        m_outdated_highlight_projects.insert(id);
    }
}

Render::TexturePtr RiceWorkspaceSidebar::get_thumbnail_texture(const std::string& path)
{
    if (path.empty()) {
        return nullptr;
    }
    auto* ir = imgui_render();
    if (!ir) {
        return nullptr;
    }
    if (auto it = m_tex_cache.find(path); it != m_tex_cache.end()) {
        if (it->second) {
            ir->use_texture(it->second);
        }
        return it->second;
    }
    std::error_code ec;
    if (!fs::exists(path, ec)) {
        return nullptr;
    }
    auto tex = ir->image_texture(path, 256);
    if (tex) {
        ir->use_texture(tex);
        if (m_tex_cache.size() > 256) {
            m_tex_cache.clear();
        }
        m_tex_cache[path] = tex;
    }
    return tex;
}

void RiceWorkspaceSidebar::render_body(const Yoga::Vec2f& pos, const Yoga::Vec2f& size)
{
    auto& ws = AppServices::instance().rice_workspace();
    ws.set_last_sidebar_rect(SidebarRect{pos.x(), pos.y(), size.x(), size.y(), true});

    sync_cache_if_needed();

    const float inner_w = std::max(80.f, size.x() - 12.f);
    const float inner_h = std::max(120.f, size.y() - 12.f);

    ImGui::SetCursorScreenPos(ImVec2(pos.x() + 6.f, pos.y() + 6.f));
    ImGui::BeginGroup();

    if (!ws.is_configured() || m_show_path_editor) {
        render_onboarding(inner_w);
    } else {
        render_header(inner_w);
        render_category_tabs(inner_w);
        render_search_and_breadcrumbs(inner_w);

        auto& state = ws.ui_state();
        const float used_y     = ImGui::GetCursorScreenPos().y - (pos.y() + 6.f);
        const float remaining  = std::max(120.f, inner_h - used_y);
        const float splitter_h = 8.f;
        const float min_list   = 110.f;
        const float min_prev   = 130.f;

        state.preview_height = std::clamp(
            state.preview_height, min_prev, std::max(min_prev, remaining - min_list - splitter_h)
        );
        const float list_h = std::max(min_list, remaining - state.preview_height - splitter_h);

        render_browser_list(inner_w, list_h);

        // Resizable horizontal splitter between File Explorer and Preview Inspector
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.28f, 0.30f, 0.35f, 0.7f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.95f, 0.48f, 0.19f, 0.85f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.95f, 0.48f, 0.19f, 1.0f));
        ImGui::Button("##RicePreviewSplitter", ImVec2(inner_w, 5.f));
        ImGui::PopStyleColor(3);
        if (ImGui::IsItemHovered() || ImGui::IsItemActive()) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
        }
        if (ImGui::IsItemActive()) {
            state.preview_height = std::clamp(
                state.preview_height - ImGui::GetIO().MouseDelta.y,
                min_prev,
                std::max(min_prev, remaining - min_list - splitter_h)
            );
            try {
                AppServices::instance().app_config().set<double>(
                    "rice_preview_panel_height", static_cast<double>(state.preview_height)
                );
            } catch (...) {
            }
        }

        render_preview_panel(inner_w, state.preview_height);
    }

    ImGui::EndGroup();

    if (m_dragging) {
        handle_active_drag(pos, size);
    }
}

void RiceWorkspaceSidebar::render_onboarding(float width)
{
    auto& ws = AppServices::instance().rice_workspace();

    ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + width);
    ImGui::TextColored(ImVec4(0.95f, 0.55f, 0.24f, 1.0f), "RICE WORKSPACE");
    ImGui::Spacing();
    ImGui::TextUnformatted(
        "Point RiceSlicer at your 3D printing home directory.\n"
        "It will organize files into ./models, ./projects, and ./sliced while tracking links & model versions."
    );
    ImGui::Spacing();

    const std::string suggested = WorkspaceService::suggested_default_workspace_dir();
    if (!suggested.empty() && !ws.is_configured()) {
        if (ImGui::Button(("Use " + suggested).c_str(), ImVec2(width, 30.f))) {
            std::string err;
            if (ws.set_workspace_root(fs::path(suggested), &err)) {
                std::strncpy(m_path_input_buf, suggested.c_str(), sizeof(m_path_input_buf) - 1);
                m_show_path_editor = false;
                m_cached_revision  = 0;
            } else {
                ws.ui_state().status_banner = err;
            }
        }
        ImGui::Spacing();
    }

    ImGui::TextUnformatted("Workspace directory:");
    ImGui::SetNextItemWidth(width);
    ImGui::InputText("##RiceWsPath", m_path_input_buf, sizeof(m_path_input_buf));
    ImGui::Spacing();

    const float btn_w = m_show_path_editor ? (width - 6.f) * 0.5f : width;
    if (ImGui::Button("Set Workspace", ImVec2(btn_w, 28.f))) {
        std::string err;
        if (ws.set_workspace_root(fs::path(m_path_input_buf), &err)) {
            m_show_path_editor          = false;
            m_cached_revision           = 0;
            ws.ui_state().status_banner = "";
        } else {
            ws.ui_state().status_banner = err;
        }
    }
    if (m_show_path_editor) {
        ImGui::SameLine(0.f, 6.f);
        if (ImGui::Button("Cancel", ImVec2(btn_w, 28.f))) {
            m_show_path_editor = false;
        }
    }

    if (!ws.ui_state().status_banner.empty()) {
        ImGui::Spacing();
        ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s", ws.ui_state().status_banner.c_str());
    }
    ImGui::PopTextWrapPos();
}

void RiceWorkspaceSidebar::render_header(float width)
{
    auto& ws    = AppServices::instance().rice_workspace();
    auto& state = ws.ui_state();

    const std::string ws_name = ws.config().root_dir().filename().string();
    ImGui::TextColored(ImVec4(0.95f, 0.55f, 0.24f, 1.0f), "%s", truncate_label(ws_name, 20).c_str());
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Workspace: %s", ws.config().root_dir().c_str());
    }

    const float buttons_w = 104.f;
    ImGui::SameLine(std::max(100.f, width - buttons_w));

    if (ImGui::SmallButton(state.grid_view ? "List" : "Grid")) {
        state.grid_view = !state.grid_view;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Toggle Grid / List view");
    }

    ImGui::SameLine(0.f, 4.f);
    if (ImGui::SmallButton("Sync")) {
        ws.request_rescan();
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Rescan workspace folders");
    }

    ImGui::SameLine(0.f, 4.f);
    if (ImGui::SmallButton("Dir")) {
        std::strncpy(
            m_path_input_buf, ws.config().root_dir().c_str(), sizeof(m_path_input_buf) - 1
        );
        m_show_path_editor = true;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Change workspace directory");
    }

    ImGui::Separator();
}

void RiceWorkspaceSidebar::render_category_tabs(float width)
{
    auto& state = AppServices::instance().rice_workspace().ui_state();

    int outdated_projects_total = 0;
    for (const auto& p : m_projects) {
        if (p.outdated_model_count > 0) {
            ++outdated_projects_total;
        }
    }

    const float gap   = 4.f;
    const float tab_w = (width - gap * 2.f) / 3.f;

    auto draw_tab = [&](AssetKind kind, const std::string& label, bool has_highlight, bool has_warning) {
        const bool active = (state.active_tab == kind);
        ImVec4 bg         = active ? ImVec4(0.92f, 0.45f, 0.16f, 0.92f)
                                   : (has_warning ? ImVec4(0.55f, 0.36f, 0.10f, 0.85f)
                                                  : (has_highlight ? ImVec4(0.18f, 0.42f, 0.68f, 0.85f)
                                                                   : ImVec4(0.20f, 0.22f, 0.26f, 0.90f)));
        ImGui::PushStyleColor(ImGuiCol_Button, bg);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(bg.x + 0.08f, bg.y + 0.08f, bg.z + 0.08f, 1.f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, bg);
        if (ImGui::Button(label.c_str(), ImVec2(tab_w, 26.f))) {
            if (state.active_tab != kind) {
                state.active_tab     = kind;
                state.current_subdir = "";
            }
        }
        ImGui::PopStyleColor(3);
    };

    const std::string m_lbl = fmt::format("Models ({})", m_models.size());
    const std::string p_lbl = outdated_projects_total > 0
        ? fmt::format("Proj ({}) !", m_projects.size())
        : fmt::format("Projects ({})", m_projects.size());
    const std::string s_lbl = fmt::format("Sliced ({})", m_slices.size());

    draw_tab(
        AssetKind::Model,
        m_lbl,
        !m_highlight_models.empty() && state.selected_kind != AssetKind::Model,
        !m_outdated_highlight_models.empty()
    );
    ImGui::SameLine(0.f, gap);
    draw_tab(
        AssetKind::Project,
        p_lbl,
        !m_highlight_projects.empty() && state.selected_kind != AssetKind::Project,
        outdated_projects_total > 0
    );
    ImGui::SameLine(0.f, gap);
    draw_tab(
        AssetKind::Slice,
        s_lbl,
        !m_highlight_slices.empty() && state.selected_kind != AssetKind::Slice,
        false
    );

    // Compact cross-tab link summary chip when an item is selected
    if (state.selected_id != 0) {
        if (!m_highlight_models.empty() || !m_highlight_projects.empty() || !m_highlight_slices.empty()) {
            ImGui::TextColored(
                ImVec4(0.48f, 0.78f, 1.0f, 1.0f),
                "Linked: %zu model(s), %zu project(s), %zu slice(s)",
                m_highlight_models.size(),
                m_highlight_projects.size(),
                m_highlight_slices.size()
            );
        }
    }
}

void RiceWorkspaceSidebar::render_search_and_breadcrumbs(float width)
{
    auto& state = AppServices::instance().rice_workspace().ui_state();

    ImGui::SetNextItemWidth(width);
    if (ImGui::InputTextWithHint("##RiceSearch", "Filter files...", m_search_buf, sizeof(m_search_buf))) {
        state.search_filter = m_search_buf;
    }

    if (!state.current_subdir.empty()) {
        if (ImGui::SmallButton(".. Up")) {
            auto slash = state.current_subdir.rfind('/');
            if (slash == std::string::npos) {
                state.current_subdir.clear();
            } else {
                state.current_subdir = state.current_subdir.substr(0, slash);
            }
        }
        ImGui::SameLine();
        ImGui::TextDisabled("%s%s", category_prefix(state.active_tab).c_str(), state.current_subdir.c_str());
    }
}

void RiceWorkspaceSidebar::render_browser_list(float width, float height)
{
    auto& ws    = AppServices::instance().rice_workspace();
    auto& state = ws.ui_state();

    ImGui::BeginChild(
        "##RiceFileBrowser",
        ImVec2(width, height),
        ImGuiChildFlags_Borders,
        ImGuiWindowFlags_HorizontalScrollbar
    );

    const std::string query = to_lower_copy(state.search_filter);
    const bool searching    = !query.empty();

    // Collect immediate child folders when not searching
    std::set<std::string> child_folders;
    auto collect_folder_for = [&](const std::string& rel_path, AssetKind kind) -> bool {
        const std::string sub = strip_category_prefix(rel_path, kind);
        if (searching) {
            return to_lower_copy(sub).find(query) != std::string::npos;
        }
        std::string rest = sub;
        if (!state.current_subdir.empty()) {
            const std::string want = state.current_subdir + "/";
            if (rest.rfind(want, 0) != 0) {
                return false;
            }
            rest = rest.substr(want.size());
        }
        const auto slash = rest.find('/');
        if (slash != std::string::npos) {
            child_folders.insert(rest.substr(0, slash));
            return false;
        }
        return true;
    };

    // Build filtered item indices first so folders appear cleanly at top
    std::vector<std::size_t> visible_indices;
    if (state.active_tab == AssetKind::Model) {
        for (std::size_t i = 0; i < m_models.size(); ++i) {
            if (collect_folder_for(m_models[i].rel_path, AssetKind::Model)) {
                visible_indices.push_back(i);
            }
        }
    } else if (state.active_tab == AssetKind::Project) {
        for (std::size_t i = 0; i < m_projects.size(); ++i) {
            if (collect_folder_for(m_projects[i].rel_path, AssetKind::Project)) {
                visible_indices.push_back(i);
            }
        }
    } else if (state.active_tab == AssetKind::Slice) {
        for (std::size_t i = 0; i < m_slices.size(); ++i) {
            if (collect_folder_for(m_slices[i].rel_path, AssetKind::Slice)) {
                visible_indices.push_back(i);
            }
        }
    }

    // Render subfolders
    for (const auto& folder : child_folders) {
        std::string label = "[Dir] " + folder;
        if (ImGui::Selectable(label.c_str(), false)) {
            state.current_subdir =
                state.current_subdir.empty() ? folder : (state.current_subdir + "/" + folder);
        }
    }

    if (visible_indices.empty() && child_folders.empty()) {
        ImGui::Spacing();
        ImGui::TextDisabled(
            searching ? "No matching files." : "Drop files here or into the 3D plate to populate this folder."
        );
    }

    const float avail_w = ImGui::GetContentRegionAvail().x;
    const int cols      = state.grid_view ? std::max(2, static_cast<int>(avail_w / 108.f)) : 1;
    const float card_w  = state.grid_view ? ((avail_w - (cols - 1) * 6.f) / cols) : avail_w;

    auto render_card = [&](AssetKind kind,
                           std::int64_t id,
                           const std::string& name,
                           const std::string& subtitle,
                           const std::string& badge,
                           const std::string& thumb_path,
                           const std::string& abs_path,
                           bool is_linked,
                           bool is_outdated,
                           std::size_t visual_idx,
                           auto&& on_activate)
    {
        if (state.grid_view && (visual_idx % cols) != 0) {
            ImGui::SameLine(0.f, 6.f);
        }

        const bool selected = (state.selected_kind == kind && state.selected_id == id);

        ImGui::PushID(static_cast<int>(id * 7 + static_cast<int>(kind)));

        const float card_h = state.grid_view ? (card_w + 34.f) : 48.f;
        const ImVec2 p0    = ImGui::GetCursorScreenPos();
        const ImVec2 p1    = ImVec2(p0.x + card_w, p0.y + card_h);

        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImU32 bg_col   = selected
              ? IM_COL32(58, 72, 92, 235)
              : (is_outdated ? IM_COL32(78, 52, 20, 220)
                             : (is_linked ? IM_COL32(34, 62, 96, 220) : IM_COL32(34, 37, 44, 210)));
        ImU32 bd_col   = selected
              ? IM_COL32(242, 122, 48, 255)
              : (is_outdated ? IM_COL32(245, 175, 50, 255)
                             : (is_linked ? IM_COL32(82, 168, 255, 255) : IM_COL32(60, 64, 74, 180)));

        dl->AddRectFilled(p0, p1, bg_col, 6.f);
        dl->AddRect(p0, p1, bd_col, 6.f, 0, (selected || is_linked || is_outdated) ? 2.0f : 1.0f);

        ImGui::InvisibleButton("##card", ImVec2(card_w, card_h));
        const bool clicked     = ImGui::IsItemClicked(ImGuiMouseButton_Left);
        const bool dbl_clicked = ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);

        if (clicked) {
            state.selected_kind       = kind;
            state.selected_id         = id;
            state.compare_version_num = 0;
            state.compare_diff_png.clear();
            refresh_highlights();
        }
        if (dbl_clicked) {
            on_activate();
        }
        if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 6.f) && !m_dragging) {
            handle_drag_start(kind, id, name);
        }

        if (ImGui::BeginPopupContextItem("##ctx")) {
            if (ImGui::MenuItem(
                    kind == AssetKind::Model ? "Add to Build Plate"
                    : (kind == AssetKind::Project ? "Open Project" : "Preview Toolpaths")
                ))
            {
                on_activate();
            }
            if (ImGui::MenuItem("Reveal in File Manager")) {
                AppServices::instance().file_explorer_handler().open_folder(
                    boost::filesystem::path(abs_path).parent_path()
                );
            }
            if (ImGui::MenuItem("Copy Full Path")) {
                ImGui::SetClipboardText(abs_path.c_str());
            }
            ImGui::EndPopup();
        }

        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s\n%s\n(Drag to 3D plate or double-click)", name.c_str(), subtitle.c_str());
        }

        // Draw thumbnail + text inside card
        auto tex = get_thumbnail_texture(thumb_path);
        if (state.grid_view) {
            const float thumb_sz = card_w - 10.f;
            const ImVec2 t0(p0.x + 5.f, p0.y + 5.f);
            const ImVec2 t1(t0.x + thumb_sz, t0.y + thumb_sz);
            if (tex) {
                dl->AddImageRounded((ImTextureID)(intptr_t)tex.get(), t0, t1, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 4.f);
            } else {
                dl->AddRectFilled(t0, t1, IM_COL32(24, 27, 33, 255), 4.f);
                const char* tag = (kind == AssetKind::Model) ? "3D" : (kind == AssetKind::Project ? "3MF" : "G");
                dl->AddText(ImVec2(t0.x + thumb_sz * 0.38f, t0.y + thumb_sz * 0.42f), IM_COL32(150, 160, 175, 255), tag);
            }
            if (!badge.empty()) {
                const ImVec2 bsz = ImGui::CalcTextSize(badge.c_str());
                const ImVec2 b0(t1.x - bsz.x - 8.f, t0.y + 3.f);
                const ImVec2 b1(t1.x - 3.f, t0.y + bsz.y + 6.f);
                dl->AddRectFilled(
                    b0, b1, is_outdated ? IM_COL32(215, 130, 20, 240) : IM_COL32(20, 24, 30, 215), 4.f
                );
                dl->AddText(ImVec2(b0.x + 3.f, b0.y + 1.f), IM_COL32_WHITE, badge.c_str());
            }
            const std::string short_name = truncate_label(name, std::max<std::size_t>(10, static_cast<std::size_t>(card_w / 7.5f)));
            dl->AddText(ImVec2(p0.x + 6.f, t1.y + 4.f), IM_COL32(235, 238, 242, 255), short_name.c_str());
            if (!subtitle.empty()) {
                const std::string short_sub = truncate_label(subtitle, std::max<std::size_t>(10, static_cast<std::size_t>(card_w / 7.0f)));
                dl->AddText(ImVec2(p0.x + 6.f, t1.y + 18.f), IM_COL32(150, 160, 175, 255), short_sub.c_str());
            }
        } else {
            const float thumb_sz = 38.f;
            const ImVec2 t0(p0.x + 5.f, p0.y + 5.f);
            const ImVec2 t1(t0.x + thumb_sz, t0.y + thumb_sz);
            if (tex) {
                dl->AddImageRounded((ImTextureID)(intptr_t)tex.get(), t0, t1, ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, 4.f);
            } else {
                dl->AddRectFilled(t0, t1, IM_COL32(24, 27, 33, 255), 4.f);
            }
            const float tx = t1.x + 8.f;
            dl->AddText(ImVec2(tx, p0.y + 7.f), IM_COL32(235, 238, 242, 255), truncate_label(name, 26).c_str());
            dl->AddText(ImVec2(tx, p0.y + 25.f), IM_COL32(150, 160, 175, 255), truncate_label(subtitle, 30).c_str());
            if (!badge.empty()) {
                const ImVec2 bsz = ImGui::CalcTextSize(badge.c_str());
                const ImVec2 b0(p1.x - bsz.x - 10.f, p0.y + 13.f);
                const ImVec2 b1(p1.x - 4.f, p0.y + 16.f + bsz.y);
                dl->AddRectFilled(
                    b0, b1, is_outdated ? IM_COL32(215, 130, 20, 240) : IM_COL32(45, 50, 62, 230), 4.f
                );
                dl->AddText(ImVec2(b0.x + 3.f, b0.y + 1.f), IM_COL32_WHITE, badge.c_str());
            }
        }

        ImGui::PopID();
    };

    for (std::size_t vi = 0; vi < visible_indices.size(); ++vi) {
        const std::size_t idx = visible_indices[vi];
        if (state.active_tab == AssetKind::Model) {
            const auto& m     = m_models[idx];
            const bool linked = m_highlight_models.count(m.id) > 0;
            const bool stale  = m_outdated_highlight_models.count(m.id) > 0;
            const std::string sub =
                m.triangle_count > 0 ? fmt::format("{} tris", format_count(m.triangle_count))
                                     : format_bytes(m.file_size);
            const std::string badge =
                m.version_count > 1 ? fmt::format("v{}", m.current_version) : "";
            render_card(
                AssetKind::Model, m.id, m.display_name, sub, badge, m.thumbnail_path, m.abs_path,
                linked, stale, vi, [this, m]() { open_model_on_plate(m); }
            );
        } else if (state.active_tab == AssetKind::Project) {
            const auto& p     = m_projects[idx];
            const bool linked = m_highlight_projects.count(p.id) > 0;
            const bool stale  = p.outdated_model_count > 0 || m_outdated_highlight_projects.count(p.id) > 0;
            const std::string sub = p.printer_name.empty()
                ? fmt::format("{} bed(s)", p.bed_count)
                : p.printer_name;
            const std::string badge = p.outdated_model_count > 0
                ? fmt::format("! {} upd", p.outdated_model_count)
                : "";
            render_card(
                AssetKind::Project, p.id, p.display_name, sub, badge, p.thumbnail_path, p.abs_path,
                linked, stale, vi, [this, p]() { open_project_file(p); }
            );
        } else if (state.active_tab == AssetKind::Slice) {
            const auto& s     = m_slices[idx];
            const bool linked = m_highlight_slices.count(s.id) > 0;
            std::string sub;
            if (!s.print_time_str.empty() && !s.material.empty()) {
                sub = s.print_time_str + " · " + s.material;
            } else if (!s.print_time_str.empty()) {
                sub = s.print_time_str;
            } else if (!s.material.empty()) {
                sub = s.material;
            } else {
                sub = format_bytes(s.file_size);
            }
            const std::string badge = (s.format == "bgcode") ? "BG" : "GC";
            render_card(
                AssetKind::Slice, s.id, s.display_name, sub, badge, s.thumbnail_path, s.abs_path,
                linked, false, vi, [this, s]() { open_slice_preview(s); }
            );
        }
    }

    ImGui::EndChild();
}

void RiceWorkspaceSidebar::render_preview_panel(float width, float height)
{
    auto& ws    = AppServices::instance().rice_workspace();
    auto& state = ws.ui_state();

    ImGui::BeginChild("##RicePreviewInspector", ImVec2(width, height), ImGuiChildFlags_Borders);
    const float avail_w = ImGui::GetContentRegionAvail().x;

    if (state.selected_id == 0 || state.selected_kind == AssetKind::Unknown) {
        ImGui::TextDisabled("Select a model, project, or slice above to preview & inspect.");
        ImGui::EndChild();
        return;
    }

    if (state.selected_kind == AssetKind::Model) {
        for (const auto& m : m_models) {
            if (m.id == state.selected_id) {
                render_model_preview(m, avail_w);
                break;
            }
        }
    } else if (state.selected_kind == AssetKind::Project) {
        for (const auto& p : m_projects) {
            if (p.id == state.selected_id) {
                render_project_preview(p, avail_w);
                break;
            }
        }
    } else if (state.selected_kind == AssetKind::Slice) {
        for (const auto& s : m_slices) {
            if (s.id == state.selected_id) {
                render_slice_preview(s, avail_w);
                break;
            }
        }
    }

    ImGui::EndChild();
}

void RiceWorkspaceSidebar::render_model_preview(
    const Slic3r::Rice::ModelRecord& model,
    float width
)
{
    auto& ws    = AppServices::instance().rice_workspace();
    auto& state = ws.ui_state();

    const std::string& img_path =
        !state.compare_diff_png.empty() ? state.compare_diff_png : model.thumbnail_path;
    const float img_sz = std::min(width, 150.f);
    if (auto tex = get_thumbnail_texture(img_path)) {
        const float pad_x = std::max(0.f, (width - img_sz) * 0.5f);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + pad_x);
        ImGui::Image((ImTextureID)(intptr_t)tex.get(), ImVec2(img_sz, img_sz));
        if (!state.compare_diff_png.empty()) {
            ImGui::TextColored(
                ImVec4(0.45f, 0.80f, 1.0f, 1.0f),
                "Diff: Orange = v%d (current) | Cyan = v%d",
                model.current_version,
                state.compare_version_num
            );
        }
    }

    ImGui::TextWrapped("%s", model.display_name.c_str());
    ImGui::TextDisabled("%s", model.rel_path.c_str());

    if (ImGui::Button("+ Add to Build Plate", ImVec2(width, 26.f))) {
        open_model_on_plate(model);
    }

    ImGui::Spacing();
    if (model.triangle_count > 0) {
        ImGui::Text("Size: %.1f x %.1f x %.1f mm", model.bbox_x, model.bbox_y, model.bbox_z);
        ImGui::Text("Geometry: %s verts · %s tris",
                    format_count(model.vertex_count).c_str(),
                    format_count(model.triangle_count).c_str());
    }
    ImGui::Text("File: %s · Active v%d (%d saved)",
                format_bytes(model.file_size).c_str(),
                model.current_version,
                model.version_count);

    // Linked projects
    if (!m_highlight_projects.empty()) {
        ImGui::Separator();
        ImGui::TextDisabled("Used in projects:");
        for (const auto& p : m_projects) {
            if (m_highlight_projects.count(p.id) == 0) {
                continue;
            }
            const bool outdated = m_outdated_highlight_projects.count(p.id) > 0;
            std::string lbl = outdated ? ("! " + p.display_name + " (outdated)") : p.display_name;
            if (outdated) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.72f, 0.25f, 1.0f));
            }
            if (ImGui::Selectable(lbl.c_str(), false)) {
                state.active_tab    = AssetKind::Project;
                state.selected_kind = AssetKind::Project;
                state.selected_id   = p.id;
                refresh_highlights();
            }
            if (outdated) {
                ImGui::PopStyleColor();
            }
        }
    }

    // Version history (compare & restore!)
    auto versions = ws.index().get_model_versions(model.id);
    if (!versions.empty()) {
        ImGui::Separator();
        ImGui::TextDisabled("Version History (%zu):", versions.size());
        for (const auto& v : versions) {
            ImGui::PushID(v.version_num);
            const bool is_cur = (v.version_num == model.current_version);
            if (is_cur) {
                ImGui::TextColored(
                    ImVec4(0.95f, 0.55f, 0.24f, 1.0f),
                    "v%d (active) · %.1fx%.1fx%.1f mm · %s tris",
                    v.version_num,
                    v.bbox_x,
                    v.bbox_y,
                    v.bbox_z,
                    format_count(v.triangle_count).c_str()
                );
            } else {
                ImGui::Text(
                    "v%d · %.1fx%.1fx%.1f mm · %s tris",
                    v.version_num,
                    v.bbox_x,
                    v.bbox_y,
                    v.bbox_z,
                    format_count(v.triangle_count).c_str()
                );
                const bool comparing = (state.compare_version_num == v.version_num);
                if (ImGui::SmallButton(comparing ? "Hide Diff" : "Compare")) {
                    if (comparing) {
                        state.compare_version_num = 0;
                        state.compare_diff_png.clear();
                    } else {
                        state.compare_version_num = v.version_num;
                        state.compare_diff_png = ws.ensure_version_diff_thumbnail(
                            model.id, v.version_num, model.current_version
                        );
                    }
                }
                ImGui::SameLine(0.f, 6.f);
                if (ImGui::SmallButton("Restore")) {
                    std::string err;
                    if (ws.index().restore_model_version(model.id, v.version_num, &err)) {
                        state.compare_version_num = 0;
                        state.compare_diff_png.clear();
                        ws.scan_now();
                        m_cached_revision = 0;
                    }
                }
            }
            ImGui::PopID();
        }
    }
}

void RiceWorkspaceSidebar::render_project_preview(
    const Slic3r::Rice::ProjectRecord& project,
    float width
)
{
    auto& ws    = AppServices::instance().rice_workspace();
    auto& state = ws.ui_state();

    const float img_sz = std::min(width, 145.f);
    if (auto tex = get_thumbnail_texture(project.thumbnail_path)) {
        const float pad_x = std::max(0.f, (width - img_sz) * 0.5f);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + pad_x);
        ImGui::Image((ImTextureID)(intptr_t)tex.get(), ImVec2(img_sz, img_sz));
    }

    ImGui::TextWrapped("%s", project.display_name.c_str());
    ImGui::TextDisabled("%s · %s", project.rel_path.c_str(), format_bytes(project.file_size).c_str());

    if (ImGui::Button("Open Project", ImVec2(width, 26.f))) {
        open_project_file(project);
    }

    if (project.outdated_model_count > 0) {
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.84f, 0.48f, 0.10f, 0.95f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.95f, 0.56f, 0.14f, 1.0f));
        std::string btn_txt = fmt::format(
            "Update {} Outdated Model(s) (Keep Settings)", project.outdated_model_count
        );
        if (ImGui::Button(btn_txt.c_str(), ImVec2(width, 28.f))) {
            update_outdated_models_in_project(project);
        }
        ImGui::PopStyleColor(2);
    }

    ImGui::Spacing();
    if (!project.printer_name.empty()) {
        ImGui::Text("Printer: %s", project.printer_name.c_str());
    }
    ImGui::Text("Beds: %d", project.bed_count);

    auto links = ws.index().get_project_model_links(project.id);
    if (!links.empty()) {
        ImGui::Separator();
        ImGui::TextDisabled("Linked Models (%zu):", links.size());
        for (const auto& l : links) {
            const std::string fname = fs::path(l.source_rel_path).filename().string();
            std::string label = l.is_outdated
                ? fmt::format("! {} (v{} -> v{})", fname, l.imported_version, l.latest_version)
                : fmt::format("  {} (v{})", fname, l.latest_version > 0 ? l.latest_version : l.imported_version);
            if (l.is_outdated) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.72f, 0.25f, 1.0f));
            }
            if (ImGui::Selectable(label.c_str(), false) && l.model_id > 0) {
                state.active_tab    = AssetKind::Model;
                state.selected_kind = AssetKind::Model;
                state.selected_id   = l.model_id;
                refresh_highlights();
            }
            if (l.is_outdated) {
                ImGui::PopStyleColor();
            }
        }
    }

    if (!m_highlight_slices.empty()) {
        ImGui::Separator();
        ImGui::TextDisabled("Produced Slices:");
        for (const auto& s : m_slices) {
            if (m_highlight_slices.count(s.id) == 0) {
                continue;
            }
            if (ImGui::Selectable(s.display_name.c_str(), false)) {
                state.active_tab    = AssetKind::Slice;
                state.selected_kind = AssetKind::Slice;
                state.selected_id   = s.id;
                refresh_highlights();
            }
        }
    }
}

void RiceWorkspaceSidebar::render_slice_preview(
    const Slic3r::Rice::SliceRecord& slice,
    float width
)
{
    auto& state = AppServices::instance().rice_workspace().ui_state();

    const float img_sz = std::min(width, 145.f);
    if (auto tex = get_thumbnail_texture(slice.thumbnail_path)) {
        const float pad_x = std::max(0.f, (width - img_sz) * 0.5f);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + pad_x);
        ImGui::Image((ImTextureID)(intptr_t)tex.get(), ImVec2(img_sz, img_sz));
    }

    ImGui::TextWrapped("%s", slice.display_name.c_str());
    ImGui::TextDisabled("%s · %s", slice.format.c_str(), format_bytes(slice.file_size).c_str());

    if (ImGui::Button("Preview Toolpaths", ImVec2(width, 26.f))) {
        open_slice_preview(slice);
    }

    ImGui::Spacing();
    if (!slice.print_time_str.empty()) {
        ImGui::Text("Print time: %s", slice.print_time_str.c_str());
    }
    if (!slice.material.empty()) {
        ImGui::Text("Material: %s", slice.material.c_str());
    }
    if (slice.filament_grams > 0.0) {
        ImGui::Text("Filament: %.1f g", slice.filament_grams);
    }
    if (slice.layer_height > 0.0) {
        ImGui::Text("Layer height: %.2f mm", slice.layer_height);
    }
    if (!slice.printer_model.empty()) {
        ImGui::Text("Printer: %s", slice.printer_model.c_str());
    }

    if (!m_highlight_projects.empty()) {
        ImGui::Separator();
        ImGui::TextDisabled("Source Project:");
        for (const auto& p : m_projects) {
            if (m_highlight_projects.count(p.id) > 0) {
                if (ImGui::Selectable(p.display_name.c_str(), false)) {
                    state.active_tab    = AssetKind::Project;
                    state.selected_kind = AssetKind::Project;
                    state.selected_id   = p.id;
                    refresh_highlights();
                }
            }
        }
    }

    if (!m_highlight_models.empty()) {
        ImGui::Separator();
        ImGui::TextDisabled("Models in Slice:");
        for (const auto& m : m_models) {
            if (m_highlight_models.count(m.id) > 0) {
                if (ImGui::Selectable(m.display_name.c_str(), false)) {
                    state.active_tab    = AssetKind::Model;
                    state.selected_kind = AssetKind::Model;
                    state.selected_id   = m.id;
                    refresh_highlights();
                }
            }
        }
    }
}

void RiceWorkspaceSidebar::open_model_on_plate(const Slic3r::Rice::ModelRecord& model)
{
    m_project_interactor.file_opening_interactor().open({boost::filesystem::path(model.abs_path)});
    m_navigator.navigate_to_module_type(Render::ModuleType::Plater);
}

void RiceWorkspaceSidebar::open_project_file(const Slic3r::Rice::ProjectRecord& project)
{
    m_project_interactor.file_opening_interactor().open({boost::filesystem::path(project.abs_path)});
}

void RiceWorkspaceSidebar::open_slice_preview(const Slic3r::Rice::SliceRecord& slice)
{
    m_project_interactor.file_opening_interactor().open({boost::filesystem::path(slice.abs_path)});
}

void RiceWorkspaceSidebar::update_outdated_models_in_project(
    const Slic3r::Rice::ProjectRecord& project
)
{
    auto& ws = AppServices::instance().rice_workspace();
    if (!ws.is_configured()) {
        return;
    }

    // Ensure this project is open & selected; if not open yet, open it first and notify user
    Domain::SelectionId target_proj_id = Domain::INVALID_ID;
    for (const auto& [pid, proj] : m_project_interactor.workbench().projects()) {
        std::error_code ec;
        if (!proj.loaded_file_path().empty() &&
            fs::equivalent(fs::path(proj.loaded_file_path().string()), fs::path(project.abs_path), ec))
        {
            target_proj_id = pid;
            break;
        }
    }

    if (target_proj_id == Domain::INVALID_ID) {
        open_project_file(project);
        return;
    }

    m_project_interactor.select_project(target_proj_id);
    const auto& domain_proj = m_project_interactor.project(target_proj_id);
    auto links              = ws.index().get_project_model_links(project.id);

    int updated_count = 0;
    for (const auto& link : links) {
        if (!link.is_outdated || link.model_id <= 0) {
            continue;
        }
        auto model_opt = ws.index().find_model_by_id(link.model_id);
        if (!model_opt) {
            continue;
        }

        // Find matching volume(s) in the live project by source path or object/volume id
        for (const auto& obj : domain_proj.model().objects) {
            if (!obj) {
                continue;
            }
            for (const auto& vol : obj->volumes) {
                if (!vol) {
                    continue;
                }
                const bool id_match =
                    (static_cast<int>(obj->id().id) == link.object_id &&
                     static_cast<int>(vol->id().id) == link.volume_id);
                const bool path_match =
                    !vol->source.input_file.empty() &&
                    (fs::path(vol->source.input_file).filename() ==
                     fs::path(model_opt->abs_path).filename());
                if (id_match || path_match) {
                    Domain::ElementRef elem(obj->id().id, 0, vol->id().id);
                    auto res = Biz::VolumeReloadLogic::replace_volume_by_ref(
                        elem,
                        boost::filesystem::path(model_opt->abs_path),
                        domain_proj,
                        m_project_interactor.scene_interactor(),
                        &AppServices::instance().dialog_manager()
                    );
                    if (res.has_value()) {
                        ++updated_count;
                    } else {
                        SPDLOG_WARN("RiceSlicer: failed to reload volume: {}", res.error());
                    }
                }
            }
        }
    }

    if (updated_count > 0) {
        (void)m_project_saver.save_project(target_proj_id);
        m_cached_revision = 0;
    }
}

void RiceWorkspaceSidebar::handle_drag_start(
    AssetKind kind,
    std::int64_t id,
    const std::string& label
)
{
    m_dragging   = true;
    m_drag_kind  = kind;
    m_drag_id    = id;
    m_drag_label = label;
}

void RiceWorkspaceSidebar::handle_active_drag(
    const Yoga::Vec2f& sidebar_pos,
    const Yoga::Vec2f& sidebar_size
)
{
    const ImVec2 mouse = ImGui::GetMousePos();
    const bool outside_sidebar =
        mouse.x < sidebar_pos.x() || mouse.x > (sidebar_pos.x() + sidebar_size.x()) ||
        mouse.y < sidebar_pos.y() || mouse.y > (sidebar_pos.y() + sidebar_size.y());

    // Floating drag preview badge following cursor
    ImGui::SetNextWindowPos(ImVec2(mouse.x + 14.f, mouse.y + 14.f));
    ImGui::Begin(
        "##RiceDragGhost",
        nullptr,
        ImGuiWindowFlags_Tooltip | ImGuiWindowFlags_AlwaysAutoResize |
            ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
            ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoDecoration
    );
    if (outside_sidebar) {
        const char* verb = (m_drag_kind == AssetKind::Model) ? "Drop to add to plate: "
            : (m_drag_kind == AssetKind::Project ? "Drop to open project: " : "Drop to preview: ");
        ImGui::TextColored(ImVec4(0.95f, 0.55f, 0.24f, 1.0f), "%s%s", verb, m_drag_label.c_str());
    } else {
        ImGui::Text("Drag to 3D plate: %s", m_drag_label.c_str());
    }
    ImGui::End();

    if (!ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (outside_sidebar) {
            if (m_drag_kind == AssetKind::Model) {
                for (const auto& m : m_models) {
                    if (m.id == m_drag_id) {
                        open_model_on_plate(m);
                        break;
                    }
                }
            } else if (m_drag_kind == AssetKind::Project) {
                for (const auto& p : m_projects) {
                    if (p.id == m_drag_id) {
                        open_project_file(p);
                        break;
                    }
                }
            } else if (m_drag_kind == AssetKind::Slice) {
                for (const auto& s : m_slices) {
                    if (s.id == m_drag_id) {
                        open_slice_preview(s);
                        break;
                    }
                }
            }
        }
        m_dragging  = false;
        m_drag_id   = 0;
        m_drag_kind = AssetKind::Unknown;
        m_drag_label.clear();
    }
}

} // namespace Slic3r::App::Rice
