# Builds only to obtain the 2nd-stage bootloader of the E-Ink 4 Plus (kiban design/006 §9). The app is a stub.
cmake_minimum_required(VERSION 3.22)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(plus_bootloader)
