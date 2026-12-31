#!/usr/bin/env bash
# Packs AppDir/ (from build-linux-release-into-appdir.sh) with its Qt libraries into Doodlebold-<version>-x86_64.AppImage.
# Needs QT_ROOT_DIR, the Qt that the release was built with.
set -euo pipefail
cd "$(dirname "$0")/.."

# linuxdeploy at pinned releases, not "continuous", so the package doesn't change under us.
LINUXDEPLOY_URL=https://github.com/linuxdeploy/linuxdeploy/releases/download/1-alpha-20251107-1/linuxdeploy-x86_64.AppImage
LINUXDEPLOY_QT_URL=https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/1-alpha-20250213-1/linuxdeploy-plugin-qt-x86_64.AppImage
# Their SHA-256, so a file changed on the server (a release replaced, an account taken over) stops the build before it runs.
# linuxdeploy's is the digest GitHub publishes for that release's file. GitHub publishes none for the Qt plugin's release, so
# its value is the file's own as downloaded on 2026-12-20, its size the 12,317,424 bytes GitHub lists for it.
LINUXDEPLOY_SHA256=c20cd71e3a4e3b80c3483cef793cda3f4e990aca14014d23c544ca3ce1270b4d
LINUXDEPLOY_QT_SHA256=15106be885c1c48a021198e7e1e9a48ce9d02a86dd0a1848f00bdbf3c1c92724
# The newest glibc and libstdc++ symbols a program here may ask for: those of Ubuntu 22.04, the oldest system the AppImage starts on.
NEWEST_GLIBC=2.35
NEWEST_GLIBCXX=3.4.30
ICON=AppDir/usr/share/icons/hicolor/256x256/apps/doodlebold.png

export APPIMAGE_EXTRACT_AND_RUN=1
export QMAKE="$QT_ROOT_DIR/bin/qmake"
export EXTRA_PLATFORM_PLUGINS="libqwayland-generic.so;libqwayland-egl.so"
export EXTRA_QT_PLUGINS="wayland-decoration-client;wayland-graphics-integration-client;wayland-shell-integration"

curl -sSLf -o linuxdeploy "$LINUXDEPLOY_URL"
curl -sSLf -o linuxdeploy-plugin-qt "$LINUXDEPLOY_QT_URL"
printf '%s  linuxdeploy\n%s  linuxdeploy-plugin-qt\n' "$LINUXDEPLOY_SHA256" "$LINUXDEPLOY_QT_SHA256" | sha256sum --check --strict
chmod +x linuxdeploy linuxdeploy-plugin-qt

# From the build, not CMakeLists.txt: a release's version is its tag (cmake/Version.cmake).
version=$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' build-linux-release/CMakeCache.txt)
export LDAI_OUTPUT="Doodlebold-$version-x86_64.AppImage"
cp "$ICON" AppDir/doodlebold.png  # appimagetool makes .DirIcon from it

# linuxdeploy's Qt plugin copies every multimedia plugin it finds and takes no list of ones to leave out, so they are out of its
# sight while it packs. Sound needs none (QAudioSink is in Qt Multimedia itself), and Qt's would bring FFmpeg and Qt Quick along.
multimedia_plugins="$QT_ROOT_DIR/plugins/multimedia"
mv "$multimedia_plugins" "$multimedia_plugins-left-out"
trap 'mv "$multimedia_plugins-left-out" "$multimedia_plugins"' EXIT

./linuxdeploy --appdir AppDir --plugin qt --desktop-file AppDir/usr/share/applications/doodlebold.desktop \
  --icon-file "$ICON" --output appimage

# The animation's sound plays through Qt Multimedia: 0.1.53 shipped without it, and played no sound.
[ -n "$(find AppDir -name libQt6Multimedia.so.6)" ] || { echo "The AppImage has no libQt6Multimedia.so.6" >&2; exit 1; }
# THIRD-PARTY-NOTICES.txt doesn't list FFmpeg's libraries, so a package that holds them can't go out.
ffmpeg=$(find AppDir -name 'libavcodec.so*' -o -name libffmpegmediaplugin.so)
[ -z "$ffmpeg" ] || { echo "The AppImage holds FFmpeg: $ffmpeg" >&2; exit 1; }

# The AppImage takes glibc and libstdc++ from the system it runs on, so a file that asks for a newer one wouldn't start there.
newest_asked_for() {  # <GLIBC or GLIBCXX>, over every program and library in the package
  { find AppDir -type f -exec objdump -p {} + 2>/dev/null || true; } | sed -n "s/.* $1_\([0-9][0-9.]*\)\$/\1/p" | sort -Vu | tail -n 1
}
check_newest() {  # <GLIBC or GLIBCXX> <the newest version allowed>
  local newest
  newest=$(newest_asked_for "$1")
  [ -n "$newest" ] || { echo "No file in the AppImage names a $1 version: the check read nothing" >&2; exit 1; }
  [ "$(printf '%s\n%s\n' "$newest" "$2" | sort -V | tail -n 1)" = "$2" ] ||
    { echo "The AppImage needs $1_$newest, newer than Ubuntu 22.04's $2" >&2; exit 1; }
}
check_newest GLIBC "$NEWEST_GLIBC"
check_newest GLIBCXX "$NEWEST_GLIBCXX"
