# SPDX-License-Identifier: GPL-3.0-only
cmake_minimum_required(VERSION 3.16)
set(COMPONENTS main esptool_py)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(gridnet_radio C ASM)
