# Standalone Amelia Core Apps (`libameliamaterial`, `mizuki-fm`, `amelia-terminal`, `amelia-store`, and Native Polkit Agent)

*   **Author:** Michael Vu
*   **Status:** Proposed
*   **Date:** 2026-12-25

--------------------------------------------------------------------------------

## Overview

This design specifies how to restore ChromiumOS-style core desktop applications—File Manager (`mizuki-fm`), Terminal (`amelia-terminal`), and App Store (`amelia-store`)—alongside a shared UI library (`libameliamaterial`) and an in-shell native Material Design 3 (MD3) Polkit authentication agent for Amelia Shell and general Linux distributions (Debian, Arch, Fedora, and generic Linux). All four standalone C++20/Meson repositories live under the `amelia-genesis` GitHub organization, run out-of-process from the `amelia-shell` Wayland compositor, and carry zero dependencies on Chromium (`chrome/`, `content/`, `Blink`, `V8`) or the `amelia-shell` source tree.

## The Problem

Amelia Shell carves ChromiumOS Ash and Exo out of Chromium without `chrome/`, `content/`, `Blink`, or `V8`. That design leaves four concrete gaps on a daily-use Linux desktop:

1.  **Missing ChromiumOS Files and Terminal apps:** Upstream ChromeOS Files (`ui/file_manager/` + `chrome/browser/ash/file_manager/`) is a System Web App that depends on Blink, V8, and ChromeOS-only private APIs. Upstream Terminal (`libapps`/`hterm`/`nassh`) is absent from the repository and relies on `crosh`/`vsh`. Users currently fall back to third-party desktop apps (`nautilus`, `foot`) with mismatched visual design and missing shell integration.
2.  **In-process coupling in `ash/amelia_store/` and missing contract writers:** Today `amelia-shell` links `ash/amelia_store:amelia_store_views` directly inside the compositor process, and `amelia_store_ui` pulls in `//ash`, `//cc`, `//gpu/*`, `//components/viz/*`, and `//ui/views`. Meanwhile, `AmeliaAppListClient` reads `~/.config/amelia-shell/installs.json` and `~/.cache/amelia-shell/store-index.json`, but nothing in `ash/amelia_store/` writes either file, and `store_client.cc` hardcodes Debian-only `apt-get`/`dpkg-query` calls.
3.  **No Polkit authentication agent in `amelia-session`:** Neither `debian/bin/amelia-session` nor `debian/control` starts or depends on a Polkit agent, even though `amelia_settings_client.cc` and `store_client.cc` already invoke `pkexec`. Privileged `UDisks2` mounts (`mizuki-fm`) and `PackageKit`/`pkexec` installs (`amelia-store`) fail with `NotAuthorized` in GUI sessions.
4.  **Protocol and theme-export gaps for standalone apps:** Sommelier currently drops `zxdg_decoration_manager_v1`, `zwp_text_input_manager_v3`, `zwp_input_method_manager_v2`, `zwp_primary_selection_device_manager_v1`, `xdg_activation_v1`, and `wp_cursor_shape_manager_v1`, and `sommelier-data-device-manager.cc:360` dereferences a null `host_icon`. `AmeliaThemeSync` exports GTK CSS and a 6-color `foot` INI but emits no machine-readable JSON token file.

To solve these problems without breaking process isolation, cross-distro packaging, or the zero-Chromium boundary, this design introduces `libameliamaterial` (a thin GTK4/GDK4 window host paired with custom-drawn Cairo/Pango/HarfBuzz ChromeOS MD3 rendering), stages three independent leaf apps (`amelia-terminal`, `mizuki-fm`, `amelia-store`), integrates a native MD3 Polkit agent inside `amelia-shell` (delegating PAM strictly to `polkit-agent-helper.socket` / `polkit-agent-helper-1`), adds atomic `theme-tokens.json` export to `AmeliaThemeSync`, and retires in-tree `ash/amelia_store/` only after feature parity passes.

## Goals

*   **Zero Chromium/Blink coupling:** Build `libameliamaterial`, `mizuki-fm`, `amelia-terminal`, and `amelia-store` as independent C++20/Meson projects using standard Linux system packages, packaged for Debian (`.deb`), Arch (`PKGBUILD`), Fedora (`.spec`), and generic Meson prefix installs.
*   **Process isolation:** Run Files, Terminal, and Store as separate OS processes so crashes, OOM kills, or blocked USB/FUSE/package I/O cannot crash or freeze `amelia-shell`. The Polkit UI runs inside `amelia-shell` as a compositor system modal while PAM verification stays isolated inside `polkit-agent-helper-1` (via systemd socket activation or setuid fallback).
*   **Shared ChromeOS MD3 UI core (`libameliamaterial`):** Avoid duplicating windowing, input, theming, and widget code across apps. Provide live light/dark sync via `~/.config/amelia-shell/theme-tokens.json` with `org.freedesktop.portal.Settings` `color-scheme` and built-in MD3 fallback when run outside Amelia Shell.
*   **Working Vietnamese input and cross-DE support:** Support Vietnamese `fcitx5` Telex/VNI IME across all three apps (rename, search, terminal input), Wayland and X11 sessions, fractional scaling, and client-side decorations (CSD) on compositors that refuse server-side decorations (e.g., GNOME Mutter).
*   **`amelia-terminal` v1:** Tabbed MD3 terminal backed by pinned `libvterm` and Linux PTY (`$SHELL`), bounded scrollback with reflow, selection/copy/paste, `Ctrl+Click` URL opening, font zoom, OSC 7/8, bracketed paste, and 60 Hz responsiveness under high-throughput output at 4K.
*   **`mizuki-fm` v1:** Navigation sidebar plus single content pane layout, fully asynchronous directory scanning/stat/MIME/file operations, FreeDesktop Trash v1.0 (including per-mount `.Trash-$UID` and `EXDEV` handling), `UDisks2` removable drive mount/eject, `inotify` live refresh, hidden-file toggle, and conflict/cancellation dialogs.
*   **`amelia-store` v1 & clean decoupling:** Cross-distro Flatpak tier-1 plus runtime-optional PackageKit tier-2 (cleanly disabled on Arch and immutable distros), `libappstream` (or lifted `store_appstream_parser`) catalog indexing, atomic writer for `~/.config/amelia-shell/installs.json` and `~/.cache/amelia-shell/store-index.json`, single-instance `--app=<id>`, preservation of the Python/GTK4 version on `legacy/gtk4` until parity passes, and subsequent removal of `ash/amelia_store/` from `amelia-shell`.
*   **Native in-shell MD3 Polkit agent:** Register `org.freedesktop.PolicyKit1.AuthenticationAgent` on `dbus::Bus::SYSTEM` from `amelia-shell`, render the system-modal password dialog via Ash `kShellWindowId_SystemModalContainer` + `ui::Views`, and delegate PAM verification strictly to `/run/polkit/agent-helper.socket` (Polkit 127+) with fallback to setuid `/usr/lib/polkit-1/polkit-agent-helper-1` or `/usr/libexec/polkit-agent-helper-1`.
*   **Automated verification & observability:** Emit structured per-app logs (`$XDG_STATE_HOME/<app>/<app>.log` or `sd-journal`) and ship Meson unit and headless integration tests covering `libvterm`/PTY, POSIX/Trash `EXDEV`, JSON schema compatibility, and theme token reload.

## Non-Goals

