#!/bin/sh
# Compiler/linker launcher (see CMakeLists.txt): runs the command as arm64,
# so Xcode's universal clang runs natively even when started by the Intel
# CMake/Ninja (which would otherwise start its Intel half under Rosetta).
exec arch -arm64 "$@"
