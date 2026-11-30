#include <catch2/catch_test_macros.hpp>

#include "Slic3r/App/Plater/ThumbnailImageGenerator.hpp"
#include "Slic3r/App/Platform/StdMainThreadDispatcher.hpp"
#include "Slic3r/App/Rice/SessionPersistence.hpp"
#include "Slic3r/Biz/Algorithms/TriangleMesh.hpp"
#include "Slic3r/Biz/AppInstance/AppInstanceMessageHandlerFactory.hpp"
#include "Slic3r/Biz/Format/3mf.hpp"
#include "Slic3r/Biz/Platform/JobManager/JobManager.hpp"
#include "Slic3r/Biz/Platform/PlatformServices.hpp"
#include "Slic3r/Biz/ProjectInteractor.hpp"
#include "Slic3r/Biz/SecretStoreDummy.hpp"
#include "Slic3r/Directories.hpp"
#include "Slic3r/Domain/Model.hpp"
#include "Slic3r/Domain/ModelObject.hpp"
#include "Slic3r/Domain/ModelVolume.hpp"
#include "Slic3r/Domain/Workbench.hpp"
#include "Slic3r/TestUtils/TestData.hpp"

#include <boost/filesystem/operations.hpp>
#include <boost/nowide/filesystem.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

namespace fs = boost::filesystem;

namespace {

struct SessionTestInstance
{
    SessionTestInstance()
    {
        using namespace Slic3r::Biz;

        boost::nowide::nowide_filesystem();
        Platform::PlatformServices::instance().set_secret_store(
            std::make_unique<SecretStoreDummy>()
        );
        Platform::PlatformServices::instance().set_app_instance_message_handler(
            AppInstance::create_app_instance_message_handler(dispatcher)
        );
        Platform::PlatformServices::instance().set_job_manager(
            std::make_unique<Platform::JobManager::JobManager>(dispatcher)
        );

        const fs::path data_dir = Tests::get_datadir();
        Slic3r::set_data_dir(data_dir.string());

        project_interactor = std::make_unique<ProjectInteractor>(
            workbench,
            dispatcher,
            thumbnail_image_generator
        );
        project_interactor->preset_interactor().load_preset_bundle(
            Preset::IO::BundlePaths::make_test_runtime(data_dir)
        );
    }

    ~SessionTestInstance()
    {
        dispatcher.close();
        project_interactor.reset();
        Slic3r::Biz::Platform::PlatformServices::instance().set_app_instance_message_handler(nullptr);
        Slic3r::Biz::Platform::PlatformServices::instance().set_job_manager(nullptr);
    }

    Slic3r::App::Platform::StdMainThreadDispatcher dispatcher;
    Slic3r::App::Plater::ThumbnailImageGenerator thumbnail_image_generator;
    Slic3r::Domain::Workbench workbench;
    std::unique_ptr<Slic3r::Biz::ProjectInteractor> project_interactor;
};

struct TempDirGuard
{
    fs::path path;

    TempDirGuard()
    {
        path = fs::temp_directory_path() / fs::unique_path("rice_session_test_%%%%-%%%%-%%%%");
        fs::create_directories(path);
    }

    ~TempDirGuard()
    {
        boost::system::error_code ec;
        fs::remove_all(path, ec);
    }
};

} // namespace

