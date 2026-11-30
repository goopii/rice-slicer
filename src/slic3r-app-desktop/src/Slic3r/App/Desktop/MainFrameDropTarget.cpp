#include "MainFrameDropTarget.hpp"

#include <boost/filesystem/path.hpp>
#include <wx/window.h>

#include "Slic3r/App/AppServices.hpp"
#include "Slic3r/App/Navigator.hpp"
#include "Slic3r/App/Rice/WorkspaceService.hpp"
#include "Slic3r/App/WX/StringConversions.hpp"
#include "Slic3r/Biz/FileLoadingLogic.hpp"
#include "Slic3r/Biz/ProjectInteractor.hpp"
#include "Slic3r/Rice/WorkspaceConfig.hpp"

#include <filesystem>

namespace Slic3r::App::Desktop {

MainFrameDropTarget::MainFrameDropTarget(
    Biz::ProjectInteractor& project_interactor,
    Navigator& navigator,
    wxWindow* frame_window,
    wxWindow* canvas_window,
    std::function<bool()> can_accept
) :
    m_project_interactor(project_interactor),
    m_navigator(navigator),
    m_frame_window(frame_window),
    m_canvas_window(canvas_window),
    m_can_accept(std::move(can_accept))
{}

bool MainFrameDropTarget::OnDropFiles(wxCoord x, wxCoord y, const wxArrayString& filenames)
{
    if (!m_can_accept()) {
        return false;
    }

    // Determine whether the drop landed on the Rice Workspace Sidebar vs. the main 3D plate
    bool dropped_on_sidebar = false;
    auto& ws                = AppServices::instance().rice_workspace();
    if (ws.is_configured() && m_frame_window && m_canvas_window) {
        const wxPoint screen_pt = m_frame_window->ClientToScreen(wxPoint(x, y));
        const wxPoint canvas_pt = m_canvas_window->ScreenToClient(screen_pt);
        dropped_on_sidebar =
            ws.last_sidebar_rect().contains(static_cast<float>(canvas_pt.x), static_cast<float>(canvas_pt.y));
    }

    std::vector<boost::filesystem::path> paths_to_open;
    paths_to_open.reserve(filenames.size());
    bool handled_any = false;

    for (const wxString& fn : filenames) {
        boost::filesystem::path p{WX::into_u8(fn)};
        if (!Biz::FileLoadingLogic::is_supported_file(p.string())
            && !Biz::FileLoadingLogic::is_archive_file(p.string()))
        {
            continue;
        }

        const std::filesystem::path std_p(p.string());
        if (ws.is_configured() && Slic3r::Rice::WorkspaceConfig::is_model_extension(std_p)) {
            const std::string subdir =
                (ws.ui_state().active_tab == Slic3r::Rice::AssetKind::Model)
                    ? ws.ui_state().current_subdir
                    : std::string{};
            if (auto ingested = ws.ingest_model(std_p, subdir)) {
                handled_any = true;
                if (!dropped_on_sidebar) {
                    paths_to_open.emplace_back(ingested->abs_path);
                }
                continue;
            }
        } else if (ws.is_configured() && dropped_on_sidebar &&
                   (Slic3r::Rice::WorkspaceConfig::is_project_extension(std_p) ||
                    Slic3r::Rice::WorkspaceConfig::is_slice_extension(std_p)))
        {
            // Dropping a .3mf or .gcode/.bgcode onto the sidebar copies it into ./projects or ./sliced
            const auto dst_dir = Slic3r::Rice::WorkspaceConfig::is_project_extension(std_p)
                ? ws.config().projects_dir()
                : ws.config().sliced_dir();
            std::error_code ec;
            std::filesystem::create_directories(dst_dir, ec);
            const auto dst = dst_dir / std_p.filename();
            if (!std::filesystem::exists(dst, ec) || !std::filesystem::equivalent(std_p, dst, ec)) {
                std::filesystem::copy_file(std_p, dst, std::filesystem::copy_options::overwrite_existing, ec);
            }
            if (!ec) {
                ws.request_rescan();
                handled_any = true;
                continue;
            }
        }

        paths_to_open.push_back(std::move(p));
    }

    if (paths_to_open.empty()) {
        return handled_any;
    }

    const bool single_project =
        paths_to_open.size() == 1 && Biz::FileLoadingLogic::is_project_file(paths_to_open.front().string());
    m_project_interactor.file_opening_interactor().open(std::move(paths_to_open));
    if (!single_project) {
        m_navigator.navigate_to_module_type(App::Render::ModuleType::Plater);
    }

    return true;
}

} // namespace Slic3r::App::Desktop
