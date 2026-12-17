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
  within budget produces `status: verified` and exit 0. The missed-frame ratio is
  the expected-frame deficit, `refresh_hz * scenario_seconds` minus the distinct
  presented frames, over that expectation. On top of that ratio the collector
  bounds the evidence itself: every observed inter-presentation interval must
  stay within a small multiple (4x) of the budget, and the distinct-sample count
  must sit inside a density band (0.5x to 1.5x) around
  `refresh_hz * scenario_seconds`. An interval above the bound, a density outside
  the band, or a deficit above 5 percent makes the scenario non-verifiable. This
  is a plausibility gate over the numbers a trace reports, not a ground-truth
  timing measurement: it refuses to certify implausible evidence, and it cannot
  detect a fully fabricated report whose interval, density and deficit numbers
  are mutually consistent.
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

## Dependency closure

The retain-versus-restore decision and the R8 threshold both depend on the
following chain. Each link is listed with its state on this host.

- Compositor runtime: an Ash/Amelia session that presents real frames. ABSENT
  here; no compositor runtime exists on this machine.
- Built instrumentation: `ash/amelia_shell/amelia_context_factory.cc`
  `PresentationRecorder` emits `AmeliaPresentedFrame` instant events. WRITTEN but
  UNBUILT and unverified here; the extraction cannot compile the translation
  unit.
- Trace capture: a Chrome-trace recording of those events. ABSENT here; no
  compositor produced one.
- Scenario labeling: the `label` subcommand of
  `scripts/collect-rendering-report.py` assigns `args.scenario` from a window
  manifest, because the compositor instrumentation cannot know which scenario is
  running. PRESENT and exercised by tests in this task.
- Baseline provenance: `docs/amelia/upstream-baseline.json` pins
  `extraction_commit` and declares `provenance_status: unresolved`. PRESENT and
  consumed by the collector's `check_provenance` gate.
- Collector and validator: `scripts/collect-rendering-report.py` computes and
  re-checks the budget, the 60-second window, the missed-frame ratio from the
  expected-frame deficit, the expected-frame count itself, timestamp uniqueness
  and refresh-rate plausibility, the maximum and minimum observed interval
  against the budget bound, and the sample density against the declared rate.
  PRESENT and exercised by real subprocess tests.

Every link except the labeling step, the provenance record and the tool logic is
missing on this host, so the chain does not close and no decision is derivable.

## Behavior failures observed

- Translation-unit compile failure. `clang++ -std=c++20 -fsyntax-only -I.
  ash/amelia_shell/amelia_context_factory.cc` fails at the first include:
  `partition_alloc/pointers/raw_ptr.h` is absent from the extraction, so the
  instrumentation cannot be compiled, linked or exercised here.
- No presentation run. There is no Ash compositor runtime, so
  `RootFrameSink::CompleteFrame` is never reached and the instrumentation emits
  nothing. Whether `CompleteFrame` fires once per genuinely presented frame or
  also through the delayed fallback path cannot be observed on this host.
- Defeatable-gate failure found in review and now fixed. An earlier revision of
  the collector divided over-budget intervals by the raw sample count and
  accepted duplicate timestamps and an implausible `refresh_hz`, so a trace with
  two real frames 30 seconds apart, or with `refresh_hz` 0.0166, reached
  `status: verified`. The collector now requires unique strictly increasing
  timestamps, a minimum distinct-sample and interval count per scenario, bounds
  `refresh_hz` to [10, 1000], and re-checks all of this in `validate`. The two
  reproductions are pinned as regression tests.
- Residual diluted-evidence failure found in the next review and now fixed. The
  interval-count denominator still let one stall contribute only `1/N`, so a
  31-sample 60 Hz trace with one 59.5-second gap, a 3601-sample trace with one
  60-second freeze, and the same traces declared at the new bounds of 10 Hz and
  1000 Hz all reached `status: verified` and `validate` exit 0. The miss metric
  is now the expected-frame deficit (`refresh_hz * scenario_seconds` minus
  distinct presented frames), so those traces now reach `status: investigate`
  with a non-zero exit at every in-bound declared rate, and `validate` recomputes
  the deficit from `refresh_hz`, `scenario_seconds` and `total_frames` and
  rejects a hand-edited report that walks a stall back to `verified`. These
  attacks are pinned as regression tests. The minimum sample count was left
  unchanged; the interval bound added in the next review round is what closes an
  arbitrarily long stall.