TEST_CASE("SessionPersistence preserves all tabs including unsaved and untitled work", "[SessionPersistence]")
{
    using namespace Slic3r;
    using namespace Slic3r::App::Rice;
    using Slic3r::Biz::Algorithms::TriangleMesh::make_cube;

    TempDirGuard tmp;
    const fs::path session_dir     = tmp.path / "session";
    const fs::path clean_proj_path = tmp.path / "clean_saved.3mf";
    const fs::path dirty_proj_path = tmp.path / "dirty_saved.3mf";
    const fs::path fake_stl_path   = tmp.path / "Toothpaste_Squeezer.stl";

    // --- Session 1: Create 4 diverse tabs and save session ---
    {
        SessionTestInstance app;
        auto& pi = *app.project_interactor;

        // Tab 0: Clean saved project with 1 cube
        const Domain::SelectionId tab0 = pi.new_project();
        pi.scene_interactor().new_object_from_mesh(make_cube(10.0, 10.0, 10.0), "clean_cube", {});
        pi.save_project(tab0, clean_proj_path, {});
        REQUIRE_FALSE(pi.backup_store().is_project_unsaved(tab0));

        // Tab 1: Saved project, then edited without saving (2 cubes in memory, 1 on disk)
        const Domain::SelectionId tab1 = pi.new_project();
        pi.scene_interactor().new_object_from_mesh(make_cube(12.0, 12.0, 12.0), "saved_cube", {});
        pi.save_project(tab1, dirty_proj_path, {});
        REQUIRE_FALSE(pi.backup_store().is_project_unsaved(tab1));
        pi.scene_interactor().new_object_from_mesh(make_cube(15.0, 15.0, 15.0), "unsaved_extra_cube", {});
        pi.backup_store().invalidate_backup(tab1);
        REQUIRE(pi.backup_store().is_project_unsaved(tab1));

        // Tab 2: Untitled unsaved project with a sourced mesh
        const Domain::SelectionId tab2 = pi.new_project();
        Domain::ModelVolume::Source src;
        src.input_file = fake_stl_path.string();
        pi.scene_interactor().new_object_from_mesh(make_cube(20.0, 10.0, 5.0), "Toothpaste_Squeezer.stl", src);
        pi.backup_store().invalidate_backup(tab2);
        REQUIRE(pi.project(tab2).loaded_file_path().empty());
        REQUIRE(pi.backup_store().is_project_unsaved(tab2));

        // Tab 3: Clean empty untitled tab
        const Domain::SelectionId tab3 = pi.new_project();
        REQUIRE(pi.project(tab3).model().objects.empty());
        REQUIRE_FALSE(pi.backup_store().is_project_unsaved(tab3));

        // Select Tab 1 as active before closing
        pi.select_project(tab1);
        REQUIRE(pi.selected_project_id() == tab1);

        REQUIRE(SessionPersistence::save_session(pi, session_dir));
    }

    // Verify manifest exists and clean saved tab did NOT create a redundant snapshot
    REQUIRE(fs::is_regular_file(session_dir / "session.json"));
    {
        boost::nowide::ifstream ifs((session_dir / "session.json").string());
        nlohmann::json manifest;
        ifs >> manifest;
        REQUIRE(manifest["tabs"].size() == 4);
        CHECK(manifest["active_tab_index"] == 1);
        CHECK(manifest["tabs"][0]["snapshot_file"].get<std::string>().empty());
        CHECK_FALSE(manifest["tabs"][1]["snapshot_file"].get<std::string>().empty());
        CHECK_FALSE(manifest["tabs"][2]["snapshot_file"].get<std::string>().empty());
        CHECK_FALSE(manifest["tabs"][3]["snapshot_file"].get<std::string>().empty());
    }

    // Verify original dirty_saved.3mf on disk was NOT overwritten by closing
    {
        const Loaded3MF on_disk = load_3mf(dirty_proj_path.string());
        CHECK(on_disk.model.objects.size() == 1);
    }

    // --- Session 2: Restore in a brand-new ProjectInteractor instance ---
    {
        SessionTestInstance app;
        auto& pi = *app.project_interactor;

        const SessionRestoreResult res = SessionPersistence::restore_session(pi, session_dir);
        REQUIRE(res.has_saved_session);
        REQUIRE(res.restored_count == 4);
        REQUIRE(res.failed_count == 0);

        const auto& tabs = pi.observable_project_list();
        REQUIRE(tabs.size() == 4);

        const Domain::SelectionId r0 = tabs.at(0);
        const Domain::SelectionId r1 = tabs.at(1);
        const Domain::SelectionId r2 = tabs.at(2);
        const Domain::SelectionId r3 = tabs.at(3);

        // Active tab restored to index 1
        CHECK(pi.selected_project_id() == r1);

        // Tab 0: clean saved project
        CHECK(pi.project(r0).loaded_file_path() == clean_proj_path);
        CHECK(pi.project(r0).file_name() == "clean_saved");
        CHECK(pi.project(r0).model().objects.size() == 1);
        CHECK_FALSE(pi.backup_store().is_project_unsaved(r0));

        // Tab 1: unsaved saved project with BOTH objects restored and original path intact
        CHECK(pi.project(r1).loaded_file_path() == dirty_proj_path);
        CHECK(pi.project(r1).file_name() == "dirty_saved");
        CHECK(pi.project(r1).model().objects.size() == 2);
        CHECK(pi.backup_store().is_project_unsaved(r1));

        // Tab 2: untitled unsaved project with source path and save-name preserved
        CHECK(pi.project(r2).loaded_file_path().empty());
        CHECK(pi.project(r2).file_name().empty());
        REQUIRE(pi.project(r2).model().objects.size() == 1);
        CHECK(pi.project(r2).model().objects.front()->volumes.front()->source.input_file == fake_stl_path.string());
        CHECK(pi.get_project_save_name(r2) == "Toothpaste_Squeezer");
        CHECK(pi.backup_store().is_project_unsaved(r2));

        // Tab 3: clean empty untitled project
        CHECK(pi.project(r3).loaded_file_path().empty());
        CHECK(pi.project(r3).file_name().empty());
        CHECK(pi.project(r3).model().objects.empty());
        CHECK_FALSE(pi.backup_store().is_project_unsaved(r3));

        // Close Tab 2 and Tab 3, re-save session, and verify stale snapshots are pruned
        pi.remove_project(r3);
        pi.remove_project(r2);
        REQUIRE(pi.observable_project_list().size() == 2);
        REQUIRE(SessionPersistence::save_session(pi, session_dir));

        std::size_t snapshot_count = 0;
        for (fs::directory_iterator it(session_dir), end; it != end; ++it) {
            if (it->path().extension() == ".3mf") {
                ++snapshot_count;
            }
        }
        // Only Tab 1 (unsaved) should have a snapshot now; Tab 0 is clean on disk
        CHECK(snapshot_count == 1);
    }
}

