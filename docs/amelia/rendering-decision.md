# Rendering decision and upstream recovery

Task: Wave 3 Task 1 (renderer evidence and upstream recovery decision).
Task base commit: b9d91f9df6be361c1ea8a78d0988f301a48e1125
Status: renderer decision deferred, current renderer retained, rendering UNVERIFIED.

## Decision

The retain-versus-restore decision for the reduced Amelia compositor
(`ash/amelia_shell/amelia_context_factory.cc`) cannot be made from evidence
available on this machine. The R8 threshold (16.7 ms budget at 60 Hz, more than
5 percent missed frames over a 60-second window-drag or scroll scenario) was not
evaluated against any real presentation sample. The decision therefore remains
open and renderer-dependent work is gated, not guessed.

No upstream factory API, commit, path or hash is asserted here. Upstream
provenance is unresolved (see `docs/amelia/upstream-baseline.json`), imports are
blocked, and a same-version tag does not prove extraction, so no matching
upstream commit is manufactured to justify a restore.

## What was actually established on this host

- A collector and validator, `scripts/collect-rendering-report.py`, that consume
  compositor presentation trace events and enforce the R8 budget. It fails
  closed: missing presentation samples produce `status: unverified` and a
  non-zero exit; a missed-frame ratio above 5 percent produces
  `status: investigate` and a non-zero exit; a complete 60-second 60 Hz run
  within budget produces `status: verified` and exit 0.
- Behavioral proof of the collector and validator only, through synthetic input
  traces under `tests/desktop/test_rendering_report.py`. These tests exercise
  the tool logic; they are not presentation measurements and are not rendering
  evidence.
- Instrumentation of the real presentation boundary,
  `AmeliaContextFactory::PresentationRecorder`, wired into
  `RootFrameSink::CompleteFrame`, emitting `AmeliaPresentedFrame` instant events
  and `AmeliaPresentedFrames` / `AmeliaMissedDeadlines` counters in the
  `amelia,rendering` trace category, plus `presented_frame_count()` and
  `missed_presentation_deadline_count()` accessors.

## What could not be established on this host

- No real presentation samples, compositor trace and frame timings: there is no
  working Ash compositor runtime on this machine. Every frame statistic in a
  report produced here would have to be invented, and none is recorded. Rendering
  is not marked verified.
- No compile or link of the instrumented translation unit. `build/util/generate_wrapper.py`
  and `base/test/tracing/gen_amalgamated_stdlib.py` are absent with no history,
  `third_party/partition_alloc` is absent, so even a syntax-only compile stops at
  the first include. Exact probe:

  ```
  clang++ -std=c++20 -fsyntax-only -I. ash/amelia_shell/amelia_context_factory.cc
  ./base/memory/raw_ptr.h:11:10: fatal error: 'partition_alloc/pointers/raw_ptr.h' file not found
  clang++ exit code: 1
  ```

  The instrumentation is therefore unbuilt and unverified on this host; it must
  be compiled and reviewed on a machine with the full build graph.
- No Ash/Amelia C++ unit tests: `ash/amelia_shell:amelia_shell_unittests` cannot
  link here for the same reasons. No C++ unit test was added for this task, so no
  `BUILD.gn` wiring was required; the traversal uses only `//base`
  (`base/trace_event/trace_event.h`), which the executable target already depends
  on.

## Why the threshold is not evaluable here

The threshold is defined over real presentation intervals. Deriving frame times
from elapsed wall time is explicitly forbidden and is rejected by the collector:
a scenario that provides only a duration and a frame count, with no per-frame
presentation timestamps, yields `status: unverified` with null percentiles rather
than synthesized numbers. Without a compositor that emits `AmeliaPresentedFrame`
events, no honest number exists.

## Trace contract consumed by the collector

Input is a compositor trace with the shape:

- root fields: `schema_version`, `extraction_commit`, `backend`, `driver`,
  `scale`, `refresh_hz`, `scenarios`, `runtime_cases`, `traceEvents`;
- `traceEvents`: Chrome-trace style instant events named `AmeliaPresentedFrame`
  with `cat` `amelia,rendering`, a microsecond `ts`, and `args.scenario` plus
  `args.frame_token`. A scenario labeler outside the compositor assigns the
  `scenario` value (`drag`, `scroll`, and the runtime cases);
- `scenarios`: per scenario `refresh_hz`, `scale`, `cpu_percent`, `rss_bytes`,
  `duration_us`;
- `runtime_cases`: optional coverage for `resize`, `video`, `popup`, `alpha`,
  `buffer-release`, `scaling`, `gpu-loss`.

The collector validates `extraction_commit` against
`docs/amelia/upstream-baseline.json`, refuses a trace that declares an imported
upstream commit while provenance is unresolved, and computes per-scenario frame
times only from consecutive presentation timestamps.

## Gates before renderer-dependent work proceeds

1. Capture a genuine compositor trace on a machine with a working Ash session and
   the built instrumentation.
2. Produce the report with:

   ```
   python3 scripts/collect-rendering-report.py collect \
     --trace <trace.json> --commit <commit> --output <report.json>
   python3 scripts/collect-rendering-report.py validate \
     --report <report.json> --commit <commit>
   ```

3. The report must reach `status: verified` for the required 60-second `drag` and
   `scroll` scenarios within the 16.7 ms budget and under 5 percent missed frames.
4. If the report reaches `status: investigate`, or shows repeatable visual
   corruption, open a renderer investigation before daily-use acceptance. A
   restore to upstream Viz requires a matching-revision prototype that renders a
   real application and names verified upstream symbols; that prototype, not
   compilation alone, selects the larger path.

Until gates 1 to 3 pass on real samples, Wave 4 renderer-dependent work and any
retain-versus-restore selection stay blocked.

## Upstream recovery

`docs/amelia/upstream-imports.json` records the import ledger with the required
fields (repository, commit, paths, hashes, license, dependency expansion,
verification). It is empty and blocked: the extraction identity is unresolved, so
no import is admissible and no upstream commit is asserted.
