#pragma once

#include <functional>

#include <wx/dnd.h>

class wxWindow;

namespace Slic3r::Biz {
class ProjectInteractor;
} // namespace Slic3r::Biz

namespace Slic3r::App {
class Navigator;
} // namespace Slic3r::App

namespace Slic3r::App::Desktop {

/**
 * wxWidgets adapter passing dropped files to RiceWorkspace / ProjectInteractor.
 * When a RiceSlicer workspace is configured:
 *  - Dropping model files onto the Workspace Sidebar ingests them into ./models only.
 *  - Dropping model files onto the main 3D plate ingests them into ./models AND adds them to the bed.
 */
class MainFrameDropTarget : public wxFileDropTarget
{
public:
    MainFrameDropTarget(
        Biz::ProjectInteractor& project_interactor,
        Navigator& navigator,
        wxWindow* frame_window,
        wxWindow* canvas_window,
        std::function<bool()> can_accept
    );
    bool OnDropFiles(wxCoord x, wxCoord y, const wxArrayString& filenames) override;

private:
    Biz::ProjectInteractor& m_project_interactor;
    Navigator& m_navigator;
    wxWindow* m_frame_window{nullptr};
    wxWindow* m_canvas_window{nullptr};
    std::function<bool()> m_can_accept;
};

} // namespace Slic3r::App::Desktop
