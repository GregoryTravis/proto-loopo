#!/bin/bash
# Configure and build Loopo2 with CMake + Ninja. Never installs unless asked.
# Every build is optimized (Release). Dev and release builds differ only in
# the plugin's identity:
#
#   dev      "Loopo2Dev", AU aumu Lp2D Mrtl, com.mrt.loopo2dev   (build/)
#   release  "Loopo2",    AU aumu Lop2 Mrtl, com.mrt.loopo2      (build-release/)
#
# so installing a dev build never touches an installed Loopo2.
#
#   ./build.sh                 dev build of the plugin, tools and tests
#   ./build.sh --release       release build
#   ./build.sh --debug         unoptimized dev build with assertions, for a
#                              debugger (build-debug/)
#   ./build.sh --test          ... then run the whole test suite (ctest):
#                              unit tests, golden renders built-in and through
#                              the real AU (registered in-process, not
#                              installed) and VST3, and the start-offset test
#   ./build.sh --install       also copy the .component/.vst3 into ~/Library/Audio/Plug-Ins
#   ./build.sh --auval         run Apple's AU validator (auval -strict) on the
#                              *installed* plugin of this identity (auval can't
#                              see uninstalled AUs); combine with --install
#   ./build.sh --xcode         generate an Xcode project in build-xcode/ (doesn't build)
#
# Outputs: <dir>/Loopo2_artefacts/<Config>/{AU,VST3,Standalone}/
#          <dir>/loopo2-*_artefacts/<Config>/ (CLI tools)

set -euo pipefail
cd "$(dirname "$0")"

CONFIG=Release
IDENTITY=dev
DIR=build
RUN_TESTS=0
RUN_AUVAL=0
INSTALL=OFF

for arg in "$@"; do
  case "$arg" in
    --release) IDENTITY=release; DIR=build-release ;;
    --debug)   CONFIG=Debug; DIR=build-debug ;;
    --test)    RUN_TESTS=1 ;;
    --install) INSTALL=ON ;;
    --auval)   RUN_AUVAL=1 ;;
    --xcode)
      cmake -S . -B build-xcode -G Xcode -DLOOPO2_IDENTITY=dev
      echo "Open build-xcode/Loopo2.xcodeproj"
      exit 0 ;;
    *) echo "unknown option $arg" >&2; exit 2 ;;
  esac
done

if [ "$IDENTITY" = release ]; then NAME=Loopo2; CODE=Lop2; else NAME=Loopo2Dev; CODE=Lp2D; fi

cmake -S . -B "$DIR" -G Ninja -DCMAKE_BUILD_TYPE="$CONFIG" -DLOOPO2_IDENTITY="$IDENTITY" -DLOOPO2_INSTALL="$INSTALL"
cmake --build "$DIR"

echo "== Built $NAME ($CONFIG):"
ls -d "$DIR"/Loopo2_artefacts/"$CONFIG"/*/"$NAME".* 2>/dev/null || true

if [ "$RUN_TESTS" = 1 ]; then
  (cd "$DIR" && ctest --output-on-failure -j "$(sysctl -n hw.ncpu)")
fi

if [ "$RUN_AUVAL" = 1 ]; then
  if [ ! -d "$HOME/Library/Audio/Plug-Ins/Components/$NAME.component" ]; then
    echo "auval: $NAME isn't installed; add --install" >&2
    exit 1
  fi
  if ! auval -a 2>/dev/null | grep -q "aumu $CODE Mrtl"; then
    echo "auval: the system hasn't registered $NAME yet. Wait a moment, or run" >&2
    echo "       killall -9 AudioComponentRegistrar   (it restarts by itself), then retry." >&2
    exit 1
  fi
  auval -strict -v aumu "$CODE" Mrtl
fi
