#!/usr/bin/env bash
set -euo pipefail

DESTDIR="${DESTDIR:-}"
PREFIX="${PREFIX:-/usr}"
LIBDIR="${LIBDIR:-${PREFIX}/lib}"
LIBEXECDIR="${LIBEXECDIR:-${PREFIX}/libexec}"
OUT_DIR="${OUT_DIR:-out/Amelia}"
AMELIA_STAGE_PAM="${AMELIA_STAGE_PAM:-auto}"

case "${AMELIA_STAGE_PAM}" in
  0|1|auto) ;;
  *)
    echo "install-prefix: invalid AMELIA_STAGE_PAM value: ${AMELIA_STAGE_PAM}" >&2
    exit 1
    ;;
esac

STAGE_ROOT=""
if [[ -n "${DESTDIR}" ]]; then
  STAGE_ROOT="$(realpath -m -- "${DESTDIR}")"
fi

ROOT="${DESTDIR}${PREFIX}"
LIB_ROOT="${DESTDIR}${LIBDIR}"
LIBEXEC_ROOT="${DESTDIR}${LIBEXECDIR}"
PAM_STAGED=0

require_staged_path() {
  local label="$1"
  local path="$2"
  if [[ -z "${STAGE_ROOT}" ]]; then
    return 0
  fi
  local resolved
  resolved="$(realpath -m -- "${path}")"
  if [[ "${resolved}" != "${STAGE_ROOT}" && "${resolved}" != "${STAGE_ROOT}/"* ]]; then
    echo "install-prefix: ${label} resolves to ${resolved}, outside DESTDIR ${STAGE_ROOT}" >&2
    return 1
  fi
}

install_pam_policy() {
  if [[ "${AMELIA_STAGE_PAM}" == "0" ]]; then
    return 0
  fi
  if [[ -z "${DESTDIR}" ]]; then
    return 0
  fi
  if [[ "${AMELIA_STAGE_PAM}" == "auto" ]]; then
    local os_id=""
    if [[ -r /etc/os-release ]]; then
      os_id="$(. /etc/os-release && printf '%s %s' "${ID:-}" "${ID_LIKE:-}")"
    fi
    if [[ "${os_id}" != *debian* && ! -e /etc/debian_version ]]; then
      return 0
    fi
  fi
  local target="${DESTDIR}/etc/pam.d/amelia-shell"
  require_staged_path "pam policy" "${target}" || return 1
  if [[ -e "${target}" ]]; then
    return 0
  fi
  install -d "${DESTDIR}/etc/pam.d"
  install -m 0644 debian/pam/amelia-shell "${target}"
  PAM_STAGED=1
}

write_install_manifest() {
  local manifest_dir="${ROOT}/share/amelia-shell"
  local manifest="${manifest_dir}/install-manifest.txt"
  local prefix_rel=""
  if [[ -n "${STAGE_ROOT}" ]]; then
    prefix_rel="$(realpath --relative-to="${STAGE_ROOT}" "$(realpath -m -- "${ROOT}")")"
  else
    prefix_rel="${PREFIX#/}"
    prefix_rel="${prefix_rel%/}"
  fi
  local package_version
  package_version="$(sed -n '1s/^[^ ]* (\([^)]*\)).*/\1/p' debian/changelog)"
  if [[ -z "${package_version}" ]]; then
    echo "install-prefix: cannot read package version from debian/changelog" >&2
    return 1
  fi
  local -a entries=()
  local rel
  while IFS= read -r rel; do
    entries+=("${prefix_rel:+${prefix_rel}/}${rel}")
  done < <(find "${ROOT}" -mindepth 1 \( -type f -o -type l \) -printf '%P\n')
  entries+=("${prefix_rel:+${prefix_rel}/}share/amelia-shell/install-manifest.txt")
  if [[ "${PAM_STAGED}" == "1" ]]; then
    entries+=("etc/pam.d/amelia-shell")
  fi
  local -a sorted_entries=()
  mapfile -t sorted_entries < <(printf '%s\n' "${entries[@]}" | LC_ALL=C sort -u)
  install -d "${manifest_dir}"
  local tmp_manifest
  tmp_manifest="$(mktemp "${manifest_dir}/.install-manifest.XXXXXX")"
  {
    printf 'prefix=%s\n' "${PREFIX}"
    printf 'package_version=%s\n' "${package_version}"
    printf '%s\n' "${sorted_entries[@]}"
  } > "${tmp_manifest}"
  chmod 0644 "${tmp_manifest}"
  mv -f "${tmp_manifest}" "${manifest}"
}

