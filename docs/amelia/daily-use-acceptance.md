# Exact-commit daily-use acceptance

Status: NOT RUN. This document defines the reference-machine acceptance gate for a
usable Amelia Shell desktop. No step in this document has been executed for this
task, and no capability in `docs/amelia/capabilities.json` is advanced by writing
it. The manual and runtime gates below remain open until an operator runs them on
the recorded reference machine and `scripts/validate-hardware-report.py` accepts
the resulting report for the exact tested commit and package hash.

## Build artifacts versus certified builds

Automated CI builds are development artifacts. The `.deb` produced by
`.github/workflows/build.yml` is uploaded as an `amelia-shell-deb-build-artifact`
artifact and the rolling nightly release is explicitly titled as a build
artifact, never as a certified or daily-use-accepted build. A passing nested
runtime gate is recorded in the artifact label and marker file, but nested
checks cannot substitute for reference-machine hardware acceptance.

A certified build requires an exact-commit daily-use acceptance report validated
with `--kind daily-use`. The validator rejects a report whose commit is stale,
whose package SHA256 is missing or differs from the expected package hash, whose
environment snapshot is incomplete, or whose required scenario evidence or
support claim is missing or failing. Build-only artifacts may remain available
as explicitly unverified development artifacts.

## Safety and operator control

- Every disruptive action is controlled by the operator: lock, suspend, resume,
  logout, and reboot are never triggered automatically by ordinary CI.
- Keep a recovery path available for the whole run: a free virtual console, a
  second local account, or a reachable SSH login.
- Do not replace the display session or install or configure system services as
  part of this procedure. Use the packaged build on the recorded reference
  machine, or an isolated prefix where appropriate.
- Record the exact tested commit with `git rev-parse HEAD` before the first
  check, and record the package path and its SHA256 with
  `sha256sum amelia-shell_*_amd64.deb`.
- Record the machine and package snapshot rather than treating rolling Debian
  Testing as a fixed version: `cat /etc/machine-id`,
  `dpkg-query -W -f='${binary:Package}\t${Version}\n'`, GPU and kernel driver,
  kernel version, and the display manager that started the session.

## Operator procedure

1. Record the exact commit and package SHA256 before running any scenario.
2. Record the environment snapshot: machine id, distribution, kernel, GPU,
   kernel driver, display manager, and installed package versions that matter.
3. Perform ten session starts and ten exits. Count every start and every exit;
   record the session logs for each cycle. Require at least ten starts and ten
   exits, not a combination that only reaches ten across both fields.
4. Run every R5 workflow in a real session and record one pass or fail result
   with a log for each scenario:
   - `native-wayland`: native Wayland applications render, accept input, and
     exit cleanly.
   - `xwayland`: X11 applications through Xwayland render, accept input, and
     exit cleanly.
   - `vietnamese-input`: Fcitx5 with its Vietnamese engine composes preedit and
     commits accented text in the recorded application matrix, including the
     focus, lock, and engine-disconnect checks in
     `docs/amelia/input-acceptance.md`.
   - `clipboard`: clipboard transfer between Wayland and Xwayland clients.
   - `shelf-launch`: application launch from the shelf.
   - `dbus-activation`: application launch through D-Bus activation on the owning
     session display.
   - `notifications`: freedesktop notification delivery and dismissal.
   - `audio`: PipeWire with PulseAudio compatibility plays and controls audio.
   - `wifi`: NetworkManager connects, lists, and disconnects Wi-Fi.
   - `screenshot`: desktop screenshot capture produces the expected image.
   - `screencast`: portal monitor screen sharing delivers changing frames from
     the shell capture source. Absent or failed capture evidence prevents a
     `portal.screencast` support claim.
   - `settings-portal`: `org.freedesktop.impl.portal.Settings` serves
     `org.freedesktop.appearance` (`color-scheme`, `accent-color`, `contrast`)
     and emits `SettingChanged` live on theme and accessibility changes.
   - `wallpaper-portal`: `org.freedesktop.impl.portal.Wallpaper.SetWallpaperURI`
     validates local image URIs, shows consent preview, and updates both desktop
     and lock screen atomically.
   - `inhibit-portal`: `org.freedesktop.impl.portal.Inhibit.Inhibit` acquires and
     releases multiplexed `systemd-logind` locks and cleans up on `Request.Close`
     or caller disconnect.
   - `screen-lock`: lock and unlock, including incorrect password, backend
     failure, session switching, and nested non-interference described in
     `docs/amelia/lock-power-acceptance.md`.
   - `suspend-resume`: lock, suspend, resume, and repeated suspend preserve the
     lock and inhibitor state.
   - `logout`: logout ends the session cleanly without leftover session
     processes or sockets.
   - `rendering`: the 60-second drag and scroll traces meet the R8 budget and
     missed-frame threshold using the procedure in
     `docs/amelia/rendering-decision.md`.
5. Run one uninterrupted two-hour actual work session using the desktop for
   real work. Record a duration of at least 7200 seconds, `uninterrupted: true`,
   a scenario log, and the work performed. If the session is interrupted, record
   `uninterrupted: false` and repeat the full two-hour run.
6. Capture failure logs verbatim. A scenario without its captured log and
   observed result is not evidence.

## Report format

