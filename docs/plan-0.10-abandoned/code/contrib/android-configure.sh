#!/bin/bash
# Configures per-ABI Android builds of the embedded liblokinet (liblokinet-android.so).
#
# usage: contrib/android-configure.sh <source dir> <build dir> [extra cmake args...]
# env:   NDK=/path/to/ndk   (default: newest under $ANDROID_HOME/ndk or ~/Android/Sdk/ndk)
#        ABIS="arm64-v8a ..." (default: armeabi-v7a arm64-v8a x86_64)
#        ANDROID_API=24
set -e

default_abis="armeabi-v7a arm64-v8a x86_64"
build_abis=${ABIS:-$default_abis}
api=${ANDROID_API:-24}

if [ -z "$NDK" ]; then
    for sdk in "$ANDROID_HOME" "$ANDROID_SDK_ROOT" "$HOME/Android/Sdk"; do
        if [ -n "$sdk" ] && [ -d "$sdk/ndk" ]; then
            NDK=$(ls -d "$sdk"/ndk/*/ 2>/dev/null | sort -V | tail -n1)
            NDK=${NDK%/}
            [ -n "$NDK" ] && break
        fi
    done
fi
test -z "$NDK" && test -e /usr/lib/android-ndk && NDK=/usr/lib/android-ndk
if [ -z "$NDK" ] || [ ! -f "$NDK/build/cmake/android.toolchain.cmake" ]; then
    echo "Android NDK not found; set NDK=/path/to/ndk" >&2
    exit 1
fi
export NDK

echo "using NDK: $NDK"
echo "building abis: $build_abis (android-$api)"

root=$(readlink -f "$1")
shift
build=$(readlink -f "$1")
shift
mkdir -p "$build"
cd "$build"

for abi in $build_abis; do
    mkdir -p build-$abi
    cd build-$abi
    cmake \
        -S "$root" -B . \
        -G 'Unix Makefiles' \
        -DANDROID=ON \
        -DANDROID_ABI=$abi \
        -DANDROID_ARM_MODE=arm \
        -DANDROID_PLATFORM=android-$api \
        -DANDROID_STL=c++_static \
        -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake \
        -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
        -DBUILD_STATIC_DEPS=ON \
        -DSTATIC_LINK=ON \
        -DBUILD_SHARED_LIBS=OFF \
        -DBUILD_TESTING=OFF \
        -DLOKINET_NATIVE_BUILD=OFF \
        -DFORCE_OXENC_SUBMODULE=ON \
        -DFORCE_FMT_SUBMODULE=ON \
        -DFORCE_SPDLOG_SUBMODULE=ON \
        -DFORCE_NLOHMANN_SUBMODULE=ON \
        -DSUBMODULE_CHECK=OFF \
        -DWITH_LTO=OFF \
        -DCMAKE_BUILD_TYPE=Release \
        "$@"
    cd - >/dev/null
done

rm -f "$build/Makefile"
{
    echo "# generated makefile"
    echo "all: $build_abis headers"
    echo
    echo "headers:"
    echo -e "\tmkdir -p out/include && cp $root/include/lokinet.hpp out/include/"
    echo
    for abi in $build_abis; do
        echo "$abi:"
        echo -e "\t\$(MAKE) -C build-$abi lokinet-android"
        echo -e "\tmkdir -p out/$abi && cp build-$abi/android/liblokinet-android.so out/$abi/liblokinet-android.so"
        echo -e "\t$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip --strip-unneeded out/$abi/liblokinet-android.so"
        echo
        echo "clean-$abi:"
        echo -e "\t\$(MAKE) -C build-$abi clean"
        echo
    done
    echo -n "clean:"
    for abi in $build_abis; do echo -n " clean-$abi"; done
    echo
    echo
    echo ".PHONY: all headers clean $build_abis"
} > "$build/Makefile"
