# Amelia portal contract and capture transport

This document describes the screenshot contract implemented by
`third_party/xdg-desktop-portal-ash` and the session-side capture transport in
`ash/amelia_shell`.

## Interfaces and signatures

The portal exposes the standard backend interfaces on the private session bus.
The screenshot method is on interface `org.freedesktop.impl.portal.Screenshot`,
at object path `/org/freedesktop/portal/desktop`, owned by bus name
`org.freedesktop.impl.portal.desktop.ash`:

```
Screenshot(IN o handle, IN s app_id, IN s parent_window, IN a{sv} options,
           OUT u response, OUT a{sv} results)
PickColor(IN o handle, IN s app_id, IN s parent_window, IN a{sv} options,
          OUT u response, OUT a{sv} results)
```

The per-request cancellation interface is `org.freedesktop.impl.portal.Request`
at the `handle` object path:

```
Close()
```

`options` is validated as a dictionary of string keys to variants and is
otherwise ignored for screenshots. The request handle must be a valid object
path that is neither the main portal path nor a handle already in flight;
otherwise the call fails with `org.freedesktop.DBus.Error.InvalidArgs`. Malformed
argument types are also rejected with `InvalidArgs`.

`third_party/xdg-desktop-portal-ash/ash.portal` advertises the five audited
Ash backend interfaces: `org.freedesktop.impl.portal.ScreenCast`,
`org.freedesktop.impl.portal.Settings`, `org.freedesktop.impl.portal.Screenshot`,
`org.freedesktop.impl.portal.Wallpaper`, and
`org.freedesktop.impl.portal.Inhibit`. `ash-portals.conf` chains
`Settings=ash;gtk` and routes `ScreenCast`, `Screenshot`, `Wallpaper`, and
`Inhibit` to `ash`, while keeping `default=gtk`, `FileChooser=gtk`, and
`AppChooser=gtk`. When no capture endpoint is configured via
`AMELIA_SESSION_DIR` (or `AMELIA_PORTAL_CAPTURE_SOCKET` in test builds
compiled with `-DAMELIA_PORTAL_TESTING`), `Screenshot` validates arguments and
replies with portal failure code `2` instead of `UnknownMethod`. See
`docs/amelia/screenshare-acceptance.md` for the screencast contract.

No backend interface XML from the pinned xdg-desktop-portal package is
installed on this host (`/usr/share/dbus-1/interfaces` contains no
`org.freedesktop.impl.portal.*.xml`). The signatures above were checked against
the repository's existing handwritten portal API and the documented upstream
backend method shape; they have not been validated against an installed copy
of the pinned upstream XML.

## Response codes

`Screenshot` always resolves with exactly one terminal reply carrying response
code `0`, `1` or `2`:

| Code | Meaning | When produced |
| --- | --- | --- |
| `0` | Success | Shell returned a non-empty image, it was persisted privately, and `results["uri"]` contains its `file://` URI. |
| `1` | Cancelled | The owning caller invoked `Request.Close`, the owning bus name disconnected, the consent dialog was denied or closed, or the session was locked (`ERR locked`) or cancelled it (`ERR cancelled`). |
| `2` | Failure | Timeout, missing or invalid capture endpoint, transport or protocol error, invalid/empty image, or failure to persist the file. |

On any non-success response `results` is empty. On success `results` contains
exactly one entry, `uri` (`s`), a percent-encoded `file://` URI for a file
named `amelia-screenshot-XXXXXX.png` with mode `0600`. The file is created in
`$AMELIA_SESSION_DIR/screenshots` when `AMELIA_SESSION_DIR` is a private
directory owned by the portal's effective UID, or in `XDG_RUNTIME_DIR`
validated with `O_NOFOLLOW` and `0700` ownership/mode checks. There is no `/tmp`
fallback. The portal never accepts a caller-supplied output path and never
writes to one.

Every completion logs exactly one line to stderr:

```
xdg-desktop-portal-ash: request <handle> completed response=<0|1|2>
```

## Request lifecycle

- `Screenshot` connects non-blockingly to the capture socket, registers the
  `handle` object path, and queues the request. Connection failures resolve
  immediately with code `2`.
- The portal sends `capture\n` to the shell once the socket is writable.
- While pending, the request is bounded by a deadline that starts when the
  `Screenshot` call is handled, defaulting to `60000 ms` (in test builds
  compiled with `-DAMELIA_PORTAL_TESTING`, `AMELIA_PORTAL_REQUEST_TIMEOUT_MS`
  overrides the timeout clamped to `50..120000 ms`). Expiry resolves with code
  `2`.
- The shell capture transport uses the same `60000 ms` default and
  `50..120000 ms` clamp for `AMELIA_PORTAL_REQUEST_TIMEOUT_MS` and sends
  `ERR timeout\n` when it expires. Set the variable identically for both the
  portal and shell processes in test runs so their deadlines agree; consent
  time counts toward the shared deadline. A slow consent answer within the
  configured deadline succeeds, and when the portal deadline expires first the
  portal closes the capture connection, which closes the pending consent dialog.
- `Request.Close` is accepted only from the same unique bus name that called
  `Screenshot`. A call from any other sender receives
  `org.freedesktop.DBus.Error.AccessDenied` and leaves the request and its
  capture connection untouched. A close from the owner returns an empty
  method reply and resolves `Screenshot` with code `1`.
