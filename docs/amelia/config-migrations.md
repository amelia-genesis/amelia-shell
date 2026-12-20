# Amelia configuration migration and rollback

Amelia keeps its generated configuration separate from host desktop settings.
This document records where each prior wave writes data, how a staged package
upgrade preserves existing user files, and how to undo Amelia's configuration
without erasing host GTK, Qt, KDE, Foot, or GSettings state.

## Configuration locations

All paths honor `XDG_CONFIG_HOME`, `XDG_DATA_HOME`, `XDG_STATE_HOME`, and
`HOME`. When an XDG variable is unset, the standard `~/.config`,
`~/.local/share`, and `~/.local/state` defaults apply. Paths containing spaces
are passed through quoted command arguments.

| Data | Path | Owner |
| --- | --- | --- |
| Amelia settings state | `$XDG_CONFIG_HOME/amelia-shell/settings-state.json` | User data, preserved by cleanup |
| Isolated Fontconfig | `$XDG_CONFIG_HOME/amelia-shell/fontconfig/fonts.conf` | Generated |
| Foot palette and config | `$XDG_CONFIG_HOME/amelia-shell/foot/amelia-colors.ini` and `foot.ini` | Generated |
| Qt5/Qt6 color scheme and config | `$XDG_CONFIG_HOME/amelia-shell/qt5ct/` and `qt6ct/` | Generated |
| KDE color and icon settings | `$XDG_CONFIG_HOME/amelia-shell/kdeglobals` | Generated |
| GTK theme data | `$XDG_DATA_HOME/amelia-shell/themes/Amelia-MD3/` | Generated |
| GSettings keyfile backend | `$XDG_CONFIG_HOME/glib-2.0/settings/keyfile` | Generated keyfile store |
| Session log | `$XDG_STATE_HOME/amelia-shell/amelia-shell.log` | Session runtime |
| Package install manifest | `$PREFIX/share/amelia-shell/install-manifest.txt` | Package metadata |

Older Amelia revisions wrote directly into host configuration locations. The
legacy files are:

- `$XDG_CONFIG_HOME/gtk-3.0/amelia-md3.css` and `gtk-4.0/amelia-md3.css`
- `$XDG_CONFIG_HOME/foot/amelia-colors.ini`
- Amelia keys in `$XDG_CONFIG_HOME/gtk-3.0/settings.ini` and
  `gtk-4.0/settings.ini` (`gtk-theme-name=Amelia-MD3`,
  `gtk-icon-theme-name=Amelia-Icons` or `Amelia-Icons-Dark`,
  `gtk-font-name=Roboto 10`)
- Amelia `@import` lines in `gtk-3.0/gtk.css` and `gtk-4.0/gtk.css`
- Amelia `include=` lines in `foot/foot.ini`

The current `amelia_theme_sync.cc` does not write those legacy host files. It
writes the generated theme, Fontconfig, Foot, Qt, and KDE files only under the
Amelia directories in the table above. Its GSettings updates launch
`gsettings` with `GSETTINGS_BACKEND=keyfile`, so they do not modify the host
dconf database.

## Staged install and upgrade

`scripts/install-prefix.sh` installs only below `DESTDIR` when staging is used.
`PREFIX`, `LIBDIR`, and `LIBEXECDIR` are resolved and rejected if they escape
the staged root. `AMELIA_STAGE_PAM` accepts `0`, `1`, or `auto`; a staged PAM
policy is written only inside `DESTDIR` and only when missing.

The installer writes a sorted manifest to
`$DESTDIR$PREFIX/share/amelia-shell/install-manifest.txt` containing:

- `prefix=<PREFIX>`
- `package_version=<version from debian/changelog>`
- one path per installed file or symlink, relative to `DESTDIR`, including the
  manifest itself and the staged PAM policy when installed

An upgrade replaces package-owned files under the install prefix and leaves
`$XDG_CONFIG_HOME/amelia-shell`, `$XDG_DATA_HOME/amelia-shell`,
`$XDG_STATE_HOME/amelia-shell`, and all host configuration files untouched.
Existing `settings-state.json` values are read by theme sync and are not
rewritten by installation.

## Reversible cleanup with `amelia-session --restore-gnome`

`amelia-session --restore-gnome` removes only Amelia-generated content:

1. It deletes legacy `amelia-md3.css` files from `gtk-3.0` and `gtk-4.0`.
2. It removes only `@import` lines that reference `amelia-md3.css` from user
   `gtk.css` files. Other CSS lines are preserved. A file is deleted only when
   it is empty after that removal.
3. It removes only exact Amelia values from `gtk-3.0/settings.ini` and
   `gtk-4.0/settings.ini`. Host theme, font, and preference keys remain, and a
   file is deleted only when no non-whitespace content remains.
4. It deletes legacy `$XDG_CONFIG_HOME/foot/amelia-colors.ini` and removes only
   `include=` lines referencing `amelia-colors.ini` from `foot/foot.ini`,
   preserving the rest of the user file.
5. It deletes the generated Fontconfig, Foot, Qt5ct, Qt6ct, and KDE files under
   `$XDG_CONFIG_HOME/amelia-shell`, removes empty Amelia directories, and
   removes the generated `Amelia-MD3` theme directory under
   `$XDG_DATA_HOME/amelia-shell/themes/`. It never removes
   `settings-state.json`.
6. It resets a GSettings key only when the current host value is one of
   Amelia's generated values: `icon-theme` (`Amelia-Icons` or
   `Amelia-Icons-Dark`), `gtk-theme` (`Amelia-MD3`), `font-name` (`Roboto 10`),
   or `document-font-name` (`Roboto 11`). It runs `gsettings reset` against the
   host backend and never calls `gsettings set`.

Run it with the same `HOME` and `XDG_*` environment that was used for the
session. For a custom configuration directory:

```sh
XDG_CONFIG_HOME="/path with spaces/config" \
XDG_DATA_HOME="/path with spaces/data" \
amelia-session --restore-gnome
```

The command leaves the GSettings keyfile backend file in place because it is
not host dconf and is not read when the host desktop uses dconf. A user who
wants to discard Amelia's keyfile state can remove
`$XDG_CONFIG_HOME/glib-2.0/settings/keyfile` after switching away from Amelia.

## Rollback of an installed package

1. Reinstall the previous package version with the distribution package
   manager, or restore the package files from a previous staged `DESTDIR`.
2. Use `$PREFIX/share/amelia-shell/install-manifest.txt` from the version being
   removed to identify package-owned paths under the install prefix.
3. Run `amelia-session --restore-gnome` under the user's XDG environment to
   remove generated theme files and legacy host snippets.
4. Do not delete `$XDG_CONFIG_HOME/amelia-shell/settings-state.json` or host
   GTK/Qt/Foot files during rollback. User settings and `settings-state.json`
   remain valid across upgrades and downgrades.

## Audited limits

The GLib keyfile backend has a fixed path of
`$XDG_CONFIG_HOME/glib-2.0/settings/keyfile`; GLib does not accept an alternate
keyfile path or read the keyfile from `XDG_CONFIG_DIRS`. Scoping that file under
`$XDG_CONFIG_HOME/amelia-shell` would require changing `XDG_CONFIG_HOME` for all
session applications, which would move their normal configuration paths and
break theme propagation. The keyfile backend is therefore kept isolated from
host dconf without changing application configuration behavior. No host GTK or
Qt settings file is overwritten by theme sync.
