#!/bin/bash
# Build the wired Xbox backend used by SDL without a Homebrew runtime dependency.
set -euo pipefail
cd "$(dirname "$0")/../../.."
version=1.0.29
sha=5977fc950f8d1395ccea9bd48c06b3f808fd3c2c961b44b0c2e6e29fc3a70a85
script="$PWD/tools/build/macos/libusb.sh"
dir="$PWD/out/macos/libusb"
mkdir -p "$dir"
cd "$dir"
if [[ -s libusb-1.0.0.dylib && -s libusb.h && -s COPYING && -f .built &&
      $(cat .built) == "$sha" && .built -nt "$script" ]]; then
    exit 0
fi
archive=libusb-$version.tar.bz2
if [[ ! -f "$archive" ]] || ! printf '%s  %s\n' "$sha" "$archive" | shasum -a 256 -c - >/dev/null 2>&1; then
    curl -fLsS --retry 3 -o "$archive.tmp" "https://github.com/libusb/libusb/releases/download/v$version/$archive"
    mv "$archive.tmp" "$archive"
fi
printf '%s  %s\n' "$sha" "$archive" | shasum -a 256 -c -
stage=$(mktemp -d "$dir/build.XXXXXXXX")
trap 'rm -rf "$stage"' EXIT
tar -xjf "$archive" -C "$stage" --strip-components 1
cd "$stage"
# New SDKs expose pipe2 at link time even on systems where the symbol is absent.
export MACOSX_DEPLOYMENT_TARGET=15.0
ac_cv_func_pipe2=no ./configure --disable-static --quiet
make -C libusb -j"${NHL_BUILD_JOBS:-6}"
lib=libusb-1.0.0.dylib
install_name_tool -id "@rpath/$lib" "libusb/.libs/$lib"
codesign --force --sign - "libusb/.libs/$lib"
cp "libusb/.libs/$lib" libusb/libusb.h COPYING "$dir/"
echo "$sha" > "$dir/.built"
