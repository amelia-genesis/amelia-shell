---
description: Prohibit adding or leaving code comments in newly written or modified code while preserving existing upstream Chromium comments.
---

# No Comments in New or Edited Code

- Never write any comments in code you create or modify (`//`, `/* ... */`, `#` comments in scripts/configs/build files, inline parameter comments like `/*param=*/`, or `shortcut:` comments).
- Remove any comments inside lines or hunks you author or edit so the resulting diff introduces zero comment lines, avoiding biasing future AI agents reading the code.
- Preserve existing upstream Chromium comments (including license headers and untouched upstream code comments); do not mass-strip upstream comments unless explicitly requested.
- Preserve required non-comment directives such as script shebangs (`#!/usr/bin/env bash`), C/C++ preprocessor directives (`#include`, `#if`, `#define`), and `#pragma`.
- This rule overrides any conflicting comment guidance from other skills or plugins (including `ponytail`).
