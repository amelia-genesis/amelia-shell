# Text composition and focus ownership acceptance

Task: Wave 3 Task 2 (text composition and focus ownership).
Status: automated checks NOT EXECUTED on this host, manual application matrix NOT RUN.

This document is the operator procedure that certifies Vietnamese text
composition, preedit editing and focus ownership for Amelia Shell. It records
what the automated tests assert, which distro packages and session variables the
integration needs, and the application matrix an operator must run before any
support claim is made.

Nothing in this document is a claim that the feature works. Every manual step
below is recorded as `NOT RUN`.

## Architecture in one paragraph

The Compositor keeps protocol ownership. Exo continues to own the
`zwp_text_input_manager_v3` and `zwp_input_method_manager_v2` resources and
remains the only thing that talks to the input method client. Fcitx5 runs as an
ordinary session-scoped input method client of the running Wayland server; it is
not a second input-method daemon and it does not get its own compositor.
`ash/amelia_shell/amelia_input_method_bridge.{h,cc}` owns focus, session-lock and
engine state for the compositor's own surfaces and keeps the native Ash text
field path and the Exo Wayland surface path as two separate adapters behind one
bridge, so neither adapter can be mistaken for the other.

## Required packages

Debian and Ubuntu package names verified against a Debian fork/sid package
index. Other distributions ship the same components under different names.

- `fcitx5` - the input method framework.
- `fcitx5-modules` - the Wayland, XIM and XCB modules. Without this package
  Fcitx5 can neither bind the Wayland text-input protocols nor serve X11
  clients through XIM.
- `fcitx5-frontend-gtk3`, `fcitx5-frontend-gtk4` - GTK immodule integration so
  GTK 3 and GTK 4 applications use Fcitx5 directly.
- `fcitx5-frontend-qt5`, `fcitx5-frontend-qt6` - Qt platform input-context
  integration for Qt 5 and Qt 6 applications.
- `fcitx5-frontend-all` - metapackage for all of the frontends above.
- A Vietnamese engine, for example `fcitx5-bamboo`, `fcitx5-unikey` or
  `fcitx5-telebit`. The engine, not the frontend, decides whether Telex or VNI
  produces "Tiếng Việt".

`debian/control` lists the core and the four frontends under `Recommends` for
the `amelia-shell` package. It deliberately does not depend on any single
Vietnamese engine.

## Session-scoped environment

`debian/bin/amelia-session` exports these only inside the Amelia session process
tree and forwards them to the D-Bus activation environment:

- `GTK_IM_MODULE=fcitx`
- `QT_IM_MODULE=fcitx`
- `XMODIFIERS=@im=fcitx`
- `INPUT_METHOD=fcitx`

Each value is only a default: an existing value inherited from the environment is
preserved. No system-wide file under `/etc` is written and no user configuration
outside the session is replaced, so removing the packages or starting another
session restores the previous behaviour.

## Automated tests and what they assert

Filter: `AmeliaInputMethodBridgeTest.*` in `//ash/amelia_shell:amelia_shell_unittests`.

- `FocusChangeCancelsPreedit` - moving focus to another surface cancels the
  preedit instead of leaving it attached to the previously focused surface.
- `LockedSessionRejectsOldCommit` - a commit prepared before the session locked
  is rejected once the session is locked, and re-enabling requires a new
  composition.
- `EngineDisconnectDisablesComposition` - losing the input engine disables
  composition and cancels the preedit, and the bridge does not silently resume
  when new text arrives on the old surface.

Supporting cases in the same suite cover a rejected commit for a stale surface
after a focus move, a commit with no active surface, a same-surface focus event
that must keep the preedit, focus loss with no replacement surface, start and
stop transitions for every adapter, a lock applied before start, and the
requirement that the default bridge exposes the native and Exo adapters as
distinct objects. Two further cases pin the two behaviours that were previously
only implied: focus change cancels the composition on the losing client rather
than the gained one, and a preedit update arriving from the input method wire
only moves the active surface's preedit state and is rejected when no surface is
focused.

### What these tests prove and do not prove

They prove a deterministic policy for the bridge object itself: which focus,
lock and engine transitions are allowed to keep composition alive. They say
nothing about a real compositor. In particular:

- They do not prove the C++ in this tree compiles or links here. See
  "Recorded prerequisite gaps".
- They do not prove that Exo's `zwp_text_input_manager_v3` path and Fcitx5 agree
  at runtime.
- They do not prove that a native Ash text field receives composed text. Wire
  protocol support for `zwp_input_method_v2` is not evidence that native Views
  text input works; only the native-Ash row of the matrix below can establish
  that.
- They do not prove Vietnamese input. No engine is exercised.

### Recorded prerequisite gaps on this host

The unit test binary cannot be produced from this extraction on this machine.
The build was attempted with the dependency root staged under
`out/task2-deps/root` on `PKG_CONFIG_PATH`, `CPATH`, `CPLUS_INCLUDE_PATH` and
`LIBRARY_PATH`:

- `ninja -C out/Amelia amelia_shell_unittests` regenerates the Ninja files and
  then stops with
  `ninja: error: '../../build/util/generate_wrapper.py', needed by 'bin/run_amelia_shell_unittests', missing and no known rule to make it`.
- The googletest sources in this tree are stubbed:
  `fatal error: 'gtest/gtest-assertion-result.h' file not found`.
- A generated header is absent:
  `fatal error: 'ui/base/ozone_buildflags.h' file not found`.
- `fatal error: 'partition_alloc/buildflags.h' file not found` and
  `_LIBCPP_HARDENING_MODE_DEFAULT is not defined` block even a syntax-only
  probe of the new header.

