# Upstream maintenance checklist

This document is the maintenance practice for the extracted Amelia Shell tree.
It complements `docs/amelia/upstream-baseline.json` and
`docs/amelia/upstream-imports.json` and applies to Chromium/ChromiumOS Ash,
Exo, Ozone, and third-party code retained in this repository.

## Current provenance state

- Extraction commit: `f0c3f90983c157b8e6da0cbd3396c3edba14c5e6`.
- Reported Chromium version: `160.0.8177.0`.
- Matching upstream commit: unresolved (`upstream_commit: null`,
  `provenance_status: unresolved`).
- Imports are blocked (`imports_allowed: false`). A same-version tag does not
  prove that this extraction matches that tag or any upstream commit.
- No silent substitution with current upstream main is permitted while matching
  provenance is unresolved. Local checks remain enabled; upstream imports do
  not.

## Maintenance checklist

- [ ] **Immutable upstream comparison**
  - Resolve the extraction to an immutable upstream commit before any restore or
    import. A branch name, moving tag, or same-version release tag is not a
    match.
  - Compare file hashes, paths, version metadata, and relevant build contracts
    between the extraction and the candidate upstream commit. Record what
    matched and what differed.
  - Record every import with repository, commit, paths, SHA256 hashes, license,
    dependency expansion, and verification in
    `docs/amelia/upstream-imports.json`.
  - Prefer an existing checkout or remote file reads over a separate full clone
    or bulk source download. Stop if provenance remains unresolved; do not
    manufacture a matching commit to justify a restore.
  - ChromeOS platform daemons are not interchangeable with Linux desktop
    services. Compare contracts when needed and retain the Linux-native
    implementations.
- [ ] **Vulnerability intake**
  - Record the advisory or CVE source, affected paths, severity, and the exact
    upstream fix commit or patch used.
  - Apply a security fix only as a recorded import from an immutable commit or a
    documented local patch with verification and rollback steps.
  - Re-check the local reduced dependency graph when an advisory touches a
    retained component; record whether omitted code makes the exposure
    unreachable or whether a retained path still needs the fix.
  - Keep failure and verification logs with the commit identity; do not claim a
    fix was verified if its test or build could not run.
- [ ] **Dependency and license review**
  - Inspect the actual dependency expansion before accepting an import and
    record it in the import ledger.
  - Preserve upstream license headers and notices for imported files. Keep
    `LICENSE`, `LICENSE.chromium`, `NOTICE`, and per-directory
    `README.chromium` files accurate.
  - Do not add a new build tool, service framework, or external service without
    a demonstrated need and recorded approval.
  - Note any library that remains under `third_party/` with its own upstream
    license, and verify the license still covers the imported paths.
- [ ] **Minimal imports**
  - Import only the files required for the demonstrated behavior, not an entire
    upstream subtree.
  - For renderer restore work, require a prototype that uses actual upstream
    interfaces and renders a real application; compilation alone is
    insufficient.
  - Retain the reduced compositor while it meets correctness and performance
    targets; fix bounded gaps before selecting a larger upstream path.
  - Keep imported changes independently reviewable with focused verification and
    explicit rollback.
- [ ] **Omitted upstream dependency rationale**
  - Record why each omitted upstream dependency remains unnecessary for every
    file or target that would otherwise reach it. Re-review the rationale when a
    change makes a new path reachable.
  - Current documented omissions and boundaries:
    - Browser-only trees (`chrome/`, `content/`, `third_party/blink/renderer/`,
      `pdfium/`) are outside the desktop shell.
    - `v8` and `gin` are outside the standalone default graph; the
      `args.gn.amelia` lean graph removes them.
    - Translation and live-caption UI paths are disabled by
      `enable_on_device_translation = false`.
    - `services/network` WebRTC sockets are disabled with P2P off, while the
      remaining `third_party/webrtc_overrides` edge through `blink_headers`,
      `media/capture`, and `chromeos/ash/components/boca` stays recorded as a
      reachable UI-facing edge rather than being treated as removed.
    - ChromeOS account, power, and network daemons are not imported; the
      Linux-native logind, NetworkManager, PipeWire, Fcitx5, and portal stack
      remains the baseline.
  - Every new omitted dependency needs its own recorded reason; an unrecorded
    omission is an open review item.
- [ ] **Reference gate and distro expansion**
  - Release claims require current exact-commit evidence validated by
    `scripts/validate-hardware-report.py --kind daily-use` as described in
    `docs/amelia/daily-use-acceptance.md`.
  - Keep other GPUs and distributions unverified until measured. Start any later
    distro expansion task only after the reference machine gate passes.
  - Record the reference environment snapshot with the package versions and
    machine configuration actually observed.

## Recording maintenance work

Each maintenance change records its base commit, resulting commit, upstream
repository and commit when applicable, changed paths with hashes, license and
dependency findings, verification commands and outcomes, and remaining
unverified gates. Store evidence separately with the commit identity rather than
rewriting source to embed its own future commit hash.
