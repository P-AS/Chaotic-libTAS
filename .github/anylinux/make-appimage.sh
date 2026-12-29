#!/bin/sh

# Build the Anylinux AppImage, which bundles everything that the program needs,
# including glibc, see https://github.com/pkgforge-dev/Anylinux-AppImages
#
# This runs in the Arch Linux container of that project, after its setup action.
# The libraries loaded in games are not built here, but by build-library.sh.
#
# Usage: make-appimage.sh LIBRARY_DIR

set -eu

LIBRARY_DIR=$1
ARCH=$(uname -m)
export ARCH

pacman -Syu --noconfirm --needed \
	alsa-lib \
	cmake \
	ffmpeg \
	glib2 \
	kvantum \
	libcap \
	libglvnd \
	libpipewire \
	libxcb \
	libxi \
	libxkbcommon \
	libxkbcommon-x11 \
	lua54 \
	lxqt-qtplugin \
	qt6-base \
	qt6-svg \
	qt6ct \
	wayland \
	wayland-protocols \
	xcb-util-cursor \
	xcb-util-keysyms

TARGETS="libTAS"
if [ "$ARCH" = x86_64 ]; then
	# Dlls loaded in Windows games
	pacman -S --noconfirm --needed mingw-w64-gcc
	TARGETS="$TARGETS steamdll xinputdll"
fi

# Must be after any other package installation
get-debloated-pkgs --add-common --prefer-nano

git config --global --add safe.directory "$PWD"
# libTAS warns when the program and the library have different commits
git log -1 --format=%h
cmake -S . -B build-anylinux -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_FLAGS="-Wall -pedantic"
cmake --build build-anylinux -j"$(nproc)" --target $TARGETS

# quick-sharun needs the program to be installed in /usr
cp build-anylinux/bin/Chaotic-libTAS /usr/bin/
mkdir -p /usr/share/icons/hicolor/scalable/apps
cp libTAS.svg /usr/share/icons/hicolor/scalable/apps/Chaotic-libTAS.svg
cp Chaotic-libTAS.desktop /usr/share/applications/

export ICON=/usr/share/icons/hicolor/scalable/apps/Chaotic-libTAS.svg
export DESKTOP=/usr/share/applications/Chaotic-libTAS.desktop
export OUTPATH=./dist
export OUTNAME=Chaotic-libTAS-anylinux-"$ARCH".AppImage

quick-sharun /usr/bin/Chaotic-libTAS

# quick-sharun replaces the /usr/share and /usr/lib paths of the program with
# links to the AppImage. Those of libTAS are about the files of the system, for
# the games (e.g. the lavapipe driver), so put back the original program and
# remove the hook that makes the links, which nothing else must use.
hook=AppDir/bin/01-path-mapping-hardcoded.hook
if [ -f "$hook" ]; then
	strip -o AppDir/shared/bin/Chaotic-libTAS build-anylinux/bin/Chaotic-libTAS
	for path in $(sed -n 's/^_tmp_[a-z]*=//p' "$hook" | tr -d '"'); do
		if grep -rlF "/tmp/$path" AppDir/lib/ AppDir/shared/; then
			echo "ERROR: the files above need the links made by $hook" >&2
			exit 1
		fi
	done
	rm "$hook"
fi

# These are for the processes of the games, not for the AppImage, so they must
# not go through quick-sharun, which would patch them and bundle the libraries
# that they need. libTAS looks for them next to its program.
cp "$LIBRARY_DIR"/libtas*.so AppDir/bin/
if [ "$ARCH" = x86_64 ]; then
	cp build-anylinux/lib/*.dll AppDir/bin/
fi

# It would be guessed from the repository otherwise, but CI builds have no updates
unset GITHUB_REPOSITORY
quick-sharun --make-appimage

quick-sharun --test "$OUTPATH"/"$OUTNAME"
