#!/usr/bin/env bash
# Installs what the Linux presets need to build and test Doodlebold with Clang and LLD, in a fedora:44 container, as root.
# Clang's version is Fedora 44's own, 22. compiler-rt holds the sanitizers, and elfutils names the functions in their reports
# (tools/sanitizer-symbolizer). clang brings gcc-c++ in itself, for GCC's C++ library, which it builds with here.
set -euo pipefail

dnf install -y --setopt=install_weak_deps=False cmake ninja-build clang lld compiler-rt elfutils git python3 \
  qt6-qtbase-devel qt6-qtsvg-devel qt6-qtwayland-devel qt6-qtmultimedia-devel mesa-libGL-devel mesa-dri-drivers gtest-devel \
  gmock-devel libjpeg-turbo-devel wayland-devel wayland-protocols-devel xorg-x11-server-Xvfb xvfb-run rpm-build