*   Restoring upstream ChromiumOS System Web Apps (`chrome://file-manager`, `hterm`/`nassh`) or re-introducing `chrome/`, `content/`, `Blink`, or `V8` into any app repository.
*   Running `mizuki-fm`, `amelia-terminal`, or `amelia-store` in-process inside `amelia-shell` (only the compositor-level Polkit system-modal dialog lives in-shell, with PAM kept outside).
*   Replacing `xdg-desktop-portal-gtk` `FileChooser` or `AppChooser` routing in `third_party/xdg-desktop-portal-ash/ash-portals.conf` during v1.
*   `mizuki-fm` v1: Cloud drives (`DriveFS`), network shares (`SMB`/`SFTP`/`GVFS`), virtual archive browsing, cross-app Wayland drag-and-drop (deferred post-v1), video/PDF thumbnailing, and full-disk search indexing.
*   `amelia-terminal` v1: `crosh`/`vsh`/`Crostini`, built-in SSH client UI (`nassh`), split panes, and Sixel/Kitty graphics protocols.
*   Writing custom Wayland wire-protocol IME, popup, or X11 fallback plumbing from scratch inside `libameliamaterial` (delegated to the thin GTK4/GDK4 canvas host).
*   Hard-requiring `PackageKit` on Arch Linux or immutable OSTree distributions.

## Resolved Design Decisions

*   **Decision 1 (`libappstream` baseline):** `amelia-store` depends directly on system `libappstream >= 1.0` (`AsPool` binary cache and full `xml:lang` locale support on Debian 13, Ubuntu 24.04+, Fedora 40+, and Arch Linux), keeping only Amelia's ID normalization, PWA filtering, and Flatpak/system deduplication rules.
*   **Decision 2 (Polkit agent placement & transport):** The native ChromeOS MD3 Polkit authentication agent lives **inside `amelia-shell`** using Ash `kShellWindowId_SystemModalContainer`, `ui::Views`, and existing `//dbus` on `dbus::Bus::SYSTEM`. It delegates PAM verification to `/run/polkit/agent-helper.socket` first (Polkit 127+ systemd socket activation writing `<username>\n<cookie>\n`) and falls back to setuid `/usr/lib/polkit-1/polkit-agent-helper-1` or `/usr/libexec/polkit-agent-helper-1` (writing `<cookie>\n`).
*   **Decision 3 (4K canvas backend in `libameliamaterial`):** v1 uses `GtkDrawingArea` (Cairo + Pango/HarfBuzz + damage tracking + cached `cairo_surface_t` glyph atlas) behind a thin `CanvasBackend` seam so `GtkGLArea` can be added strictly for `amelia-terminal`'s viewport later only if 4K benchmarks exceed 16.6 ms.

## Critical User Journeys (CUJs)

### CUJ 1: Live MD3 Theme Sync Under Amelia Shell and Standalone Fallback

*   **Given**: `amelia-terminal`, `mizuki-fm`, and `amelia-store` are open under Amelia Shell with `~/.config/amelia-shell/theme-tokens.json` present.
*   **When**: The user switches Amelia Shell from light mode to dark mode (or changes accent color/font), and in a separate check launches `mizuki-fm` inside GNOME or Sway without Amelia Shell running.
*   **Then**: `AmeliaThemeSync` atomically replaces `theme-tokens.json` with an incremented `generation`; all three running apps detect the update via directory watch and repaint in the new palette without restart. When launched without `theme-tokens.json`, `mizuki-fm` falls back to `org.freedesktop.portal.Settings` `color-scheme` and its compiled-in MD3 palette.

### CUJ 2: Vietnamese Input and High-Throughput Output in `amelia-terminal`

*   **Given**: `amelia-terminal` is running under Amelia Shell with `fcitx5` active on a 4K fractional-scale display (150%).
*   **When**: The user types Vietnamese Telex/VNI text with stacked diacritics (`ệ`, `ữ`, `ắ`), opens `vim`/`tmux`, runs a high-output command (`cat` of a multi-MB file), `Ctrl+Clicks` a URL, and zooms font size (`Ctrl+Plus`/`Ctrl+0`).
*   **Then**: Preedit text updates inline with a correctly positioned candidate popup and unclipped diacritics; mouse clicks still pass to `vim`/`tmux` while `Ctrl+Click` opens the URL via default handler; rapid output coalesces on frame callbacks without starving keyboard input or dropping compositor responsiveness.

### CUJ 3: Safe Async File Operations and USB Trash in `mizuki-fm`

*   **Given**: `mizuki-fm` is open showing a 50,000-entry local directory and a removable USB drive discovered via `UDisks2`.
*   **When**: The user searches/renames a file (including a non-UTF-8 filename), cancels a large cross-filesystem copy, moves a file on the USB drive to Trash, and clicks Eject on the USB drive.
*   **Then**: The UI stays responsive because all `readdir`/`lstat`/MIME/copy calls run on worker threads; non-UTF-8 names render with replacement characters while syscalls preserve raw byte paths; Trash uses per-mount `.Trash-$UID` (or prompts for permanent deletion on `EXDEV`); privileged mount/eject triggers the native MD3 Polkit dialog via `polkit-agent-helper-1`.

### CUJ 4: Cross-Distro App Install, Launcher Sync, and Graceful Arch Mode in `amelia-store`

*   **Given**: `amelia-store` is launched via `amelia-store --app=<id>` on Debian (with Flatpak and PackageKit), Fedora, and Arch Linux (without `PackageKit`).
*   **When**: The user searches the unified catalog, installs a Flatpak app (or a native package on Debian/Fedora), and re-opens the Amelia Shell App List launcher.
*   **Then**: Only one window opens and focuses; `amelia-store` atomically updates `~/.config/amelia-shell/installs.json` and `~/.cache/amelia-shell/store-index.json` so Amelia Shell displays promise progress and search results; PackageKit installs prompt through the native MD3 Polkit agent; on Arch without healthy PackageKit, `amelia-store` operates in Flatpak-only mode with clear status text and no crash or transaction error.

--------------------------------------------------------------------------------

## Technical Plan (Architecture)

### 1. Repository Topology & Process Boundaries

All four standalone C++20/Meson repositories live under `https://github.com/amelia-genesis/` and form an acyclic dependency DAG with zero compile-time or link-time references to `amelia-shell` or Chromium:

```text
+-------------------------------------------------------------------+
|                     amelia-shell (Compositor)                     |
|  Ash + Exo + Sommelier + AmeliaThemeSync + AmeliaAppListClient    |
|  - Writes: ~/.config/amelia-shell/theme-tokens.json (atomic)      |
|  - Reads : ~/.config/amelia-shell/installs.json                   |
|  - Reads : ~/.cache/amelia-shell/store-index.json                 |
|  - Launches apps via .desktop / XDG / CLI (--app=<id>)            |
+-------+-------------------------+-------------------+-------------+
        | Wayland / X11 + D-Bus   |                   |
        | (via Sommelier/GTK4)    |                   |
        v                         v                   v
+---------------+       +-----------------+   +---------------+
|amelia-terminal|       |    mizuki-fm    |   | amelia-store  |
| libvterm + PTY|       | POSIX + Trash + |   | Flatpak T1 +  |
| scrollback    |       | UDisks2 D-Bus   |   | opt. PK T2 +  |
|               |       |                 |   | AppStream     |
+-------+-------+       +--------+--------+   +-------+-------+
        |                        |                    |
        +------------------------+--------------------+
                                 | pkg-config (or Meson .wrap)
                                 v
                +--------------------------------+
                |       libameliamaterial        |
                | Thin GTK4/GDK4 canvas host +   |
                | custom-drawn Cairo/Pango/HB    |
                | MD3 widgets + theme watcher +  |
                | icon resolver + JSON helpers   |
                +--------------------------------+

+-------------------------------------------------------------------+
|              In-Shell MD3 Polkit Authentication Agent             |
|  Hosted inside amelia-shell (kShellWindowId_SystemModalContainer) |
|  - D-Bus: org.freedesktop.PolicyKit1.AuthenticationAgent          |
|  - Primary: /run/polkit/agent-helper.socket (Polkit 127+)         |
|  - Fallback: setuid /usr/lib/polkit-1/polkit-agent-helper-1       |
|  - UI: Ash ui::Views system-modal password/identity dialog        |
+-------------------------------------------------------------------+
```

