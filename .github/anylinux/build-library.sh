#!/bin/sh

# Build the libraries that libTAS loads in the games, for the Anylinux AppImage.
#
# The AppImage bundles its own glibc for the program, but games run with the
# glibc and libstdc++ of the system, so libtas.so must be built against old ones.
# This runs in an AlmaLinux 8 container (glibc 2.28), whose gcc toolsets link
# statically the parts of libstdc++ that the system one does not have.
#
# Usage: build-library.sh OUTPUT_DIR

set -eu

OUTPUT_DIR=$1
MAX_GLIBC=2.28
MAX_GLIBCXX=3.4.25 # libstdc++ of gcc 8

dnf -y install dnf-plugins-core epel-release
dnf config-manager --set-enabled powertools
# For the headers of ffmpeg
dnf -y install https://download1.rpmfusion.org/free/el/rpmfusion-free-release-8.noarch.rpm
dnf -y install \
	alsa-lib-devel \
	cmake \
	ffmpeg-devel \
	file \
	gcc-toolset-14-gcc-c++ \
	git \
	libX11-devel \
	libXi-devel \
	libxcb-devel \
	libxkbcommon-devel \
	make \
	mesa-libEGL-devel \
	mesa-libGL-devel \
	pkgconf-pkg-config \
	systemd-devel \
	xcb-util-keysyms-devel

BUILD_I386=OFF
if [ "$(uname -m)" = x86_64 ]; then
	BUILD_I386=ON
	dnf -y install \
		alsa-lib-devel.i686 \
		gcc-toolset-14-libstdc++-devel.i686 \
		glibc-devel.i686 \
		libX11-devel.i686 \
		libgcc.i686 \
		libstdc++.i686
fi

# The script of the toolset uses unset variables
set +u
. /opt/rh/gcc-toolset-14/enable
set -u

# The git commit is embedded in the library
git config --global --add safe.directory "$PWD"
# libTAS warns when the program and the library have different commits
git log -1 --format=%h

# Don't export the static parts of libstdc++, or games would use them
cmake -S . -B build-library \
	-DCMAKE_BUILD_TYPE=Release \
	-DCMAKE_CXX_FLAGS="-Wall -pedantic" \
	-DCMAKE_SHARED_LINKER_FLAGS="-Wl,--exclude-libs,ALL" \
	-DLIBTAS_LIB_ONLY=ON \
	-DLIBTAS_BUILD_I386=$BUILD_I386
cmake --build build-library -j"$(nproc)"

mkdir -p "$OUTPUT_DIR"
cp build-library/lib/libtas*.so "$OUTPUT_DIR"

# Check that the libraries can be loaded on old systems
check_version() {
	version=$(objdump -T "$1" | grep -oE "\(?$2_[0-9.]+" | sed 's/.*_//' | sort -uV | tail -n 1)
	echo "$1 needs $2 $version"
	if [ "$(printf '%s\n%s\n' "$version" "$3" | sort -V | tail -n 1)" != "$3" ]; then
		echo "ERROR: $1 needs $2 $version, which is newer than $3" >&2
		exit 1
	fi
}
for lib in "$OUTPUT_DIR"/libtas*.so; do
	check_version "$lib" GLIBC $MAX_GLIBC
	check_version "$lib" GLIBCXX $MAX_GLIBCXX
done