- Interval-and-density failure found in review and now fixed. The count-only
  deficit still let a trace inflate its distinct-sample count to meet
  `refresh_hz * scenario_seconds` while packing those samples into microseconds
  and leaving the rest of the 60-second window empty; a 572-sample trace with a
  single ~59.999 s stall at 10 Hz reached `status: verified` with a 0.045 deficit,
  as did a 3422-sample trace with a ~59 s stall at 60 Hz. The collector now
  bounds each observed interval (above 4x the budget makes the scenario
  non-verifiable) and the sampling density (outside 0.5x to 1.5x of the declared
  rate makes it non-verifiable), and reports the maximum and minimum interval and
  the density so `validate` re-checks them and the interval's relation to the
  mean interval rather than re-deriving a verdict from the same counts. The
  reproductions above now reach non-zero exits and are pinned as regression
  tests.
- No behavior outside the collector could be exercised; nothing is marked green
  that was not run.

## Trace contract consumed by the collector

Input is a compositor trace with the shape:

- root fields: `schema_version`, `extraction_commit`, `backend`, `driver`,
  `scale`, `refresh_hz`, `scenarios`, `runtime_cases`, `traceEvents`;
- `traceEvents`: Chrome-trace style instant events named `AmeliaPresentedFrame`
  with `cat` `amelia,rendering`, a microsecond `ts`, and `args.frame_token`. The
  compositor instrumentation cannot know which scenario is running, so it does
  not write `args.scenario`; that value is added by the labeling step shipped in
  this task (see below), not by an external or unbuilt component;
- `scenarios`: per scenario `refresh_hz`, `scale`, `cpu_percent`, `rss_bytes`,
  `duration_us`;
- `runtime_cases`: optional coverage for `resize`, `video`, `popup`, `alpha`,
  `buffer-release`, `scaling`, `gpu-loss`.

The collector validates `extraction_commit` against
`docs/amelia/upstream-baseline.json`, refuses a trace that declares an imported
upstream commit while provenance is unresolved, and computes per-scenario frame
times only from consecutive presentation timestamps.

Per-scenario `missed_frames` is the expected-frame deficit of the 60-second
window: `round(refresh_hz * scenario_seconds) - total_frames`, clamped at zero,
where `total_frames` counts the distinct presented samples and
`scenario_seconds` spans the first to the last sample. `missed_frame_ratio` is
that deficit over `refresh_hz * scenario_seconds`. `expected_frames` is reported
so the validator can re-derive both from `refresh_hz` and `scenario_seconds`
without trusting the reported miss count.

The report also carries the raw interval and density evidence the gate uses:
`max_interval_ms` and `min_interval_ms` (largest and smallest observed
inter-presentation gap), `interval_budget_ms` (the bound, `4x` the per-frame
budget), and `sample_density` (`total_frames / expected_frames`). A maximum
interval above `interval_budget_ms`, or a density outside `0.5x` to `1.5x`,
makes the scenario non-verifiable; otherwise a deficit above 5 percent makes it
`investigate`. `validate` re-checks these against `refresh_hz`,
`scenario_seconds`, `interval_count` and `total_frames`, including that the
maximum interval is at least the mean interval and the minimum interval at most
the mean, so a report whose interval evidence contradicts its own counts is
rejected rather than certified.

### Labeling step shipped in this task

The compositor emits unlabeled `AmeliaPresentedFrame` events. The `label`
subcommand assigns `args.scenario` from an explicit window manifest and writes a
trace the collector accepts:

```
python3 scripts/collect-rendering-report.py label \
  --trace <raw.json> --windows <windows.json> --output <labeled.json>
```

`windows.json` names each scenario window (`scenario`, `start_us`, `end_us`,
optional `refresh_hz`, `scale`, `cpu_percent`, `rss_bytes`, `runtime`) and the
trace-level `extraction_commit`, `backend`, `driver`, `scale` and `refresh_hz`.
Events whose `ts` falls in a window receive that window's scenario; events
outside every window stay unlabeled and the collector ignores them. This closes
the producer/consumer contract inside the task instead of leaving an unbuilt
labeler in the evidence chain; the round trip is covered by
`test_labeler_bridges_unlabeled_compositor_events`.

## Gates before renderer-dependent work proceeds

1. Capture a genuine compositor trace on a machine with a working Ash session and
   the built instrumentation.
2. Label the raw trace with the shipped `label` subcommand, then produce the
   report with:

   ```
   python3 scripts/collect-rendering-report.py label \
     --trace <raw.json> --windows <windows.json> --output <labeled.json>
   python3 scripts/collect-rendering-report.py collect \
     --trace <labeled.json> --commit <commit> --output <report.json>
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
