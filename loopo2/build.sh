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
#   ./build.sh --intel         build for Intel (x86_64) instead of Apple Silicon
#   ./build.sh --universal     build for both (takes about twice as long)
#                              (switching architecture rebuilds everything)
#   ./build.sh --test          ... then run the whole test suite (ctest):
#                              unit tests, golden renders built-in and through
#                              the real AU (registered in-process, not
#                              installed) and VST3, and the start-offset test
#   ./build.sh --install       also copy the .component/.vst3 into ~/Library/Audio/Plug-Ins
#   ./build.sh --auval         run Apple's AU validator (auval -strict) on the
#                              *installed* plugin of this identity (auval can't
#                              see uninstalled AUs); combine with --install
#   ./build.sh --no-diagnostics  build with the glitch log compiled out (as if
#                              kDiagnosticsCompiledIn were false), into <dir>-nodiag/
#                              (see performance-config.md)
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
ARCHS=arm64
EXTRA_CXX_FLAGS=

for arg in "$@"; do
  case "$arg" in
    --release) IDENTITY=release; DIR=build-release ;;
    --debug)   CONFIG=Debug; DIR=build-debug ;;
    --test)    RUN_TESTS=1 ;;
    --install) INSTALL=ON ;;
    --auval)   RUN_AUVAL=1 ;;
    --intel)   ARCHS=x86_64 ;;
    --universal) ARCHS="arm64;x86_64" ;;
    --no-diagnostics) EXTRA_CXX_FLAGS="-DLOOPO2_DIAGNOSTICS=0"; NODIAG=1 ;;
    --xcode)
      cmake -S . -B build-xcode -G Xcode -DLOOPO2_IDENTITY=dev
      echo "Open build-xcode/Loopo2.xcodeproj"
      exit 0 ;;
    *) echo "unknown option $arg" >&2; exit 2 ;;
  esac
done

# On Apple Silicon, CMake and Ninja should be native: under Rosetta,
# everything they start (the compiler too) gets Intel slices. (Compiles go
# through Tools/arm64-launch.sh anyway; this is just a heads-up.)
if [ "$(uname -m)" = arm64 ]; then
  for tool in cmake ninja; do
    if ! file -L "$(command -v "$tool")" | grep -q arm64; then
      echo "warning: $(command -v "$tool") isn't an Apple Silicon build (it runs under Rosetta)" >&2
    fi
  done
fi

if [ "${NODIAG:-0}" = 1 ]; then DIR="$DIR-nodiag"; fi
if [ "$IDENTITY" = release ]; then NAME=Loopo2; CODE=Lop2; else NAME=Loopo2Dev; CODE=Lp2D; fi


# Never install while Logic is running: it keeps the old plugin loaded until
# it restarts, and replacing a loaded binary can crash it. Quitting Logic is
# up to the user; this script never stops it.
if [ "$INSTALL" = ON ] && pgrep -qf '/Logic Pro[^/]*\.app/Contents/MacOS/'; then
  echo "Logic is running: quit it first, then run the install again. (Nothing was installed.)" >&2
  exit 1
fi

cmake -S . -B "$DIR" -G Ninja -DCMAKE_BUILD_TYPE="$CONFIG" -DLOOPO2_IDENTITY="$IDENTITY" \
      -DLOOPO2_INSTALL="$INSTALL" -DCMAKE_OSX_ARCHITECTURES="$ARCHS" -DCMAKE_CXX_FLAGS="$EXTRA_CXX_FLAGS"
cmake --build "$DIR"

echo "== Built $NAME ($CONFIG, $ARCHS):"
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
    echo "       killall -9 -u \$(id -un) AudioComponentRegistrar   (it restarts by itself), then retry." >&2
    exit 1
  fi
  if ! auval -strict -v aumu "$CODE" Mrtl; then
    echo "auval failed. If it says it can't open the component right after a reinstall" >&2
    echo "(e.g. an Intel build was installed before), macOS's component cache is stale: run" >&2
    echo "       killall -9 -u \$(id -un) AudioComponentRegistrar   (it restarts by itself), then retry." >&2
    exit 1
  fi
fi
