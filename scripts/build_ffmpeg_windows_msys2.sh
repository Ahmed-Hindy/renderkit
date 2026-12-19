#!/usr/bin/env bash
set -euo pipefail

: "${FFMPEG_VERSION:=8.0.1}"

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd "${script_dir}/.." && pwd)"
build_root="${repo_root}/_ffmpeg_build"
vendor_dir="${repo_root}/vendor/ffmpeg/windows"
tarball="ffmpeg-${FFMPEG_VERSION}.tar.xz"
tarball_url="https://ffmpeg.org/releases/${tarball}"

export PATH="/ucrt64/bin:${PATH}"
export PKG_CONFIG="/ucrt64/bin/pkgconf"
export PKG_CONFIG_PATH="/ucrt64/lib/pkgconfig"

for pkg in x264 x265 aom; do
  if ! "${PKG_CONFIG}" --exists "$pkg"; then
    echo "Missing pkg-config package: $pkg" >&2
    exit 1
  fi
done

rm -rf "${build_root}"
mkdir -p "${build_root}"
cd "${build_root}"

curl -L -o "${tarball}" "${tarball_url}"
tar -xf "${tarball}"
cd "ffmpeg-${FFMPEG_VERSION}"

./configure \
  --prefix="${build_root}/ffmpeg/build" \
  --target-os=mingw32 --arch=x86_64 \
  --enable-gpl \
  --disable-doc --disable-debug --enable-small \
  --disable-programs --enable-ffmpeg --enable-ffprobe \
  --disable-ffplay \
  --disable-everything \
  --enable-protocol=file,pipe \
  --enable-demuxer=rawvideo,mov,matroska,avi,wav,aac,image2 \
  --enable-decoder=rawvideo,h264,hevc,av1,prores,dnxhd,mpeg4,aac,pcm_s16le,pcm_s24le,pcm_f32le \
  --enable-muxer=rawvideo,mov,mp4,matroska,wav,image2,null \
  --enable-filter=scale,format,select,setpts,aresample,anull \
  --enable-bsf=extract_extradata \
  --enable-swscale \
  --enable-libx264 --enable-libx265 --enable-libaom \
  --enable-encoder=rawvideo,libx264,libx265,libaom_av1,prores_ks,dnxhd,mpeg4,aac,pcm_s16le \
  --enable-parser=h264,hevc,av1,mpeg4video,aac

make -j"$(nproc)"
make install

if ! "${build_root}/ffmpeg/build/bin/ffmpeg.exe" -hide_banner -encoders 2>&1 | grep -qi "libaom"; then
  echo "libaom-av1 encoder was not enabled in the FFmpeg build." >&2
  exit 1
fi

if ! "${build_root}/ffmpeg/build/bin/ffmpeg.exe" -hide_banner -muxers 2>&1 | grep -qi "rawvideo"; then
  echo "rawvideo muxer was not enabled in the FFmpeg build." >&2
  exit 1
fi

if ! "${build_root}/ffmpeg/build/bin/ffprobe.exe" -version >/dev/null 2>&1; then
  echo "ffprobe.exe failed to run after build." >&2
  exit 1
fi

mkdir -p "${vendor_dir}"
for bin_name in ffmpeg.exe ffprobe.exe; do
  cp -f "${build_root}/ffmpeg/build/bin/${bin_name}" "${vendor_dir}/${bin_name}"
  strip "${vendor_dir}/${bin_name}"

  if ldd "${vendor_dir}/${bin_name}" | grep -q "not found"; then
    echo "Missing DLL dependencies for ${bin_name}" >&2
    exit 1
  fi
done

while IFS= read -r dep; do
  [[ -n "${dep}" ]] || continue
  cp -f "${dep}" "${vendor_dir}/"
done < <(
  ldd "${vendor_dir}/ffmpeg.exe" "${vendor_dir}/ffprobe.exe" \
    | awk '/=>/ {print $3}' \
    | grep -i 'ucrt64/bin/.*\.dll$' \
    | sort -u
)

echo "Bundled ffmpeg and ffprobe written to ${vendor_dir}"
