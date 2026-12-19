#!/bin/bash
# Configure and build Loopo2 with CMake + Ninja. Never installs unless asked.
#
#   ./build.sh                 Debug build of the plugin, tools and tests
#   ./build.sh --release       Release build (build-release/)
#   ./build.sh --test          build, then run the whole test suite (ctest):
#                              unit tests, golden renders built-in and through
#                              the real AU (registered in-process, not
#                              installed) and VST3, and the start-offset test
#   ./build.sh --install       also copy Loopo2.component/.vst3 into ~/Library/Audio/Plug-Ins
#   ./build.sh --auval         run Apple's AU validator (auval -strict) on the
#                              *installed* Loopo2 (auval can't see uninstalled
#                              AUs); combine with --install to install first
#   ./build.sh --xcode         generate an Xcode project in build-xcode/ (doesn't build)
#
# Outputs: build/Loopo2_artefacts/<Config>/{AU/Loopo2.component,VST3/Loopo2.vst3,Standalone/Loopo2.app}
#          build/loopo2-render_artefacts/... etc. (see `./build.sh` output)

set -euo pipefail
cd "$(dirname "$0")"

CONFIG=Debug
DIR=build
RUN_TESTS=0
RUN_AUVAL=0
INSTALL=OFF

for arg in "$@"; do
  case "$arg" in
    --release) CONFIG=Release; DIR=build-release ;;
    --test)    RUN_TESTS=1 ;;
    --install) INSTALL=ON ;;
    --auval)   RUN_AUVAL=1 ;;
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

if [ "$RUN_AUVAL" = 1 ]; then
  if [ ! -d "$HOME/Library/Audio/Plug-Ins/Components/Loopo2.component" ]; then
    echo "auval: Loopo2 isn't installed; run with --install --auval" >&2
    exit 1
  fi
  if ! auval -a 2>/dev/null | grep -q 'aumu Lop2 Mrtl'; then
    echo "auval: the system hasn't registered Loopo2 yet. Wait a moment, or run" >&2
    echo "       killall -9 AudioComponentRegistrar   (it restarts by itself), then retry." >&2
    exit 1
  fi
  auval -strict -v aumu Lop2 Mrtl
fi
