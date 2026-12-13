#!/usr/bin/env bash
# Builds a universal (Apple Silicon + Intel) macOS installer for FakePiano:
#   build/pkg/FakePiano-<version>-universal.pkg
# It installs only the plug-ins:
#   /Library/Audio/Plug-Ins/VST3/FakePiano.vst3
#   /Library/Audio/Plug-Ins/CLAP/FakePiano.clap
#   /Library/Audio/Plug-Ins/Components/FakePiano.component (AU, for Logic Pro)
#
# Usage: scripts/make-pkg.sh [--skip-build]
#   JOBS=3 limits parallel compile jobs.
#
# The plug-ins get an ad-hoc signature and the package is unsigned until there
# is a Developer ID to sign and notarize with. Files installed from a .pkg don't
# get the download quarantine flag, so DAWs load them without per-plugin warnings.
set -euo pipefail

cd "$(dirname "$0")/.."

NAME="FakePiano"
TARGET="FakePiano"
PKG_ID="com.openfeltlab.fakepiano.pkg"
VERSION="$(sed -n 's/^project([A-Za-z]* VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)"
BUILD_DIR="build/universal"
BUNDLES="$BUILD_DIR/${TARGET}_artefacts/Release"
OUT_DIR="build/pkg"
STAGE="$OUT_DIR/stage"
PKG_NAME="${NAME// /-}-$VERSION-universal.pkg"

CMAKE="$(command -v cmake || echo /Applications/CMake.app/Contents/bin/cmake)"

if [[ "${1:-}" != "--skip-build" ]]; then
  "$CMAKE" -S . -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release "-DCMAKE_OSX_ARCHITECTURES=arm64;x86_64"
  "$CMAKE" --build "$BUILD_DIR" --config Release --target "${TARGET}_VST3" "${TARGET}_CLAP" "${TARGET}_AU" \
    --parallel "${JOBS:-$(sysctl -n hw.ncpu)}"
fi

rm -rf "$OUT_DIR"
mkdir -p "$STAGE/Library/Audio/Plug-Ins/VST3" "$STAGE/Library/Audio/Plug-Ins/CLAP" "$STAGE/Library/Audio/Plug-Ins/Components"
cp -R "$BUNDLES/VST3/$NAME.vst3" "$STAGE/Library/Audio/Plug-Ins/VST3/"
cp -R "$BUNDLES/CLAP/$NAME.clap" "$STAGE/Library/Audio/Plug-Ins/CLAP/"
cp -R "$BUNDLES/AU/$NAME.component" "$STAGE/Library/Audio/Plug-Ins/Components/"

for bundle in "$STAGE/Library/Audio/Plug-Ins/VST3/$NAME.vst3" "$STAGE/Library/Audio/Plug-Ins/CLAP/$NAME.clap" "$STAGE/Library/Audio/Plug-Ins/Components/$NAME.component"; do
  bin="$bundle/Contents/MacOS/$NAME"
  # Both architectures must be present, or Intel (or Apple Silicon) users get a plug-in that won't load.
  archs="$(lipo -archs "$bin")"
  [[ "$archs" == *arm64* && "$archs" == *x86_64* ]] || { echo "error: $bin has only: $archs" >&2; exit 1; }
  plist_version="$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$bundle/Contents/Info.plist")"
  [[ "$plist_version" == "$VERSION" ]] || { echo "error: $bundle is $plist_version, CMakeLists.txt says $VERSION" >&2; exit 1; }
  xattr -cr "$bundle"
  codesign --force --deep --sign - "$bundle"
  codesign --verify --deep --strict "$bundle"
done

# Without this, Installer may "relocate" the plug-ins to wherever an older copy
# with the same bundle ID lives (for example ~/Library or build), and may skip
# reinstalling the same or an older version.
pkgbuild --analyze --root "$STAGE" "$OUT_DIR/components.plist" >/dev/null
i=0
while /usr/libexec/PlistBuddy -c "Print :$i" "$OUT_DIR/components.plist" >/dev/null 2>&1; do
  plutil -replace "$i.BundleIsRelocatable" -bool NO "$OUT_DIR/components.plist"
  plutil -replace "$i.BundleIsVersionChecked" -bool NO "$OUT_DIR/components.plist"
  i=$((i + 1))
done

# Every installer replaces the old version (rule 3591c5abc88a): after installing into /Library,
# remove this plugin's own older bundles from the user's ~/Library/Audio/Plug-Ins (test builds,
# hand copies) so a DAW can't load the old one, then make macOS re-read its AU list. The names
# are the ones this package installs, so nothing else is touched.
SCRIPTS="$OUT_DIR/scripts"
rm -rf "$SCRIPTS"
mkdir -p "$SCRIPTS"
{
  echo '#!/bin/sh'
  echo 'user=$(stat -f %Su /dev/console 2>/dev/null)'
  echo 'if [ -n "$user" ] && [ "$user" != "root" ]; then'
  echo '  home=$(dscl . -read "/Users/$user" NFSHomeDirectory 2>/dev/null | awk '"'"'{print $2}'"'"')'
  echo '  if [ -n "$home" ] && [ -d "$home/Library/Audio/Plug-Ins" ]; then'
  (cd "$STAGE/Library/Audio/Plug-Ins" && find . -mindepth 2 -maxdepth 2 \( -name '*.vst3' -o -name '*.clap' -o -name '*.component' -o -name '*.vst' \)) |
    sed 's|^\./||' | while IFS= read -r rel; do
      printf '    rm -rf "$home/Library/Audio/Plug-Ins/%s"\n' "$rel"
    done
  echo '  fi'
  echo 'fi'
  echo 'killall -9 AudioComponentRegistrar >/dev/null 2>&1 || true'
  echo 'exit 0'
} > "$SCRIPTS/postinstall"
chmod +x "$SCRIPTS/postinstall"

pkgbuild \
  --root "$STAGE" \
  --component-plist "$OUT_DIR/components.plist" \
  --identifier "$PKG_ID.plugins" \
  --version "$VERSION" \
  --install-location / \
  --scripts "$SCRIPTS" \
  "$OUT_DIR/plugins.pkg" >/dev/null

cat > "$OUT_DIR/distribution.xml" <<EOF
<?xml version="1.0" encoding="utf-8"?>
<installer-gui-script minSpecVersion="2">
  <title>$NAME $VERSION</title>
  <options customize="never" require-scripts="false" hostArchitectures="arm64,x86_64"/>
  <domains enable_localSystem="true" enable_anywhere="false" enable_currentUserHome="false"/>
  <volume-check>
    <allowed-os-versions><os-version min="11.0"/></allowed-os-versions>
  </volume-check>
  <choices-outline>
    <line choice="plugins"/>
  </choices-outline>
  <choice id="plugins" title="$NAME (VST3 + CLAP + AU)">
    <pkg-ref id="$PKG_ID.plugins"/>
  </choice>
  <pkg-ref id="$PKG_ID.plugins" version="$VERSION" onConclusion="none">plugins.pkg</pkg-ref>
</installer-gui-script>
EOF

productbuild \
  --distribution "$OUT_DIR/distribution.xml" \
  --package-path "$OUT_DIR" \
  --identifier "$PKG_ID" \
  --version "$VERSION" \
  "$OUT_DIR/$PKG_NAME" >/dev/null

rm -rf "$STAGE" "$OUT_DIR/plugins.pkg" "$OUT_DIR/components.plist" "$OUT_DIR/distribution.xml"
echo "Created $OUT_DIR/$PKG_NAME"
