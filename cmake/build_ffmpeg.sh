#!/bin/bash
# build_ffmpeg.sh — DawCastRecorder が使う分だけの FFmpeg を静的ライブラリとしてビルドする
# Usage: build_ffmpeg.sh <install_prefix> <work_dir> <macos_min_version>
#   <macos_min_version> は CMakeLists.txt の CMAKE_OSX_DEPLOYMENT_TARGET を渡す
#
# なぜ自前でビルドするか:
#   Homebrew の ffmpeg の dylib にリンクすると、brew upgrade で dylib の
#   メジャーバージョン（libavcodec.62 → 63 など）が変わった時点で
#   録画アプリが起動しなくなる。配布版でも、Homebrew の ffmpeg が依存する
#   x264 / x265 / openssl などまで同梱しないと、ffmpeg を入れていない Mac では
#   起動しない。必要な機能だけを静的ライブラリにしてリンクすれば、
#   録画アプリは macOS のシステムライブラリ以外に依存しなくなる。
#
# 有効にするもの（Source/Recorder/FFmpegMuxer.cpp で使うものだけ）:
#   エンコーダ: h264_videotoolbox, prores_videotoolbox,
#               aac_at（macOS の AudioToolbox の AAC）, aac（aac_at の予備）, pcm_s24le
#   muxer: mp4, mov / protocol: file / ライブラリ: swresample
#   AAC は aac_at を使う。FFmpeg 内蔵の aac は、指定したビットレートより
#   大幅に低く出る（320k を指定して 140k 程度）。
#   GPL の部品（libx264 など）は含めない。ライセンスは LGPL 2.1 以降のまま。
#
# CMakeLists.txt が configure のたびに呼ぶ。同じ版・同じ設定でビルド済みなら
# 何もしない（<install_prefix>/.build-stamp で判定）。

set -euo pipefail

FFMPEG_VERSION="9.1"
FFMPEG_SHA256="1a4d394ae63d190a526cd052eb4415c156b5c5e2df37efab41a7de0b8fde2433"
FFMPEG_URL="https://ffmpeg.org/releases/ffmpeg-${FFMPEG_VERSION}.tar.xz"
PREFIX="${1:-}"
WORK_DIR="${2:-}"
MACOS_MIN="${3:-}"
if [[ -z "$PREFIX" || -z "$WORK_DIR" || -z "$MACOS_MIN" ]]; then
    echo "Usage: build_ffmpeg.sh <install_prefix> <work_dir> <macos_min_version>" >&2
    exit 1
fi

CONFIGURE_FLAGS=(
    --prefix="$PREFIX"
    --arch=arm64
    --extra-cflags="-arch arm64 -mmacosx-version-min=${MACOS_MIN}"
    --extra-ldflags="-arch arm64 -mmacosx-version-min=${MACOS_MIN}"
    --enable-static
    --disable-shared
    --enable-pic
    --disable-programs
    --disable-doc
    --disable-network
    --disable-avdevice
    --disable-avfilter
    # 色の変換は ScreenCaptureKit / VideoToolbox が行うので swscale は使わない
    --disable-swscale
    # zlib / iconv / SecureTransport などを勝手に拾わないようにする
    --disable-autodetect
    --enable-videotoolbox
    --enable-audiotoolbox
    --disable-everything
    --enable-encoder=h264_videotoolbox,prores_videotoolbox,aac_at,aac,pcm_s24le
    --enable-muxer=mp4,mov
    --enable-protocol=file
)

STAMP="${FFMPEG_VERSION} ${CONFIGURE_FLAGS[*]}"
if [[ -f "$PREFIX/.build-stamp" && "$(cat "$PREFIX/.build-stamp")" == "$STAMP" ]]; then
    echo "[build_ffmpeg] FFmpeg ${FFMPEG_VERSION} is already built: $PREFIX"
    exit 0
fi

echo "[build_ffmpeg] Building FFmpeg ${FFMPEG_VERSION} (static, minimal) into $PREFIX"

mkdir -p "$WORK_DIR"
TARBALL="$WORK_DIR/ffmpeg-${FFMPEG_VERSION}.tar.xz"
SRC_DIR="$WORK_DIR/ffmpeg-${FFMPEG_VERSION}"

if [[ ! -f "$TARBALL" ]] || ! echo "${FFMPEG_SHA256}  ${TARBALL}" | shasum -a 256 -c --status; then
    curl --proto '=https' --tlsv1.2 -fL --retry 3 -o "$TARBALL.part" "$FFMPEG_URL"
    mv "$TARBALL.part" "$TARBALL"
fi
if ! echo "${FFMPEG_SHA256}  ${TARBALL}" | shasum -a 256 -c --status; then
    echo "[build_ffmpeg] ERROR: SHA-256 mismatch for $TARBALL" >&2
    rm -f "$TARBALL"
    exit 1
fi

rm -rf "$SRC_DIR"
tar -xJf "$TARBALL" -C "$WORK_DIR"

rm -rf "$PREFIX"
(
    cd "$SRC_DIR"
    ./configure "${CONFIGURE_FLAGS[@]}"
    make -j"$(sysctl -n hw.ncpu)"
    make install
)

# 必要なエンコーダが揃っているか確認（configure の依存関係で落ちていないか）
for ENCODER in h264_videotoolbox prores_videotoolbox aac_at aac pcm_s24le; do
    if ! grep -q "ff_${ENCODER}_encoder" "$SRC_DIR/libavcodec/codec_list.c"; then
        echo "[build_ffmpeg] ERROR: encoder '${ENCODER}' was not enabled" >&2
        exit 1
    fi
done

echo "$STAMP" > "$PREFIX/.build-stamp"
echo "[build_ffmpeg] Done."
