cmake_minimum_required(VERSION 3.28)
project(RuzinoRenderAddons LANGUAGES C CXX)

include(GNUInstallDirs)

add_library(ArHosekSkyModel STATIC "${HOSEK_SOURCE_DIR}/ArHosekSkyModel.c")
target_include_directories(ArHosekSkyModel INTERFACE
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/ArHosek>")
if(UNIX)
    target_link_libraries(ArHosekSkyModel PUBLIC m)
endif()

add_library(ImGuiColorTextEdit STATIC "${TEXT_EDITOR_SOURCE_DIR}/TextEditor.cpp")
target_compile_features(ImGuiColorTextEdit PRIVATE cxx_std_20)
target_compile_definitions(ImGuiColorTextEdit PRIVATE
    IMGUI_USER_CONFIG="imgui_user_config.h"
    NOMINMAX
)
target_include_directories(ImGuiColorTextEdit PRIVATE
    "${IMGUI_SOURCE_DIR}" "${RUZINO_SOURCE_DIR}/external/user_imgui")
target_include_directories(ImGuiColorTextEdit INTERFACE
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")

add_library(ImGuizmo STATIC imguizmo.cpp)
target_compile_features(ImGuizmo PRIVATE cxx_std_20)
target_compile_definitions(ImGuizmo PRIVATE
    IMGUI_USER_CONFIG="imgui_user_config.h" BUILD_GUI_MODULE NOMINMAX)
target_include_directories(ImGuizmo PRIVATE
    "${IMGUIZMO_SOURCE_DIR}/src" "${IMGUI_SOURCE_DIR}"
    "${RUZINO_SOURCE_DIR}/external/user_imgui"
    "${RUZINO_SOURCE_DIR}/source/Editor/GUI/include")

add_library(ImGuiNodeEditor STATIC
    "${NODE_EDITOR_SOURCE_DIR}/imgui_node_editor.cpp"
    "${NODE_EDITOR_SOURCE_DIR}/imgui_node_editor_api.cpp"
    "${NODE_EDITOR_SOURCE_DIR}/imgui_canvas.cpp"
    "${NODE_EDITOR_SOURCE_DIR}/crude_json.cpp")
target_compile_features(ImGuiNodeEditor PRIVATE cxx_std_20)
target_compile_definitions(ImGuiNodeEditor PRIVATE
    IMGUI_USER_CONFIG="imgui_user_config.h" NOMINMAX)
if(WIN32)
    target_compile_definitions(ImGuiNodeEditor PRIVATE
        "IMGUI_NODE_EDITOR_API=__declspec(dllexport)")
endif()
target_include_directories(ImGuiNodeEditor PRIVATE
    "${IMGUI_SOURCE_DIR}" "${RUZINO_SOURCE_DIR}/external/user_imgui")

set_target_properties(ArHosekSkyModel ImGuiColorTextEdit ImGuizmo ImGuiNodeEditor PROPERTIES
    POSITION_INDEPENDENT_CODE ON)
install(TARGETS ArHosekSkyModel ImGuiColorTextEdit ImGuizmo ImGuiNodeEditor EXPORT RuzinoRenderAddonsTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(EXPORT RuzinoRenderAddonsTargets NAMESPACE RuzinoDeps::
    FILE RuzinoRenderAddonsConfig.cmake
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/RuzinoRenderAddons")
install(FILES "${HOSEK_SOURCE_DIR}/ArHosekSkyModel.h"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/ArHosek")
install(FILES "${TEXT_EDITOR_SOURCE_DIR}/TextEditor.h"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/ImGuiColorTextEdit")
install(FILES "${IMGUIZMO_SOURCE_DIR}/src/ImGuizmo.h"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/ImGuizmo")
install(FILES "${NODE_EDITOR_SOURCE_DIR}/imgui_node_editor.h"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/ImGuiNodeEditor")
install(FILES "${HOSEK_SOURCE_DIR}/README.txt"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/ArHosekSkyModel")
install(FILES "${TEXT_EDITOR_SOURCE_DIR}/LICENSE"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/ImGuiColorTextEdit")
install(FILES "${IMGUIZMO_SOURCE_DIR}/LICENSE"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/ImGuizmo")
install(FILES "${NODE_EDITOR_SOURCE_DIR}/LICENSE"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/ImGuiNodeEditor")
