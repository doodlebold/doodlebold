#!/usr/bin/env bash
# Installs what the AppImage build needs on Ubuntu 22.04, besides Qt, which the workflow installs. libpulse0: Qt Multimedia's sound
# output on Linux goes through PulseAudio.
set -euo pipefail

# Clang and LLD come from LLVM's own packages, as Ubuntu 22.04's are version 14. 22 is what Fedora 44 and the Windows build have
# (install-fedora-build-packages.sh, install-windows-llvm.ps1), so every package is made by the same compiler. apt.llvm.org keeps
# only its newest versions: when 22 is gone from there, move all three on together.
LLVM_VERSION=22
LLVM_KEY_FINGERPRINT=6084F3CF814B57C1CF12EFD515CF4D18AF4F7421  # the key apt.llvm.org says its packages are signed with
LLVM_KEYRING=/usr/share/keyrings/apt.llvm.org.asc

WAYLAND_PROTOCOLS_VERSION=1.49  # Ubuntu 22.04's own are too old for cursor-shape-v1 and ext-background-effect-v1

# The file may hold that one key and no other, and the key counts for LLVM's packages alone (signed-by), not for Ubuntu's.
curl -sSLf -o llvm-key.asc https://apt.llvm.org/llvm-snapshot.gpg.key
keys=$(gpg --show-keys --with-colons llvm-key.asc | awk -F: '$1 == "pub" { primary = 1 } $1 == "fpr" && primary { print $10; primary = 0 }')
[ "$keys" = "$LLVM_KEY_FINGERPRINT" ] || { echo "apt.llvm.org's key is not the expected one, but: $keys" >&2; exit 1; }
sudo install -m 644 llvm-key.asc "$LLVM_KEYRING"
echo "deb [signed-by=$LLVM_KEYRING] https://apt.llvm.org/jammy/ llvm-toolchain-jammy-$LLVM_VERSION main" |
  sudo tee /etc/apt/sources.list.d/llvm.list

sudo apt-get update
# Clang builds with the newest GCC library it finds: 12's, whose symbols Ubuntu 22.04's own libstdc++ has (package-appimage.sh checks).
sudo apt-get install -y "clang-$LLVM_VERSION" "lld-$LLVM_VERSION" libstdc++-12-dev ninja-build meson \
  libjpeg-turbo8-dev libwayland-dev libgl1-mesa-dev libxkbcommon-dev libxcb-cursor0 libfuse2 file libpulse0

curl -sSL -o wp.tar.xz "https://gitlab.freedesktop.org/wayland/wayland-protocols/-/releases/$WAYLAND_PROTOCOLS_VERSION/downloads/wayland-protocols-$WAYLAND_PROTOCOLS_VERSION.tar.xz"
tar xf wp.tar.xz
meson setup wp-build "wayland-protocols-$WAYLAND_PROTOCOLS_VERSION" --prefix=/usr -Dtests=false
sudo meson install -C wp-build

# The programs' names there have no version on them, as the presets ask for them. The path counts from the job's
# next step on, which checks that this version is the one found: the runner has older ones of its own.
echo "/usr/lib/llvm-$LLVM_VERSION/bin" >> "$GITHUB_PATH"
echo "DOODLEBOLD_CLANG_VERSION=$LLVM_VERSION" >> "$GITHUB_ENV"
