#pragma once

#include "Slic3r/App/Rice/WorkspaceService.hpp"
#include "Slic3r/App/Yoga/Window.hpp"
#include "Slic3r/App/Render/Texture.hpp"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Slic3r::Biz {
class ProjectInteractor;
} // namespace Slic3r::Biz

namespace Slic3r::App {
class Navigator;
class ProjectSaver;
} // namespace Slic3r::App

namespace Slic3r::App::Rice {

class RiceWorkspaceSidebar final : public Yoga::Window
{
public:
    RiceWorkspaceSidebar(
        Biz::ProjectInteractor& project_interactor,
        Navigator& navigator,
        ProjectSaver& project_saver
    );
    ~RiceWorkspaceSidebar() override;

    void render_body(const Yoga::Vec2f& pos, const Yoga::Vec2f& size) override;

private:
    void sync_cache_if_needed();
    void refresh_highlights();

    void render_onboarding(float width);
    void render_header(float width);
    void render_category_tabs(float width);
    void render_search_and_breadcrumbs(float width);
    void render_browser_list(float width, float height);
    void render_preview_panel(float width, float height);

    void render_model_preview(const Slic3r::Rice::ModelRecord& model, float width);
    void render_project_preview(const Slic3r::Rice::ProjectRecord& project, float width);
    void render_slice_preview(const Slic3r::Rice::SliceRecord& slice, float width);

    void open_model_on_plate(const Slic3r::Rice::ModelRecord& model);
    void open_project_file(const Slic3r::Rice::ProjectRecord& project);
    void open_slice_preview(const Slic3r::Rice::SliceRecord& slice);
    void update_outdated_models_in_project(const Slic3r::Rice::ProjectRecord& project);

    Render::TexturePtr get_thumbnail_texture(const std::string& path);

    void handle_drag_start(Slic3r::Rice::AssetKind kind, std::int64_t id, const std::string& label);
    void handle_active_drag(const Yoga::Vec2f& sidebar_pos, const Yoga::Vec2f& sidebar_size);

private:
    Biz::ProjectInteractor& m_project_interactor;
    Navigator& m_navigator;
    ProjectSaver& m_project_saver;

    std::uint64_t m_cached_revision{0};
    std::vector<Slic3r::Rice::ModelRecord> m_models;
    std::vector<Slic3r::Rice::ProjectRecord> m_projects;
    std::vector<Slic3r::Rice::SliceRecord> m_slices;

    std::unordered_set<std::int64_t> m_highlight_models;
    std::unordered_set<std::int64_t> m_highlight_projects;
    std::unordered_set<std::int64_t> m_highlight_slices;
    std::unordered_set<std::int64_t> m_outdated_highlight_models;
    std::unordered_set<std::int64_t> m_outdated_highlight_projects;

    std::unordered_map<std::string, Render::TexturePtr> m_tex_cache;

    // Workspace path input buffer for setup / folder switcher
    char m_path_input_buf[1024]{};
    char m_search_buf[256]{};
    bool m_show_path_editor{false};

    // Internal drag-from-sidebar -> 3D viewport state
    bool m_dragging{false};
    Slic3r::Rice::AssetKind m_drag_kind{Slic3r::Rice::AssetKind::Unknown};
    std::int64_t m_drag_id{0};
    std::string m_drag_label;
};

} // namespace Slic3r::App::Rice
