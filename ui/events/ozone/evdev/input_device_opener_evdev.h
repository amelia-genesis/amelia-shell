// Copyright 2022 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef UI_EVENTS_OZONE_EVDEV_INPUT_DEVICE_OPENER_EVDEV_H_
#define UI_EVENTS_OZONE_EVDEV_INPUT_DEVICE_OPENER_EVDEV_H_

#include "base/component_export.h"
#include "base/files/scoped_file.h"
#include "ui/events/ozone/evdev/event_device_info.h"
#include "ui/events/ozone/evdev/input_device_opener.h"

#if defined(USE_LIBSEAT)
struct libseat;
#endif

namespace ui {

class COMPONENT_EXPORT(EVDEV) InputDeviceOpenerEvdev
    : public InputDeviceOpener {
 public:
  InputDeviceOpenerEvdev() = default;

  InputDeviceOpenerEvdev(const InputDeviceOpenerEvdev&) = delete;
  InputDeviceOpenerEvdev& operator=(const InputDeviceOpenerEvdev&) = delete;

  ~InputDeviceOpenerEvdev() override = default;

  std::unique_ptr<EventConverterEvdev> OpenInputDevice(
      const OpenInputDeviceParams& params) override;

  // Sets the libseat seat used by OpenInputDevice when USE_LIBSEAT is
  // defined; not owned by this object.
#if defined(USE_LIBSEAT)
  static void SetLibseatSeat(struct libseat* seat) { libseat_seat_ = seat; }

 private:
  static struct libseat* libseat_seat_;
#endif
};
}  // namespace ui

#endif  // UI_EVENTS_OZONE_EVDEV_INPUT_DEVICE_OPENER_EVDEV_H_
