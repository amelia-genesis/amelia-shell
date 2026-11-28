// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "components/exo/wayland/zwp_text_input_manager_v3.h"

#include <text-input-unstable-v3-server-protocol.h>
#include <wayland-server-protocol-core.h>

#include "base/memory/raw_ptr.h"
#include "base/strings/utf_string_conversions.h"
#include "components/exo/text_input.h"
#include "components/exo/wayland/server_util.h"

extern "C" {
extern const struct wl_interface zwp_input_method_v2_interface;

const struct wl_interface zwp_input_method_manager_v2_interface = {
    "zwp_input_method_manager_v2", 1, 0, nullptr, 0, nullptr};
const struct wl_interface zwp_input_method_v2_interface = {
    "zwp_input_method_v2", 1, 0, nullptr, 0, nullptr};
const struct wl_interface zwp_virtual_keyboard_v1_interface = {
    "zwp_virtual_keyboard_v1", 1, 0, nullptr, 0, nullptr};
}

namespace exo::wayland {
namespace {

class WaylandTextInputV3Delegate : public TextInput::Delegate {
 public:
  explicit WaylandTextInputV3Delegate(wl_resource* resource)
      : resource_(resource) {}

  // TextInput::Delegate: forwarded to Linux clients as zwp_text_input_v3
  // events; the Ash input method drives them via exo::TextInput.
  void Activated() override {
    zwp_text_input_v3_send_enter(resource_, nullptr);
    flush();
  }
  void Deactivated() override {
    zwp_text_input_v3_send_leave(resource_, nullptr);
    flush();
  }
  void SetCompositionText(const ui::CompositionText& composition) override {
    std::string text = base::UTF16ToUTF8(composition.text);
    zwp_text_input_v3_send_preedit_string(
        resource_, text.c_str(),
        static_cast<int32_t>(composition.selection.start()),
        static_cast<int32_t>(composition.selection.end()));
    zwp_text_input_v3_send_done(resource_, GetNextSerial());
    flush();
  }
  void Commit(std::u16string_view text) override {
    std::string text_utf8 = base::UTF16ToUTF8(std::u16string(text));
    zwp_text_input_v3_send_commit_string(resource_, text_utf8.c_str());
    zwp_text_input_v3_send_done(resource_, GetNextSerial());
    flush();
  }
  void SetCursor(std::u16string_view, const gfx::Range&) override {}
  void DeleteSurroundingText(std::u16string_view, const gfx::Range&) override {}
  void SendKey(const ui::KeyEvent&) override {}
  void OnTextDirectionChanged(base::i18n::TextDirection) override {}
  void SetCompositionFromExistingText(std::u16string_view, const gfx::Range&,
                                      const gfx::Range&,
                                      const std::vector<ui::ImeTextSpan>&)
      override {}
  void ClearGrammarFragments(std::u16string_view, const gfx::Range&) override {}
  void AddGrammarFragment(std::u16string_view, const ui::GrammarFragment&)
      override {}
  void SetAutocorrectRange(std::u16string_view, const gfx::Range&) override {}
  bool HasImageInsertSupport() override { return false; }
  void InsertImage(const GURL&) override {}
  bool ConfirmComposition(bool) override { return false; }
  bool SupportsConfirmPreedit() override { return false; }
  void OnVirtualKeyboardVisibilityChanged(bool) override {}
  void OnVirtualKeyboardOccludedBoundsChanged(const gfx::Rect&) override {}
  bool SupportsFinalizeVirtualKeyboardChanges() override { return false; }

 private:
  void flush() { wl_client_flush(wl_resource_get_client(resource_)); }
  uint32_t GetNextSerial() { return serial_++; }

  raw_ptr<wl_resource, DanglingUntriaged> resource_;
  uint32_t serial_ = 0;
};

void text_input_v3_destroy(wl_client* client, wl_resource* resource) {
  wl_resource_destroy(resource);
}
void text_input_v3_enable(wl_client* client, wl_resource* resource) {}
void text_input_v3_disable(wl_client* client, wl_resource* resource) {}
void text_input_v3_set_surrounding_text(wl_client* client, wl_resource* resource,
                                        const char* text, int32_t cursor,
                                        int32_t anchor) {}
void text_input_v3_set_text_change_cause(wl_client* client, wl_resource* resource,
                                         uint32_t cause) {}
void text_input_v3_set_content_type(wl_client* client, wl_resource* resource,
                                    uint32_t hint, uint32_t purpose) {}
void text_input_v3_set_cursor_rectangle(wl_client* client, wl_resource* resource,
                                        int32_t x, int32_t y, int32_t width,
                                        int32_t height) {}
void text_input_v3_commit(wl_client* client, wl_resource* resource) {}

const struct zwp_text_input_v3_interface text_input_v3_impl = {
    text_input_v3_destroy,
    text_input_v3_enable,
    text_input_v3_disable,
    text_input_v3_set_surrounding_text,
    text_input_v3_set_text_change_cause,
    text_input_v3_set_content_type,
    text_input_v3_set_cursor_rectangle,
    text_input_v3_commit,
};

void text_input_v3_manager_destroy(wl_client* client, wl_resource* resource) {
  wl_resource_destroy(resource);
}

void text_input_v3_manager_get_text_input(wl_client* client,
                                          wl_resource* resource,
                                          uint32_t id,
                                          wl_resource* seat) {
  wl_resource* text_input =
      wl_resource_create(client, &zwp_text_input_v3_interface, 1, id);
  SetImplementation(
      text_input, &text_input_v3_impl,
      std::make_unique<TextInput>(std::make_unique<WaylandTextInputV3Delegate>(
          text_input)));
}

const struct zwp_text_input_manager_v3_interface text_input_manager_v3_impl = {
    text_input_v3_manager_destroy,
    text_input_v3_manager_get_text_input,
};

}  // namespace

void bind_text_input_manager_v3(wl_client* client,
                                void* data,
                                uint32_t version,
                                uint32_t id) {
  wl_resource* resource = wl_resource_create(
      client, &zwp_text_input_manager_v3_interface, 1, id);
  wl_resource_set_implementation(resource, &text_input_manager_v3_impl, data,
                                 nullptr);
}

// ---------------------------------------------------------------------------
// zwp_input_method_manager_v2 / zwp_input_method_v2
namespace {

struct ZwpInputMethodV2Ops {
  void (*activate)(wl_client*, wl_resource*);
  void (*deactivate)(wl_client*, wl_resource*);
  void (*commit_string)(wl_client*, wl_resource*, const char* text);
  void (*set_composition)(wl_client*, wl_resource*, const char* preedit,
                          int32_t cursor);
  void (*destroy)(wl_client*, wl_resource*);
};

class WaylandInputMethodV2 {
 public:
  explicit WaylandInputMethodV2(wl_resource* resource) : resource_(resource) {}

