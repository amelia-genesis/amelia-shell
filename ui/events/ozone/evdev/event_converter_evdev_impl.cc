// Copyright 2014 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ui/events/ozone/evdev/event_converter_evdev_impl.h"

#include <errno.h>
#include <linux/input.h>
#include <stddef.h>

#include <algorithm>
#include <array>
#include <cmath>

#include "base/containers/span.h"
#include "base/logging.h"
#include "base/trace_event/trace_event.h"
#include "ui/events/devices/stylus_state.h"
#include "ui/events/event.h"
#include "ui/events/event_utils.h"
#include "ui/events/keycodes/dom/keycode_converter.h"
#include "ui/events/ozone/evdev/device_event_dispatcher_evdev.h"
#include "ui/events/ozone/evdev/event_device_util.h"
#include "ui/events/ozone/evdev/numberpad_metrics.h"
#include "ui/events/ozone/features.h"

#if BUILDFLAG(IS_CHROMEOS)
#include "ui/events/ozone/evdev/numberpad_metrics.h"
#endif

namespace ui {

namespace {

// Values for EV_KEY.
const int kKeyReleaseValue = 0;
const int kKeyRepeatValue = 2;

// Values for the EV_SW code.
const int kSwitchStylusInserted = SW_PEN_INSERTED;

// Telephony Device Page (0x0B) Phone Mute (0x2F) is defined in
// https://usb.org/sites/default/files/hut1_5.pdf.
const int kTelephonyDevicePhoneMute = 0x0b002f;

constexpr unsigned int kModifierEvdevCodes[] = {
    KEY_LEFTALT,  KEY_RIGHTALT,  KEY_LEFTMETA,  KEY_RIGHTMETA,
    KEY_LEFTCTRL, KEY_RIGHTCTRL, KEY_LEFTSHIFT, KEY_RIGHTSHIFT};

}  // namespace

EventConverterEvdevImpl::EventConverterEvdevImpl(
    base::ScopedFD fd,
    base::FilePath path,
    int id,
    const EventDeviceInfo& devinfo,
    CursorDelegateEvdev* cursor,
    DeviceEventDispatcherEvdev* dispatcher)
    : EventConverterEvdev(fd.get(),
                          path,
                          id,
                          devinfo.device_type(),
                          devinfo.name(),
                          devinfo.phys(),
                          devinfo.vendor_id(),
                          devinfo.product_id(),
                          devinfo.version()),
      input_device_fd_(std::move(fd)),
      keyboard_type_(devinfo.GetKeyboardType()),
      has_touchpad_(devinfo.HasTouchpad()),
      has_numberpad_(devinfo.HasNumberpad()),
      has_stylus_switch_(devinfo.HasStylusSwitch()),
      has_assistant_key_(devinfo.HasKeyEvent(KEY_ASSISTANT)),
      has_function_key_(devinfo.HasKeyEvent(KEY_FN)),
      has_caps_lock_led_(devinfo.HasLedEvent(LED_CAPSL)),
      controller_(FROM_HERE),
      cursor_(cursor),
      dispatcher_(dispatcher) {
#if BUILDFLAG(IS_CHROMEOS)
  if (has_numberpad_)
    NumberpadMetricsRecorder::GetInstance()->AddDevice(input_device_);

  microphone_mute_key_metrics_ = std::make_unique<MicrophoneMuteKeyMetrics>(
      input_device_, devinfo.HasKeyboard());
#endif
  const auto key_bits = devinfo.GetKeyBits();
  key_bits_.resize(EVDEV_BITS_TO_INT64(KEY_CNT));
  for (int i = 0; i < KEY_CNT; i++) {
    if (EvdevBitIsSet(key_bits, i)) {
      EvdevSetUint64Bit(key_bits_, i);
    }
  }
#ifdef REL_WHEEL_HI_RES
  has_rel_wheel_hi_res_ = devinfo.HasRelEvent(REL_WHEEL_HI_RES);
#endif
#ifdef REL_HWHEEL_HI_RES
  has_rel_hwheel_hi_res_ = devinfo.HasRelEvent(REL_HWHEEL_HI_RES);
#endif
  if (has_touchpad_) {
    touchpad_mt_ = devinfo.HasAbsEvent(ABS_MT_POSITION_X) &&
                   devinfo.HasAbsEvent(ABS_MT_POSITION_Y);
    input_absinfo abs_x = devinfo.GetAbsInfoByCode(
        touchpad_mt_ ? ABS_MT_POSITION_X : ABS_X);
    input_absinfo abs_y = devinfo.GetAbsInfoByCode(
        touchpad_mt_ ? ABS_MT_POSITION_Y : ABS_Y);
    if (abs_x.resolution > 0) {
      touchpad_scale_x_ = 16.0f / static_cast<float>(abs_x.resolution);
    } else if (abs_x.maximum > abs_x.minimum) {
      touchpad_scale_x_ =
          1600.0f / static_cast<float>(abs_x.maximum - abs_x.minimum);
    }
    if (abs_y.resolution > 0) {
      touchpad_scale_y_ = 16.0f / static_cast<float>(abs_y.resolution);
    } else if (abs_y.maximum > abs_y.minimum) {
      touchpad_scale_y_ =
          1000.0f / static_cast<float>(abs_y.maximum - abs_y.minimum);
    }
    touchpad_scale_x_ = std::clamp(touchpad_scale_x_, 0.12f, 2.5f);
    touchpad_scale_y_ = std::clamp(touchpad_scale_y_, 0.12f, 2.5f);
  }
}

EventConverterEvdevImpl::~EventConverterEvdevImpl() {
#if BUILDFLAG(IS_CHROMEOS)
  if (has_numberpad_)
    NumberpadMetricsRecorder::GetInstance()->RemoveDevice(input_device_);
#endif
}

void EventConverterEvdevImpl::OnFileCanReadWithoutBlocking(int fd) {
  TRACE_EVENT1("evdev", "EventConverterEvdevImpl::OnFileCanReadWithoutBlocking",
               "fd", fd);

  std::array<input_event, 4> inputs;
  ssize_t read_size = read(fd, inputs.data(), sizeof(inputs));
  if (read_size < 0) {
    if (errno == EINTR || errno == EAGAIN)
      return;
    if (errno != ENODEV)
      PLOG(ERROR) << "error reading device " << path_.value();
    Stop();
    return;
  }

  if (!IsEnabled())
    return;

  CHECK_EQ(read_size % sizeof(input_event), 0u, base::NotFatalUntil::M163);
  ProcessEvents(base::span(inputs).first(read_size / sizeof(input_event)));
}

KeyboardType EventConverterEvdevImpl::GetKeyboardType() const {
  return keyboard_type_;
}

bool EventConverterEvdevImpl::HasKeyboard() const {
  return keyboard_type_ == KeyboardType::VALID_KEYBOARD;
}

bool EventConverterEvdevImpl::HasTouchpad() const {
  return has_touchpad_;
}

bool EventConverterEvdevImpl::HasCapsLockLed() const {
  return has_caps_lock_led_;
}

bool EventConverterEvdevImpl::HasStylusSwitch() const {
  return has_stylus_switch_;
}

bool EventConverterEvdevImpl::HasAssistantKey() const {
  return has_assistant_key_;
}

bool EventConverterEvdevImpl::HasFunctionKey() const {
  return has_function_key_;
}

void EventConverterEvdevImpl::SetKeyFilter(bool enable_filter,
                                           std::vector<DomCode> allowed_keys) {
  if (!enable_filter) {
    blocked_keys_.reset();
    return;
  }

  blocked_keys_.set();
  for (const DomCode& code : allowed_keys) {
    blocked_keys_.reset(KeycodeConverter::DomCodeToEvdevCode(code));
  }

  // Release any pressed blocked keys.
  base::TimeTicks timestamp = ui::EventTimeForNow();
  for (int key = 0; key < KEY_CNT; ++key) {
    if (blocked_keys_.test(key))
      OnKeyChange(key, false /* down */, timestamp);
  }
}

void EventConverterEvdevImpl::SetBlockModifiers(bool block_modifiers) {
  // Release held modifiers if we are changing from not blocking modifiers ->
  // blocking modifiers.
  const bool should_release_held_modifiers =
      block_modifiers && !block_modifiers_;
  if (should_release_held_modifiers) {
    base::TimeTicks timestamp = ui::EventTimeForNow();
    for (const int key : kModifierEvdevCodes) {
      if (key_state_.test(key)) {
        OnKeyChange(key, false /* down */, timestamp);
      }
    }
  }

  // Update flag for blocking modifiers only after releasing the already pressed
  // keys.
  block_modifiers_ = block_modifiers;
}

void EventConverterEvdevImpl::OnDisabled() {
  ReleaseKeys();
  ReleaseMouseButtons();
  ResetTouchpadState();
}

std::vector<uint64_t> EventConverterEvdevImpl::GetKeyboardKeyBits() const {
  return key_bits_;
}

ui::StylusState EventConverterEvdevImpl::GetStylusSwitchState() {
  if (!HasStylusSwitch()) {
    return ui::StylusState::REMOVED;
  }

  // Prepare storage for SW_MAX bits
  unsigned long array[EVDEV_BITS_TO_LONGS(SW_MAX)] = {};
  int result = ioctl(input_device_fd_.get(), EVIOCGSW(SW_MAX), array);
  if (result == -1) {
    return ui::StylusState::REMOVED;
  }

  return EvdevBitIsSet(array, kSwitchStylusInserted) ? ui::StylusState::INSERTED
                                                     : ui::StylusState::REMOVED;
}

void EventConverterEvdevImpl::ProcessEvents(
    base::span<const input_event> inputs) {
  for (const input_event& input : inputs) {
    switch (input.type) {
      case EV_MSC:
        if (input.code == MSC_SCAN)
          last_scan_code_ = input.value;
        break;
      case EV_KEY:
        ConvertKeyEvent(input);
        last_scan_code_ = 0;
        break;
      case EV_REL:
        ConvertMouseMoveEvent(input);
        break;
      case EV_ABS:
        ConvertAbsEvent(input);
        break;
      case EV_SYN:
        if (input.code == SYN_DROPPED)
          OnLostSync();
        else if (input.code == SYN_REPORT)
          FlushEvents(input);
        last_scan_code_ = 0;
        break;
      case EV_SW:
        if (input.code == kSwitchStylusInserted) {
          dispatcher_->DispatchStylusStateChanged(
              input.value ? ui::StylusState::INSERTED
                          : ui::StylusState::REMOVED);
        }
        break;
    }
  }
}

void EventConverterEvdevImpl::ConvertKeyEvent(const input_event& input) {
  // Ignore repeat events.
  if (input.value == kKeyRepeatValue)
    return;

  if (has_touchpad_ && input.code == BTN_TOUCH) {
    if (input.value == 0) {
      touchpad_st_down_ = false;
      touchpad_st_has_prev_ = false;
    } else {
      touchpad_st_down_ = true;
    }
    return;
  }

  if (input.code >= BTN_MOUSE && input.code < BTN_JOYSTICK) {
    if (has_touchpad_ && input.value != 0) {
      touchpad_clicked_during_touch_ = true;
    }
    DispatchMouseButton(input);
    return;
  }

  // Keyboard processing.
  OnKeyChange(input.code, input.value != kKeyReleaseValue,
              TimeTicksFromInputEvent(input));
}

void EventConverterEvdevImpl::ConvertMouseMoveEvent(const input_event& input) {
  if (!cursor_)
    return;
  switch (input.code) {
    case REL_X:
      x_offset_ += input.value;
      break;
    case REL_Y:
      y_offset_ += input.value;
      break;
    case REL_WHEEL:
      if (!has_rel_wheel_hi_res_) {
        wheel_y_ += input.value * 120;
      }
      break;
    case REL_HWHEEL:
      if (!has_rel_hwheel_hi_res_) {
        wheel_x_ += input.value * 120;
      }
      break;
#ifdef REL_WHEEL_HI_RES
    case REL_WHEEL_HI_RES:
      wheel_y_ += input.value;
      break;
#endif
#ifdef REL_HWHEEL_HI_RES
    case REL_HWHEEL_HI_RES:
      wheel_x_ += input.value;
      break;
#endif
  }
}

void EventConverterEvdevImpl::ConvertAbsEvent(const input_event& input) {
  if (!has_touchpad_ || !cursor_) {
    return;
  }
  if (touchpad_mt_) {
    switch (input.code) {
      case ABS_MT_SLOT:
        if (input.value >= 0 &&
            static_cast<size_t>(input.value) < kMaxTouchpadSlots) {
          current_slot_ = static_cast<size_t>(input.value);
        }
        break;
      case ABS_MT_TRACKING_ID: {
        TouchpadSlot& slot = touchpad_slots_[current_slot_];
        slot.tracking_id = input.value;
        if (input.value < 0) {
          slot.has_x = false;
          slot.has_y = false;
          slot.has_prev = false;
        } else {
          slot.has_prev = false;
        }
        break;
      }
      case ABS_MT_POSITION_X:
        touchpad_slots_[current_slot_].x = input.value;
        touchpad_slots_[current_slot_].has_x = true;
        break;
      case ABS_MT_POSITION_Y:
        touchpad_slots_[current_slot_].y = input.value;
        touchpad_slots_[current_slot_].has_y = true;
        break;
    }
    return;
  }
  switch (input.code) {
    case ABS_X:
      touchpad_st_x_ = input.value;
      break;
    case ABS_Y:
      touchpad_st_y_ = input.value;
      break;
  }
}

void EventConverterEvdevImpl::ResetTouchpadState() {
  for (auto& slot : touchpad_slots_) {
    slot = TouchpadSlot{};
  }
  current_slot_ = 0;
  touchpad_st_down_ = false;
  touchpad_st_has_prev_ = false;
  touchpad_accum_x_ = 0.0f;
  touchpad_accum_y_ = 0.0f;
  touchpad_scroll_x_ = 0.0f;
  touchpad_scroll_y_ = 0.0f;
  touchpad_peak_fingers_ = 0;
  touchpad_tap_travel_ = 0.0f;
  touchpad_tap_start_ = base::TimeTicks();
  touchpad_clicked_during_touch_ = false;
}

void EventConverterEvdevImpl::OnKeyChange(unsigned int key,
                                          bool down,
                                          const base::TimeTicks& timestamp) {
  if (key > KEY_MAX)
    return;

  if (down == key_state_.test(key))
    return;

  // Apply key filter (releases for previously pressed keys are excepted).
  if (down && blocked_keys_.test(key))
    return;

  // Block all modifiers from continuing down stream from this device if the
  // flag is set.
  if (block_modifiers_ && std::ranges::contains(kModifierEvdevCodes, key)) {
    return;
  }

  GenerateKeyMetrics(key, down);

  // TODO: crbug.com/356306613 - Sync mute state between telephony devices and
  // CrOS
  // Ignore Telephony Phone Mute scan code so that it does not toggle system
  // mic mute to resolve user confusions. We don't want to block `KEY_MICMUTE`
  // as there are other scan codes that map to the same key code. Not suitable
  // to use `blocked_keys_`.
  if (key == KEY_MICMUTE && last_scan_code_ == kTelephonyDevicePhoneMute) {
    return;
  }

  // State transition: !(down) -> (down)
  key_state_.set(key, down);

  const double timestamp_in_seconds = ui::EventTimeStampToSeconds(timestamp);

  // Checks for a key press that could only have occurred from a non-imposter
  // keyboard. Disables Imposter flag and triggers a callback which will update
  // the dispatched list of keyboards with this new information.
  if (key_state_.count() == 1 && IsValidKeyboardKeyPress(key)) {
    bool was_suspected = IsSuspectedKeyboardImposter();
    SetSuspectedKeyboardImposter(false);
    if (was_suspected && received_valid_input_callback_) {
      received_valid_input_callback_.Run(this, timestamp_in_seconds);
    }
  }

  // For internal devices with with valid key presses trigger the valid input
  // callback.
  if (down && type() == InputDeviceType::INPUT_DEVICE_INTERNAL &&
      received_valid_input_callback_) {
    received_valid_input_callback_.Run(this, timestamp_in_seconds);
  }

  dispatcher_->DispatchKeyEvent(
      KeyEventParams(input_device_.id, ui::EF_NONE, key, last_scan_code_, down,
                     false /* suppress_auto_repeat */, timestamp));
}

void EventConverterEvdevImpl::GenerateKeyMetrics(unsigned int key, bool down) {
#if BUILDFLAG(IS_CHROMEOS)
  microphone_mute_key_metrics_->RecordMicMuteKeyMetrics(key, down,
                                                        last_scan_code_);

  if (!has_numberpad_)
    return;
  NumberpadMetricsRecorder::GetInstance()->ProcessKey(key, down, input_device_);
#endif
}

void EventConverterEvdevImpl::ReleaseKeys() {
  base::TimeTicks timestamp = ui::EventTimeForNow();
  for (int key = 0; key < KEY_CNT; ++key)
    OnKeyChange(key, false /* down */, timestamp);
}

void EventConverterEvdevImpl::ReleaseMouseButtons() {
  base::TimeTicks timestamp = ui::EventTimeForNow();
  for (int code = BTN_MOUSE; code < BTN_JOYSTICK; ++code)
    OnButtonChange(code, false /* down */, timestamp);
}

void EventConverterEvdevImpl::OnLostSync() {
  LOG(WARNING) << "kernel dropped input events";

  // We may have missed key releases. Release everything.
  // TODO(spang): Use EVIOCGKEY to avoid releasing keys that are still held.
  ReleaseKeys();
  ReleaseMouseButtons();
  ResetTouchpadState();
}

void EventConverterEvdevImpl::DispatchMouseButton(const input_event& input) {
  if (!cursor_)
    return;

  OnButtonChange(input.code, input.value, TimeTicksFromInputEvent(input));
}

void EventConverterEvdevImpl::OnButtonChange(int code,
                                             bool down,
                                             base::TimeTicks timestamp) {
  int button_offset = code - BTN_MOUSE;
  if (mouse_button_state_.test(button_offset) == down)
    return;

  mouse_button_state_.set(button_offset, down);

  dispatcher_->DispatchMouseButtonEvent(MouseButtonEventParams(
      input_device_.id, EF_NONE, cursor_->GetLocation(), code, down,
      MouseButtonMapType::kMouse, PointerDetails(EventPointerType::kMouse),
      timestamp));
}

void EventConverterEvdevImpl::SetReceivedValidInputCallback(
    ReceivedValidInputCallback callback) {
  received_valid_input_callback_ = callback;
}

void EventConverterEvdevImpl::FlushEvents(const input_event& input) {
  if (!cursor_)
    return;

  const base::TimeTicks timestamp = TimeTicksFromInputEvent(input);

  if (has_touchpad_) {
    int active_fingers = 0;
    float sum_dx = 0.0f;
    float sum_dy = 0.0f;
    int moving_fingers = 0;
    if (touchpad_mt_) {
      for (auto& slot : touchpad_slots_) {
        if (slot.tracking_id < 0) {
          continue;
        }
        ++active_fingers;
        if (slot.has_x && slot.has_y) {
          if (slot.has_prev) {
            sum_dx += static_cast<float>(slot.x - slot.prev_x) * touchpad_scale_x_;
            sum_dy += static_cast<float>(slot.y - slot.prev_y) * touchpad_scale_y_;
            ++moving_fingers;
          }
          slot.prev_x = slot.x;
          slot.prev_y = slot.y;
          slot.has_prev = true;
        }
      }
    } else if (touchpad_st_down_) {
      active_fingers = 1;
      if (touchpad_st_has_prev_) {
        sum_dx =
            static_cast<float>(touchpad_st_x_ - touchpad_st_prev_x_) *
            touchpad_scale_x_;
        sum_dy =
            static_cast<float>(touchpad_st_y_ - touchpad_st_prev_y_) *
            touchpad_scale_y_;
        moving_fingers = 1;
      }
      touchpad_st_prev_x_ = touchpad_st_x_;
      touchpad_st_prev_y_ = touchpad_st_y_;
      touchpad_st_has_prev_ = true;
    }

    if (active_fingers > 0) {
      if (touchpad_peak_fingers_ == 0) {
        touchpad_tap_start_ = timestamp;
        touchpad_tap_travel_ = 0.0f;
        touchpad_clicked_during_touch_ = false;
      }
      if (active_fingers > touchpad_peak_fingers_) {
        touchpad_peak_fingers_ = active_fingers;
      }
      if (moving_fingers > 0) {
        const float dx = sum_dx / static_cast<float>(moving_fingers);
        const float dy = sum_dy / static_cast<float>(moving_fingers);
        touchpad_tap_travel_ += std::hypot(dx, dy);
        if (active_fingers == 1) {
          touchpad_accum_x_ += dx;
          touchpad_accum_y_ += dy;
          const int ix = static_cast<int>(std::trunc(touchpad_accum_x_));
          const int iy = static_cast<int>(std::trunc(touchpad_accum_y_));
          if (ix != 0 || iy != 0) {
            touchpad_accum_x_ -= static_cast<float>(ix);
            touchpad_accum_y_ -= static_cast<float>(iy);
            x_offset_ += ix;
            y_offset_ += iy;
          }
        } else if (active_fingers == 2) {
          touchpad_scroll_x_ += dx * 3.0f;
          touchpad_scroll_y_ += dy * 3.0f;
          const int sx = static_cast<int>(std::trunc(touchpad_scroll_x_));
          const int sy = static_cast<int>(std::trunc(touchpad_scroll_y_));
          if (sx != 0 || sy != 0) {
            touchpad_scroll_x_ -= static_cast<float>(sx);
            touchpad_scroll_y_ -= static_cast<float>(sy);
            wheel_x_ += sx;
            wheel_y_ += sy;
          }
        }
      }
    } else if (touchpad_peak_fingers_ > 0) {
      const base::TimeDelta elapsed = timestamp - touchpad_tap_start_;
      if (!touchpad_clicked_during_touch_ && touchpad_tap_travel_ < 14.0f &&
          elapsed <= base::Milliseconds(220)) {
        const int btn = touchpad_peak_fingers_ >= 2 ? BTN_RIGHT : BTN_LEFT;
        OnButtonChange(btn, true, timestamp);
        OnButtonChange(btn, false, timestamp);
      }
      touchpad_peak_fingers_ = 0;
      touchpad_tap_travel_ = 0.0f;
      touchpad_accum_x_ = 0.0f;
      touchpad_accum_y_ = 0.0f;
      touchpad_scroll_x_ = 0.0f;
      touchpad_scroll_y_ = 0.0f;
      touchpad_clicked_during_touch_ = false;
    }
  }

  if (x_offset_ != 0 || y_offset_ != 0) {
    cursor_->MoveCursor(gfx::Vector2dF(x_offset_, y_offset_));
    dispatcher_->DispatchMouseMoveEvent(MouseMoveEventParams(
        input_device_.id, EF_NONE, cursor_->GetLocation(), nullptr,
        PointerDetails(EventPointerType::kMouse), timestamp));
    x_offset_ = 0;
    y_offset_ = 0;
  }

  if (wheel_x_ != 0 || wheel_y_ != 0) {
    auto scale_delta = [](int ticks_120) {
      if (ticks_120 == 0) {
        return 0;
      }
      int px = (ticks_120 * 53) / 120;
      return px != 0 ? px : (ticks_120 > 0 ? 1 : -1);
    };
    const gfx::Vector2d delta(scale_delta(wheel_x_), scale_delta(wheel_y_));
    const gfx::Vector2d tick_120ths(wheel_x_, wheel_y_);
    dispatcher_->DispatchMouseWheelEvent(MouseWheelEventParams(
        input_device_.id, cursor_->GetLocation(), delta, tick_120ths,
        timestamp));
    wheel_x_ = 0;
    wheel_y_ = 0;
  }
}

std::ostream& EventConverterEvdevImpl::DescribeForLog(std::ostream& os) const {
  os << "class=ui::EventConverterEvdevImpl id=" << input_device_.id << std::endl
     << " keyboard_type=" << keyboard_type_ << std::endl
     << " has_keyboard=" << HasKeyboard() << std::endl
     << " has_touchpad=" << has_touchpad_ << std::endl
     << " has_caps_lock_led=" << has_caps_lock_led_ << std::endl
     << " has_stylus_switch=" << has_stylus_switch_ << std::endl
     << "base ";
  return EventConverterEvdev::DescribeForLog(os);
}

}  // namespace ui
