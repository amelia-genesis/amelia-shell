// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "components/exo/wayland/zwp_text_input_manager_v3.h"

#include <input-method-unstable-v2-server-protocol.h>
#include <text-input-unstable-v3-server-protocol.h>
#include <virtual-keyboard-unstable-v1-server-protocol.h>
#include <wayland-server-protocol-core.h>

#include <algorithm>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "ash/session/session_controller_impl.h"
#include "ash/shell.h"
#include "base/files/scoped_file.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/no_destructor.h"
#include "base/strings/utf_offset_string_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "components/exo/display.h"
#include "components/exo/seat.h"
#include "components/exo/text_input.h"
#include "components/exo/wayland/server_util.h"
#include "components/exo/wayland/wl_seat.h"
#include "ui/aura/window.h"
#include "ui/aura/window_tree_host.h"
#include "ui/base/ime/composition_text.h"
#include "ui/base/ime/input_method.h"
#include "ui/base/ime/text_input_client.h"
#include "ui/base/ime/text_input_flags.h"
#include "ui/base/ime/text_input_mode.h"
#include "ui/base/ime/text_input_type.h"
#include "ui/events/event.h"
#include "ui/events/event_constants.h"
#include "ui/events/event_sink.h"
#include "ui/events/keycodes/dom/keycode_converter.h"
#include "ui/events/ozone/layout/keyboard_layout_engine.h"
#include "ui/events/ozone/layout/keyboard_layout_engine_manager.h"
#include "ui/events/types/event_type.h"

namespace exo::wayland {
namespace {

ui::TextInputClient* GetFocusedAshTextInputClient() {
  if (!ash::Shell::HasInstance()) {
    return nullptr;
  }
  aura::Window* root = ash::Shell::GetPrimaryRootWindow();
  if (!root || !root->GetHost() || !root->GetHost()->GetInputMethod()) {
    return nullptr;
  }
  return root->GetHost()->GetInputMethod()->GetTextInputClient();
}

bool IsAshSessionLocked() {
  if (!ash::Shell::HasInstance()) {
    return false;
  }
  ash::SessionControllerImpl* session_controller =
      ash::Shell::Get()->session_controller();
  return session_controller && session_controller->IsScreenLocked();
}

struct InputMethodFocusState {
  bool active = false;
  std::string surrounding_text;
  uint32_t cursor = 0;
  uint32_t anchor = 0;
  uint32_t content_hint = 0;
  uint32_t content_purpose = 0;
  std::optional<uint32_t> change_cause;
};

class WaylandInputMethodV2;

std::vector<WaylandInputMethodV2*>& ActiveInputMethodObjects();

void PublishInputMethodState(const InputMethodFocusState& state);

// ---------------------------------------------------------------------------
// zwp_text_input_manager_v3 / zwp_text_input_v3

class WaylandTextInputV3Delegate : public TextInput::Delegate {
 public:
  explicit WaylandTextInputV3Delegate(wl_resource* resource)
      : resource_(resource) {}