  void Activate() { activated_ = true; }
  void Deactivate() { activated_ = false; }

 private:
  raw_ptr<wl_resource, DanglingUntriaged> resource_;
  bool activated_ = false;
};

void im2_activate(wl_client*, wl_resource* resource) {
  GetUserDataAs<WaylandInputMethodV2>(resource)->Activate();
}
void im2_deactivate(wl_client*, wl_resource* resource) {
  GetUserDataAs<WaylandInputMethodV2>(resource)->Deactivate();
}
void im2_commit_string(wl_client*, wl_resource*, const char*) {}
void im2_set_composition(wl_client*, wl_resource*, const char*, int32_t) {}
void im2_destroy(wl_client*, wl_resource* resource) {
  wl_resource_destroy(resource);
}

const struct ZwpInputMethodV2Ops input_method_v2_impl = {
    im2_activate, im2_deactivate, im2_commit_string, im2_set_composition,
    im2_destroy};

void im2_manager_get_input_method(wl_client* client,
                                  wl_resource* resource,
                                  uint32_t id,
                                  wl_resource*) {
  wl_resource* method = wl_resource_create(
      client, &::zwp_input_method_v2_interface, 1, id);
  SetImplementation(method, &input_method_v2_impl,
                    std::make_unique<WaylandInputMethodV2>(method));
}
void im2_manager_destroy(wl_client*, wl_resource* resource) {
  wl_resource_destroy(resource);
}

struct ZwpInputMethodManagerV2Ops {
  void (*get_input_method)(wl_client*, wl_resource*, uint32_t id,
                           wl_resource* text_input);
  void (*destroy)(wl_client*, wl_resource*);
};

const struct ZwpInputMethodManagerV2Ops
    input_method_manager_v2_impl = {im2_manager_get_input_method,
                                    im2_manager_destroy};

}  // namespace

void bind_input_method_manager_v2(wl_client* client, void* data,
                                  uint32_t version, uint32_t id) {
  wl_resource* resource = wl_resource_create(
      client, &::zwp_input_method_manager_v2_interface, 1, id);
  wl_resource_set_implementation(resource, &input_method_manager_v2_impl,
                                 data, nullptr);
}

// ---------------------------------------------------------------------------
// zwp_virtual_keyboard_v1
struct ZwpVirtualKeyboardV1Ops {
  void (*keysym)(wl_client*, wl_resource*, int32_t keysym, uint32_t pressed,
                 uint32_t time);
  void (*modifier)(wl_client*, wl_resource*, uint32_t serial, uint32_t mods,
                   uint32_t latched, uint32_t locked, uint32_t base);
  void (*done)(wl_client*, wl_resource*);
  void (*destroy)(wl_client*, wl_resource*);
};

namespace {

void vk_keysym(wl_client* client, wl_resource* resource, int32_t keysym,
               uint32_t pressed, uint32_t time) {
  wl_resource_post_event(resource, /*event=*/0, keysym, pressed, time);
  wl_client_flush(client);
}
void vk_modifier(wl_client* client, wl_resource* resource, uint32_t serial,
                 uint32_t mods, uint32_t latched, uint32_t locked,
                 uint32_t base) {
  wl_resource_post_event(resource, /*event=*/1, serial, mods, latched, locked,
                         base);
  wl_client_flush(client);
}
void vk_done(wl_client* client, wl_resource* resource) {
  wl_resource_post_event(resource, /*event=*/2);
  wl_client_flush(client);
}
void vk_destroy(wl_client*, wl_resource* resource) {
  wl_resource_destroy(resource);
}

const struct ZwpVirtualKeyboardV1Ops virtual_keyboard_v1_impl = {
    vk_keysym, vk_modifier, vk_done, vk_destroy};

}  // namespace

void bind_virtual_keyboard_v1(wl_client* client, void* data, uint32_t version,
                              uint32_t id) {
  wl_resource* resource = wl_resource_create(
      client, &::zwp_virtual_keyboard_v1_interface, 1, id);
  wl_resource_set_implementation(resource, &virtual_keyboard_v1_impl,
                                 data, nullptr);
}

}  // namespace exo::wayland
