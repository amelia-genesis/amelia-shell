#!/usr/bin/env bash
set -euo pipefail

DESTDIR="${DESTDIR:-}"
PREFIX="${PREFIX:-/usr}"
LIBDIR="${LIBDIR:-${PREFIX}/lib}"
LIBEXECDIR="${LIBEXECDIR:-${PREFIX}/libexec}"
OUT_DIR="${OUT_DIR:-out/Amelia}"

ROOT="${DESTDIR}${PREFIX}"
LIB_ROOT="${DESTDIR}${LIBDIR}"
LIBEXEC_ROOT="${DESTDIR}${LIBEXECDIR}"

install_pam_policy() {
  if [[ -z "${DESTDIR}" ]]; then
    return 0
  fi
  local os_id=""
  if [[ -r /etc/os-release ]]; then
    os_id="$(. /etc/os-release && printf '%s %s' "${ID:-}" "${ID_LIKE:-}")"
  fi
  if [[ "${os_id}" != *debian* && ! -e /etc/debian_version ]]; then
    return 0
  fi
  if [[ -e "${DESTDIR}/etc/pam.d/amelia-shell" ]]; then
    return 0
  fi
  install -d "${DESTDIR}/etc/pam.d"
  install -m 0644 debian/pam/amelia-shell "${DESTDIR}/etc/pam.d/amelia-shell"
}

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
