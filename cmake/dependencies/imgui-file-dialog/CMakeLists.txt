cmake_minimum_required(VERSION 3.28)
project(RuzinoImGuiFileDialogSDK LANGUAGES CXX)

include(GNUInstallDirs)

add_library(ImGuiFileDialog STATIC "${IGFD_SOURCE_DIR}/ImGuiFileDialog.cpp")
set_target_properties(ImGuiFileDialog PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_features(ImGuiFileDialog PRIVATE cxx_std_20)
target_include_directories(ImGuiFileDialog PRIVATE
    "${IMGUI_SOURCE_DIR}"
    "${RUZINO_SOURCE_DIR}/external/user_imgui"
    "${RUZINO_SOURCE_DIR}/source/Editor/GUI/include"
    "${CMAKE_INSTALL_PREFIX}/include"
)
target_compile_definitions(ImGuiFileDialog PRIVATE
    IMGUI_USER_CONFIG="imgui_user_config.h"
    CUSTOM_IMGUIFILEDIALOG_CONFIG="GUI/ImGuiFileDialogConfig.h"
    DONT_DEFINE_AGAIN__STB_IMAGE_IMPLEMENTATION
    DONT_DEFINE_AGAIN__STB_IMAGE_RESIZE_IMPLEMENTATION
    NOMINMAX
)
if(MSVC)
    target_compile_definitions(ImGuiFileDialog PRIVATE "IGFD_API=__declspec(dllexport)")
endif()

install(TARGETS ImGuiFileDialog EXPORT ImGuiFileDialogTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
)
install(EXPORT ImGuiFileDialogTargets NAMESPACE ImGuiFileDialog::
    FILE ImGuiFileDialogConfig.cmake DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/ImGuiFileDialog"
)
install(FILES "${IGFD_SOURCE_DIR}/ImGuiFileDialog.h" "${IGFD_SOURCE_DIR}/ImGuiFileDialogConfig.h"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/ImGuiFileDialog"
)
install(FILES "${IGFD_SOURCE_DIR}/LICENSE" DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/ImGuiFileDialog")