Each leaf application runs in its own OS process. A crash, out-of-memory kill, or blocked syscall inside `amelia-terminal`, `mizuki-fm`, or `amelia-store` cannot take down `amelia-shell`. The Polkit UI runs inside `amelia-shell` to guarantee compositor-level system-modal stacking and input grab while PAM stays isolated inside `polkit-agent-helper-1`.

### 2. Shared Library: `libameliamaterial`

`libameliamaterial` is built as a C++20/Meson library (`amelia-material.pc`, SemVer API, system `pkg-config` first with pinned Meson `.wrap` fallback for distros that do not yet package it).

*   **Window host layer (Thin GTK4/GDK4 Canvas):** Creates a plain `GtkWindow` containing a `GtkDrawingArea` behind a thin `CanvasBackend` seam (Cairo + Pango/HarfBuzz + damage tracking + cached `cairo_surface_t` glyph atlas for v1, allowing an optional `GtkGLArea` backend strictly for `amelia-terminal`'s viewport later if 4K benchmarks exceed 16.6 ms). Default GTK/Libadwaita styling is suppressed (`gtk-application-prefer-dark-theme` unused, empty transparent widget CSS on the root host) so 100% of visible UI is painted by custom Cairo/Pango/HarfBuzz MD3 code. GTK4/GDK4 handles Wayland and X11 connections, fractional scaling, `fcitx5` Vietnamese IME (`GtkIMContext` with `set_cursor_location` and preedit callbacks), clipboard/primary selection, popup grabs (`GtkPopover` or overlay surface), client-side decorations (CSD) on compositors that reject `xdg-decoration` (e.g., GNOME Mutter), and base AT-SPI2 surface registration.
*   **Custom MD3 rendering & widget core:**
    *   MD3 geometry primitives (rounded containers, tonal surface elevation layers, outline strokes, ripple state machines, focus rings).
    *   Reusable widgets: titlebar/CSD controls, tab strip, pill/tonal/outlined buttons, search/text field (wired to `GtkIMContext` preedit, cursor movement, selection, undo, copy/paste), virtualized list and grid viewport (only lays out and paints visible items), context menu, modal confirmation dialog, progress banner, and toast overlay.
    *   Keyboard traversal (`Tab`/`Shift+Tab`, arrow keys, `Enter`/`Space`, `Escape`) built into the widget focus tree from day 1.
*   **Rendering performance contract:** Coalesce redraws on GDK frame-clock ticks, invalidate only changed rectangles via damage tracking, and cache decoded icons/images in a bounded offscreen `cairo_surface_t` LRU cache (default cap 128 MB per process).
*   **Theme sync & standalone fallback:**
    *   Watches the directory `~/.config/amelia-shell/` (using `GFileMonitor` / `inotify` for `MOVED_TO` and `CLOSE_WRITE` so atomic renames do not detach the watch).
    *   Reads `~/.config/amelia-shell/theme-tokens.json`. On parse error or missing file, logs a warning with path and `generation` and falls back to `org.freedesktop.portal.Settings` (`org.freedesktop.appearance.color-scheme`) plus compiled-in MD3 light/dark palettes.
*   **Icon resolver:** Ports the BFS theme-inheritance lookup from `ash/amelia_shell/amelia_icon_resolver.{h,cc}` to standard C++20 `std::filesystem`, adding SVG rasterization via `librsvg2` and PNG loading cached in memory.
*   **Shared utilities:** Atomic file writer (`write temp in same dir -> fsync -> rename`), tolerant JSON parser wrapper, structured logger writing to `$XDG_STATE_HOME/<app>/<app>.log` (rotating) with `stderr`/`sd-journal` support, and startup diagnostics logging display backend (`wayland`/`x11`), scale factor, IME module, and active theme source/generation.

### 3. Versioned Filesystem Contracts

All cross-process JSON files enforce a single writer, include `schema_version`, and use atomic temp-file replacement in the target directory.

*   **`~/.config/amelia-shell/theme-tokens.json`** *(Writer: `amelia-shell` / `AmeliaThemeSync`; Readers: `libameliamaterial` apps)*:
    ```json
    {
      "schema_version": 1,
      "generation": 42,
      "updated_at_ms": 1766640000000,
      "dark": true,
      "ui_font": "Roboto",
      "ui_font_size": 13,
      "mono_font": "JetBrains Mono",
      "mono_font_size": 13,
      "icon_theme": "Amelia-Icons-Dark",
      "colors": {
        "primary": "#A8C7FA",
        "on_primary": "#062E6F",
        "primary_container": "#0842A0",
        "on_primary_container": "#D3E3FD",
        "secondary_container": "#004A77",
        "app_base": "#131314",
        "app_base_shaded": "#1E1F20",
        "base_elevated": "#28292A",
        "system_base_elevated_opaque": "#28292A",
        "system_on_base": "#E3E3E3",
        "header": "#1E1F20",
        "header_unfocused": "#18191A",
        "on_surface": "#E3E3E3",
        "on_surface_variant": "#C4C7C5",
        "outline": "#444746",
        "separator": "#333537",
        "hover_on_subtle": "#2D2E30",
        "error": "#F2B8B5",
        "on_error": "#601410",
        "positive": "#6DD58C",
        "warning": "#FDD663"
      },
      "ansi_palette": ["#1E1F20", "#F28B82", "... 16 hex entries total ..."]
    }
    ```
*   **`~/.config/amelia-shell/installs.json`** *(Writer: `amelia-store`; Reader: `amelia-shell` `AmeliaAppListClient`)*:
    Preserves the existing contract expected by `amelia_app_list_client.cc`:
    ```json
    {
      "schema_version": 1,
      "items": [
        {
          "id": "org.example.App",
          "status": "pending|installing|ready|error",
          "name": "Example App",
          "icon_path": "/abs/path/to/icon.png",
          "progress": 0.45,
          "error_message": ""
        }
      ]
    }
    ```
    Writes preserve unknown keys on round-trip and coordinate with an advisory `flock` lock file so concurrent operations cannot truncate or lose updates.
*   **`~/.cache/amelia-shell/store-index.json`** *(Writer: `amelia-store`; Reader: `amelia-shell` `AmeliaAppListClient`)*:
    Preserves the existing search-index contract:
    ```json
    {
      "schema_version": 1,
      "updated_at_ms": 1766640000000,
      "apps": [
        {
          "id": "org.example.App",
          "name": "Example App",
          "summary": "Short one-line summary",
          "legacy_aliases": ["apt:example"]
        }
      ]
    }
    ```

### 4. `amelia-terminal` Architecture

*   **VT parser & PTY engine:**
    *   Links a pinned `libvterm` release via Meson `.wrap` (with optional `-Dsystem_libvterm=true` guarded by `>= 0.3.3, < 0.4.0`) to eliminate 0.2 vs. 0.3 ABI breakage across Debian, Fedora, and Arch.
    *   Spawns user login `$SHELL` (or `-e <cmd>`) via `openpty()`/`fork()` with `O_CLOEXEC` (and `close_range` before `exec`), `setsid()`, `TIOCSCTTY`, default signal mask reset, and debounced `TIOCSWINSZ` updates.
    *   Tracks active foreground child PID/process name per tab to show a close confirmation modal before terminating running jobs.
*   **Scrollback & selection:** Implements a compact bounded ring buffer (target <= 16 B/cell plus side-table for wide/combining grapheme clusters, configurable line cap defaulting to 10,000 lines) fed by `VTermScreenCallbacks::sb_pushline` / `sb_popline`, supporting resize reflow and selection across wrapped/scrolled lines.
*   **Rendering fast path:**
    *   Snaps cell dimensions to physical pixels at the active fractional scale factor.
    *   Uses a pre-rasterized glyph atlas for ASCII and box-drawing codepoints; routes Vietnamese combining marks, CJK wide glyphs, and emoji through Pango/HarfBuzz with explicit vertical padding so stacked diacritics (`ệ`, `ữ`, `ắ`) are not clipped.
    *   Marks dirty rows from `libvterm` damage callbacks and coalesces burst PTY reads (`cat`, `ninja`) onto the GTK frame clock with backpressure so keyboard input stays responsive.
*   **Input & shell UX:** Handles inline `GtkIMContext` preedit overlay (positioned at cursor rect) with Vietnamese Telex/VNI support, bracketed paste mode, clipboard (`Ctrl+Shift+C`/`V`) and primary selection (middle-click paste), `Ctrl+Click` URL opening (regex plus OSC 8 hyperlinks, preserving plain clicks for TUI mouse reporting), OSC 7 current-working-directory tracking for new tabs, font zoom (`Ctrl+Plus`/`Ctrl+Minus`/`Ctrl+0`), and CLI options (`-e`, `--working-directory`, `--help`, `--version`).

### 5. `mizuki-fm` Architecture

*   **Layout:** ChromeOS Files layout: fixed-width navigation sidebar (`Home`, `Desktop`, `Documents`, `Downloads`, `Pictures`, `Trash`, and removable drives from `UDisks2`) plus a single main content pane (breadcrumb/editable path bar with `Ctrl+L`, search/filter toggle with `Ctrl+F`, list/grid toggle, hidden-file toggle with `Ctrl+H`, virtualized item viewport, and non-blocking job progress bar).
*   **Async worker pool (zero blocking on UI thread):**
    *   All `readdir`, `lstat`, MIME sniffing, size calculation, recursive copy/move, Trash, and delete operations run on a bounded worker thread pool with cancellation tokens and generation IDs. Navigating away cancels stale directory listings immediately.
    *   Stores canonical paths as raw POSIX byte buffers (`std::filesystem::path` / `std::string`); performs lossy UTF-8 conversion (`U+FFFD`) strictly for rendering labels and never feeds display strings back into syscalls.
*   **FreeDesktop Trash v1.0 & safe mutations:**
    *   Compares `st_dev` against `$XDG_DATA_HOME/Trash`; on matching filesystem, moves directly. On other mounts (e.g., USB drives), probes/creates mountpoint `.Trash-$UID` (validating ownership, permissions, and no symlink traversal via `O_NOFOLLOW`), creates `.trashinfo` atomically with `O_CREAT|O_EXCL` and URL-encoded original paths, and handles `EXDEV` with explicit user prompt (copy-delete with progress or permanent delete).
    *   Uses `openat`/`unlinkat` with `AT_SYMLINK_NOFOLLOW` to guard against symlink loops and TOCTOU races. Uses `copy_file_range` with `read`/`write` fallback.
    *   Presents explicit conflict resolution dialogs (`Overwrite`, `Skip`, `Keep Both`, `Apply to All`) and actionable error dialogs (`EACCES`, `ENOSPC`, read-only FS, `EBUSY` unmount).
*   **Live monitoring & desktop integration:**
    *   Debounces `inotify` / `GFileMonitor` directory events (100–250 ms) to handle bulk writes without UI thrashing.
    *   Integrates `UDisks2` asynchronously over GLib/GIO D-Bus (`GVolumeMonitor` / `org.freedesktop.UDisks2`) for mount, unmount, eject, and LUKS unlock with `ALLOW_INTERACTIVE_AUTHORIZATION`.
    *   Opens files via `GAppInfo` / `xdg-open` and supports file clipboard (`text/uri-list` via `Ctrl+C`/`X`/`V`).

### 6. `amelia-store` Architecture & `ash/amelia_store/` Retirement

*   **Backend layering (tier-based cross-distro design):**
    *   **Catalog layer:** Unifies system and Flatpak metadata into a local stale-while-revalidate cache using system `libappstream >= 1.0` (`AsPool` binary cache with full `xml:lang` support), keeping only Amelia's ID normalization, PWA filtering, and deduplication rules, and emits `~/.cache/amelia-shell/store-index.json`.
    *   **Tier 1 — Flatpak (`libflatpak` / async GIO worker):** Universal cross-distro backend across Debian, Fedora, Arch, and immutable distros. Handles Flathub remote onboarding guidance when missing.
    *   **Tier 2 — PackageKit (`libpackagekit-glib2` D-Bus, runtime-optional):** Probed asynchronously at startup. Active on Debian/Fedora when `org.freedesktop.PackageKit` is healthy; automatically disabled on Arch Linux (when `alpm` backend is absent or explicitly flagged unsupported) and immutable OSTree distros, switching the UI cleanly to Flatpak-only mode with an explanatory status banner rather than failing transactions.
    *   **Legacy ID aliasing:** Normalizes canonical AppStream IDs while resolving legacy `apt:<pkg>` and `flatpak:<id>` aliases (for example `apt:gufw` from `privacy_panel.cc`) in `--app=<id>`, `installs.json`, and `store-index.json`.
    *   **Event-loop safety:** Runs all Flatpak, PackageKit, and HTTP icon/screenshot fetches on dedicated GLib worker threads with cancellation, bounded disk cache (256 MB LRU), and structured logging of backend exit codes and stderr tails to `$XDG_STATE_HOME/amelia-store/ops.log`.
*   **Single-instance & CLI:** Uses `GApplication` / `$XDG_RUNTIME_DIR/amelia-store.sock` so invoking `amelia-store --app=<id>` focuses the existing window and opens the requested app detail view (showing an explicit not-found view if `<id>` is unknown).
*   **Safe migration & `ash/amelia_store/` retirement:**
    1. Archive existing Python+GTK4+Libadwaita `amelia-genesis/amelia-store` on branch/tag `legacy/gtk4` before introducing the C++20/Meson rewrite on `main`.
    2. Capture golden `installs.json` and `store-index.json` fixtures from the legacy store and verify C++ round-trip compatibility.
    3. Update `amelia-shell` callers (`main.cc`, `amelia_settings_window.cc`, `amelia_app_list_client.cc`) to launch standalone `amelia-store` via `.desktop`/CLI contract (dropping hardcoded `amelia-store-ui`).
    4. Remove `ash/amelia_store/` from `amelia-shell`, update `scripts/install-prefix.sh`, `tests/desktop/test_install_layout.py`, and `README.md` only after parity soak passes.

### 7. Native In-Shell ChromeOS MD3 Polkit Authentication Agent

*   Hosted directly inside `amelia-shell` (`ash/amelia_shell/amelia_polkit_agent.{h,cc}` + `amelia_polkit_helper.{h,cc}`) using Chromium's existing `//dbus` on `dbus::Bus::SYSTEM` (zero GLib/`libpolkit-agent-1` coupling) and Ash's `kShellWindowId_SystemModalContainer` + `ui::Views` for compositor-level modal stacking and input focus.
*   Exports `/org/amelia/PolicyKit1/AuthenticationAgent` (`org.freedesktop.PolicyKit1.AuthenticationAgent`) and calls `org.freedesktop.PolicyKit1.Authority.RegisterAuthenticationAgent` scoped to the active `XDG_SESSION_ID` (`unix-session` subject, falling back to `unix-process` when unset). Re-registers automatically on `org.freedesktop.PolicyKit1` `NameOwnerChanged`.
*   On `BeginAuthentication(action_id, message, icon_name, details, cookie, identities)`:
    *   Displays a system-modal ChromeOS MD3 dialog (`ModalType::kSystem`, `ash::kHideInShelfKey`, action message, optional identity selector when multiple identities are passed, masked password field with paste disabled, Cancel/Authenticate buttons).
    *   Connects to `/run/polkit/agent-helper.socket` first (Polkit 127+ systemd socket activation: writes `<username>\n<cookie>\n`). If the socket is unavailable, falls back to spawning `/usr/lib/polkit-1/polkit-agent-helper-1 <username>` or `/usr/libexec/polkit-agent-helper-1 <username>` over pipes (writes `<cookie>\n` to stdin).
    *   Parses `PAM_PROMPT_ECHO_OFF` / `PAM_PROMPT_ECHO_ON` / `PAM_ERROR_MSG` / `PAM_TEXT_INFO` / `SUCCESS` / `FAILURE` on a worker thread, zeroes password buffers immediately after write, supports `CancelAuthentication(cookie)`, multi-attempt retry on bad password, explicit timeout handling, and structured logging without ever logging password bytes.

### 8. Independent `amelia-shell` Integration Changes

*   **`AmeliaThemeSync` (`ash/amelia_shell/amelia_theme_sync.{h,cc}`):** Emit atomic `~/.config/amelia-shell/theme-tokens.json` alongside existing GTK/Qt/`foot` outputs, including all `kCrosSys*` colors, fonts, icon theme, `generation`, and derived 16-color ANSI palette. Clean up on `--restore-gnome` only if desired (it lives inside `amelia-shell`'s own config dir).
*   **Sommelier / Exo targeted fixes (non-blocking for app development):** Fix null `host_icon` dereference at `third_party/sommelier/sommelier-data-device-manager.cc:360`. Follow-up work can fix `xdg_activation_v1` window raising and `zwp_primary_selection_v1` bridging so single-instance focus raising and cross-app middle-click paste work under Amelia Shell as well as GNOME/KDE/Sway.
*   **Default launchers & shelf pins:** Add `amelia-terminal` to `kTerminalCandidates` (`amelia_desktop_entry.cc`), prefer `mizuki-fm` / `amelia-terminal` / `amelia-store` in `main.cc` (`OpenFileManager`, `OpenDownloadsFolder`, `OpenCrosh`) and `amelia_shelf_controller.cc` when installed, and update `debian/control` `Recommends:` accordingly. Keep `FileChooser=gtk` and `AppChooser=gtk` untouched in `third_party/xdg-desktop-portal-ash/ash-portals.conf`.

--------------------------------------------------------------------------------

## Alternatives Considered

### Alternative A: Restore Upstream ChromiumOS Files and Terminal System Web Apps

*   **Pros**: Matches upstream ChromiumOS UI and features directly without rewriting file manager or terminal interfaces.
*   **Cons**: Requires bringing `chrome/`, `content/`, `Blink`, `V8`, and ChromeOS private extension APIs (`fileManagerPrivate`, `terminalPrivate`) back into the build tree, re-implementing `cros-disks`/`DriveFS`/`crosh` on standard Linux, and sourcing `libapps`/`hterm`/`nassh` (which are absent from the repository).
*   **Reason for Rejection**: Rejected by author: violates the core Amelia Shell constraint against pulling `chrome/`, `content/`, `Blink`, and `V8` back into the build graph, and upstream Terminal source is not present in the repository.

### Alternative B: Run Files and Terminal In-Process Inside `amelia-shell`

*   **Pros**: Reuses Ash's `ui::Views`, `ash::style`, and `ash::resources::vector_icons` directly, matching the existing `Amelia Settings` precedent.
*   **Cons**: A crash, memory leak, untrusted archive/thumbnail fault, or hung USB/FUSE syscall inside Files or Terminal kills or freezes the entire Wayland compositor session. It also prevents independent cross-distro packaging of the three apps.
*   **Reason for Rejection**: Rejected by author: core desktop apps must run as separate OS processes so failures are isolated from the compositor, and all three apps must ship independently across Debian, Arch, Fedora, and generic Linux.

### Alternative C: Pure `wayland-client` Host Inside `libameliamaterial`

*   **Pros**: Drops the `libgtk-4` runtime dependency (~15–20 MB RSS saved per process) and gives full direct control over Wayland wire protocol handling.
*   **Cons**: Drops X11 desktop compatibility (XFCE, Cinnamon, MATE, i3, legacy NVIDIA), forces building and maintaining ~8k–15k LOC of clipboard/DnD/popup/CSD/keyboard-repeat/AT-SPI2 plumbing, and fails immediately under current `amelia-shell` because Sommelier drops and Exo stubs `zwp_text_input_manager_v3`, `zwp_input_method_manager_v2`, `zxdg_decoration_manager_v1`, `zwp_primary_selection_device_manager_v1`, `xdg_activation_v1`, and `wp_cursor_shape_manager_v1`.
*   **Reason for Rejection**: Rejected by author: using a thin GTK4/GDK4 canvas host inside `libameliamaterial` preserves 100% custom-drawn MD3 rendering while delivering working `fcitx5` Vietnamese IME, Wayland+X11, GNOME CSD, popups, and GPU texture upload without blocking the apps on Exo/Sommelier protocol work.

### Alternative D: Duplicate Custom Wayland/Cairo UI Code Across All Three Repos

*   **Pros**: Zero cross-repository library wiring or version-pinning coordination.
*   **Cons**: Duplicates windowing, IME, theme token loading, icon resolution, and MD3 widgets three times, guaranteeing rapid visual and behavioral drift and 3x bug-fix cost.
*   **Reason for Rejection**: Rejected by author: replaced by `amelia-genesis/libameliamaterial`, consumed via system `pkg-config` with pinned Meson `.wrap` fallback.

### Alternative E: Third-Party Polkit Agent (`mate-polkit`, `lxpolkit`, `polkit-kde-agent-1`)

*   **Pros**: Zero Polkit code to write or audit; immediately packaged on Debian, Fedora, and Arch.
*   **Cons**: Visual mismatch with Amelia Shell's ChromeOS MD3 theme and extra desktop-environment package dependencies.
*   **Reason for Rejection**: Rejected by author: chose a native ChromeOS MD3 Polkit authentication agent that registers `org.freedesktop.PolicyKit1.AuthenticationAgent` on D-Bus and delegates PAM verification strictly to the standard setuid `/usr/lib/polkit-1/polkit-agent-helper-1` binary so UI code never runs as root.

### Alternative F: Ship Existing Off-the-Shelf Linux Apps (`foot`, `nautilus`, `gnome-software`, or Python/GTK4 `amelia-store`)

*   **Pros**: Lowest initial code and maintenance burden, especially while `amelia-shell`'s core runtime capabilities remain unverified.
*   **Cons**: Does not deliver a cohesive custom-drawn ChromeOS MD3 suite across Files, Terminal, and Store; keeps Python/GTK4/Libadwaita UI chrome in `amelia-store`.
*   **Reason for Rejection**: Rejected by author for v1 product direction in favor of custom-drawn MD3 apps over `libameliamaterial`, while keeping `amelia-store.git`'s existing Python+GTK4 implementation archived on `legacy/gtk4` until the C++ rewrite reaches feature parity.

### Alternative G: Native Toolkit Widgets (`gtkmm4` + MD3 CSS or Qt6 Quick Material 3)

*   **Pros**: Inherits mature widget layouts, text editing, accessibility trees, and GPU rendering directly from the toolkit instead of maintaining custom-drawn MD3 widget code.
*   **Cons**: Constrains visual geometry, ripple timing, and layout details to toolkit widget internals rather than full custom canvas control.
*   **Reason for Rejection**: Not selected by author in favor of full custom-drawn MD3 painting inside `libameliamaterial`'s GTK4 canvas host.

--------------------------------------------------------------------------------

## Non-Functional Requirements

### Security & Privilege Boundaries

*   **In-shell modal UI, isolated PAM helper:** The Polkit agent UI runs inside `amelia-shell` without root privileges and never calls PAM directly. All credential checks go through `/run/polkit/agent-helper.socket` (Polkit 127+) or the distro-packaged setuid `polkit-agent-helper-1` binary over pipes; password buffers are overwritten with zeroes immediately after writing and are never written to logs or crash dumps. Paste is disabled on the Polkit password field.
*   **Path traversal & symlink safety (`mizuki-fm`):** All recursive operations (copy, move, Trash, delete) use `openat`/`unlinkat` with `O_NOFOLLOW` / `AT_SYMLINK_NOFOLLOW`, validate `.Trash-$UID` ownership and sticky bits without following symlinks, and never round-trip lossy display strings back to filesystem syscalls.
*   **Child process hygiene (`amelia-terminal`):** PTY spawns enforce `O_CLOEXEC` (plus `close_range` before `exec`) so Wayland, D-Bus, and internal log file descriptors do not leak into user shells.
*   **Untrusted remote media (`amelia-store`):** AppStream icon and screenshot fetches run off the UI thread with bounded HTTP timeouts, size limits, and a 256 MB LRU disk cache; image decoding uses standard maintained system libraries (`libpng`, `librsvg2`, `gdk-pixbuf` / `libjpeg` / `libwebp`).

### Performance & Resource Ceilings

*   **4K @ 60 Hz frame budget:** Steady-state scrolling (`mizuki-fm`, `amelia-store`) and rapid terminal output (`amelia-terminal`) target <= 16.6 ms per frame at 3840x2160 with fractional scaling via frame-clock coalescing, damage-rect tracking, ASCII/box-drawing glyph atlas caching, and virtualized viewports.
*   **Memory bounds:**
    *   `libameliamaterial` offscreen image/icon cache: capped at 128 MB LRU per process.
    *   `amelia-terminal` scrollback ring buffer: compact storage (<= 16 B/cell plus grapheme side-table) with configurable line cap (default 10,000 lines).
    *   `amelia-store` remote media cache: capped at 256 MB LRU on disk.
*   **UI thread non-blocking rule:** Zero synchronous `readdir`, `lstat`, MIME sniffing, HTTP, D-Bus (`UDisks2`, `PackageKit`, `Flatpak`), or `polkit-agent-helper-1` calls on the GTK main thread.

### Cross-Distro Compatibility & ABI Safety

*   **Distro matrix:** Target Debian 13 (Testing/Trixie), Fedora latest, Arch Linux, and generic Linux via Meson/prefix install.
*   **Pinned / version-guarded dependencies:** Pin `libvterm` via Meson `.wrap` (system fallback guarded by `>= 0.3.3, < 0.4.0`). Require system `libappstream >= 1.0`. Treat `PackageKit` strictly as runtime-optional (gracefully disabled on Arch and immutable distros).
*   **Multi-path helper discovery:** Probe both `/usr/lib/polkit-1/polkit-agent-helper-1` (Debian/Arch) and `/usr/libexec/polkit-agent-helper-1` (Fedora) at runtime.

### Rollout, Migration & Rollback

*   **Staged rollout:** Phase 0 (contracts, `theme-tokens.json`, Sommelier null-icon fix, `libameliamaterial`, Polkit agent) -> Phase 1 (`amelia-terminal`) -> Phase 2 (`mizuki-fm`) -> Phase 3 (`amelia-store` + `ash/amelia_store/` retirement).
*   **Rollback safety:** Existing Python+GTK4 `amelia-store.git` remains preserved on `legacy/gtk4`; in-tree `ash/amelia_store/` stays untouched in `amelia-shell` until the C++20 `amelia-store` passes golden fixture and runtime parity checks; all three standalone apps are optional packages (`Recommends:` in `debian/control`) so reverting to `foot`/`nautilus`/`legacy/gtk4` requires no shell rebuild.

### Observability & Diagnostics

*   **Per-app logs:** Rotating structured logs under `$XDG_STATE_HOME/<app>/<app>.log` (with `AMELIA_LOG` / `--log-level` and `sd-journal` / `stderr` support).
*   **Startup diagnostics:** Log display backend (`wayland`/`x11`), scale factor, active IME module, `theme-tokens.json` `generation` (or fallback source), Polkit agent availability (`amelia-store`/`mizuki-fm`), and detected package backends (`flatpak`, `packagekit`).
*   **Backend error fidelity:** `amelia-store` records transaction ID, backend name, exit status, and stderr tail in `$XDG_STATE_HOME/amelia-store/ops.log` instead of discarding stdout/stderr.

--------------------------------------------------------------------------------

## Detailed Implementation Plan

Work is organized into four sequential phases so each layer is built and tested before the next depends on it. No implementation code is included here; entries specify file targets, responsibilities, and contracts.

### Phase 0 — Contracts, Foundation & `amelia-shell` Preparation

#### A. Repository: `amelia-shell` (`/home/limorina/Projects/amelia-shell`)

1.  **`ash/amelia_shell/amelia_theme_sync.h` & `ash/amelia_shell/amelia_theme_sync.cc`** (Modify)
    *   Add atomic export of `~/.config/amelia-shell/theme-tokens.json` (`schema_version: 1`, monotonic `generation`, `updated_at_ms`, `dark`, `ui_font`, `ui_font_size`, `mono_font`, `mono_font_size`, `icon_theme`, full `colors` map derived from `cros_tokens::kCrosSys*`, and derived 16-entry `ansi_palette`). Reuse existing `WriteAtomicFile` temp+move pattern.
2.  **`third_party/sommelier/sommelier-data-device-manager.cc`** (Modify)
    *   Guard `host_icon->has_role = 1` at line 360 against null `host_icon` when a Wayland DnD source passes no icon surface.
3.  **`ash/amelia_shell/amelia_polkit_helper.{h,cc}`, `ash/amelia_shell/amelia_polkit_agent.{h,cc}`, `ash/amelia_shell/main.cc`, & `ash/amelia_shell/BUILD.gn`** (Create / Modify)
    *   Implement the in-shell ChromeOS MD3 Polkit Authentication Agent using `//dbus` on `dbus::Bus::SYSTEM` and Ash `kShellWindowId_SystemModalContainer` + `ui::Views`, connecting to `/run/polkit/agent-helper.socket` first with fallback to setuid `polkit-agent-helper-1` (`/usr/lib/polkit-1/` or `/usr/libexec/`).
4.  **`debian/control`** (Modify)
    *   Add runtime `Recommends:` entries for `mizuki-fm`, `amelia-terminal`, and updated `amelia-store` once released. Keep `FileChooser=gtk` untouched in `third_party/xdg-desktop-portal-ash/ash-portals.conf`.
5.  **`components/exo/wayland/zwp_text_input_manager_v3.cc` & `components/exo/wayland/server.cc`** (Follow-up Modify — non-blocking for GTK4 host)
    *   Fix `WaylandTextInputV3Delegate` missing `enter`/`leave` events, implement `xdg_activation_v1` Aura window focusing, and implement `zwp_primary_selection_device_v1` cross-client bridging so direct Wayland apps also benefit.

#### B. Repository: `amelia-genesis/libameliamaterial` (`https://github.com/amelia-genesis/libameliamaterial.git`)

6.  **`meson.build` & `meson_options.txt`** (Create)
    *   Build `libameliamaterial` (C++20, static or shared library), generate `amelia-material.pc`, declare dependencies on `gtk4`, `cairo`, `pango`, `pangocairo`, `harfbuzz`, `librsvg-2.0`, `libpng`, `gio-2.0`, and optional `libsystemd` (for `sd-journal`). Expose `-Dtests=true|false`.
7.  **`include/amelia_material/window_host.h` & `src/window_host.cc`** (Create)
    *   Thin GTK4/GDK4 window wrapper owning `GtkApplication`, `GtkWindow`, `GtkDrawingArea` (behind a thin `CanvasBackend` seam for optional future `GtkGLArea`), frame-clock coalescing, damage-rect queue, pointer/scroll/key events, `GtkIMContext` preedit/commit/cursor-location bridge, clipboard & primary selection helpers, CSD/SSD chrome control hooks, and display/IME startup diagnostics.
8.  **`include/amelia_material/theme.h` & `src/theme.cc`** (Create)
    *   Defines `ThemeTokens` struct (`schema_version`, `generation`, colors, fonts, `icon_theme`, `ansi_palette`), directory-level `GFileMonitor` watcher for `~/.config/amelia-shell/` (`theme-tokens.json`), atomic reload, `org.freedesktop.portal.Settings` `color-scheme` fallback, and built-in MD3 light/dark default palettes.
9.  **`include/amelia_material/widgets.h`, `src/draw_primitives.cc`, & `src/widgets.cc`** (Create)
    *   Custom-drawn Cairo/Pango/HarfBuzz ChromeOS MD3 primitives (rounded containers, tonal elevation, outlines, ripples, focus rings) and widget library: headerbar/CSD buttons, tab strip, pill/tonal/outlined buttons, editable search/text field (with IME preedit, selection, undo, clipboard), virtualized list/grid viewport, context menu, modal dialog, progress banner, and toast overlay, with full keyboard traversal.
10. **`include/amelia_material/icon_resolver.h` & `src/icon_resolver.cc`** (Create)
    *   Ports `ash/amelia_shell/amelia_icon_resolver.{h,cc}` to C++20 `std::filesystem`, adding PNG and `librsvg2` SVG decoding backed by a bounded 128 MB LRU `cairo_surface_t` cache.
11. **`include/amelia_material/atomic_io.h`, `src/atomic_io.cc`, `include/amelia_material/logger.h`, & `src/logger.cc`** (Create)
    *   Atomic file write (`temp -> fsync -> rename`), advisory `flock` helper, tolerant JSON parser/writer helper preserving unknown keys, and rotating structured logger (`$XDG_STATE_HOME/<app>/<app>.log`, `AMELIA_LOG`, `sd-journal`, `stderr`).
12. **`tests/`** (Create)
    *   Meson unit tests for `ThemeTokens` parsing/fallback/atomic reload, atomic writer + `flock` concurrency, `icon_resolver` theme inheritance, and LRU cache eviction.
13. **`packaging/` & `.github/workflows/ci.yml`** (Create)
    *   Debian (`debian/`), Arch (`PKGBUILD`), Fedora (`.spec`), and CI matrix building and testing across Debian 13, Fedora latest, and Arch containers.

#### C. In-Shell Polkit Verification Targets *(integrated in Phase 0A inside `amelia-shell`)*

14. **`ash/amelia_shell/amelia_polkit_helper_unittest.cc` & `ash/amelia_shell/amelia_theme_sync_unittest.cc`** (Create)
    *   Unit tests for `AmeliaPolkitHelperSession` (socket mode, setuid fallback via mock script, PAM line parsing, cancellation, zeroing of password buffers) and `ThemeTokensPayload` serialization / atomic writes.
15. **`tests/desktop/` live Polkit integration check** (Follow-up)
    *   Verify interactive `UDisks2` mount/eject, `pkexec`, and PackageKit authentication against the in-shell MD3 modal dialog on both Polkit 127+ socket activation and older setuid distros.

---

### Phase 1 — Repository: `amelia-genesis/amelia-terminal`

16. **`meson.build`, `meson_options.txt`, & `subprojects/libvterm.wrap`** (Create)
    *   Pins `libvterm` via Meson wrap (with `-Dsystem_libvterm=true` guarded by `>= 0.3.3, < 0.4.0`), depends on `libameliamaterial`, and exposes `-Dtests=true|false`.
17. **`src/pty_session.h` & `src/pty_session.cc`** (Create)
    *   Spawns login `$SHELL` (or `-e <cmd>`) via `openpty()`/`fork()` with `O_CLOEXEC`, `close_range`, `setsid()`, `TIOCSCTTY`, signal reset, debounced `TIOCSWINSZ`, non-blocking read loop integrated with `GMainLoop`, write backpressure, and foreground PID/process-name detection for close confirmation.
18. **`src/scrollback_buffer.h` & `src/scrollback_buffer.cc`** (Create)
    *   Compact bounded ring buffer (<= 16 B/cell + grapheme side-table, default 10,000 lines) wired to `libvterm` `sb_pushline`/`sb_popline`, supporting resize reflow and selection mapping across wrapped lines.
19. **`src/glyph_atlas.h`, `src/glyph_atlas.cc`, `src/terminal_view.h`, & `src/terminal_view.cc`** (Create)
    *   Physical-pixel snapped cell renderer: pre-rasterized ASCII/box-drawing glyph atlas, Pango/HarfBuzz fallback for Vietnamese combining marks/CJK/emoji with vertical padding against diacritic clipping, dirty-row damage tracking, frame-clock PTY coalescing, inline IME preedit overlay, bracketed paste, clipboard + primary selection, `Ctrl+Click` URL detection + OSC 8 hyperlinks, and OSC 7 cwd tracking.
20. **`src/main.cc`, `data/org.amelia.Terminal.desktop`, `data/org.amelia.Terminal.metainfo.xml`, `packaging/`, & `.github/workflows/ci.yml`** (Create)
    *   Tabbed MD3 window, CLI (`-e`, `--working-directory`, `--help`, `--version`), font zoom (`Ctrl+Plus`/`Ctrl+Minus`/`Ctrl+0`), active-job tab close confirm, desktop/AppStream metadata, distro packaging, and CI.
21. **`tests/test_pty_and_scrollback.cc` & `tests/test_url_and_reflow.cc`** (Create)
    *   Automated `openpty` tests, scrollback cap/eviction, wide-char/Vietnamese combining-mark reflow, OSC 7/8 parsing, and URL regex boundaries.

---

### Phase 2 — Repository: `amelia-genesis/mizuki-fm`

22. **`meson.build`, `meson_options.txt`, & `subprojects/libameliamaterial.wrap`** (Create)
    *   Depends on `libameliamaterial`, `gio-2.0`, `gio-unix-2.0`, `gdk-pixbuf-2.0`, and optional `libsystemd`.
23. **`src/fs_worker.h` & `src/fs_worker.cc`** (Create)
    *   Bounded background worker pool with generation IDs and cancellation tokens. Executes `readdir`, `lstat`, MIME sniffing, recursive size calculation, copy (`copy_file_range` fallback `read`/`write`), move (`EXDEV` copy+unlink), delete (`openat`/`unlinkat` with `AT_SYMLINK_NOFOLLOW`), and preserves raw POSIX byte paths separately from lossy UTF-8 display strings.
24. **`src/trash_manager.h` & `src/trash_manager.cc`** (Create)
    *   FreeDesktop Trash v1.0 implementation: `st_dev` check, per-mount `.Trash-$UID` validation without following symlinks, atomic `O_CREAT|O_EXCL` `.trashinfo` with URL-encoded paths, collision suffixing, restore, empty-trash, and `EXDEV` fallback signal to UI.
25. **`src/volume_monitor.h` & `src/volume_monitor.cc`** (Create)
    *   Async `UDisks2` / `GVolumeMonitor` watcher emitting sidebar removable-drive snapshots and handling mount, unmount, eject, and LUKS unlock with `ALLOW_INTERACTIVE_AUTHORIZATION`.
26. **`src/fm_window.h`, `src/fm_window.cc`, `src/main.cc`, `data/org.amelia.Files.desktop`, `data/org.amelia.Files.metainfo.xml`, `packaging/`, & `.github/workflows/ci.yml`** (Create)
    *   ChromeOS Files layout (navigation sidebar + single content pane), debounced `GFileMonitor` (`100–250 ms`), breadcrumb/`Ctrl+L` path bar, `Ctrl+F` filter, `Ctrl+H` hidden toggle, list/grid virtualized views, `GAppInfo`/`xdg-open` launch, `text/uri-list` file clipboard, conflict/cancel/permission dialogs, CLI (`[dir]`, `--help`, `--version`), packaging, and CI.
27. **`tests/test_fs_worker.cc` & `tests/test_trash_manager.cc`** (Create)
    *   `tmpfs`/tempdir tests for non-UTF-8 byte filenames, symlink loops, cancellation, conflict actions, and Trash `.trashinfo` encoding/collision/`EXDEV` paths.

---

### Phase 3 — Repository: `amelia-genesis/amelia-store` & `ash/amelia_store/` Retirement

#### A. Repository: `amelia-genesis/amelia-store`

28. **Git archival step** (No code edit)
    *   Create branch/tag `legacy/gtk4` pointing to the current Python+GTK4+Libadwaita `main` commit before starting the C++20/Meson rewrite on `main`.
29. **`tests/fixtures/installs_legacy.json` & `tests/fixtures/store_index_legacy.json`** (Create)
    *   Golden compatibility fixtures captured from the legacy Python store schema for round-trip tests.
30. **`meson.build`, `meson_options.txt`, & `subprojects/libameliamaterial.wrap`** (Create)
    *   Depends on `libameliamaterial`, `flatpak`, `gio-2.0`, `libcurl`, optional `packagekit-glib2`, and `appstream >= 1.0`.
31. **`src/catalog_service.h` & `src/catalog_service.cc`** (Create)
    *   Unifies system AppStream and Flatpak metadata into a stale-while-revalidate local cache (reusing or mirroring `ash/amelia_store/store_appstream_parser.{h,cc}` and `store_appstream_provider.cc` merge logic), maps legacy `apt:<pkg>` / `flatpak:<id>` aliases, and atomically writes `~/.cache/amelia-shell/store-index.json`.
32. **`src/backend_flatpak.h`, `src/backend_flatpak.cc`, `src/backend_packagekit.h`, `src/backend_packagekit.cc`, & `src/package_manager.h/.cc`** (Create)
    *   Tier-1 Flatpak worker (`libflatpak` async GIO) and tier-2 runtime-probed PackageKit D-Bus worker (auto-disabled cleanly on Arch/immutable distros). Tracks active transactions, atomically writes `~/.config/amelia-shell/installs.json` under `flock` (preserving unknown keys), and logs transaction ID, backend, exit code, and stderr tail to `$XDG_STATE_HOME/amelia-store/ops.log`.
33. **`src/media_cache.h`, `src/media_cache.cc`, `src/store_window.h`, `src/store_window.cc`, `src/main.cc`, `data/`, `packaging/`, & `.github/workflows/ci.yml`** (Create)
    *   Bounded 256 MB LRU remote media cache with async HTTP fetch, single-instance `GApplication` / socket handling for `--app=<id>`, Play Store Tablet MD3 UI (`Apps`, `Games`, `Updates`, `Installed`, source filter, detail view, Flatpak-only status banner when PackageKit is disabled), desktop/AppStream metadata, distro packaging, and CI.
34. **`tests/test_contracts.cc` & `tests/test_catalog_merge.cc`** (Create)
    *   Golden round-trip tests for `installs.json` and `store-index.json`, legacy alias lookup (`apt:gufw`), PackageKit-absent degradation, and `flock` atomic write tests.

#### B. Decouple & Retire `ash/amelia_store/` in `amelia-shell` *(only after Phase 3 parity passes)*

35. **`ash/amelia_shell/main.cc`, `ash/amelia_shell/amelia_settings_window.cc`, `ash/amelia_shell/amelia_app_list_client.cc`, `ash/amelia_shell/amelia_personalization_window.cc`, `ash/amelia_shell/amelia_desktop_entry.cc`, & `ash/amelia_shell/amelia_shelf_controller.cc`** (Modify)
    *   Remove `ShowAmeliaStoreWindow` in-process call sites; launch standalone `amelia-store` (`--app=<id>`) instead of `amelia-store-ui`; add `amelia-terminal` to `kTerminalCandidates`; prefer `mizuki-fm`, `amelia-terminal`, and `amelia-store` in default launchers and shelf pins when installed.
36. **`ash/amelia_shell/BUILD.gn`, `ash/amelia_store/` (Delete), `scripts/install-prefix.sh`, `tests/desktop/test_install_layout.py`, & `README.md`** (Modify / Delete)
    *   Drop `//ash/amelia_store:amelia_store_views` and `amelia_store_ui` references, remove `ash/amelia_store/`, update layout assertions and documentation to match the standalone package contract.

### Verification Plan

*   **Compilation & Build (per repo CI matrix):** `meson setup build && meson compile -C build` cleanly on Debian 13 (Testing), Fedora latest, and Arch Linux containers (including Arch build without PackageKit active).
*   **Unit & Contract Tests:** `meson test -C build` across all 4 repos + Polkit agent covering JSON schemas/golden fixtures, Trash `EXDEV`/symlink/non-UTF-8 paths, `openpty` + `libvterm` scrollback/reflow/OSC 7/8, theme-token atomic reload, and Polkit helper protocol parsing.
*   **Headless Integration Tests:** Run under `weston --backend=headless` + `dbus-run-session` + `python-dbusmock` (mocked `UDisks2`, `PackageKit`, and `PolicyKit1.Authority`), plus `amelia-shell` contract check (`python3 scripts/verify-desktop-contract.py` and `python3 -m unittest discover -s tests/desktop -p test_install_layout.py -v`).
*   **Empirical Hardware & IME Gates:**
    *   Vietnamese `fcitx5` Telex/VNI preedit, candidate popup positioning, and stacked diacritics (`ệ`, `ữ`, `ắ`) verified in all three apps under Amelia Shell (Wayland/Sommelier) and GNOME Mutter (CSD).
    *   4K (`3840x2160`) 150% fractional-scale frame-time check: scrolling `mizuki-fm` (50k entries), `amelia-store` image grid, and multi-MB `cat` in `amelia-terminal` staying within 16.6 ms median frame budget without starving input.
    *   Interactive Polkit verification: `UDisks2` mount/eject, `pkexec`, and PackageKit install trigger the native MD3 dialog and succeed or cancel cleanly.

--------------------------------------------------------------------------------

*Drafted with EGM*
