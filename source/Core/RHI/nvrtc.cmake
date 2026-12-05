set(CUDA_NVRTC_ENABLED 1)
set(nvrtc_include_dirs
    "${RUZINO_OPTIX_INCLUDE_DIR}"
    "${CMAKE_CURRENT_LIST_DIR}/include/RHI/internal/optix"
    "${GLM_INCLUDE_DIR}"
    ${CMAKE_CUDA_TOOLKIT_INCLUDE_DIRECTORIES}
)
foreach(dir IN LISTS CMAKE_CUDA_TOOLKIT_INCLUDE_DIRECTORIES)
    if(IS_DIRECTORY "${dir}/cuda/std")
        list(APPEND nvrtc_include_dirs "${dir}/cuda/std")
    endif()
endforeach()
list(REMOVE_ITEM nvrtc_include_dirs "")
list(JOIN nvrtc_include_dirs "\", \\\n  \"" nvrtc_include_entries)
set(OptiX_ABSOLUTE_INCLUDE_DIRS "\\\n  \"${nvrtc_include_entries}\"")

  # NVRTC include paths relative to the sample path
set(OptiX_RELATIVE_INCLUDE_DIRS "\\
  \"include\", \\
  \".\", ")

set(CUDA_NVRTC_FLAGS -std=c++20 -arch compute_75 -lineinfo -use_fast_math -default-device -rdc true -D__x86_64 -D__CUDACC_RTC__ CACHE STRING "Semi-colon delimit multiple arguments." FORCE)
mark_as_advanced(CUDA_NVRTC_FLAGS)

# Build a null-terminated option list for NVRTC
set(CUDA_NVRTC_OPTIONS)
foreach(flag ${CUDA_NVRTC_FLAGS})
  set(CUDA_NVRTC_OPTIONS "${CUDA_NVRTC_OPTIONS} \\\n  \"${flag}\",")
endforeach()
set(CUDA_NVRTC_OPTIONS "${CUDA_NVRTC_OPTIONS}")

message( "list dir: ${CMAKE_CURRENT_LIST_DIR}")
message( "source dir: ${CMAKE_CURRENT_SOURCE_DIR}")

configure_file(${CMAKE_CURRENT_LIST_DIR}/source/nvrtc_config.h.in
    ${CMAKE_CURRENT_SOURCE_DIR}/source/nvrtc_config.h @ONLY)

