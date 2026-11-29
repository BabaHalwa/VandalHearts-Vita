#!/usr/bin/env bash
# Build just the Windows tools used by vh_vita_movies.py. Inputs are the two
# pristine source archives and a MinGW-w64 compiler suite, selected by the caller.
set -euo pipefail
ffmpeg=$(realpath "$1")
x264=$(realpath "$2")
destination=$(realpath -m "$3")
prefix=${CROSS_PREFIX:-x86_64-w64-mingw32-}
compiler=${CROSS_CC:-${prefix}gcc}
jobs=${JOBS:-4}
work=$(mktemp -d)
mkdir -p "$destination" "$work/ffmpeg" "$work/x264"
tar -xf "$ffmpeg" --strip-components=1 -C "$work/ffmpeg"
tar -xf "$x264" --strip-components=1 -C "$work/x264"
(
    cd "$work/x264"
    CC="$compiler" ./configure --prefix="$work/deps" --host=x86_64-w64-mingw32 \
        --cross-prefix="$prefix" --enable-static --disable-cli --disable-opencl
    make -j "$jobs"
    make install-lib-static
    cp config.mak "$destination/x264-config.mak"
)
(
    cd "$work/ffmpeg"
    PKG_CONFIG_PATH= PKG_CONFIG_LIBDIR="$work/deps/lib/pkgconfig" ./configure \
        --arch=x86_64 --target-os=mingw32 --enable-cross-compile --cross-prefix="$prefix" --cc="$compiler" \
        --disable-autodetect --disable-everything --disable-doc --disable-debug --disable-network \
        --disable-ffplay --disable-pthreads --enable-w32threads --enable-gpl --enable-libx264 \
        --pkg-config=pkg-config --pkg-config-flags=--static --extra-ldflags=-static \
        --enable-demuxer=str,mov --enable-decoder=mdec,h264,adpcm_xa \
        --enable-parser=h264 --enable-encoder=libx264 --enable-muxer=mp4,null --enable-protocol=file \
        --enable-filter=scale,format,buffer,buffersink,aformat,anull,null,transpose,hflip,vflip,trim,setpts
    make -j "$jobs" ffmpeg.exe ffprobe.exe
    cp ffmpeg.exe ffprobe.exe "$destination"
    cp config.h ffbuild/config.mak "$destination"
)
