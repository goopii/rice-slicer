project(slic3r-rice-workspace)

find_package(SQLite3 REQUIRED)
find_package(nlohmann_json REQUIRED)
find_package(pugixml REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(LibBGCode REQUIRED COMPONENTS Convert)
slic3r_remap_configs(LibBGCode::bgcode_core RelWithDebInfo Release)
slic3r_remap_configs(LibBGCode::bgcode_binarize RelWithDebInfo Release)
slic3r_remap_configs(LibBGCode::bgcode_convert RelWithDebInfo Release)

add_library(slic3r-rice-workspace STATIC
    include/Slic3r/Rice/WorkspaceTypes.hpp
    include/Slic3r/Rice/WorkspaceConfig.hpp
    src/Slic3r/Rice/WorkspaceConfig.cpp
    include/Slic3r/Rice/Hashing.hpp
    src/Slic3r/Rice/Hashing.cpp
    include/Slic3r/Rice/LineageCodec.hpp
    src/Slic3r/Rice/LineageCodec.cpp
    include/Slic3r/Rice/WorkspaceIndex.hpp
    src/Slic3r/Rice/WorkspaceIndex.cpp
    include/Slic3r/Rice/WorkspaceWatcher.hpp
    src/Slic3r/Rice/WorkspaceWatcher.cpp
    include/Slic3r/Rice/ThumbnailRenderer.hpp
    src/Slic3r/Rice/ThumbnailRenderer.cpp
)

target_include_directories(slic3r-rice-workspace PUBLIC include)
target_include_directories(slic3r-rice-workspace PRIVATE src)

target_link_libraries(slic3r-rice-workspace PUBLIC
    slic3r-base
    slic3r-biz-algorithms
    SQLite3::SQLite3
    nlohmann_json::nlohmann_json
    pugixml::pugixml
    OpenSSL::Crypto
    LibBGCode::bgcode_core
    LibBGCode::bgcode_binarize
    LibBGCode::bgcode_convert
)

if (SLIC3R_BUILD_TESTS)
    add_executable(slic3r-rice-workspace-tests
        test/WorkspaceTests.cpp
    )
    find_package(Catch2 3.8 REQUIRED)
    slic3r_remap_configs(Catch2::Catch2 RelWithDebInfo Release)
    slic3r_remap_configs(Catch2::Catch2WithMain RelWithDebInfo Release)

    target_link_libraries(slic3r-rice-workspace-tests PRIVATE
        slic3r-rice-workspace
        Catch2::Catch2WithMain
    )

    add_test(NAME slic3r-rice-workspace-tests
        COMMAND slic3r-rice-workspace-tests ${CATCH_ALL_ARGS}
        WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    )
endif ()
