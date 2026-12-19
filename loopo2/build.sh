#!/bin/bash
# Configure and build Loopo2 with CMake + Ninja. Never installs unless asked.
#
#   ./build.sh                 Debug build of the plugin, tools and tests
#   ./build.sh --release       Release build (build-release/)
#   ./build.sh --test          build, then run all tests (ctest)
#   ./build.sh --install       also copy Loopo2.component/.vst3 into ~/Library/Audio/Plug-Ins
#   ./build.sh --xcode         generate an Xcode project in build-xcode/ (doesn't build)
#
# Outputs: build/Loopo2_artefacts/<Config>/{AU/Loopo2.component,VST3/Loopo2.vst3,Standalone/Loopo2.app}
#          build/loopo2-render_artefacts/... etc. (see `./build.sh` output)

set -euo pipefail
cd "$(dirname "$0")"

CONFIG=Debug
DIR=build
RUN_TESTS=0
INSTALL=OFF

for arg in "$@"; do
  case "$arg" in
    --release) CONFIG=Release; DIR=build-release ;;
    --test)    RUN_TESTS=1 ;;
    --install) INSTALL=ON ;;
    --xcode)
      cmake -S . -B build-xcode -G Xcode
      echo "Open build-xcode/Loopo2.xcodeproj"
      exit 0 ;;
    *) echo "unknown option $arg" >&2; exit 2 ;;
  esac
done

cmake -S . -B "$DIR" -G Ninja -DCMAKE_BUILD_TYPE="$CONFIG" -DLOOPO2_INSTALL="$INSTALL"
cmake --build "$DIR"

echo "== Built ($CONFIG):"
ls -d "$DIR"/Loopo2_artefacts/"$CONFIG"/*/Loopo2.* 2>/dev/null || true
ls "$DIR"/loopo2-*_artefacts/"$CONFIG"/loopo2-* 2>/dev/null || true

if [ "$RUN_TESTS" = 1 ]; then
  (cd "$DIR" && ctest --output-on-failure)
fi
