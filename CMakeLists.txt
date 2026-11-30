cmake_minimum_required(VERSION 3.16.0)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# Versjonen settes her. Git-hashen kommer fra scripts/git_version.py, fordi PlatformIO ikke
# alltid kjører CMake (og ESP-IDFs egen git describe) på nytt etter en ny commit.
# OTA godtar bare filer med samme prosjektnavn. Ikke endre navnet på kort som er i drift.
project(remote-io VERSION 0.1.0)
