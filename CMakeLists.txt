# Copyright (c) Zorro DJ, Northern Italy
# SPDX-License-Identifier: GPL-2.0-or-later

cmake_minimum_required(VERSION 3.16)
project(undisk C CXX)

include(GNUInstallDirs)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

# --- vendored ADFlib (LGPL-2.1) ---
set(ADFLIB_DIR ${CMAKE_CURRENT_SOURCE_DIR}/ADFlib)
add_subdirectory(${ADFLIB_DIR} ADFlib-build EXCLUDE_FROM_ALL)

# --- vendored xDMS (public domain) ---
file(GLOB DMS_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/dms/*.cpp)
add_library(undisk_dms STATIC ${DMS_SOURCES})
target_include_directories(undisk_dms PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/dms)

# --- libipf (native IPF decoder, needed only by ipf2adf) ---
set(IPFLIB_DIR ${CMAKE_CURRENT_SOURCE_DIR}/libipf)
if(EXISTS ${IPFLIB_DIR}/CMakeLists.txt)
  add_subdirectory(${IPFLIB_DIR} libipf-build EXCLUDE_FROM_ALL)
  set(HAVE_LIBIPF 1)
endif()

# --- the tool ---
set(UNDISK_SOURCES src/undisk.c)
if(HAVE_LIBIPF)
  list(APPEND UNDISK_SOURCES src/ipf2adf/ipf2adf.c src/ipf2adf/ipf2adf_util.c)
endif()
add_executable(undisk ${UNDISK_SOURCES})
if(HAVE_LIBIPF)
  target_compile_definitions(undisk PRIVATE HAVE_IPF2ADF=1)
  target_include_directories(undisk PRIVATE ${IPFLIB_DIR})
  target_link_libraries(undisk PRIVATE ipf)
  target_include_directories(undisk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/ipf2adf)
endif()
target_include_directories(undisk PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/dms
    ${ADFLIB_DIR}/src)
target_link_libraries(undisk PRIVATE adf undisk_dms)

install(TARGETS undisk RUNTIME DESTINATION bin)
install(FILES doc/undisk.1 DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)
