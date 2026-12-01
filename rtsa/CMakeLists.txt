cmake_minimum_required(VERSION 3.16)
project(ces_vlog_rtsa_simulator VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(RTSA_SDK_ROOT "$ENV{RTSA_SDK_ROOT}" CACHE PATH
    "RTSA-Lite package root containing agora_sdk/include and agora_sdk/lib/aarch64")
set(GATEWAY_SDK_ROOT "$ENV{GATEWAY_SDK_ROOT}" CACHE PATH
    "Optional Agora Server Gateway SDK root used only for the fallback binary")

set(COMMON_SOURCES
  src/config.cpp
  src/file_media_source.cpp
  src/jsonl_logger.cpp
  src/main.cpp
)

if(NOT RTSA_SDK_ROOT)
  message(FATAL_ERROR "Set RTSA_SDK_ROOT to the unpacked ARM64 RTSA-Lite package root")
endif()
set(RTSA_INCLUDE_DIR "${RTSA_SDK_ROOT}/agora_sdk/include")
set(RTSA_LIB_DIR "${RTSA_SDK_ROOT}/agora_sdk/lib/aarch64")
if(NOT EXISTS "${RTSA_INCLUDE_DIR}/agora_rtc_api.h")
  message(FATAL_ERROR "RTSA-Lite public header not found below ${RTSA_INCLUDE_DIR}")
endif()
find_library(RTSA_LIBRARY NAMES agora-rtc-sdk PATHS "${RTSA_LIB_DIR}" NO_DEFAULT_PATH REQUIRED)

# Platform-independent CV75 orchestration. The final CV75 executable links this
# library with its BSP implementations of Cv75Platform and N1VisitorClient.
add_library(ces_vlog_cv75_integration STATIC
  platform/cv75/src/cv75_integration.cpp
)
target_include_directories(ces_vlog_cv75_integration PUBLIC
  include
  platform/cv75/include
)
target_compile_options(ces_vlog_cv75_integration PRIVATE
  -Wall -Wextra -Wpedantic
)

add_executable(ces_vlog_rtsa_simulator
  src/rtsa_lite_transport.cpp
  ${COMMON_SOURCES}
)
target_include_directories(ces_vlog_rtsa_simulator PRIVATE include)
target_include_directories(ces_vlog_rtsa_simulator SYSTEM PRIVATE "${RTSA_INCLUDE_DIR}")
target_compile_options(ces_vlog_rtsa_simulator PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(ces_vlog_rtsa_simulator PRIVATE "${RTSA_LIBRARY}" dl pthread m)
set_target_properties(ces_vlog_rtsa_simulator PROPERTIES
  BUILD_RPATH "${RTSA_LIB_DIR}"
  INSTALL_RPATH "$ORIGIN/../lib;${RTSA_LIB_DIR}"
)

if(GATEWAY_SDK_ROOT AND EXISTS "${GATEWAY_SDK_ROOT}/include/rtc/low_level_api/include/IAgoraService.h")
  set(GATEWAY_INCLUDE_DIR "${GATEWAY_SDK_ROOT}/include/rtc/low_level_api/include")
  set(GATEWAY_LIB_DIR "${GATEWAY_SDK_ROOT}/lib")
  set(GATEWAY_LIBRARIES)
  foreach(lib_name agora_rtc_sdk agora-fdkaac agora-ffmpeg agora-soundtouch aosl)
    find_library(GATEWAY_${lib_name}_LIBRARY NAMES ${lib_name}
                 PATHS "${GATEWAY_LIB_DIR}" NO_DEFAULT_PATH REQUIRED)
    list(APPEND GATEWAY_LIBRARIES "${GATEWAY_${lib_name}_LIBRARY}")
  endforeach()

  add_executable(ces_vlog_gateway_simulator
    src/agora_gateway_transport.cpp
    ${COMMON_SOURCES}
  )
  target_include_directories(ces_vlog_gateway_simulator PRIVATE include)
  target_include_directories(ces_vlog_gateway_simulator SYSTEM PRIVATE "${GATEWAY_INCLUDE_DIR}")
  target_compile_options(ces_vlog_gateway_simulator PRIVATE -Wall -Wextra -Wpedantic)
  target_link_libraries(ces_vlog_gateway_simulator PRIVATE ${GATEWAY_LIBRARIES} dl pthread)
  set_target_properties(ces_vlog_gateway_simulator PROPERTIES
    BUILD_RPATH "${GATEWAY_LIB_DIR}"
    INSTALL_RPATH "$ORIGIN/../lib;${GATEWAY_LIB_DIR}"
  )
else()
  message(STATUS "Gateway fallback SDK not provided; fallback binary will not be built")
endif()
