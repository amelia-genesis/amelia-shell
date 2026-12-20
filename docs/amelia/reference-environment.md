# Reference environment: observed values

This document records the machine and package versions actually observed for
the Amelia Shell work at base commit
`cca8506cb193b7c68286947a3d9e771f1c0e6efb` on 2026-12-18. It is evidence from
one host, not a fixed Debian Testing image or a claim that the host is an
official Debian Testing snapshot.

## Machine

| Item | Observed value |
| --- | --- |
| Host name | `magnolia` |
| Operating system | Debian GNU/Linux forky/sid (`ID=debian`, `VERSION_CODENAME=forky`) |
| Kernel | `7.3.8-cachyos` (`x86_64`) |
| Hardware | Dell Inc. Latitude 5590, SKU 0817, version A00 |
| Firmware | 1.41.0, dated 2025-04-09 |
| CPU | Intel Core i5-8250U, 4 cores / 8 threads, 1.60 GHz base |
| GPU | Intel Kaby Lake-R GT2 UHD Graphics 620 |
| Memory | 7,984,360 kB total |
| Disk | KINGSTON SNV2S500G |
| Ethernet | Intel Ethernet Connection (4) I219-LM |
| Wireless | Intel Wireless 8265 / 8275 |
| Display manager | gdm3 51.2-1 |
| Default systemd target | `graphical.target` |
| systemd / logind | 262.2-1 |
| Python | 3.14.11 |
| C compiler | Debian GCC 16.2.0-8 |
| CMake | not installed |

## Reference stack package versions

Versions below were read with
`dpkg-query -W -f='${binary:Package}\t${Version}\n' <package>`.

| Package | Version |
| --- | --- |
| `pipewire` | `1.6.12-1+b1` |
| `pipewire-bin` | `1.6.12-1+b1` |
| `pipewire-pulse` | `1.6.12-1+b1` |
| `libpipewire-0.3-0t64` | `1.6.12-1+b1` |
| `wireplumber` | `0.5.21-1` |
| `network-manager` | `1.58.1-1+b1` |
| `upower` | `1.91.6-1` |
| `systemd` | `262.2-1` |
| `seatd` | not installed |
| `xwayland` | `2:24.1.15-1` |
| `xdg-desktop-portal` | `1.22.1+ds-1` |
| `xdg-desktop-portal-gtk` | `1.15.3-2` |
| `fcitx5` | `5.1.25-2` |
| `fcitx5-modules` | `5.1.25-2` |
| `foot` | `1.28.0-1` |
| `fonts-roboto` | `2:3.016-1` |
| `fontconfig` | `2.17.1-5` |
| `libfontconfig1` | `2.17.1-5` |
| `libgtk-3-0t64` | `3.24.52-3` |
| `libgtk-4-1` | `4.24.1+ds-1` |
| `libqt5core5t64` | `5.15.19+dfsg-9` |
| `libqt6core6t64` | `6.11.2+dfsg-8` |
| `libpam0g` | `1.7.0-8` |
| `libpam-runtime` | `1.7.0-8` |
| `libpam-modules` | `1.7.0-8` |
| `libdbus-1-3` | `1.16.6-2` |
| `dbus-daemon` | `1.16.6-2` |
| `libdconf1` | `51.0-2` |
| `dconf-gsettings-backend` | `51.0-2` |
| `gsettings-desktop-schemas` | `51.0-2` |
| `libpulse0` | `17.0+dfsg1-3+b1` |
| `xdg-utils` | `1.2.1-2` |

Observed executable locations:

- `xdg-desktop-portal` is `/usr/libexec/xdg-desktop-portal`.
- `pipewire`, `pw-dump`, `pw-link`, and `pw-cli` are provided by
  `pipewire-bin`; `pipewire.conf` is `/usr/share/pipewire/pipewire.conf`.
- `dbus-daemon` is `/usr/bin/dbus-daemon`.
- `wpctl` is `/usr/bin/wpctl` from `wireplumber`; `pactl` is absent.
- `gsettings` is `/usr/bin/gsettings`.
- `fcitx5` and `foot` are installed.

## Missing from this host

The following host facts were not observed, so they remain unverified for this
task:

- `Xvfb`, `xdotool`, and `cmake` are not installed, so the portal Python suites
  and desktop C++ probe could not be run.
- No built `amelia-shell` binary is present, so portal and session runtime
  prerequisites are incomplete.
- `pactl` is absent; the audio probe helper available on this host is
  `wpctl`.
- The host is Debian forky/sid, not a recorded Debian Testing amd64 reference
  machine. A package snapshot from a real Testing installation was not
  captured.
- No real Ash session, Wayland compositor, Xvfb display, system D-Bus, PAM
  change, or display-manager change was exercised.
- No `.deb` was built and no package contents or shared-library dependencies
  were inspected.
- No C++ compile or gtest execution was possible in this extracted tree.

These limits are environment gates for the install-layout task, not results
that were evaluated and passed.