TEST_CASE("SessionPersistence handles missing files and empty session gracefully", "[SessionPersistence]")
{
    using namespace Slic3r;
    using namespace Slic3r::App::Rice;
    using Slic3r::Biz::Algorithms::TriangleMesh::make_cube;

    TempDirGuard tmp;
    const fs::path session_dir  = tmp.path / "session";
    const fs::path deleted_path = tmp.path / "will_be_deleted.3mf";

    // No session yet -> returns empty result cleanly
    {
        SessionTestInstance app;
        const SessionRestoreResult res =
            SessionPersistence::restore_session(*app.project_interactor, session_dir);
        CHECK_FALSE(res.has_saved_session);
        CHECK(res.restored_count == 0);
        CHECK(res.failed_count == 0);
    }

    // Save 2 tabs: one clean saved file that gets deleted, one untitled unsaved tab
    {
        SessionTestInstance app;
        auto& pi = *app.project_interactor;

        const Domain::SelectionId tab0 = pi.new_project();
        pi.scene_interactor().new_object_from_mesh(make_cube(8.0, 8.0, 8.0), "ephemeral", {});
        pi.save_project(tab0, deleted_path, {});

        const Domain::SelectionId tab1 = pi.new_project();
        pi.scene_interactor().new_object_from_mesh(make_cube(9.0, 9.0, 9.0), "survivor", {});
        pi.backup_store().invalidate_backup(tab1);

        REQUIRE(SessionPersistence::save_session(pi, session_dir));
    }

    // Delete the saved file externally before relaunch
    REQUIRE(fs::remove(deleted_path));

    // Restore should skip the deleted file and still restore the surviving unsaved tab
    {
        SessionTestInstance app;
        auto& pi = *app.project_interactor;

        const SessionRestoreResult res = SessionPersistence::restore_session(pi, session_dir);
        CHECK(res.has_saved_session);
        CHECK(res.restored_count == 1);
        CHECK(res.failed_count == 1);
        REQUIRE(pi.observable_project_list().size() == 1);
        const Domain::SelectionId survivor = pi.observable_project_list().at(0);
        CHECK(pi.project(survivor).model().objects.size() == 1);
        CHECK(pi.backup_store().is_project_unsaved(survivor));
    }
}
