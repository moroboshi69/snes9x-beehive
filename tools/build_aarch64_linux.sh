#!/bin/sh
# Portable aarch64 Linux build of the core, for ARM64 Linux handhelds
# (RK3326, RK3566, H700 and others; ArkOS, ROCKNIX, Knulli, muOS, ...).
#
# Run it on an old distribution so the result loads on old and new
# handheld OSes alike: glibc symbols are versioned, and a library built
# against glibc 2.27 (Ubuntu 18.04) loads on any glibc from 2.27 up. The
# C++ runtime is linked in, so the device's libstdc++ doesn't matter.
# Code is generic ARMv8, tuned for the Cortex-A53/A35/A55 these use.
#
# CI runs it in an ubuntu:18.04 arm64 container (.github/workflows):
#   docker run --rm -v "$PWD":/src -w /src ubuntu:18.04 sh tools/build_aarch64_linux.sh --deps
set -e
MAX_GLIBC=2.27

if [ "$1" = "--deps" ]; then
	export DEBIAN_FRONTEND=noninteractive
	apt-get update -qq
	apt-get install -y -qq --no-install-recommends build-essential git ca-certificates binutils >/dev/null
	git config --global --add safe.directory '*'
fi

[ "$(uname -m)" = aarch64 ] || { echo "run this on aarch64 (got $(uname -m))"; exit 1; }

export CFLAGS="-march=armv8-a -mtune=cortex-a53"
export CXXFLAGS="$CFLAGS"
export LDFLAGS="-static-libstdc++ -static-libgcc"
make -C libretro clean >/dev/null
make -C libretro -j"$(nproc)"
make -C tests check

so=libretro/snes9x_beehive_libretro.so
newest=$(objdump -T "$so" | grep -o 'GLIBC_[0-9.]*' | sed 's/GLIBC_//' | sort -t. -k1,1n -k2,2n | tail -1)
echo "newest glibc symbol: $newest (limit $MAX_GLIBC)"
[ "$(printf '%s\n%s\n' "$newest" "$MAX_GLIBC" | sort -t. -k1,1n -k2,2n | tail -1)" = "$MAX_GLIBC" ] ||
	{ echo "FAIL  needs glibc $newest, newer than $MAX_GLIBC"; exit 1; }
if readelf -d "$so" | grep NEEDED | grep -q 'libstdc++\|libgcc_s'; then
	echo "FAIL  depends on the system C++ runtime:"; readelf -d "$so" | grep NEEDED; exit 1
fi
echo "needs only: $(readelf -d "$so" | grep NEEDED | sed 's/.*\[\(.*\)\]/\1/' | tr '\n' ' ')"