- When the owning bus name loses its owner (`NameOwnerChanged` with an empty
  new owner), all of its pending requests resolve with code `1`.
- On every terminal path the request is removed, its object path is
  unregistered, its capture and image descriptors are closed, and the caller
  receives its single reply. A second `Close` after completion fails because
  the request path is gone.

## Capture socket protocol

The shell creates a dedicated per-session Unix stream socket at
`<AMELIA_SESSION_DIR>/capture.sock`. `Start(session_dir)` succeeds only when
`session_dir` is absolute, is a directory owned by the shell's UID, has mode
`0700`, and the socket can be bound. The socket mode is `0600`. The transport
uses `SO_PEERCRED` and rejects accepted peers whose UID differs from the
shell's UID. At most eight clients are tracked at once.

Client-to-shell request (bounded to 64 bytes, newline terminated):

```
capture\n
```

Shell-to-client success response is a single header line followed by the image
bytes in a sealed read-only file descriptor:

```
OK <width> <height> <length>\n
```

The descriptor is passed with `SCM_RIGHTS` alongside the header and refers to a
memfd named `amelia-capture` sealed with `F_SEAL_SHRINK | F_SEAL_GROW |
F_SEAL_WRITE | F_SEAL_SEAL`. Width and height are in pixels; `length` is the
exact byte length of the PNG image and must match the descriptor size. The
portal accepts widths and heights in `1..32768` and lengths in
`1..64 MiB`.

Shell-to-client error responses are newline-terminated lines:

```
ERR locked\n
ERR cancelled\n
ERR timeout\n
ERR busy\n
ERR failed\n
ERR malformed\n
ERR shutdown\n
```

The portal maps `ERR locked` and `ERR cancelled` to response code `1` and every
other error line, unknown line, malformed header, missing descriptor, size
mismatch, empty image, or closed peer to response code `2`.

The shell sends `ERR cancelled\n` when consent is denied or the dialog is
closed, `ERR locked\n` when the session is locked, and `ERR timeout\n` when the
aligned transport deadline expires.

## Lock and consent semantics

`SetLocked(true)` immediately cancels every pending capture: awaiting clients
receive `ERR locked\n` and all client connections are closed. A capture result
that arrives later is discarded by generation and is never sent; no image file
descriptor is returned. The lock state also cancels any visible consent dialog
and rejects new capture requests with `ERR locked\n` until unlocked.

For an unlocked session, each capture request surfaces one consent dialog in
the shell UI. It is a centered, non-shelved dialog titled "Allow screen
capture?" with `Cancel` and `Allow` buttons. `Allow` resolves consent once and
starts the screen capture; `Cancel` or closing the window resolves consent as
denied and the portal returns response code `1`. Locking the session while the
dialog is open closes it as denied. Denial or closing the dialog sends
`ERR cancelled\n` on the capture socket, which the portal maps to response code
`1`. Consent time counts toward the shared `AMELIA_PORTAL_REQUEST_TIMEOUT_MS`
deadline described above; when the portal deadline expires first the portal
resolves with code `2` and the shell transport closes the pending consent
dialog after the capture connection closes or its own aligned timeout expires.

After approval the shell requests a copy of the primary root window output,
encodes the non-empty RGBA result as PNG, and transfers the sealed image via
the capture socket. Empty results, encoding failures, and copy timeouts are
reported as errors rather than success.

## Evidence state

Recorded for commit `portal lifecycle and real screenshot` (parent
`c0f08dff16b552df17471e0a6a72d5fd25b330b7`):

- `tests/portals/test_portal_contract.py` was executed against the real
  compiled portal daemon on a private `dbus-daemon` bus: 4 tests passed
  (`test_close_completes_once`, `test_foreign_sender_cannot_close_request`,
  `test_timeout_reports_failure`, `test_sender_disconnect_completes_once`).
  The daemon was built locally using extracted libdbus development headers
  because the host lacks system `libdbus-1-dev`.
- Fix round 1 added `test_cancelled_result_reports_cancelled` and
  `test_slow_consent_succeeds_with_configured_timeout`; the full contract suite
  (6 tests) passed against the compiled daemon on the private bus.
- `tests/portals/test_screenshot.py` (`test_pixels_match_fixture`) was
  discovered and failed loudly as a missing prerequisite: no built
  `amelia-shell` binary and no `Xvfb` exist on this host. It has not executed
  real screen capture, consent automation, or pixel comparison.
- The C++ unit test `AmeliaCaptureTransportTest.LockCancelsPendingCapture` and
  the rest of `//ash/amelia_shell:amelia_shell_unittests` could not be linked
  or executed in this extraction: generated headers
  (`partition_alloc/buildflags.h`, `ui/base/ozone_buildflags.h`) and
  generator scripts (`build/util/generate_wrapper.py`,
  `base/test/tracing/gen_amalgamated_stdlib.py`) are missing and googletest is
  stubbed. No C++ test result is claimed.
- End-to-end portal screenshot success, real pixel comparison against the
  quadrant fixture, consent UI click coordinates, and execution under a real
  X11/Ash runtime remain unverified in this environment.
