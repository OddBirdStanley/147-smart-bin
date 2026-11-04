# smartbin - ESP-IDF project for the smart recycling bin.
# Pinned ESP-IDF: v5.5.6 (see scripts/idf-build.sh and firmware/README.md).
cmake_minimum_required(VERSION 3.16)

# sdkconfig.defaults first, then the git-ignored sdkconfig.secrets (WiFi
# credentials) when it exists; later files win. Defaults only apply when
# sdkconfig is (re)generated: after creating or editing sdkconfig.secrets,
# delete firmware/sdkconfig so the values are picked up.
set(SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults")
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.secrets")
    list(APPEND SDKCONFIG_DEFAULTS "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.secrets")
endif()

set(PROJECT_VER "0.1.0")

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(smartbin)
