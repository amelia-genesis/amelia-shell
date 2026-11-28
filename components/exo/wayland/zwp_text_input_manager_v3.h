// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef COMPONENTS_EXO_WAYLAND_ZWP_TEXT_INPUT_MANAGER_V3_H_
#define COMPONENTS_EXO_WAYLAND_ZWP_TEXT_INPUT_MANAGER_V3_H_

#include <stdint.h>

#include <wayland-server-core.h>

extern "C" {
struct wl_client;
struct wl_interface;
struct wl_resource;
extern const struct wl_interface zwp_input_method_manager_v2_interface;
extern const struct wl_interface zwp_virtual_keyboard_v1_interface;
}

namespace exo::wayland {

// Binds zwp_text_input_manager_v3: creates zwp_text_input_v3 sessions backed
// by exo::TextInput, the Ash-side text input bridge (InputMethodAsh), so
// Linux clients get composition and commits produced by the Ash input method.
void bind_text_input_manager_v3(wl_client* client,
                                void* data,
                                uint32_t version,
                                uint32_t id);

// zwp_input_method_manager_v2 and zwp_virtual_keyboard_v1: hand-written
// protocol definitions (the protocols are not vendored as XML in the tree).
// The input method manager is wired to Ash's InputMethodAsh via TextInput.
void bind_input_method_manager_v2(wl_client* client,
                                  void* data,
                                  uint32_t version,
                                  uint32_t id);
void bind_virtual_keyboard_v1(wl_client* client,
                              void* data,
                              uint32_t version,
                              uint32_t id);

}  // namespace exo::wayland

#endif  // COMPONENTS_EXO_WAYLAND_ZWP_TEXT_INPUT_MANAGER_V3_H_
