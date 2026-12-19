#!/bin/bash
# Regenerate the Xcode project from Loopo.jucer and build the plugin locally,
# WITHOUT installing it into ~/Library/Audio/Plug-Ins.
#
# Usage: ./no-install-build.sh [Debug|Release] [scheme]
#   defaults: Debug, "Loopo - All"
#   schemes:  "Loopo - All", "Loopo - AU", "Loopo - VST3", "Loopo - Standalone Plugin"
#
# Output goes to Builds/MacOSX/build/<config>/SamplerPlugin.{component,vst3,app}
#
# How it avoids installing: the generated Xcode project has a post-build script
# that rm -rf's and replaces ~/Library/Audio/Plug-Ins/.../SamplerPlugin.* .
# It writes to ${HOME}, so we pass HOME=<temp dir> as a build setting. The JUCE
# module paths are also $(HOME)/JUCE/modules, so the temp dir gets a JUCE
# symlink pointing at the real ~/JUCE.

set -euo pipefail

CONFIG="${1:-Debug}"
SCHEME="${2:-Loopo - All}"

REPO="$(cd "$(dirname "$0")" && pwd)"
JUCE_DIR="$HOME/JUCE"
PROJUCER="$JUCE_DIR/Projucer.app/Contents/MacOS/Projucer"

FAKE_HOME="$(mktemp -d -t loopo-build-home)"
trap 'rm -rf "$FAKE_HOME"' EXIT
ln -s "$JUCE_DIR" "$FAKE_HOME/JUCE"

echo "== Regenerating Xcode project"
"$PROJUCER" --resave "$REPO/Loopo.jucer"

echo "== Building $SCHEME ($CONFIG), not installing"
cd "$REPO/Builds/MacOSX"
xcodebuild -project Loopo.xcodeproj \
           -scheme "$SCHEME" \
           -configuration "$CONFIG" \
           HOME="$FAKE_HOME" \
           build

echo "== Built:"
ls -d "$REPO/Builds/MacOSX/build/$CONFIG"/SamplerPlugin.*
