#!/usr/bin/env bash
set -euo pipefail

uname_s="$(uname -s)"
case "${uname_s}" in
  Linux) default_platform="linux" ;;
  Darwin) default_platform="macos" ;;
  *)
    echo "Unsupported operating system for portable FFmpeg staging: ${uname_s}" >&2
    exit 1
    ;;
esac

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source_ffmpeg="${1:-$(command -v ffmpeg || true)}"
target_dir="${2:-${repo_root}/vendor/ffmpeg/${default_platform}}"

if [[ -z "${source_ffmpeg}" || ! -f "${source_ffmpeg}" ]]; then
  echo "A system FFmpeg executable is required." >&2
  exit 1
fi

encoders="$("${source_ffmpeg}" -hide_banner -encoders 2>&1)"
for encoder in libx264 libx265; do
  if [[ "${encoders}" != *"${encoder}"* ]]; then
    echo "FFmpeg is missing the required encoder: ${encoder}" >&2
    exit 1
  fi
done
if [[ "${encoders}" != *"libaom-av1"* && "${encoders}" != *"libsvtav1"* ]]; then
  echo "FFmpeg is missing a required AV1 encoder (libaom-av1 or libsvtav1)." >&2
  exit 1
fi

ffmpeg_dir="$(cd "$(dirname "${source_ffmpeg}")" && pwd)"
source_ffprobe=""
if [[ -f "${ffmpeg_dir}/ffprobe" && -x "${ffmpeg_dir}/ffprobe" ]]; then
  source_ffprobe="${ffmpeg_dir}/ffprobe"
elif path_ffprobe="$(command -v ffprobe || true)" && [[ -n "${path_ffprobe}" && -f "${path_ffprobe}" && -x "${path_ffprobe}" ]]; then
  source_ffprobe="${path_ffprobe}"
fi

write_wrapper() {
  local tool_name="$1"
  local lib_env_var="$2"
  cat > "${target_dir}/${tool_name}" <<EOF
#!/usr/bin/env sh
set -eu
here="\$(CDPATH='' cd -- "\$(dirname -- "\$0")" && pwd)"
export ${lib_env_var}="\${here}/lib\${${lib_env_var}:+:\$${lib_env_var}}"
exec "\${here}/${tool_name}.bin" "\$@"
EOF
  chmod +x "${target_dir}/${tool_name}"
}

