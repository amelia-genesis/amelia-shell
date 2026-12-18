# Amelia screen share acceptance

This document records how real PipeWire monitor sharing from
`third_party/xdg-desktop-portal-ash` is verified. Per-window sharing is not
implemented in this baseline; only whole-monitor sharing is offered.

## Protocol and source contract

The daemon implements the standard backend interfaces on the private session
bus under `org.freedesktop.impl.portal.desktop.ash`:

- `org.freedesktop.impl.portal.ScreenCast` at
  `/org/freedesktop/portal/desktop` with `CreateSession`, `SelectSources`,
  `Start`, and the read-only properties `AvailableSourceTypes`,
  `AvailableCursorModes`, and `version`.
- `org.freedesktop.impl.portal.Session` at the session object path with `Close`
  and the `Closed` signal.
- `org.freedesktop.impl.portal.Request` at each request handle with `Close`.

Sessions move through `Created`, `SourcesSelected`, `Started`, and `Closed`.
`SelectSources` accepts only monitor sources (`types` bit 0) and embedded
cursor mode (`cursor_mode` 1); other selections return response 2. `Start`
does not complete until the shell capture source delivers an explicitly
consented frame. The reply contains the standard `streams` array of
`(u a{sv})` entries with a real PipeWire node id, `position`, `size`,
`source_type` 1, `mapping_id`, and `pipewire-serial`; the legacy fabricated
`pipe_wire_node_id` result is gone.

The session-side capture transport at `AMELIA_SESSION_DIR/capture.sock` (or
`AMELIA_PORTAL_CAPTURE_SOCKET`) accepts `capture\n` for one screenshot and
`stream\n` for continuous monitor frames. Frames are CPU-copied BGRA buffers
at the negotiated size; this baseline does not claim zero-copy. The portal
publishes one PipeWire video producer node per started session using system
`libpipewire-0.3` and SPA headers, and the node exists in the registry before
`Start` replies.

Source ownership is enforced on the bus: only the caller that created a
session or request may close it. Lock (`SetLocked` or the portal receiving an
`ERR locked` frame) stops delivery, removes the producer node, closes the
capture connection, and emits `Closed`. Removing the producer node from the
registry, a capture peer disconnect, or caller disconnect also closes the
session and revokes the source. Repeated `Close` calls fail after the first
without leaking descriptors.

Restricted PipeWire remote access is not advertised. `ash.portal` keeps
`Interfaces=` unadvertised in this task; routing and browser advertisement are
handled by the portal routing task after the private-bus checks pass.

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
python3 -m unittest discover -s tests/portals -p test_screencast.py -v
```

The suite builds the portal daemon and a real PipeWire consumer helper in
temporary directories, starts a private `dbus-daemon` and a private `pipewire`
instance under a temporary `XDG_RUNTIME_DIR`, and uses a temporary capture
socket. It never touches the system portal daemon, the system PipeWire daemon,
or a real display session. A missing prerequisite fails the affected tests
loudly; tests are not skipped or mocked into a pass.

Required behavioral tests:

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
- `test_output_removed_closes_session`: destroying the registry node emits
  `Closed` and closes the capture connection.

Additional coverage: `test_resize_renegotiates_frames`,
`test_producer_backpressure_keeps_delivery_healthy`,
`test_pending_start_close_and_errors`, `test_unsupported_sources_rejected`,
`test_caller_disconnect_closes_session`, `test_daemon_shutdown_removes_node`,
and `test_repeated_close_without_leaks`.

## Manual acceptance

Until the portal routing task lands, manual browser sharing is recorded in the
routing task and is not claimed here. When manually checking this baseline:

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