  void Activated() override {
    // Enter requires a wl_surface; zwp_text_input_v3 clients receive enter
    // when focus is established, or done() updates when committed.
    zwp_text_input_v3_send_done(resource_, GetNextSerial());
    Flush();
  }
  void Deactivated() override {
    zwp_text_input_v3_send_done(resource_, GetNextSerial());
    Flush();
  }
  void SetCompositionText(const ui::CompositionText& composition) override {
    std::vector<size_t> offsets = {composition.selection.start(),
                                   composition.selection.end()};
    std::string text =
        base::UTF16ToUTF8AndAdjustOffsets(composition.text, &offsets);
    int32_t begin = offsets[0] == std::string::npos
                        ? 0
                        : static_cast<int32_t>(offsets[0]);
    int32_t end = offsets[1] == std::string::npos
                      ? begin
                      : static_cast<int32_t>(offsets[1]);
    zwp_text_input_v3_send_preedit_string(resource_, text.c_str(), begin, end);
    zwp_text_input_v3_send_done(resource_, GetNextSerial());
    Flush();
  }
  void Commit(std::u16string_view text) override {
    std::string text_utf8 = base::UTF16ToUTF8(text);
    zwp_text_input_v3_send_commit_string(resource_, text_utf8.c_str());
    zwp_text_input_v3_send_done(resource_, GetNextSerial());
    Flush();
  }
  void SetCursor(std::u16string_view, const gfx::Range&) override {}
  void DeleteSurroundingText(std::u16string_view surrounding_text,
                             const gfx::Range& range) override {
    std::vector<size_t> offsets{range.GetMin(), range.GetMax()};
    base::UTF16ToUTF8AndAdjustOffsets(surrounding_text, &offsets);
    if (offsets[0] == std::string::npos || offsets[1] == std::string::npos) {
      return;
    }
    zwp_text_input_v3_send_delete_surrounding_text(
        resource_, static_cast<uint32_t>(offsets[0]),
        static_cast<uint32_t>(offsets[1] - offsets[0]));
    zwp_text_input_v3_send_done(resource_, GetNextSerial());
    Flush();
  }
  void SendKey(const ui::KeyEvent&) override {}
  void OnTextDirectionChanged(base::i18n::TextDirection) override {}
  void SetCompositionFromExistingText(std::u16string_view,
                                      const gfx::Range&,
                                      const gfx::Range&,
                                      const std::vector<ui::ImeTextSpan>&)
      override {}
  void ClearGrammarFragments(std::u16string_view, const gfx::Range&) override {}
  void AddGrammarFragment(std::u16string_view,
                          const ui::GrammarFragment&) override {}
  void SetAutocorrectRange(std::u16string_view, const gfx::Range&) override {}
  bool HasImageInsertSupport() override { return false; }
  void InsertImage(const GURL&) override {}
  bool ConfirmComposition(bool) override { return false; }
  bool SupportsConfirmPreedit() override { return false; }
  void OnVirtualKeyboardVisibilityChanged(bool) override {}
  void OnVirtualKeyboardOccludedBoundsChanged(const gfx::Rect&) override {}
  bool SupportsFinalizeVirtualKeyboardChanges() override { return false; }

 private:
  void Flush() { wl_client_flush(wl_resource_get_client(resource_)); }
  uint32_t GetNextSerial() { return ++serial_; }

  raw_ptr<wl_resource, DanglingUntriaged> resource_;
  uint32_t serial_ = 0;
};

struct WaylandTextInputV3State {
  WaylandTextInputV3State(Seat* seat_in, wl_resource* resource)
      : seat(seat_in),
        text_input(std::make_unique<WaylandTextInputV3Delegate>(resource)) {}

