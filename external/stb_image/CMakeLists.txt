cmake_minimum_required(VERSION 3.28)
project(RuzinoStbSDK LANGUAGES CXX)

include(GNUInstallDirs)

add_library(stb_image STATIC stb/stb_impl.cpp)
set_target_properties(stb_image PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(stb_image
    PRIVATE "${STB_SOURCE_DIR}" "${STB_RESIZE_SOURCE_DIR}"
    INTERFACE
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
        "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/stb>"
)

install(TARGETS stb_image EXPORT stbTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
install(EXPORT stbTargets NAMESPACE stb:: FILE stbConfig.cmake
    DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/stb"
)
install(FILES
    "${STB_SOURCE_DIR}/stb_image.h"
    "${STB_RESIZE_SOURCE_DIR}/stb_image_resize2.h"
    "${STB_SOURCE_DIR}/stb_image_write.h"
    DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/stb"
)
install(FILES "${STB_SOURCE_DIR}/LICENSE" DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/stb")
install(FILES "${STB_RESIZE_SOURCE_DIR}/LICENSE"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/stb_image_resize"
)
