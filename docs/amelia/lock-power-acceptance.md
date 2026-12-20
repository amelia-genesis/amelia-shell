# Lock and suspend reference-machine acceptance

This document is the operator procedure that certifies `desktop.lock` and
`desktop.suspend-resume` on the designated reference machine. Automated suites can prove
failure handling and control flow; they cannot certify real hardware, the real PAM stack,
systemd-logind, or the realized display state. The acceptance result therefore stays
recorded as pending until an operator runs this procedure on the reference machine and
`scripts/validate-hardware-report.py` accepts the resulting report for the exact tested
commit.

No step in this procedure runs automatically from ordinary CI. The validator reads and
checks a report only; it never suspends the host, never takes a lock, and never contacts
systemd-logind.

## Reference machine record

Record these values from the designated reference machine and place them in the report.

- `machine_id`: the value of `cat /etc/machine-id`
- `gpu`: the marketing or device name of the GPU
- `driver`: the kernel driver and version for that GPU
- `packages`: the installed Amelia build plus the display and auth packages that matter
- `display_manager`: the component that started the session under test

## Safety and recovery

- Keep a recovery session available for the whole run: a free virtual console, a second
  local account, or a reachable SSH login. Never run this with no way back in.
- Do not replace the display session or install or configure system services as part of
  this procedure. Install the build into an isolated prefix.
- Perform every suspend and every lock interactively. The procedure is human-driven from
  start to finish.
- Record the exact commit of the tested tree before the first check:
  `git rev-parse HEAD`.

## Operator procedure

1. Build the tree, then record the exact commit with `git rev-parse HEAD`. The acceptance
   report must carry this commit, and the validator must be given the same commit.
2. Install the build into an isolated prefix with `scripts/install-prefix.sh`. Do not
   alter the system PAM stack or the system display manager configuration.
3. Confirm the recovery session is reachable before continuing.
4. Lock and unlock cycle, 10 times: lock the session, confirm the lock UI is shown,
   unlock with the correct password, and confirm the desktop returns. Count every cycle
   and require 10 successful cycles.
5. Wrong password: enter an incorrect password. The session must stay locked and must
   report the failed attempt. Do not treat the session as unlocked.
6. Correct password: enter the correct password. The session must unlock.
7. Backend failure: make the auth backend unavailable, for example by stopping the
   amelia-shell PAM service, then attempt to unlock. The session must stay locked and the
   failure must be visible. Restore the backend afterwards.
8. Lock then suspend and resume cycle, 5 times: lock the session, suspend, resume, and
   confirm the session is still locked and requires the password. Count every cycle and
   require 5 successful cycles.
9. Repeated suspend: while locked, request suspend more than once in a row. State must
   stay locked and inhibitor ownership must be preserved across the repeats.
10. Session switching: switch away from the session and back. The host session lock must
    not be released by the switch, and returning must still require authentication.
11. Nested non-interference: from a nested session, attempt to control the host session
    lock. The host session lock must not change.
12. After each step, observe the display state and capture the relevant logs. Record any
    failure logs verbatim.

## Report format

Write one JSON object with these fields. An absent or stale mandatory field fails the
validator; a report that is not at the current commit is rejected rather than assumed
successful.

```json
{
  "schema_version": 1,
  "commit": "f3b270abecd671f33ffb09153e97af6375044342",
  "machine_id": "reference-machine-01",
  "gpu": "AMD Radeon RX 7800 XT",
  "driver": "amdgpu 6.12",
  "packages": ["amelia-shell 0.0.1", "systemd 256"],
  "display_manager": "amelia-session",
  "cycles": {"lock_unlock": 10, "suspend_resume": 5},
  "checks": [
    {"id": "password-incorrect", "result": "pass", "evidence": "password-incorrect.log"},
    {"id": "password-correct", "result": "pass", "evidence": "password-correct.log"},
    {"id": "backend-failure", "result": "pass", "evidence": "backend-failure.log"},
    {"id": "lock-suspend-resume", "result": "pass", "evidence": "lock-suspend-resume.log"},
    {"id": "repeated-suspend", "result": "pass", "evidence": "repeated-suspend.log"},
    {"id": "session-switching", "result": "pass", "evidence": "session-switching.log"},
    {"id": "nested-non-interference", "result": "pass", "evidence": "nested-non-interference.log"}
  ],
  "result": "pass"
}
```

Mandatory checks, all of which must be present and must report `pass`:

- `password-incorrect`: an incorrect password is rejected and the session stays locked
- `password-correct`: the correct password unlocks the session
- `backend-failure`: an auth backend failure keeps the session locked and is reported
- `lock-suspend-resume`: locking before suspend survives a resume with the lock intact
- `repeated-suspend`: repeated suspend requests preserve state and inhibitor ownership
- `session-switching`: switching sessions does not release the host session lock
- `nested-non-interference`: a nested session cannot control the host session lock

Cycle minimums: `cycles.lock_unlock` must be at least 10 and `cycles.suspend_resume` must
be at least 5. An empty, pending, or failing check, a missing mandatory check, or a
below-minimum cycle count is a rejection.

## Validator

```
python3 scripts/validate-hardware-report.py --report PATH --commit SHA
```

Exit status 0 means the report carries the current commit and complete passing evidence.
A nonzero exit status means the report is rejected; the reason is printed on stderr. The
validator never invokes suspend and never triggers a lock.

## Evidence retention

Store the report JSON, the failure logs, and the commit identity together as one evidence
set. Do not rewrite source code to embed its own future commit hash; the commit is
recorded in the report after the run, not baked into the tree.

## Capability state

`desktop.lock` and `desktop.suspend-resume` remain `unverified` in
`docs/amelia/capabilities.json` until this procedure passes on the reference machine with
a current-commit report. Only then may their state be advanced to `supported`, with the
accepted report recorded as evidence.