resolve_realpath() {
  local target="$1"
  local dir=""
  local link=""
  while [[ -L "${target}" ]]; do
    dir="$(cd "$(dirname "${target}")" && pwd)"
    link="$(readlink "${target}")"
    if [[ "${link}" == /* ]]; then
      target="${link}"
    else
      target="${dir}/${link}"
    fi
  done
  dir="$(cd "$(dirname "${target}")" && pwd)"
  printf '%s/%s\n' "${dir}" "$(basename "${target}")"
}

stage_linux_binary() {
  local source_bin="$1"
  local tool_name="$2"
  local ldd_output=""
  if ldd_output="$(ldd "${source_bin}" 2>&1)"; then
    :
  elif [[ "${ldd_output}" != *"not a dynamic executable"* &&
          "${ldd_output}" != *"statically linked"* ]]; then
    echo "Could not inspect ${tool_name}'s shared libraries: ${ldd_output}" >&2
    exit 1
  fi
  if [[ "${ldd_output}" == *"not found"* ]]; then
    echo "${tool_name} has missing shared libraries:" >&2
    echo "${ldd_output}" >&2
    exit 1
  fi

  cp -fL -- "${source_bin}" "${target_dir}/${tool_name}.bin"
  chmod +x "${target_dir}/${tool_name}.bin"
  while read -r soname library; do
    case "${soname}" in
      libc.so.*|libm.so.*|libpthread.so.*|libdl.so.*|librt.so.*|ld-linux*) continue ;;
    esac
    if [[ ! -e "${target_dir}/lib/${soname}" ]]; then
      cp -fL -- "${library}" "${target_dir}/lib/${soname}"
    fi
  done < <(printf '%s\n' "${ldd_output}" | awk '$2 == "=>" && $3 ~ /^\// {print $1, $3}')

  write_wrapper "${tool_name}" "LD_LIBRARY_PATH"
}

list_macos_deps() {
  local macho="$1"
  local self_id=""
  self_id="$(otool -D "${macho}" 2>/dev/null | sed -n '2p' || true)"
  otool -L "${macho}" | tail -n +2 | sed -E 's/^[[:space:]]+//; s/ \(compatibility version .*$//' | while IFS= read -r dep; do
    [[ -n "${dep}" ]] || continue
    if [[ -n "${self_id}" && "${dep}" == "${self_id}" ]]; then
      continue
    fi
    case "${dep}" in
      /System/*|/usr/lib/*) continue ;;
    esac
    printf '%s\n' "${dep}"
  done
}

resolve_macos_dep() {
  local dep="$1"
  local loader_dir="$2"
  local exec_dir="$3"
  local macho="$4"
  local candidate=""
  case "${dep}" in
    /*)
      if [[ -f "${dep}" ]]; then
        printf '%s\n' "${dep}"
        return 0
      fi
      ;;
    @loader_path/*)
      candidate="${loader_dir}/${dep#@loader_path/}"
      if [[ -f "${candidate}" ]]; then
        printf '%s\n' "${candidate}"
        return 0
      fi
      ;;
    @executable_path/*)
      candidate="${exec_dir}/${dep#@executable_path/}"
      if [[ -f "${candidate}" ]]; then
        printf '%s\n' "${candidate}"
        return 0
      fi
      ;;
    @rpath/*)
      local rel="${dep#@rpath/}"
      local rpath_entry=""
      while IFS= read -r rpath_entry; do
        [[ -n "${rpath_entry}" ]] || continue
        rpath_entry="${rpath_entry/@loader_path/${loader_dir}}"
        rpath_entry="${rpath_entry/@executable_path/${exec_dir}}"
        if [[ -f "${rpath_entry}/${rel}" ]]; then
          printf '%s\n' "${rpath_entry}/${rel}"
          return 0
        fi
      done < <(otool -l "${macho}" | awk '/cmd LC_RPATH/{found=1; next} found && /path /{sub(/^[[:space:]]*path /, ""); sub(/ \(offset .*\)$/, ""); print; found=0}')
      for fallback_dir in "${loader_dir}" "${loader_dir}/../lib" "${exec_dir}/../lib" "/opt/homebrew/lib" "/usr/local/lib"; do
        if [[ -f "${fallback_dir}/${rel}" ]]; then
          printf '%s\n' "${fallback_dir}/${rel}"
          return 0
        fi
      done
      ;;
  esac
  return 1
}

stage_macos_binary() {
  local source_bin="$1"
  local tool_name="$2"
  local real_bin=""
  local exec_dir=""
  local staged_bin="${target_dir}/${tool_name}.bin"
  real_bin="$(resolve_realpath "${source_bin}")"
  exec_dir="$(dirname "${real_bin}")"

  cp -fL -- "${real_bin}" "${staged_bin}"
  chmod 755 "${staged_bin}"

  local -a queue_orig=("${real_bin}")
  local -a queue_staged=("${staged_bin}")
  local -a queue_is_dylib=("0")
  local idx=0

  while [[ "${idx}" -lt "${#queue_orig[@]}" ]]; do
    local orig_item="${queue_orig[${idx}]}"
    local staged_item="${queue_staged[${idx}]}"
    local is_dylib="${queue_is_dylib[${idx}]}"
    local loader_dir=""
    loader_dir="$(dirname "${orig_item}")"
    idx=$((idx + 1))

    if command -v install_name_tool >/dev/null 2>&1; then
      if [[ "${is_dylib}" == "1" ]]; then
        install_name_tool -id "@rpath/$(basename "${staged_item}")" "${staged_item}" 2>/dev/null || true
        install_name_tool -add_rpath "@loader_path" "${staged_item}" 2>/dev/null || true
      else
        install_name_tool -add_rpath "@executable_path/lib" "${staged_item}" 2>/dev/null || true
      fi
    fi

    while IFS= read -r dep; do
      [[ -n "${dep}" ]] || continue
      local resolved_dep=""
      if ! resolved_dep="$(resolve_macos_dep "${dep}" "${loader_dir}" "${exec_dir}" "${orig_item}")"; then
        echo "Could not resolve macOS shared library '${dep}' for ${orig_item}" >&2
        exit 1
      fi
      local real_dep=""
      real_dep="$(resolve_realpath "${resolved_dep}")"
      local dep_name=""
      dep_name="$(basename "${dep}")"

      if [[ ! -e "${target_dir}/lib/${dep_name}" ]]; then
        cp -fL -- "${real_dep}" "${target_dir}/lib/${dep_name}"
        chmod 755 "${target_dir}/lib/${dep_name}"
        queue_orig+=("${real_dep}")
        queue_staged+=("${target_dir}/lib/${dep_name}")
        queue_is_dylib+=("1")
      fi

      if command -v install_name_tool >/dev/null 2>&1; then
        install_name_tool -change "${dep}" "@rpath/${dep_name}" "${staged_item}" 2>/dev/null || true
      fi
    done < <(list_macos_deps "${orig_item}")

    if command -v codesign >/dev/null 2>&1; then
      codesign --force --sign - "${staged_item}" >/dev/null 2>&1 || true
    fi
  done

  write_wrapper "${tool_name}" "DYLD_LIBRARY_PATH"
}

mkdir -p "${target_dir}/lib"

if [[ "${uname_s}" == "Linux" ]]; then
  if ! command -v ldd >/dev/null 2>&1; then
    echo "ldd is required to discover FFmpeg's shared libraries." >&2
    exit 1
  fi
  stage_linux_binary "${source_ffmpeg}" "ffmpeg"
  if [[ -n "${source_ffprobe}" ]]; then
    stage_linux_binary "${source_ffprobe}" "ffprobe"
  fi
else
  if ! command -v otool >/dev/null 2>&1; then
    echo "otool is required to discover FFmpeg's shared libraries on macOS." >&2
    exit 1
  fi
  stage_macos_binary "${source_ffmpeg}" "ffmpeg"
  if [[ -n "${source_ffprobe}" ]]; then
    stage_macos_binary "${source_ffprobe}" "ffprobe"
  fi
fi

version="$("${target_dir}/ffmpeg" -version)"
printf '%s\n' "${version%%$'\n'*}"
if [[ -x "${target_dir}/ffprobe" ]]; then
  ffprobe_version="$("${target_dir}/ffprobe" -version)"
  printf '%s\n' "${ffprobe_version%%$'\n'*}"
else
  echo "ffprobe not found alongside ${source_ffmpeg} or on PATH; skipping ffprobe staging."
fi
echo "Staged FFmpeg in ${target_dir}"
