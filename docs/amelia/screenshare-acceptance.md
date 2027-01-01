# Amelia screen share acceptance

This document records how real PipeWire monitor sharing from
`third_party/xdg-desktop-portal-ash` is verified. Per-window sharing is
unavailable in this baseline; only whole-monitor sharing is offered.

## Protocol and source contract

The daemon implements the standard backend interfaces on the private session
bus under `org.freedesktop.impl.portal.desktop.ash`:

- `org.freedesktop.impl.portal.ScreenCast` at
  `/org/freedesktop/portal/desktop` with `CreateSession`, `SelectSources`,
  `Start`, and the read-only properties `AvailableSourceTypes`,
  `AvailableCursorModes`, and `version`.
- `org.freedesktop.impl.portal.Session` at the session object path with `Close`
  and the `Closed` signal.
- `org.freedesktop.impl.portal.Request` for pending requests with `Close`.
  For ScreenCast only `Start` registers its request handle; `CreateSession`
  and `SelectSources` accept and ignore their request handle. The registered
  `Start` request handle exists only while `Start` is pending, and
  `Request.Close` cancels it and closes the session. Screenshot registers its
  request handle on the screenshot path and `Request.Close` cancels that
  pending screenshot.

Introspection advertises the dispatched interfaces and methods:
`org.freedesktop.DBus.Peer`, `org.freedesktop.DBus.Introspectable`,
`org.freedesktop.DBus.Properties` (`Get`, `GetAll`, `Set`), `Settings` (`Read`,
`ReadOne`, `ReadAll`, `SettingChanged`), `Screenshot` (`Screenshot`,
`PickColor`), `Wallpaper` (`SetWallpaperURI`), `Inhibit` (`Inhibit`),
`ScreenCast` (`CreateSession`, `SelectSources`, `Start` and its properties),
`Session`, and `Request`. `GlobalShortcuts` is not advertised and returns
`UnknownMethod`.

Sessions move through `Created`, `SourcesSelected`, `Started`, and `Closed`.
`SelectSources` accepts client bitmasks containing monitor sources (`types` bit
0 set) and hidden cursor mode (`cursor_mode` bit 0 set), matching real portal
clients that pass combined bitmasks such as `3`; requests without bit 0 set
return response 2. `Start` does not complete until the shell
capture source delivers an explicitly consented frame. The reply contains the
standard `streams` array of `(u a{sv})` entries with a real PipeWire node id,
`position`, `size`, `source_type` 1, `mapping_id`, and `pipewire-serial`; the
legacy fabricated `pipe_wire_node_id` result is gone.

The session-side capture transport at `AMELIA_SESSION_DIR/capture.sock` (or
`AMELIA_PORTAL_CAPTURE_SOCKET`) accepts `capture\n` for one screenshot and
`stream\n` for continuous monitor frames. One consent approval covers all
frames of a single stream until that client disconnects or closes, the session
locks, or an error occurs; every new stream or capture client is prompted
again, while single capture keeps the existing per-request consent behavior.
The shell consent dialog distinguishes snapshot from stream requests: stream
consent states that frames are shared continuously with the requesting
application until it stops sharing, disconnects, the session locks, or the user
cancels. There is no persistent shell indicator while sharing is active yet;
that visibility gap is a known limitation and remains part of the manual
acceptance gate. Frames are CPU-copied BGRA buffers at the negotiated size;
this baseline does not claim zero-copy. The portal publishes one PipeWire video
producer node per
started session using system `libpipewire-0.3` and SPA headers, and the node
exists in the registry before `Start` replies.

Source ownership is enforced on the bus: only the caller that created a
session or request may close it. Lock (`SetLocked` or the portal receiving an
`ERR locked` frame) stops delivery, removes the producer node, closes the
capture connection, and emits `Closed`. Removing the producer node from the
registry, capture peer disconnect or `ERR failed` while `Started`, or caller
disconnect also closes the session and revokes the source. Repeated `Close`
calls fail after the first without leaking descriptors.

## Routing and advertisement

`ash.portal` advertises `ScreenCast`, `Settings`, `Screenshot`, `Wallpaper`,
and `Inhibit`. `ash-portals.conf` keeps `default=gtk`, routes `FileChooser` and
`AppChooser` to GTK, chains `Settings=ash;gtk`, and explicitly routes
`ScreenCast`, `Screenshot`, `Wallpaper`, and `Inhibit` to Ash.
`GlobalShortcuts`, `AppChooser` on Ash, and per-window sharing remain
unadvertised or unavailable.

Before enabling the ScreenCast advertisement, the installed frontend
xdg-desktop-portal 1.22.1+ds-1 was audited for restricted PipeWire remote
access. The installed package matches its packaged files (`dpkg -V
xdg-desktop-portal` is clean); its source in `src/screen-cast.c`
(`open_pipewire_screen_cast_remote`) and `src/pipewire.c`
(`pipewire_remote_new_sync`) shows that `OpenPipeWireRemote` creates a
dedicated PipeWire core connection in the portal process with
`module.rt=false`, sets `pipewire.access.portal.app_id` to the session app id
and `pipewire.access.portal.media_roles` to an empty value, and updates the
client permissions with RWX on `PW_ID_CORE` and each session stream node,
read-only on the node factory, and a terminating deny entry for `PW_ID_ANY`
before returning the stolen core fd (`pw_core_steal_fd`). The calling
application therefore receives a restricted connection. OpenPipeWireRemote fd
delivery through the frontend and end-to-end app-side denial of unrelated
PipeWire objects were not separately exercised in this environment; only the
frontend routing to the Ash session and a real registry node were exercised
by `tests/portals/test_routing.py`.

