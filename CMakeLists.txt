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

# --- the tool ---
add_executable(undisk src/undisk.c)
target_include_directories(undisk PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/dms
    ${ADFLIB_DIR}/src)
target_link_libraries(undisk PRIVATE adf undisk_dms)

install(TARGETS undisk RUNTIME DESTINATION bin)
install(FILES doc/undisk.1 DESTINATION ${CMAKE_INSTALL_MANDIR}/man1)