Zero tests executed. This is a missing prerequisite, not a passing result, and
not the intended red test either: a setup failure establishes nothing about the
behaviour under test.

## Deferred: native Ash text-field composition entry point

The native adapter is not a working native text-input path and this task does
not claim one. What exists is the policy layer: the native adapter records the
active surface, receives the composition-enabled flag derived from start, lock
and engine state, and clears a composition through the same shared
`ClearCompositionOn` helper the Exo adapter uses. What does not exist in this
extraction is a reachable entry point that would let a native Ash or Views text
field hand composed text to the bridge:

- There is no native text input context owner. Nothing instantiates a text input
  context bound to the bridge's native adapter, so there is no object that would
  receive composition or commit from an input method for a native field.
- The Ash input method wiring in this shell is the fake delegate path used to
  stand the shell up. It forwards descriptor and keyboard configuration but it
  does not create input contexts for Ash widgets.
- No native Views widget in this tree registers itself as the focused
  `ui::TextInputClient` for an Ash surface, so the bridge has no client to clear
  and no client to deliver to on the native path.

An earlier revision carried native `CommitComposition` wrappers on both adapters.
They had no caller and no context to call them, so they were removed rather than
left as apparent capability. Restoring the native path is a separate piece of
work that needs a real input method manager backed context owner wired to the
native adapter plus at least one native text field that registers with
`ui::TextInputClient`; until then the native Ash row of the matrix below stays
`NOT RUN` and no support claim may cite the native adapter as working.

## Application matrix

Run each row in a real Amelia session. Record the client, its toolkit, the
engine and the observed result. Every row is `NOT RUN`.

| Client | Integration | Expected | Result |
| --- | --- | --- | --- |
| GTK 3 application, Wayland backend | `zwp_text_input_manager_v3` + `fcitx5-frontend-gtk3` | Telex produces composed text, preedit is editable, focus change does not leak text | NOT RUN |
| GTK 4 application, Wayland backend | `zwp_text_input_manager_v3` + `fcitx5-frontend-gtk4` | same as above | NOT RUN |
| Qt 5 or Qt 6 application, Wayland backend | `zwp_text_input_manager_v3` + `fcitx5-frontend-qt*` | same as above | NOT RUN |
| X11 application through Xwayland | XIM via `XMODIFIERS=@im=fcitx` and `fcitx5-modules` | same as above | NOT RUN |
| Native Ash text field (an Ash or Views widget that is not an Exo surface) | Amelia InputMethodBridge native adapter over the Ash InputMethod | typed text reaches the focused Ash text field and preedit is cancelled on focus change | NOT RUN |

The native Ash row is separate on purpose. It is the only row that can show
native Views text input working, and the Exo rows cannot stand in for it.

## Manual acceptance transcript

Perform these steps in order in a single session and paste the real output next
to each step. Do not mark a step passed without the captured line.

1. Record the tested commit: `git rev-parse HEAD`. Result: NOT RUN.
2. Confirm the packages are present: `dpkg-query -W fcitx5 fcitx5-modules
   fcitx5-frontend-gtk3 fcitx5-frontend-gtk4 fcitx5-frontend-qt5 fcitx5-frontend-qt6`.
   Result: NOT RUN.
3. Confirm the session variables: `tr '\0' '\n' < /proc/$FCITX5_PID/environ |
   grep -E '^(GTK_IM_MODULE|QT_IM_MODULE|XMODIFIERS|INPUT_METHOD)='`. Result:
   NOT RUN.
4. In a GTK Wayland text field with the Telex engine active, type the sequence
   that composes "Tiếng Việt". Expected: the preedit shows the in-progress
   syllables and the committed text is exactly `Tiếng Việt`. Result: NOT RUN.
5. Type a diacritic-bearing word, then press backspace before committing.
   Expected: backspace edits the preedit and never leaves a half-composed
   character in the document. Result: NOT RUN.
6. While a preedit is active, move focus to a second text field in another
   window. Expected: the preedit is cancelled on the first field and no part of
   it is inserted there; the second field starts a fresh composition. Record
   whether the implementation cancelled or committed, and that the choice was
   consistent. Result: NOT RUN.
7. Focus a password field and type a Vietnamese sequence. Expected: the
   surrounding text is not exposed to the input method and no preedit text is
   recorded in the client. Confirm through the Fcitx5 log that no surrounding
   text was sent while the password field was focused. Result: NOT RUN.
8. Lock the session while a preedit is active, then unlock. Expected: the
   preedit does not survive the lock and no stale text is delivered after
   unlock. Result: NOT RUN.
9. Stop Fcitx5 while a text field is focused. Expected: composition is disabled,
   the preedit is cleared, and typing falls back to direct key input without
   crashing the compositor. Result: NOT RUN.
10. Repeat steps 4 to 8 for the Qt Wayland row, the Xwayland row and the native
    Ash row. Result: NOT RUN.

## What remains unproven

- Whether the sources in this task compile or link in a complete build graph.
- Whether any automated test executes, and whether the named assertions pass.
- Whether Exo's text-input-v3 and input-method-v2 resources interoperate with a
  real Fcitx5 process.
- Whether a native Ash text field accepts composed text through the bridge.
- Whether Telex or VNI produces "Tiếng Việt" in any client.
- Whether the focus, lock and engine-disconnect policy holds on real hardware
  rather than in the policy object alone.
- Whether the package names above are correct for distributions other than the
  Debian and Ubuntu releases they were checked against.

## Recording a result

Attach the tested commit, the package list from step 2, the environment dump
from step 3, and the transcript for every row to the acceptance report. A row
without its captured output stays `NOT RUN`. A missing engine, a missing
frontend package or a compositor that fails to start is a failure of that row,
not a pass.