## Automated acceptance

Prerequisites on the test host:

- `make`, `pkg-config`, and a C++17 compiler.
- `libdbus-1-dev`, `libpipewire-0.3-dev`, and `libpng-dev` development files.
- `dbus-daemon`, `pipewire`, `pw-link`, `pw-dump`, and `pw-cli` on `PATH`.
- `/usr/share/pipewire/pipewire.conf` from the PipeWire package.
- Python `dbus` and `gi` (`python3-dbus`, `python3-gi`).

Run from the repository root:

```
python3 -m py_compile tests/portals/test_screencast.py
python3 -m unittest discover -s tests/portals -p test_routing.py -v
python3 -m unittest discover -s tests/portals -p test_screencast.py -v
```

The suite builds the portal daemon and a real PipeWire consumer helper in
temporary directories, starts a private `dbus-daemon` and a private `pipewire`
instance under a temporary `XDG_RUNTIME_DIR`, and uses a temporary capture
socket. It never touches the system portal daemon, the system PipeWire daemon,
or a real display session. A missing prerequisite fails the affected tests
loudly; tests are not skipped or mocked into a pass. These tests use a fake
capture peer with the real private PipeWire daemon; real shell-to-portal
streaming was not run in this environment and remains a manual gate.

Required routing tests use the real `/usr/libexec/xdg-desktop-portal` frontend,
xdg-desktop-portal 1.22.1+ds-1, on a private bus with private PipeWire and
temporary config directories:

- `test_file_chooser_uses_gtk`: FileChooser routes to GTK and does not reach Ash.
- `test_screen_cast_uses_verified_ash`: ScreenCast routes to Ash, reaches the
  Ash capture peer, completes `Start`, and produces a real node in the private
  PipeWire registry while GTK receives no call.
- `test_missing_backend_returns_error`: with the Ash backend absent, ScreenCast
  fails instead of succeeding while FileChooser still routes to GTK.

Required screencast behavioral tests:

- `test_start_requires_consent`: `Start` stays pending and no producer node
  exists until the capture peer supplies a consented frame.
- `test_consumer_receives_changing_frames`: a real PipeWire consumer links to
  the reported node and observes changing pixels, including PNG-encoded input.
- `test_node_id_is_actual_registry_object`: the reported node id resolves to a
  registry `PipeWire:Interface:Node` with the expected properties and serial.
- `test_close_revokes_stream`: `Session.Close` removes the node, closes the
  capture connection, stops frames, and rejects a second `Close`.
- `test_lock_stops_delivery`: an `ERR locked` frame emits `Closed`, removes the
  node, and stops frame delivery.
- `test_output_removed_closes_session`: capture-source revocation after
  `Started` emits one `Closed`, removes the producer node, stops frame
  delivery, closes the capture connection, and rejects `Session.Close`. Real
  compositor output removal is not available in this environment and remains
  a manual Task 3 gate.
- `test_capture_peer_eof_closes_started_session`: capture peer EOF while
  `Started` emits exactly one `Closed`, removes the producer node, stops
  consumer frames, closes the peer connection, and cleans up the session.
- `test_capture_peer_error_closes_started_session`: `ERR failed` from the
  capture peer while `Started` produces the same single-close revocation.

Additional coverage: `test_producer_node_removal_closes_session`,
`test_resize_renegotiates_frames`,
`test_producer_backpressure_keeps_delivery_healthy`,
`test_pending_start_close_and_errors`, `test_unsupported_sources_rejected`,
`test_caller_disconnect_closes_session`, `test_daemon_shutdown_removes_node`,
and `test_repeated_close_without_leaks`.

## Manual acceptance

Manual browser screen-sharing acceptance is NOT RUN for this task. Recorded
identity and versions:

- Base commit: `a0c14adf220411a62c51264e2fd7543abf7c4bea` (commit title `portal
  routing and application acceptance`; the resulting commit hash is stored in
  the task report rather than embedded in source).
- Installed browsers: `firefox` 153.8.0esr and `google-chrome` 159.0.8154.107.
- Portal stack: xdg-desktop-portal 1.22.1+ds-1, xdg-desktop-portal-gtk
  1.15.3-2, pipewire 1.6.12.

Manual browser screen selection, changing frames, cancellation, and ending a
share were not executed. Real shell-to-portal streaming, real compositor output
removal, and the consent dialog also remain NOT RUN gates in this environment.
When manually checking this baseline in a real session:

1. Start the shell session with a running PipeWire session and
   `AMELIA_SESSION_DIR` pointing at the session directory containing
   `capture.sock`.
2. Request monitor sharing through the portal frontend, approve the consent
   dialog, and confirm changing frames in the client.
3. Lock the session and confirm the client stream ends and the producer node
   disappears; unlock and request a new share to confirm a fresh session works.
4. Close the share from the client and confirm the node disappears and no
   portal or shell capture children remain.
5. Inspect `dbus-monitor` and daemon logs for protocol errors, duplicate
   completions, or leaked descriptors.
