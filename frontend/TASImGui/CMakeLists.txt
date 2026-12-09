cmake_minimum_required(VERSION 3.20)
project(TASImGui LANGUAGES C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(SDL3 3.4 CONFIG REQUIRED)
find_package(ZLIB 1.2.9 REQUIRED)
find_package(nlohmann_json 3.11 CONFIG REQUIRED)
find_package(Threads REQUIRED)

set(REPOSITORY_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(IMGUI_CORE "${REPOSITORY_ROOT}/third_party/cimgui/imgui")
set(IMGUI_BACKENDS "${CMAKE_CURRENT_SOURCE_DIR}/Sources/CImGuiHost/Vendor")
set(STUDIO_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/Sources/TASImGui")

add_library(TASImGuiSession STATIC
    "${STUDIO_SOURCES}/Movie.cpp"
    "${STUDIO_SOURCES}/Session.cpp"
    "${STUDIO_SOURCES}/Wire.cpp"
    "${REPOSITORY_ROOT}/runtime/net/tas_socket.c"
)
target_compile_features(TASImGuiSession PUBLIC cxx_std_17)
target_include_directories(TASImGuiSession PUBLIC "${STUDIO_SOURCES}" "${REPOSITORY_ROOT}/runtime/net")
target_link_libraries(TASImGuiSession PUBLIC SDL3::SDL3 nlohmann_json::nlohmann_json
    PRIVATE ZLIB::ZLIB Threads::Threads)
if(WIN32)
    target_link_libraries(TASImGuiSession PRIVATE ws2_32)
endif()

add_executable(TASImGui
    "${STUDIO_SOURCES}/App.cpp"
    "${STUDIO_SOURCES}/Launcher.cpp"
    "${STUDIO_SOURCES}/Studio.cpp"
    "${STUDIO_SOURCES}/Inspector.cpp"
    Sources/CImGuiHost/ImGuiHost.cpp
    "${IMGUI_CORE}/imgui.cpp"
    "${IMGUI_CORE}/imgui_draw.cpp"
    "${IMGUI_CORE}/imgui_tables.cpp"
    "${IMGUI_CORE}/imgui_widgets.cpp"
    "${IMGUI_BACKENDS}/imgui_impl_sdl3.cpp"
    "${IMGUI_BACKENDS}/imgui_impl_sdlrenderer3.cpp"
)
target_include_directories(TASImGui PRIVATE Sources/CImGuiHost/include "${IMGUI_BACKENDS}" "${IMGUI_CORE}")
target_link_libraries(TASImGui PRIVATE TASImGuiSession)

include(CTest)
if(BUILD_TESTING)
    add_executable(TASImGuiMovieTests Tests/MovieTests.cpp)
    target_link_libraries(TASImGuiMovieTests PRIVATE TASImGuiSession)
    add_test(NAME TASImGuiMovieFormats COMMAND TASImGuiMovieTests)
endif()
