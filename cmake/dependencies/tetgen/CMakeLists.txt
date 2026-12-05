cmake_minimum_required(VERSION 3.28)
project(RuzinoTetGenSDK LANGUAGES CXX)

add_subdirectory("${TETGEN_SOURCE_DIR}" tetgen)

if(MSVC)
    # Match the upstream -O0 setting for exact geometric predicates.
    set_property(SOURCE "${TETGEN_SOURCE_DIR}/predicates.cxx"
        DIRECTORY "${TETGEN_SOURCE_DIR}" PROPERTY COMPILE_OPTIONS /Od)
endif()