Write one JSON object with this shape. Placeholder values are schema examples
only, not recorded evidence; a real report carries the observed commit, package
hash, environment, and per-scenario logs. Do not rewrite source code to embed
its own future commit hash; the commit and package hash are recorded in the
report after the run.

```json
{
  "schema_version": 1,
  "kind": "daily-use",
  "commit": "3c4a0c2dd1d34f0f9d5b2f1a7c8e6b4d2a1f0e9d",
  "package": {
    "name": "amelia-shell_0.0.1_amd64.deb",
    "sha256": "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
  },
  "environment": {
    "machine_id": "reference-machine-01",
    "distro": "Debian Testing amd64",
    "kernel": "6.12.0-amd64",
    "gpu": "AMD Radeon RX 7800 XT",
    "driver": "amdgpu 6.12",
    "display_manager": "gdm3",
    "packages": ["amelia-shell 0.0.1", "systemd 256", "fcitx5 5.1.25"]
  },
  "sessions": {"starts": 10, "exits": 10},
  "work_session": {
    "duration_seconds": 7200,
    "uninterrupted": true,
    "log": "work-session.log"
  },
  "scenarios": [
    {"id": "native-wayland", "result": "pass", "evidence": "native-wayland.log"},
    {"id": "xwayland", "result": "pass", "evidence": "xwayland.log"},
    {"id": "vietnamese-input", "result": "pass", "evidence": "vietnamese-input.log"},
    {"id": "clipboard", "result": "pass", "evidence": "clipboard.log"},
    {"id": "shelf-launch", "result": "pass", "evidence": "shelf-launch.log"},
    {"id": "dbus-activation", "result": "pass", "evidence": "dbus-activation.log"},
    {"id": "notifications", "result": "pass", "evidence": "notifications.log"},
    {"id": "audio", "result": "pass", "evidence": "audio.log"},
    {"id": "wifi", "result": "pass", "evidence": "wifi.log"},
    {"id": "screenshot", "result": "pass", "evidence": "screenshot.log"},
    {"id": "screencast", "result": "pass", "evidence": "screencast.log"},
    {"id": "settings-portal", "result": "pass", "evidence": "settings-portal.log"},
    {"id": "wallpaper-portal", "result": "pass", "evidence": "wallpaper-portal.log"},
    {"id": "inhibit-portal", "result": "pass", "evidence": "inhibit-portal.log"},
    {"id": "screen-lock", "result": "pass", "evidence": "screen-lock.log"},
    {"id": "suspend-resume", "result": "pass", "evidence": "suspend-resume.log"},
    {"id": "logout", "result": "pass", "evidence": "logout.log"},
    {"id": "rendering", "result": "pass", "evidence": "rendering-report.json"}
  ],
  "support_claims": [
    "desktop.native-wayland",
    "desktop.xwayland",
    "desktop.vietnamese-input",
    "desktop.clipboard",
    "desktop.application-launch",
    "desktop.notifications",
    "desktop.audio",
    "desktop.wifi",
    "portal.screencast",
    "desktop.lock",
    "desktop.suspend-resume",
    "desktop.logout",
    "desktop.rendering"
  ],
  "result": "pass"
}
```

Required scenario ids: `native-wayland`, `xwayland`, `vietnamese-input`,
`clipboard`, `shelf-launch`, `dbus-activation`, `notifications`, `audio`,
`wifi`, `screenshot`, `screencast`, `settings-portal`, `wallpaper-portal`,
`inhibit-portal`, `screen-lock`, `suspend-resume`, `logout`, and `rendering`. Every scenario must carry a non-empty evidence log and a
`pass` result. Missing Vietnamese input, suspend/resume, or screencast evidence
prevents the corresponding support claim; a failed or missing scenario backing
any claim is rejected.

Support claims are capability ids recorded in `docs/amelia/capabilities.json`.
`desktop.application-launch` requires both `shelf-launch` and
`dbus-activation` to pass. `portal.screencast` requires `screencast` to pass; a
failed or absent screencast scenario cannot be supported. Unknown capability
claims are rejected.

## Validator

Hardware lock/suspend reports keep the existing default mode:

```
python3 scripts/validate-hardware-report.py --report PATH --commit SHA
```

Daily-use acceptance reports use the explicit mode and bind the expected package
hash:

```
python3 scripts/validate-hardware-report.py --kind daily-use \
  --report PATH --commit SHA --package-sha256 SHA256
```

Exit status 0 means the report is bound to the exact current commit and expected
package SHA256, carries a complete environment snapshot, records at least ten
session starts and ten session exits, records an uninterrupted two-hour work
session with a log, and has every required scenario passing with logs and every
support claim backed by passing scenarios. A nonzero status rejects the report
with the reason on stderr. The validator reads files only; it never locks,
suspends, starts a session, or contacts system services.

## Evidence retention and capability state

Store the report JSON, all scenario and work-session logs, the package artifact
with its SHA256, and the commit identity together as one evidence set. Keep other
GPUs, other distributions, and unrecorded scenarios unverified. Only capabilities
backed by an accepted report may advance in `docs/amelia/capabilities.json`;
until then the desktop capabilities remain `unverified` and unsupported portal
interfaces remain `unavailable`. A later distro expansion task starts only after
this reference gate passes.