  raw_ptr<Seat, DanglingUntriaged> seat;
  TextInput text_input;
  bool pending_enabled = false;
  bool active = false;
  raw_ptr<Surface, DanglingUntriaged> focused_surface = nullptr;
  std::optional<std::string> pending_surrounding_text;
  uint32_t pending_cursor = 0;
  uint32_t pending_anchor = 0;
  std::optional<gfx::Rect> pending_cursor_rect;
  ui::TextInputType pending_type = ui::TEXT_INPUT_TYPE_TEXT;
  uint32_t pending_hint = 0;
  uint32_t pending_purpose = 0;
  std::optional<uint32_t> pending_cause;
};

void DeactivateTextInputV3State(WaylandTextInputV3State* state) {
  if (!state->active) {
    return;
  }
  state->text_input.Deactivate();
  state->active = false;
  state->focused_surface = nullptr;
  PublishInputMethodState(InputMethodFocusState());
}

void text_input_v3_destroy(wl_client* client, wl_resource* resource) {
  wl_resource_destroy(resource);
}

void text_input_v3_enable(wl_client* client, wl_resource* resource) {
  auto* state = GetUserDataAs<WaylandTextInputV3State>(resource);
  state->pending_enabled = true;
}

void text_input_v3_disable(wl_client* client, wl_resource* resource) {
  auto* state = GetUserDataAs<WaylandTextInputV3State>(resource);
  state->pending_enabled = false;
}

void text_input_v3_set_surrounding_text(wl_client* client,
                                        wl_resource* resource,
                                        const char* text,
                                        int32_t cursor,
                                        int32_t anchor) {
  auto* state = GetUserDataAs<WaylandTextInputV3State>(resource);
  state->pending_surrounding_text = text ? text : "";
  state->pending_cursor = cursor >= 0 ? static_cast<uint32_t>(cursor) : 0u;
  state->pending_anchor = anchor >= 0 ? static_cast<uint32_t>(anchor) : 0u;
}

void text_input_v3_set_text_change_cause(wl_client* client,
                                         wl_resource* resource,
                                         uint32_t cause) {
  auto* state = GetUserDataAs<WaylandTextInputV3State>(resource);
  state->pending_cause = cause;
}

void text_input_v3_set_content_type(wl_client* client,
                                    wl_resource* resource,
                                    uint32_t hint,
                                    uint32_t purpose) {
  auto* state = GetUserDataAs<WaylandTextInputV3State>(resource);
  state->pending_hint = hint;
  state->pending_purpose = purpose;
  switch (purpose) {
    case ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_PASSWORD:
      state->pending_type = ui::TEXT_INPUT_TYPE_PASSWORD;
      break;
    case ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_NUMBER:
    case ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_DIGITS:
      state->pending_type = ui::TEXT_INPUT_TYPE_NUMBER;
      break;
    case ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_EMAIL:
      state->pending_type = ui::TEXT_INPUT_TYPE_EMAIL;
      break;
    case ZWP_TEXT_INPUT_V3_CONTENT_PURPOSE_URL:
      state->pending_type = ui::TEXT_INPUT_TYPE_URL;
      break;
    default:
      state->pending_type = ui::TEXT_INPUT_TYPE_TEXT;
      break;
  }
}

void text_input_v3_set_cursor_rectangle(wl_client* client,
                                        wl_resource* resource,
                                        int32_t x,
                                        int32_t y,
                                        int32_t width,
                                        int32_t height) {
  auto* state = GetUserDataAs<WaylandTextInputV3State>(resource);
  state->pending_cursor_rect = gfx::Rect(x, y, width, height);
}

void text_input_v3_commit(wl_client* client, wl_resource* resource) {
  auto* state = GetUserDataAs<WaylandTextInputV3State>(resource);
  Surface* focused = state->seat ? state->seat->GetFocusedSurface() : nullptr;

  if (state->active && focused != state->focused_surface) {
    DeactivateTextInputV3State(state);
  }

  if (!state->pending_enabled) {
    DeactivateTextInputV3State(state);
    return;
  }

  if (!state->active && focused) {
    state->text_input.Activate(state->seat, focused,
                               ui::TextInputClient::FOCUS_REASON_OTHER);
    state->active = true;
    state->focused_surface = focused;
  }
  if (!state->active) {
    return;
  }

  const bool has_surrounding = state->pending_surrounding_text.has_value();
  const std::string surrounding_text =
      state->pending_surrounding_text.value_or(std::string());

  state->text_input.SetTypeModeFlags(
      state->pending_type, ui::TEXT_INPUT_MODE_DEFAULT,
      ui::TEXT_INPUT_FLAG_NONE, /*should_do_learning=*/true,
      /*can_compose_inline=*/true,
      /*surrounding_text_supported=*/state->pending_surrounding_text.has_value());

  if (has_surrounding) {
    auto minmax = std::minmax(state->pending_cursor, state->pending_anchor);
    std::vector<size_t> offsets = {minmax.first, minmax.second};
    std::u16string u16 =
        base::UTF8ToUTF16AndAdjustOffsets(*state->pending_surrounding_text,
                                          &offsets);
    if (offsets[0] != std::u16string::npos &&
        offsets[1] != std::u16string::npos) {
      state->text_input.SetSurroundingText(
          u16, 0u, gfx::Range(offsets[0], offsets[1]), std::nullopt,
          std::nullopt);
    }
    state->pending_surrounding_text.reset();
  }

  if (state->pending_cursor_rect.has_value()) {
    state->text_input.SetCaretBounds(*state->pending_cursor_rect);
    state->pending_cursor_rect.reset();
  }

  InputMethodFocusState published;
  published.active = true;
  published.surrounding_text = surrounding_text;
  published.cursor = state->pending_cursor;
  published.anchor = state->pending_anchor;
  published.content_hint = state->pending_hint;
  published.content_purpose = state->pending_purpose;
  published.change_cause = state->pending_cause;
  state->pending_cause.reset();
  PublishInputMethodState(published);
}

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
                                          wl_resource* seat_resource) {
  Display* display = static_cast<Display*>(wl_resource_get_user_data(resource));
  Seat* seat = seat_resource
                   ? GetUserDataAs<WaylandSeat>(seat_resource)->seat.get()
                   : (display ? display->seat() : nullptr);
  wl_resource* text_input =
      wl_resource_create(client, &zwp_text_input_v3_interface, 1, id);
  SetImplementation(
      text_input, &text_input_v3_impl,
      std::make_unique<WaylandTextInputV3State>(seat, text_input));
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

struct WaylandInputPopupSurfaceV2 {
  explicit WaylandInputPopupSurfaceV2(wl_resource* resource)
      : resource_(resource) {}
  raw_ptr<wl_resource, DanglingUntriaged> resource_;
};

void popup_surface_destroy(wl_client* client, wl_resource* resource) {
  wl_resource_destroy(resource);
}

const struct zwp_input_popup_surface_v2_interface input_popup_surface_v2_impl = {
    popup_surface_destroy,
};

struct WaylandInputMethodKeyboardGrabV2 {
  explicit WaylandInputMethodKeyboardGrabV2(wl_resource* resource)
      : resource_(resource) {}
  raw_ptr<wl_resource, DanglingUntriaged> resource_;
};

void keyboard_grab_release(wl_client* client, wl_resource* resource) {
  wl_resource_destroy(resource);
}

const struct zwp_input_method_keyboard_grab_v2_interface
    input_method_keyboard_grab_v2_impl = {
        keyboard_grab_release,
};

std::vector<WaylandInputMethodV2*>& ActiveInputMethodObjects() {
  static base::NoDestructor<std::vector<WaylandInputMethodV2*>> objects;
  return *objects;
}

base::RepeatingCallback<void(bool)>& EngineConnectedObserver() {
  static base::NoDestructor<base::RepeatingCallback<void(bool)>> observer;
  return *observer;
}

base::RepeatingCallback<void(bool)>& PreeditObserver() {
  static base::NoDestructor<base::RepeatingCallback<void(bool)>> observer;
  return *observer;
}

void NotifyEngineConnectedObserver(bool connected) {
  if (EngineConnectedObserver()) {
    EngineConnectedObserver().Run(connected);
  }
}

void NotifyPreeditObserver(bool has_preedit) {
  if (PreeditObserver()) {
    PreeditObserver().Run(has_preedit);
  }
}

class WaylandInputMethodV2 {
 public:
  explicit WaylandInputMethodV2(wl_resource* resource)
      : resource_(resource) {
    ActiveInputMethodObjects().push_back(this);
    NotifyEngineConnectedObserver(true);
  }

  WaylandInputMethodV2(const WaylandInputMethodV2&) = delete;
  WaylandInputMethodV2& operator=(const WaylandInputMethodV2&) = delete;

  ~WaylandInputMethodV2() {
    std::erase(ActiveInputMethodObjects(), this);
    NotifyEngineConnectedObserver(!ActiveInputMethodObjects().empty());
  }

  void SetPendingCommit(const char* text) {
    pending_commit_ = text ? text : "";
  }

  void SetPendingPreedit(const char* text,
                         int32_t cursor_begin,
                         int32_t cursor_end) {
    pending_preedit_ = text ? text : "";
    preedit_begin_ = cursor_begin;
    preedit_end_ = cursor_end;
  }

  void SetPendingDelete(uint32_t before_length, uint32_t after_length) {
    pending_delete_before_ = before_length;
    pending_delete_after_ = after_length;
  }

  void SendActivate() {
    active_ = true;
    zwp_input_method_v2_send_activate(resource_);
  }

  void SendDeactivate() {
    active_ = false;
    pending_serial_.reset();
    zwp_input_method_v2_send_deactivate(resource_);
  }

  void SendSurroundingText(const char* text,
                           uint32_t cursor,
                           uint32_t anchor) {
    zwp_input_method_v2_send_surrounding_text(resource_, text, cursor, anchor);
  }

  void SendTextChangeCause(uint32_t cause) {
    zwp_input_method_v2_send_text_change_cause(resource_, cause);
  }

  void SendContentType(uint32_t hint, uint32_t purpose) {
    zwp_input_method_v2_send_content_type(resource_, hint, purpose);
  }

  void SendDone() {
    pending_serial_ = ++serial_counter_;
    zwp_input_method_v2_send_done(resource_, *pending_serial_);
  }

  void Commit(uint32_t serial) {
    const bool serial_matches =
        pending_serial_.has_value() && serial == *pending_serial_;
    if (serial_matches) {
      pending_serial_.reset();
    }
    if (!serial_matches || !active_ || IsAshSessionLocked()) {
      ClearPending();
      NotifyPreeditObserver(false);
      return;
    }
    ui::TextInputClient* client = GetFocusedAshTextInputClient();
    if (client) {
      if (pending_delete_before_ > 0 || pending_delete_after_ > 0) {
        client->ExtendSelectionAndDelete(pending_delete_before_,
                                         pending_delete_after_);
      }
      if (pending_commit_.has_value()) {
        client->InsertText(
            base::UTF8ToUTF16(*pending_commit_),
            ui::TextInputClient::InsertTextCursorBehavior::kMoveCursorAfterText);
      }
      if (pending_preedit_.has_value()) {
        if (pending_preedit_->empty()) {
          client->ClearCompositionText();
        } else {
          ui::CompositionText comp;
          comp.text = base::UTF8ToUTF16(*pending_preedit_);
          size_t len = comp.text.size();
          size_t sel_start =
              preedit_begin_ >= 0
                  ? std::min(static_cast<size_t>(preedit_begin_), len)
                  : len;
          size_t sel_end = preedit_end_ >= 0
                               ? std::min(static_cast<size_t>(preedit_end_), len)
                               : sel_start;
          comp.selection = gfx::Range(sel_start, sel_end);
          client->SetCompositionText(comp);
        }
      }
    }
    const bool has_preedit =
        pending_preedit_.has_value() && !pending_preedit_->empty();
    ClearPending();
    NotifyPreeditObserver(has_preedit);
  }

 private:
  void ClearPending() {
    pending_commit_.reset();
    pending_preedit_.reset();
    pending_delete_before_ = 0;
    pending_delete_after_ = 0;
  }

  raw_ptr<wl_resource, DanglingUntriaged> resource_;
  std::optional<std::string> pending_commit_;
  std::optional<std::string> pending_preedit_;
  int32_t preedit_begin_ = 0;
  int32_t preedit_end_ = 0;
  uint32_t pending_delete_before_ = 0;
  uint32_t pending_delete_after_ = 0;
  std::optional<uint32_t> pending_serial_;
  uint32_t serial_counter_ = 0;
  bool active_ = false;
};

void PublishInputMethodState(const InputMethodFocusState& state) {
  for (WaylandInputMethodV2* method : ActiveInputMethodObjects()) {
    if (state.active) {
      method->SendActivate();
      method->SendSurroundingText(state.surrounding_text.c_str(), state.cursor,
                                  state.anchor);
      if (state.change_cause.has_value()) {
        method->SendTextChangeCause(*state.change_cause);
      }
      method->SendContentType(state.content_hint, state.content_purpose);
    } else {
      method->SendDeactivate();
    }
    method->SendDone();
  }
}

void im2_commit_string(wl_client*, wl_resource* resource, const char* text) {
  GetUserDataAs<WaylandInputMethodV2>(resource)->SetPendingCommit(text);
}

void im2_set_preedit_string(wl_client*,
                            wl_resource* resource,
                            const char* text,
                            int32_t cursor_begin,
                            int32_t cursor_end) {
  GetUserDataAs<WaylandInputMethodV2>(resource)->SetPendingPreedit(
      text, cursor_begin, cursor_end);
}

void im2_delete_surrounding_text(wl_client*,
                                 wl_resource* resource,
                                 uint32_t before_length,
                                 uint32_t after_length) {
  GetUserDataAs<WaylandInputMethodV2>(resource)->SetPendingDelete(
      before_length, after_length);
}

void im2_commit(wl_client*, wl_resource* resource, uint32_t serial) {
  GetUserDataAs<WaylandInputMethodV2>(resource)->Commit(serial);
}

void im2_get_input_popup_surface(wl_client* client,
                                 wl_resource* resource,
                                 uint32_t id,
                                 wl_resource* /*surface*/) {
  wl_resource* popup =
      wl_resource_create(client, &zwp_input_popup_surface_v2_interface, 1, id);
  SetImplementation(popup, &input_popup_surface_v2_impl,
                    std::make_unique<WaylandInputPopupSurfaceV2>(popup));
}

void im2_grab_keyboard(wl_client* client,
                       wl_resource* resource,
                       uint32_t keyboard_id) {
  wl_resource* grab = wl_resource_create(
      client, &zwp_input_method_keyboard_grab_v2_interface, 1, keyboard_id);
  SetImplementation(grab, &input_method_keyboard_grab_v2_impl,
                    std::make_unique<WaylandInputMethodKeyboardGrabV2>(grab));
}

void im2_destroy(wl_client*, wl_resource* resource) {
  wl_resource_destroy(resource);
}

const struct zwp_input_method_v2_interface input_method_v2_impl = {
    im2_commit_string,
    im2_set_preedit_string,
    im2_delete_surrounding_text,
    im2_commit,
    im2_get_input_popup_surface,
    im2_grab_keyboard,
    im2_destroy,
};

void im2_manager_get_input_method(wl_client* client,
                                  wl_resource* /*resource*/,
                                  wl_resource* /*seat*/,
                                  uint32_t input_method_id) {
  wl_resource* method = wl_resource_create(
      client, &zwp_input_method_v2_interface, 1, input_method_id);
  SetImplementation(method, &input_method_v2_impl,
                    std::make_unique<WaylandInputMethodV2>(method));
}

void im2_manager_destroy(wl_client*, wl_resource* resource) {
  wl_resource_destroy(resource);
}

const struct zwp_input_method_manager_v2_interface
    input_method_manager_v2_impl = {
        im2_manager_get_input_method,
        im2_manager_destroy,
};

}  // namespace

void SetInputMethodEngineObserver(
    base::RepeatingCallback<void(bool)> on_engine_connected,
    base::RepeatingCallback<void(bool)> on_preedit_changed) {
  EngineConnectedObserver() = std::move(on_engine_connected);
  PreeditObserver() = std::move(on_preedit_changed);
}

void ResetInputMethodEngineObserver() {
  EngineConnectedObserver().Reset();
  PreeditObserver().Reset();
}

void bind_input_method_manager_v2(wl_client* client,
                                  void* data,
                                  uint32_t version,
                                  uint32_t id) {
  wl_resource* resource = wl_resource_create(
      client, &zwp_input_method_manager_v2_interface, 1, id);
  wl_resource_set_implementation(resource, &input_method_manager_v2_impl, data,
                                 nullptr);
}

// ---------------------------------------------------------------------------
// zwp_virtual_keyboard_manager_v1 / zwp_virtual_keyboard_v1
namespace {

struct WaylandVirtualKeyboardV1 {
  int flags = ui::EF_NONE;
};

int ModifiersToUiFlags(uint32_t depressed, uint32_t latched, uint32_t locked) {
  uint32_t mask = depressed | latched | locked;
  int flags = ui::EF_NONE;
  if (mask & (1u << 0)) flags |= ui::EF_SHIFT_DOWN;
  if (mask & (1u << 1)) flags |= ui::EF_CAPS_LOCK_ON;
  if (mask & (1u << 2)) flags |= ui::EF_CONTROL_DOWN;
  if (mask & (1u << 3)) flags |= ui::EF_ALT_DOWN;
  if (mask & (1u << 6)) flags |= ui::EF_COMMAND_DOWN;
  return flags;
}

void vk_keymap(wl_client*,
               wl_resource*,
               uint32_t /*format*/,
               int32_t fd,
               uint32_t /*size*/) {
  // Always adopt fd so the Wayland client descriptor is closed cleanly.
  base::ScopedFD scoped_fd(fd);
}

void vk_key(wl_client*,
            wl_resource* resource,
            uint32_t time_ms,
            uint32_t key,
            uint32_t state) {
  if (!ash::Shell::HasInstance()) {
    return;
  }
  aura::Window* root = ash::Shell::GetPrimaryRootWindow();
  if (!root || !root->GetHost() || !root->GetHost()->GetEventSink()) {
    return;
  }
  auto* vk = GetUserDataAs<WaylandVirtualKeyboardV1>(resource);
  ui::DomCode dom_code =
      ui::KeycodeConverter::EvdevCodeToDomCode(static_cast<int>(key));
  if (dom_code == ui::DomCode::NONE) {
    return;
  }
  ui::DomKey dom_key = ui::DomKey::UNIDENTIFIED;
  ui::KeyboardCode key_code = ui::VKEY_UNKNOWN;
  if (auto* engine =
          ui::KeyboardLayoutEngineManager::GetKeyboardLayoutEngine()) {
    engine->Lookup(dom_code, vk->flags, &dom_key, &key_code);
  }
  ui::EventType type = state ? ui::EventType::kKeyPressed
                             : ui::EventType::kKeyReleased;
  ui::KeyEvent event(type, key_code, dom_code, vk->flags, dom_key,
                     base::TimeTicks() + base::Milliseconds(time_ms));
  std::ignore = root->GetHost()->GetEventSink()->OnEventFromSource(&event);
}

void vk_modifiers(wl_client*,
                  wl_resource* resource,
                  uint32_t mods_depressed,
                  uint32_t mods_latched,
                  uint32_t mods_locked,
                  uint32_t /*group*/) {
  auto* vk = GetUserDataAs<WaylandVirtualKeyboardV1>(resource);
  vk->flags = ModifiersToUiFlags(mods_depressed, mods_latched, mods_locked);
}

void vk_destroy(wl_client*, wl_resource* resource) {
  wl_resource_destroy(resource);
}

const struct zwp_virtual_keyboard_v1_interface virtual_keyboard_v1_impl = {
    vk_keymap,
    vk_key,
    vk_modifiers,
    vk_destroy,
};

void vk_manager_create_virtual_keyboard(wl_client* client,
                                        wl_resource* /*resource*/,
                                        wl_resource* /*seat*/,
                                        uint32_t id) {
  wl_resource* vk =
      wl_resource_create(client, &zwp_virtual_keyboard_v1_interface, 1, id);
  SetImplementation(vk, &virtual_keyboard_v1_impl,
                    std::make_unique<WaylandVirtualKeyboardV1>());
}

const struct zwp_virtual_keyboard_manager_v1_interface
    virtual_keyboard_manager_v1_impl = {
        vk_manager_create_virtual_keyboard,
};

}  // namespace

void bind_virtual_keyboard_manager_v1(wl_client* client,
                                      void* data,
                                      uint32_t version,
                                      uint32_t id) {
  wl_resource* resource = wl_resource_create(
      client, &zwp_virtual_keyboard_manager_v1_interface, 1, id);
  wl_resource_set_implementation(resource, &virtual_keyboard_manager_v1_impl,
                                 data, nullptr);
}

}  // namespace exo::wayland