verify_staged_layout() {
  local -a required=(
    "${ROOT}/bin/amelia-shell"
    "${ROOT}/bin/amelia-session"
    "${ROOT}/bin/amelia-shell-ctl"
    "${ROOT}/bin/amelia-wallpaper"
    "${ROOT}/bin/sommelier"
    "${LIB_ROOT}/amelia-shell/amelia-shell"
    "${LIB_ROOT}/amelia-shell/amelia-store-ui"
    "${LIBEXEC_ROOT}/xdg-desktop-portal-ash"
    "${ROOT}/share/applications/amelia-settings.desktop"
    "${ROOT}/share/applications/amelia-store.desktop"
    "${ROOT}/share/applications/amelia-wallpaper.desktop"
    "${ROOT}/share/wayland-sessions/amelia-shell.desktop"
    "${ROOT}/share/xdg-desktop-portal/portals/ash.portal"
    "${ROOT}/share/xdg-desktop-portal/ash-portals.conf"
    "${ROOT}/lib/systemd/user/xdg-desktop-portal-ash.service"
    "${ROOT}/share/dbus-1/services/org.freedesktop.impl.portal.desktop.ash.service"
    "${ROOT}/share/icons/Amelia-Icons/index.theme"
    "${ROOT}/share/icons/Amelia-Icons-Dark/index.theme"
    "${ROOT}/share/amelia-shell/install-manifest.txt"
  )
  if [[ "${PAM_STAGED}" == "1" ]]; then
    required+=("${DESTDIR}/etc/pam.d/amelia-shell")
  fi
  local missing=()
  local path
  for path in "${required[@]}"; do
    if [[ ! -e "${path}" && ! -L "${path}" ]]; then
      missing+=("${path}")
    fi
  done
  if (( ${#missing[@]} > 0 )); then
    printf 'install-prefix: staged layout missing required paths:\n' >&2
    printf '  %s\n' "${missing[@]}" >&2
    return 1
  fi
}

require_staged_path "prefix" "${ROOT}"
require_staged_path "libdir" "${LIB_ROOT}"
require_staged_path "libexecdir" "${LIBEXEC_ROOT}"

install -d \
  "${ROOT}/bin" \
  "${ROOT}/lib/systemd/user" \
  "${ROOT}/share/applications" \
  "${ROOT}/share/dbus-1/services" \
  "${ROOT}/share/icons/Amelia-Icons" \
  "${ROOT}/share/icons/Amelia-Icons-Dark" \
  "${ROOT}/share/wayland-sessions" \
  "${ROOT}/share/xdg-desktop-portal/portals" \
  "${LIB_ROOT}/amelia-shell" \
  "${LIBEXEC_ROOT}"

if [[ "${LIBDIR}" == "${PREFIX}/lib" ]]; then
  BIN_REL="../lib/amelia-shell"
else
  BIN_REL="${LIBDIR}/amelia-shell"
fi

install -m 0755 "${OUT_DIR}/amelia-shell" "${LIB_ROOT}/amelia-shell/amelia-shell"
ln -sfn "${BIN_REL}/amelia-shell" "${ROOT}/bin/amelia-shell"

install -m 0755 "${OUT_DIR}/amelia-store-ui" "${LIB_ROOT}/amelia-shell/amelia-store-ui"
ln -sfn "${BIN_REL}/amelia-store-ui" "${ROOT}/bin/amelia-store-ui"

install -m 0755 debian/bin/amelia-session "${ROOT}/bin/amelia-session"
install -m 0755 debian/bin/amelia-shell-ctl "${ROOT}/bin/amelia-shell-ctl"
install -m 0755 debian/bin/amelia-wallpaper "${ROOT}/bin/amelia-wallpaper"

install -m 0755 "${OUT_DIR}/helpers/sommelier" "${ROOT}/bin/sommelier"
install -m 0755 "${OUT_DIR}/helpers/xdg-desktop-portal-ash" \
  "${LIBEXEC_ROOT}/xdg-desktop-portal-ash"

install -m 0644 debian/amelia-shell.desktop \
  "${ROOT}/share/wayland-sessions/amelia-shell.desktop"
install -m 0644 debian/amelia-settings.desktop \
  "${ROOT}/share/applications/amelia-settings.desktop"
install -m 0644 debian/amelia-store.desktop \
  "${ROOT}/share/applications/amelia-store.desktop"
install -m 0644 debian/amelia-wallpaper.desktop \
  "${ROOT}/share/applications/amelia-wallpaper.desktop"

install -m 0644 debian/icons/Amelia-Icons/index.theme \
  "${ROOT}/share/icons/Amelia-Icons/index.theme"
install -m 0644 debian/icons/Amelia-Icons-Dark/index.theme \
  "${ROOT}/share/icons/Amelia-Icons-Dark/index.theme"
cp -a debian/icons/Amelia-Icons/192x192 "${ROOT}/share/icons/Amelia-Icons/"
cp -a debian/icons/Amelia-Icons/scalable "${ROOT}/share/icons/Amelia-Icons/"
cp -a debian/icons/Amelia-Icons/192x192 "${ROOT}/share/icons/Amelia-Icons-Dark/"
cp -a debian/icons/Amelia-Icons/scalable "${ROOT}/share/icons/Amelia-Icons-Dark/"
cp -a debian/icons/Amelia-Icons-Dark/scalable/. \
  "${ROOT}/share/icons/Amelia-Icons-Dark/scalable/"

install -m 0644 third_party/xdg-desktop-portal-ash/ash.portal \
  "${ROOT}/share/xdg-desktop-portal/portals/ash.portal"
install -m 0644 third_party/xdg-desktop-portal-ash/ash-portals.conf \
  "${ROOT}/share/xdg-desktop-portal/ash-portals.conf"

sed "s|/usr/libexec/xdg-desktop-portal-ash|${LIBEXECDIR}/xdg-desktop-portal-ash|g" \
  third_party/xdg-desktop-portal-ash/xdg-desktop-portal-ash.service \
  > "${ROOT}/lib/systemd/user/xdg-desktop-portal-ash.service"
chmod 0644 "${ROOT}/lib/systemd/user/xdg-desktop-portal-ash.service"

sed "s|/usr/libexec/xdg-desktop-portal-ash|${LIBEXECDIR}/xdg-desktop-portal-ash|g" \
  third_party/xdg-desktop-portal-ash/org.freedesktop.impl.portal.desktop.ash.service \
  > "${ROOT}/share/dbus-1/services/org.freedesktop.impl.portal.desktop.ash.service"
chmod 0644 \
  "${ROOT}/share/dbus-1/services/org.freedesktop.impl.portal.desktop.ash.service"

find "${OUT_DIR}" -maxdepth 1 \( -name '*.so' -o -name '*.so.*' \) \
  ! -name '*.TOC' ! -name '*.unstripped' \
  -exec cp -a --no-preserve=ownership -t "${LIB_ROOT}/amelia-shell" {} +

find "${OUT_DIR}" -maxdepth 1 \
  \( -name 'icudtl.dat' -o -name '*.pak' -o -name 'vk_swiftshader_icd.json' \) \
  -exec cp -a --no-preserve=ownership -t "${LIB_ROOT}/amelia-shell" {} +

install_pam_policy
write_install_manifest
verify_staged_layout
