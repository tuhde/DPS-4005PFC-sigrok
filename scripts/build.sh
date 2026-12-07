#!/bin/sh
# Build libsigrok with the DPS-4005PFC driver, and SmuView on top of it,
# into build/prefix. Nothing is installed system wide.
#
#   scripts/build.sh [libsigrok|smuview|all]
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
BUILD=$ROOT/build
PREFIX=$BUILD/prefix
JOBS=$(nproc)

LIBSIGROK_REV=0bc2487778e660f4d3116729b6f4aee2b1996bb0
SMUVIEW_REV=1a98415669b2006f53606e003461e0c4994ee3af

fetch() { # directory url revision
	[ -d "$BUILD/$1" ] || git clone "$2" "$BUILD/$1"
	git -C "$BUILD/$1" cat-file -e "$3^{commit}" 2>/dev/null ||
		git -C "$BUILD/$1" fetch origin
	git -C "$BUILD/$1" checkout -q "$3"
	git -C "$BUILD/$1" submodule update -q --init --recursive
}

build_libsigrok() {
	fetch libsigrok https://github.com/sigrokproject/libsigrok.git $LIBSIGROK_REV
	src=$BUILD/libsigrok
	rm -rf "$src/src/hardware/dps-4005pfc"
	ln -s "$ROOT/driver/dps-4005pfc" "$src/src/hardware/dps-4005pfc"
	if ! grep -q dps-4005pfc "$src/configure.ac"; then
		sed -i '/^SR_DRIVER(\[Atten PPS3xxx\]/a SR_DRIVER([DPS-4005PFC], [dps-4005pfc], [serial_comm])' \
			"$src/configure.ac"
		sed -i '/^if HW_BAYLIBRE_ACME$/i if HW_DPS_4005PFC\
src_libdrivers_la_SOURCES += \\\
	src/hardware/dps-4005pfc/protocol.h \\\
	src/hardware/dps-4005pfc/protocol.c \\\
	src/hardware/dps-4005pfc/api.c\
endif' "$src/Makefile.am"
		rm -f "$src/configure"
	fi
	cd "$src"
	[ -x configure ] || ./autogen.sh
	# Always configure, so that newly installed packages are picked up.
	./configure --prefix="$PREFIX" --libdir="$PREFIX/lib" \
		--disable-python --disable-ruby --disable-java
	make -j"$JOBS"
	make install
}

build_smuview() {
	if [ ! -f "$PREFIX/lib/pkgconfig/libsigrokcxx.pc" ]; then
		echo "libsigrok was built without C++ bindings; install the" \
			"packages listed in README.md and run $0 again." >&2
		exit 1
	fi
	fetch smuview https://github.com/knarfS/smuview.git $SMUVIEW_REV
	PKG_CONFIG_PATH=$PREFIX/lib/pkgconfig \
		cmake -S "$BUILD/smuview" -B "$BUILD/smuview/build" \
		-DCMAKE_BUILD_TYPE=Release \
		-DCMAKE_DISABLE_FIND_PACKAGE_Qt6=ON \
		-DDISABLE_WERROR=ON \
		-DENABLE_TESTS=OFF \
		-DCMAKE_INSTALL_PREFIX="$PREFIX" \
		-DCMAKE_INSTALL_RPATH="$PREFIX/lib"
	cmake --build "$BUILD/smuview/build" --parallel "$JOBS"
	cmake --install "$BUILD/smuview/build"
}

mkdir -p "$BUILD"
case ${1:-all} in
libsigrok) build_libsigrok ;;
smuview) build_smuview ;;
all) build_libsigrok; build_smuview ;;
*) echo "usage: $0 [libsigrok|smuview|all]" >&2; exit 1 ;;
esac
