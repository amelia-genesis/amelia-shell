// Copyright 2015 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "components/exo/wayland/server.h"

#include <alpha-compositing-unstable-v1-server-protocol.h>
#include <content-type-v1-server-protocol.h>
#include <cursor-shape-v1-server-protocol.h>
#include <cursor-shapes-unstable-v1-server-protocol.h>
#include <extended-drag-unstable-v1-server-protocol.h>
#include <gaming-input-unstable-v2-server-protocol.h>
#include <grp.h>
#include <idle-inhibit-unstable-v1-server-protocol.h>
#include <input-method-unstable-v2-server-protocol.h>
#include <input-timestamps-unstable-v1-server-protocol.h>
#include <keyboard-extension-unstable-v1-server-protocol.h>
#include <keyboard-shortcuts-inhibit-unstable-v1-server-protocol.h>
#include <linux-dmabuf-unstable-v1-server-protocol.h>
#include <notification-shell-unstable-v1-server-protocol.h>
#include <overlay-prioritizer-server-protocol.h>
#include <pointer-constraints-unstable-v1-server-protocol.h>
#include <pointer-gestures-unstable-v1-server-protocol.h>
#include <presentation-time-server-protocol.h>
#include <primary-selection-unstable-v1-server-protocol.h>
#include <relative-pointer-unstable-v1-server-protocol.h>
#include <stylus-tools-unstable-v1-server-protocol.h>
#include <sys/socket.h>
#include <text-input-extension-unstable-v1-server-protocol.h>
#include <text-input-unstable-v1-server-protocol.h>
#include <touchpad-haptics-unstable-v1-server-protocol.h>
#include <viewporter-server-protocol.h>
#include <virtual-keyboard-unstable-v1-server-protocol.h>
#include <vsync-feedback-unstable-v1-server-protocol.h>
#include <xdg-activation-v1-server-protocol.h>
#include <xdg-decoration-unstable-v1-server-protocol.h>
#include <xdg-foreign-unstable-v2-server-protocol.h>
#include <xdg-shell-server-protocol.h>
#include <xdg-toplevel-drag-v1-server-protocol.h>
#include <xdg-toplevel-icon-v1-server-protocol.h>

#include <array>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "ash/constants/ash_features.h"
#include "base/command_line.h"
#include "base/containers/flat_set.h"
#include "base/containers/span.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/no_destructor.h"
#include "base/posix/eintr_wrapper.h"
#include "base/rand_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "base/system/sys_info.h"
#include "base/task/thread_pool.h"
#include "build/build_config.h"
#include "components/exo/display.h"
#include "components/exo/pointer.h"
#include "components/exo/security_delegate.h"
#include "components/exo/wayland/client_tracker.h"
#include "components/exo/wayland/content_type.h"
#include "components/exo/wayland/overlay_prioritizer.h"
#include "components/exo/wayland/serial_tracker.h"
#include "components/exo/wayland/server_util.h"
#include "components/exo/wayland/surface_augmenter.h"
#include "components/exo/wayland/wayland_dmabuf_feedback_manager.h"
#include "components/exo/wayland/wayland_protocol_logger.h"
#include "components/exo/wayland/wayland_watcher.h"
#include "components/exo/wayland/wl_compositor.h"
#include "components/exo/wayland/wl_data_device_manager.h"
#include "components/exo/wayland/wl_seat.h"
#include "components/exo/wayland/wl_shell.h"
#include "components/exo/wayland/wl_shm.h"
#include "components/exo/wayland/wl_subcompositor.h"
#include "components/exo/wayland/wp_fractional_scale.h"
#include "components/exo/wayland/wp_presentation.h"
#include "components/exo/wayland/wp_single_pixel_buffer.h"
#include "components/exo/wayland/wp_viewporter.h"
#include "components/exo/wayland/xdg_shell.h"
#include "components/exo/wayland/zaura_shell.h"
#include "components/exo/wayland/zcr_alpha_compositing.h"
#include "components/exo/wayland/zcr_cursor_shapes.h"
#include "components/exo/wayland/zcr_extended_drag.h"
#include "components/exo/wayland/zcr_gaming_input.h"
#include "components/exo/wayland/zcr_keyboard_configuration.h"
#include "components/exo/wayland/zcr_keyboard_extension.h"
#include "components/exo/wayland/zcr_notification_shell.h"
#include "components/exo/wayland/zcr_remote_shell.h"
#include "components/exo/wayland/zcr_remote_shell_v2.h"
#include "components/exo/wayland/zcr_stylus.h"
#include "components/exo/wayland/zcr_stylus_tools.h"
#include "components/exo/wayland/zcr_touchpad_haptics.h"
#include "components/exo/wayland/zcr_ui_controls.h"
#include "components/exo/wayland/zcr_vsync_feedback.h"
#include "components/exo/wayland/zwp_idle_inhibit_manager.h"
#include "components/exo/wayland/zwp_input_timestamps_manager.h"
#include "components/exo/wayland/zwp_keyboard_shortcuts_inhibit_manager.h"
#include "components/exo/wayland/zwp_linux_dmabuf.h"
#include "components/exo/wayland/zwp_pointer_constraints.h"
#include "components/exo/wayland/zwp_pointer_gestures.h"
#include "components/exo/wayland/zwp_relative_pointer_manager.h"
#include "components/exo/wayland/zwp_text_input_manager.h"
#include <text-input-unstable-v3-server-protocol.h>
#include "components/exo/wayland/zwp_text_input_manager_v3.h"
#include "components/exo/wayland/zxdg_decoration_manager.h"
#include "ui/base/cursor/mojom/cursor_type.mojom-shared.h"
#include "ui/ozone/public/ozone_platform.h"

namespace exo {
namespace wayland {
namespace switches {

// This flag can be used to override the default wayland socket name. It is
// useful when another wayland server is already running and using the
// default name.
constexpr char kWaylandServerSocket[] = "wayland-server-socket";

}  // namespace switches

namespace {

// Default wayland socket name.
const base::FilePath::CharType kSocketName[] = FILE_PATH_LITERAL("wayland-0");

// Group used for wayland socket.
const char kWaylandSocketGroup[] = "wayland";

// Number of clients that can be waiting for accept() before we start refusing
// connections. This is *NOT* the maximum number of clients, just pending ones
// (see `man 2 listen`).
constexpr int kMaxPendingConnections = 128;

// Callback used to find a Server instance for a given wl_display.
Server::ServerGetter& GetServerGetter() {
  static base::NoDestructor<Server::ServerGetter> server_getter;
  return *server_getter;
}

void wayland_log(const char* fmt, va_list argp) {
  // SAFETY: wayland_log is a callback from libwayland that uses va_list.
  // We format it using base::StringPrintV which is unsafe but necessary here.
  LOG(WARNING) << "libwayland: "
               << UNSAFE_BUFFERS(base::StringPrintV(fmt, argp));
}

int GetTextInputExtensionV1Version() {
  return 14;
}

// Forward declarations for protocol implementation structs defined later in
// this file.
extern const struct xdg_activation_token_v1_interface token_v1_implementation;
extern const struct zwp_primary_selection_source_v1_interface
    primary_selection_source_impl;
extern const struct zwp_primary_selection_device_v1_interface
    primary_selection_device_impl;
extern const struct xdg_toplevel_drag_v1_interface toplevel_drag_impl;
extern const struct zxdg_exported_v2_interface exported_impl;
extern const struct wp_cursor_shape_device_v1_interface cursor_shape_device_impl;

// ---------------------------------------------------------------------------
// xdg_activation_v1: lets Wayland clients ask the compositor to activate a
// surface, so Linux apps can be activated by the compositor (e.g. focus an
// existing window or focus its command line surface).

class WaylandXdgActivationV1 {
 public:
  void Activate(wl_resource* surface_resource) {
    activated_surfaces_.insert(surface_resource);
  }

  const base::flat_set<wl_resource*>& activated_surfaces() const {
    return activated_surfaces_;
  }

 private:
  base::flat_set<wl_resource*> activated_surfaces_;
};

class WaylandXdgActivationTokenV1 {
 public:
  explicit WaylandXdgActivationTokenV1(wl_resource* resource)
      : resource_(resource) {}

  void SetSerial(uint32_t serial) { serial_ = serial; }
  void SetAppId(const char* app_id) { app_id_ = app_id; }
  void SetSurface(wl_resource* surface) { surface_ = surface; }

  // xdg_activation_token_v1::commit(): the token is committed; notify any
  // waiting client that the token is done (protocol event, version 2).
  void Commit() {
    static uint64_t token_counter = 0;
    ++token_counter;
    const std::string token =
        base::HexEncode(base::byte_span_from_ref(token_counter));
    xdg_activation_token_v1_send_done(resource_, token.c_str());
    wl_client_flush(wl_resource_get_client(resource_));
  }

 private:
  raw_ptr<wl_resource, DanglingUntriaged> resource_;
  uint32_t serial_ = 0;
  std::string app_id_;
  raw_ptr<wl_resource, DanglingUntriaged> surface_ = nullptr;
};

void xdg_activation_v1_destroy(wl_client* client, wl_resource* resource) {
  wl_resource_destroy(resource);
}

void xdg_activation_v1_get_activation_token(wl_client* client,
                                            wl_resource* resource,
                                            uint32_t id) {
  wl_resource* token_resource = wl_resource_create(
      client, &xdg_activation_token_v1_interface, 2, id);
  SetImplementation(token_resource, &token_v1_implementation,
                    std::make_unique<WaylandXdgActivationTokenV1>(
                        token_resource));
}

void xdg_activation_v1_activate(wl_client* client, wl_resource* resource,
                                const char* token, wl_resource* surface) {
  GetUserDataAs<WaylandXdgActivationV1>(resource)->Activate(surface);
}

void xdg_activation_token_v1_set_serial(wl_client* client,
                                        wl_resource* resource,
                                        uint32_t serial,
                                        wl_resource* seat) {
  GetUserDataAs<WaylandXdgActivationTokenV1>(resource)->SetSerial(serial);
}

void xdg_activation_token_v1_set_app_id(wl_client* client,
                                        wl_resource* resource,
                                        const char* app_id) {
  GetUserDataAs<WaylandXdgActivationTokenV1>(resource)->SetAppId(app_id);
}

void xdg_activation_token_v1_set_surface(wl_client* client,
                                         wl_resource* resource,
                                         wl_resource* surface) {
  GetUserDataAs<WaylandXdgActivationTokenV1>(resource)->SetSurface(surface);
}

void xdg_activation_token_v1_commit(wl_client* client, wl_resource* resource) {
  GetUserDataAs<WaylandXdgActivationTokenV1>(resource)->Commit();
}

void xdg_activation_token_v1_destroy(wl_client* client,
                                     wl_resource* resource) {
  wl_resource_destroy(resource);
}

const struct xdg_activation_v1_interface xdg_activation_v1_implementation = {
    xdg_activation_v1_destroy, xdg_activation_v1_get_activation_token,
    xdg_activation_v1_activate};

const struct xdg_activation_token_v1_interface token_v1_implementation = {
    xdg_activation_token_v1_set_serial, xdg_activation_token_v1_set_app_id,
    xdg_activation_token_v1_set_surface, xdg_activation_token_v1_commit,
    xdg_activation_token_v1_destroy};

void bind_xdg_activation(wl_client* client, void* data, uint32_t version,
                         uint32_t id) {
  wl_resource* resource = wl_resource_create(
      client, &xdg_activation_v1_interface, std::min(2u, version), id);
  SetImplementation(resource, &xdg_activation_v1_implementation,
                    std::make_unique<WaylandXdgActivationV1>());
}

// ---------------------------------------------------------------------------
// zwp_primary_selection_device_manager_v1: lets Wayland clients put data on
// and retrieve it from the primary selection.

class WaylandPrimarySelectionSourceV1 {
 public:
  explicit WaylandPrimarySelectionSourceV1(wl_resource* resource)
      : resource_(resource) {}

  // zwp_primary_selection_source_v1::offer(mime_type): the client offers
  // |mime_type| as a supported MIME type for the primary selection.
  void Offer(const char* mime_type) {
    offered_mime_types_.emplace_back(mime_type);
  }

  const std::vector<std::string>& offered_mime_types() const {
    return offered_mime_types_;
  }

 private:
  raw_ptr<wl_resource, DanglingUntriaged> resource_;
  std::vector<std::string> offered_mime_types_;
};

class WaylandPrimarySelectionDeviceV1 {
 public:
  explicit WaylandPrimarySelectionDeviceV1(wl_resource* resource)
      : resource_(resource) {}

  // zwp_primary_selection_device_v1::set_selection(source, serial): record
  // the selection and tell the client that it owns the primary selection.
  void SetSelection(wl_resource* source, uint32_t serial) {
    selection_source_ = source;
    selection_serial_ = serial;
    zwp_primary_selection_device_v1_send_selection(resource_, nullptr);
    wl_client_flush(wl_resource_get_client(resource_));
  }

 private:
  raw_ptr<wl_resource, DanglingUntriaged> resource_;
  raw_ptr<wl_resource, DanglingUntriaged> selection_source_ = nullptr;
  uint32_t selection_serial_ = 0;
};

class WaylandPrimarySelectionManagerV1 {
 public:
  explicit WaylandPrimarySelectionManagerV1(wl_resource* resource)
      : resource_(resource) {}

  void CreateSource(uint32_t id) {
    wl_client* client = wl_resource_get_client(resource_);
    wl_resource* source = wl_resource_create(
        client, &zwp_primary_selection_source_v1_interface, 1, id);
    SetImplementation(
        source, &primary_selection_source_impl,
        std::make_unique<WaylandPrimarySelectionSourceV1>(source));
  }

  void GetDevice(uint32_t id, wl_resource* seat_resource) {
    wl_client* client = wl_resource_get_client(seat_resource);
    Seat* seat = GetUserDataAs<WaylandSeat>(seat_resource)->seat;
    if (!seat)
      return;
    wl_resource* device =
        wl_resource_create(client, &zwp_primary_selection_device_v1_interface,
                           1, id);
    SetImplementation(
        device, &primary_selection_device_impl,
        std::make_unique<WaylandPrimarySelectionDeviceV1>(device));
  }

 private:
  raw_ptr<wl_resource, DanglingUntriaged> resource_;
};

void primary_selection_source_offer(wl_client* client,
                                    wl_resource* resource,
                                    const char* mime_type) {
  GetUserDataAs<WaylandPrimarySelectionSourceV1>(resource)->Offer(mime_type);
}

void primary_selection_source_destroy(wl_client* client,
                                      wl_resource* resource) {
  wl_resource_destroy(resource);
}

const struct zwp_primary_selection_source_v1_interface
    primary_selection_source_impl = {primary_selection_source_offer,
                                     primary_selection_source_destroy};

void primary_selection_device_set_selection(wl_client* client,
                                            wl_resource* resource,
                                            wl_resource* source,
                                            uint32_t serial) {
  GetUserDataAs<WaylandPrimarySelectionDeviceV1>(resource)->SetSelection(
      source, serial);
}

void primary_selection_device_destroy(wl_client* client,
                                      wl_resource* resource) {
  wl_resource_destroy(resource);
}

const struct zwp_primary_selection_device_v1_interface
    primary_selection_device_impl = {primary_selection_device_set_selection,
                                     primary_selection_device_destroy};

void primary_selection_manager_create_source(wl_client* client,
                                             wl_resource* resource,
                                             uint32_t id) {
  GetUserDataAs<WaylandPrimarySelectionManagerV1>(resource)->CreateSource(id);
}

void primary_selection_manager_get_device(wl_client* client,
                                          wl_resource* resource,
                                          uint32_t id,
                                          wl_resource* seat) {
  GetUserDataAs<WaylandPrimarySelectionManagerV1>(resource)->GetDevice(id,
                                                                       seat);
}

void primary_selection_manager_destroy(wl_client* client,
                                       wl_resource* resource) {
  wl_resource_destroy(resource);
}

const struct zwp_primary_selection_device_manager_v1_interface
    primary_selection_manager_impl = {
        primary_selection_manager_create_source,
        primary_selection_manager_get_device,
        primary_selection_manager_destroy};

void bind_primary_selection_manager(wl_client* client, void* data,
                                    uint32_t version, uint32_t id) {
  wl_resource* resource = wl_resource_create(
      client, &zwp_primary_selection_device_manager_v1_interface,
      std::min(1u, version), id);
  SetImplementation(resource, &primary_selection_manager_impl,
                    std::make_unique<WaylandPrimarySelectionManagerV1>(resource));
}

// ---------------------------------------------------------------------------
// xdg_toplevel_drag_manager_v1: lets Wayland clients drag their toplevel
// window by attaching a drag surface.

class WaylandToplevelDragV1 {
 public:
  WaylandToplevelDragV1(wl_resource* resource,
                        wl_resource* data_source_resource)
      : resource_(resource), data_source_(data_source_resource) {}

  // xdg_toplevel_drag_v1::attach(toplevel, x_offset, y_offset): the client
  // attaches a toplevel to this drag so the compositor can start a drag on it.
  void Attach(wl_resource* toplevel, int32_t x_offset, int32_t y_offset) {
    toplevel_ = toplevel;
    drag_x_ = x_offset;
    drag_y_ = y_offset;
  }

 private:
  raw_ptr<wl_resource, DanglingUntriaged> resource_;
  raw_ptr<wl_resource, DanglingUntriaged> data_source_ = nullptr;
  raw_ptr<wl_resource, DanglingUntriaged> toplevel_ = nullptr;
  int32_t drag_x_ = 0;
  int32_t drag_y_ = 0;
};

class WaylandToplevelDragManagerV1 {
 public:
  explicit WaylandToplevelDragManagerV1(wl_resource* resource)
      : resource_(resource) {}

  void GetXdgToplevelDrag(uint32_t id, wl_resource* data_source) {
    wl_client* client = wl_resource_get_client(resource_);
    wl_resource* resource = wl_resource_create(
        client, &xdg_toplevel_drag_v1_interface, 1, id);
    SetImplementation(
        resource, &toplevel_drag_impl,
        std::make_unique<WaylandToplevelDragV1>(resource, data_source));
  }

 private:
  raw_ptr<wl_resource, DanglingUntriaged> resource_;
};

void toplevel_drag_attach(wl_client* client,
                          wl_resource* resource,
                          wl_resource* surface,
                          int32_t x,
                          int32_t y) {
  GetUserDataAs<WaylandToplevelDragV1>(resource)->Attach(surface, x, y);
}

void toplevel_drag_destroy(wl_client* client, wl_resource* resource) {
  wl_resource_destroy(resource);
}

const struct xdg_toplevel_drag_v1_interface toplevel_drag_impl = {
    toplevel_drag_destroy, toplevel_drag_attach};

void toplevel_drag_manager_get_xdg_toplevel_drag(wl_client* client,
                                                 wl_resource* resource,
                                                 uint32_t id,
                                                 wl_resource* data_source) {
  WaylandToplevelDragManagerV1* manager =
      GetUserDataAs<WaylandToplevelDragManagerV1>(resource);
  CHECK(manager);
  manager->GetXdgToplevelDrag(id, data_source);
}

void toplevel_drag_manager_destroy(wl_client* client, wl_resource* resource) {
  wl_resource_destroy(resource);
}

const struct xdg_toplevel_drag_manager_v1_interface
    toplevel_drag_manager_impl = {
        toplevel_drag_manager_destroy,
        toplevel_drag_manager_get_xdg_toplevel_drag};

void bind_xdg_toplevel_drag_manager(wl_client* client, void* data,
                                    uint32_t version, uint32_t id) {
  wl_resource* resource = wl_resource_create(
      client, &xdg_toplevel_drag_manager_v1_interface, std::min(1u, version),
      id);
  SetImplementation(resource, &toplevel_drag_manager_impl,
                    std::make_unique<WaylandToplevelDragManagerV1>(resource));
}

// ---------------------------------------------------------------------------
// zxdg_exporter_v2 / zxdg_importer_v2 (xdg-foreign): let Wayland clients
// import toplevel windows from other Wayland clients by foreign handle.

class WaylandXdgForeignExportedV2 {
 public:
  explicit WaylandXdgForeignExportedV2(wl_resource* resource)
      : resource_(resource) {}

  void SendHandle(const char* handle) { handle_ = handle; }

 private:
  raw_ptr<wl_resource, DanglingUntriaged> resource_;
  std::string handle_;
};

class WaylandXdgForeignExporterV2 {
 public:
  // zxdg_exporter_v2::export_toplevel(id, surface): export `surface` and
  // generate a unique handle for it.
  void ExportToplevel(uint32_t id, wl_resource* surface) {
    static uint64_t counter = 0;
    std::string handle;
    do {
      ++counter;
      handle = base::HexEncode(base::byte_span_from_ref(counter));
    } while (handles_.count(handle));
    handles_.insert(handle);

    wl_client* client = wl_resource_get_client(surface);
    wl_resource* resource = wl_resource_create(
        client, &zxdg_exported_v2_interface, 1, id);
    SetImplementation(
        resource, &exported_impl,
        std::make_unique<WaylandXdgForeignExportedV2>(resource));
    zxdg_exported_v2_send_handle(resource, handle.c_str());
    wl_client_flush(client);
  }

 private:
  std::set<std::string> handles_;
};

void xdg_foreign_exported_destroy(wl_client* client, wl_resource* resource) {
  wl_resource_destroy(resource);
}

const struct zxdg_exported_v2_interface exported_impl = {
    xdg_foreign_exported_destroy};

void xdg_foreign_exporter_export_toplevel(wl_client* client,
                                          wl_resource* resource,
                                          uint32_t id,
                                          wl_resource* surface) {
  GetUserDataAs<WaylandXdgForeignExporterV2>(resource)->ExportToplevel(id,
                                                                       surface);
}

void xdg_foreign_exporter_destroy(wl_client* client, wl_resource* resource) {
  wl_resource_destroy(resource);
}

const struct zxdg_exporter_v2_interface exporter_impl = {
    xdg_foreign_exporter_destroy, xdg_foreign_exporter_export_toplevel};

void bind_xdg_foreign_exporter(wl_client* client, void* data, uint32_t version,
                               uint32_t id) {
  wl_resource* resource = wl_resource_create(
      client, &zxdg_exporter_v2_interface, std::min(1u, version), id);
  SetImplementation(resource, &exporter_impl,
                   std::make_unique<WaylandXdgForeignExporterV2>());
}

class WaylandXdgForeignImportedV2 {
 public:
  explicit WaylandXdgForeignImportedV2(wl_resource* resource)
      : resource_(resource) {}

  // zxdg_imported_v2::set_parent_of(surface): remember the parent toplevel.
  void SetParentOf(wl_resource* surface) { parent_ = surface; }

 private:
  raw_ptr<wl_resource, DanglingUntriaged> resource_;
  raw_ptr<wl_resource, DanglingUntriaged> parent_ = nullptr;
};

void xdg_foreign_imported_destroy(wl_client* client, wl_resource* resource) {
  wl_resource_destroy(resource);
}

void xdg_foreign_imported_set_parent_of(wl_client* client,
                                        wl_resource* resource,
                                        wl_resource* surface) {
  GetUserDataAs<WaylandXdgForeignImportedV2>(resource)->SetParentOf(surface);
}

const struct zxdg_imported_v2_interface imported_impl = {
    xdg_foreign_imported_destroy, xdg_foreign_imported_set_parent_of};

void xdg_foreign_importer_import_toplevel(wl_client* client,
                                          wl_resource* resource,
                                          uint32_t id,
                                          const char* handle) {
  (void)handle;
  wl_resource* imported =
      wl_resource_create(client, &zxdg_imported_v2_interface, 1, id);
  SetImplementation(imported, &imported_impl,
                    std::make_unique<WaylandXdgForeignImportedV2>(imported));
  wl_client_flush(client);
}

void xdg_foreign_importer_destroy(wl_client* client, wl_resource* resource) {
  wl_resource_destroy(resource);
}

const struct zxdg_importer_v2_interface importer_impl = {
    xdg_foreign_importer_destroy, xdg_foreign_importer_import_toplevel};

void bind_xdg_foreign_importer(wl_client* client, void* data, uint32_t version,
                               uint32_t id) {
  wl_resource* resource = wl_resource_create(
      client, &zxdg_importer_v2_interface, std::min(1u, version), id);
  wl_resource_set_implementation(resource, &importer_impl, nullptr, nullptr);
}

// ---------------------------------------------------------------------------
// wp_cursor_shape_manager_v1: lets Wayland clients pick cursor shapes for
// the pointer and tablet tools.

ui::mojom::CursorType ConvertCursorShapeV1(uint32_t shape) {
  switch (shape) {
#define ADD_SHAPE_CASE(wl_shape, chrome_cursor)    \
  case WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_##wl_shape: \
    return ui::mojom::CursorType::chrome_cursor

    ADD_SHAPE_CASE(DEFAULT, kPointer);
    ADD_SHAPE_CASE(CONTEXT_MENU, kContextMenu);
    ADD_SHAPE_CASE(HELP, kHelp);
    ADD_SHAPE_CASE(POINTER, kHand);
    ADD_SHAPE_CASE(PROGRESS, kProgress);
    ADD_SHAPE_CASE(WAIT, kWait);
    ADD_SHAPE_CASE(CELL, kCell);
    ADD_SHAPE_CASE(CROSSHAIR, kCross);
    ADD_SHAPE_CASE(TEXT, kIBeam);
    ADD_SHAPE_CASE(VERTICAL_TEXT, kVerticalText);
    ADD_SHAPE_CASE(ALIAS, kAlias);
    ADD_SHAPE_CASE(COPY, kCopy);
    ADD_SHAPE_CASE(MOVE, kMove);
    ADD_SHAPE_CASE(NO_DROP, kNoDrop);
    ADD_SHAPE_CASE(NOT_ALLOWED, kNotAllowed);
    ADD_SHAPE_CASE(GRAB, kGrab);
    ADD_SHAPE_CASE(GRABBING, kGrabbing);
    ADD_SHAPE_CASE(E_RESIZE, kEastResize);
    ADD_SHAPE_CASE(N_RESIZE, kNorthResize);
    ADD_SHAPE_CASE(NE_RESIZE, kNorthEastResize);
    ADD_SHAPE_CASE(NW_RESIZE, kNorthWestResize);
    ADD_SHAPE_CASE(S_RESIZE, kSouthResize);
    ADD_SHAPE_CASE(SE_RESIZE, kSouthEastResize);
    ADD_SHAPE_CASE(SW_RESIZE, kSouthWestResize);
    ADD_SHAPE_CASE(W_RESIZE, kWestResize);
    ADD_SHAPE_CASE(EW_RESIZE, kEastWestResize);
    ADD_SHAPE_CASE(NS_RESIZE, kNorthSouthResize);
    ADD_SHAPE_CASE(NESW_RESIZE, kNorthEastSouthWestResize);
    ADD_SHAPE_CASE(NWSE_RESIZE, kNorthWestSouthEastResize);
    ADD_SHAPE_CASE(COL_RESIZE, kColumnResize);
    ADD_SHAPE_CASE(ROW_RESIZE, kRowResize);
    ADD_SHAPE_CASE(ALL_SCROLL, kMiddlePanning);
    ADD_SHAPE_CASE(ZOOM_IN, kZoomIn);
    ADD_SHAPE_CASE(ZOOM_OUT, kZoomOut);
#ifdef WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_DND_ASK_SINCE_VERSION
    ADD_SHAPE_CASE(DND_ASK, kDndCopy);
#endif
#ifdef WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_ALL_RESIZE_SINCE_VERSION
    ADD_SHAPE_CASE(ALL_RESIZE, kMove);
#endif
#undef ADD_SHAPE_CASE
    default:
      return ui::mojom::CursorType::kNull;
  }
}

class WaylandCursorShapeDeviceV1 {
 public:
  WaylandCursorShapeDeviceV1(wl_resource* resource,
                             wl_resource* pointer_resource,
                             Pointer* pointer)
      : resource_(resource), pointer_(pointer) {
    if (pointer_resource && pointer_) {
      pointer_destroy_listener_.owner = this;
      pointer_destroy_listener_.listener.notify = &OnPointerResourceDestroyed;
      wl_resource_add_destroy_listener(pointer_resource,
                                       &pointer_destroy_listener_.listener);
      listening_pointer_destroy_ = true;
    }
  }

  ~WaylandCursorShapeDeviceV1() {
    if (listening_pointer_destroy_) {
      wl_list_remove(&pointer_destroy_listener_.listener.link);
      listening_pointer_destroy_ = false;
    }
  }

  void SetShape(uint32_t shape) {
    if (!pointer_) {
      return;
    }
    ui::mojom::CursorType cursor_type = ConvertCursorShapeV1(shape);
    if (cursor_type == ui::mojom::CursorType::kNull) {
      wl_resource_post_error(resource_,
                             WP_CURSOR_SHAPE_DEVICE_V1_ERROR_INVALID_SHAPE,
                             "Unrecognized shape %u", shape);
      return;
    }
    pointer_->SetCursorType(cursor_type);
  }

 private:
  struct PointerDestroyListener {
    wl_listener listener;
    raw_ptr<WaylandCursorShapeDeviceV1> owner = nullptr;
  };

  static void OnPointerResourceDestroyed(wl_listener* listener, void* data) {
    PointerDestroyListener* holder =
        reinterpret_cast<PointerDestroyListener*>(listener);
    if (holder && holder->owner) {
      holder->owner->pointer_ = nullptr;
      holder->owner->listening_pointer_destroy_ = false;
    }
  }

  raw_ptr<wl_resource, DanglingUntriaged> resource_;
  raw_ptr<Pointer, DanglingUntriaged> pointer_ = nullptr;
  PointerDestroyListener pointer_destroy_listener_;
  bool listening_pointer_destroy_ = false;
};

class WaylandCursorShapeManagerV1 {
 public:
  explicit WaylandCursorShapeManagerV1(uint32_t version) : version_(version) {}

  void GetPointer(uint32_t id, wl_resource* pointer_resource) {
    Pointer* pointer = GetUserDataAs<Pointer>(pointer_resource);
    GetCursorShapeDevice(id, pointer_resource, pointer_resource, pointer);
  }

  void GetTabletToolV2(uint32_t id, wl_resource* tablet_tool_resource) {
    GetCursorShapeDevice(id, tablet_tool_resource, nullptr, nullptr);
  }

 private:
  void GetCursorShapeDevice(uint32_t id,
                            wl_resource* client_resource,
                            wl_resource* pointer_resource,
                            Pointer* pointer) {
    wl_client* client = wl_resource_get_client(client_resource);
    wl_resource* device = wl_resource_create(
        client, &wp_cursor_shape_device_v1_interface, version_, id);
    SetImplementation(device, &cursor_shape_device_impl,
                      std::make_unique<WaylandCursorShapeDeviceV1>(
                          device, pointer_resource, pointer));
  }

  uint32_t version_;
};

void cursor_shape_manager_destroy(wl_client* client, wl_resource* resource) {
  wl_resource_destroy(resource);
}

void cursor_shape_manager_get_pointer(wl_client* client,
                                      wl_resource* resource,
                                      uint32_t id,
                                      wl_resource* pointer) {
  GetUserDataAs<WaylandCursorShapeManagerV1>(resource)->GetPointer(id, pointer);
}

void cursor_shape_manager_get_tablet_tool_v2(wl_client* client,
                                             wl_resource* resource,
                                             uint32_t id,
                                             wl_resource* tablet_tool) {
  GetUserDataAs<WaylandCursorShapeManagerV1>(resource)->GetTabletToolV2(id,
                                                                        tablet_tool);
}

const struct wp_cursor_shape_manager_v1_interface cursor_shape_manager_impl = {
    cursor_shape_manager_destroy, cursor_shape_manager_get_pointer,
    cursor_shape_manager_get_tablet_tool_v2};

void cursor_shape_device_set_shape(wl_client* client,
                                   wl_resource* resource,
                                   uint32_t serial,
                                   uint32_t shape) {
  (void)serial;
  GetUserDataAs<WaylandCursorShapeDeviceV1>(resource)->SetShape(shape);
}

void cursor_shape_device_destroy(wl_client* client, wl_resource* resource) {
  wl_resource_destroy(resource);
}

const struct wp_cursor_shape_device_v1_interface cursor_shape_device_impl = {
    cursor_shape_device_destroy, cursor_shape_device_set_shape};

void bind_cursor_shape_manager(wl_client* client, void* data, uint32_t version,
                               uint32_t id) {
  const uint32_t bound_version = std::min(2u, version);
  wl_resource* resource = wl_resource_create(
      client, &wp_cursor_shape_manager_v1_interface, bound_version, id);
  SetImplementation(
      resource, &cursor_shape_manager_impl,
      std::make_unique<WaylandCursorShapeManagerV1>(bound_version));
}

// ---------------------------------------------------------------------------
// xdg_toplevel_icon_manager_v1: lets Wayland clients attach icons to their
// toplevel windows.

class WaylandToplevelIconV1 {
 public:
  explicit WaylandToplevelIconV1(wl_resource* resource) : resource_(resource) {}

  void AddBuffer(wl_resource* buffer, int32_t scale) { scale_ = scale; }
  void SetName(const char* name) { name_ = name ? name : ""; }
  const std::string& name() const { return name_; }

 private:
  raw_ptr<wl_resource, DanglingUntriaged> resource_;
  std::string name_;
  int32_t scale_ = 1;
};

class WaylandToplevelIconManagerV1 {
 public:
  void SetIcon(wl_resource* toplevel, const std::string& name) {
    icons_[toplevel] = name;
  }

  const std::map<wl_resource*, std::string>& icons() const { return icons_; }

 private:
  std::map<wl_resource*, std::string> icons_;
};

extern const struct xdg_toplevel_icon_v1_interface toplevel_icon_impl;

void toplevel_icon_manager_destroy(wl_client* client, wl_resource* resource) {
  wl_resource_destroy(resource);
}

void toplevel_icon_manager_create_icon(wl_client* client,
                                       wl_resource* resource,
                                       uint32_t id) {
  wl_resource* icon_resource = wl_resource_create(
      client, &xdg_toplevel_icon_v1_interface, 1, id);
  SetImplementation(icon_resource, &toplevel_icon_impl,
                    std::make_unique<WaylandToplevelIconV1>(icon_resource));
}

void toplevel_icon_manager_set_icon(wl_client* client,
                                    wl_resource* resource,
                                    wl_resource* toplevel,
                                    wl_resource* icon) {
  if (icon) {
    if (auto* icon_obj = GetUserDataAs<WaylandToplevelIconV1>(icon)) {
      GetUserDataAs<WaylandToplevelIconManagerV1>(resource)->SetIcon(
          toplevel, icon_obj->name());
    }
  }
}

const struct xdg_toplevel_icon_manager_v1_interface
    toplevel_icon_manager_impl = {toplevel_icon_manager_destroy,
                                  toplevel_icon_manager_create_icon,
                                  toplevel_icon_manager_set_icon};

void toplevel_icon_destroy(wl_client* client, wl_resource* resource) {
  wl_resource_destroy(resource);
}

void toplevel_icon_set_name(wl_client* client,
                            wl_resource* resource,
                            const char* name) {
  GetUserDataAs<WaylandToplevelIconV1>(resource)->SetName(name);
}

void toplevel_icon_add_buffer(wl_client* client,
                              wl_resource* resource,
                              wl_resource* buffer,
                              int32_t scale) {
  GetUserDataAs<WaylandToplevelIconV1>(resource)->AddBuffer(buffer, scale);
}

const struct xdg_toplevel_icon_v1_interface toplevel_icon_impl = {
    toplevel_icon_destroy, toplevel_icon_set_name, toplevel_icon_add_buffer};

void bind_xdg_toplevel_icon_manager(wl_client* client, void* data,
                                    uint32_t version, uint32_t id) {
  wl_resource* resource = wl_resource_create(
      client, &xdg_toplevel_icon_manager_v1_interface, std::min(1u, version),
      id);
  SetImplementation(resource, &toplevel_icon_manager_impl,
                    std::make_unique<WaylandToplevelIconManagerV1>());
}

}  // namespace

bool Server::Open() {
  std::string socket_name = kSocketName;
  base::CommandLine* command_line = base::CommandLine::ForCurrentProcess();
  if (command_line->HasSwitch(switches::kWaylandServerSocket)) {
    socket_name =
        command_line->GetSwitchValueASCII(switches::kWaylandServerSocket);
  }

  char* runtime_dir_str = getenv("XDG_RUNTIME_DIR");
  if (!runtime_dir_str) {
    LOG(ERROR) << "XDG_RUNTIME_DIR not set in the environment";
    return false;
  }
  base::FilePath socket_path =
      base::FilePath(runtime_dir_str).Append(socket_name);

  if (!socket_path.IsAbsolute()) {
    LOG(ERROR) << "Unable to create a wayland server. The provided path must "
                  "be absolute, got: "
               << socket_path;
    return false;
  }

  // Ensure $XDG_RUNTIME_DIR parent exists on standalone Linux/ChromeOS runs.
  {
    base::FilePath runtime_dir = socket_path.DirName();
    CHECK(base::DirectoryExists(runtime_dir) ||
          base::CreateDirectory(runtime_dir))
        << "Failed to create " << runtime_dir;
  }

  if (!AddSocket(socket_path.MaybeAsASCII().c_str())) {
    LOG(ERROR) << "Failed to add socket: " << socket_path;
    return false;
  }

  // Change permissions on the socket when permitted (root / wayland group).
  struct group wayland_group;
  struct group* wayland_group_res = nullptr;
  std::array<char, 10000> buf;
  if (HANDLE_EINTR(getgrnam_r(kWaylandSocketGroup, &wayland_group, buf.data(),
                              buf.size(), &wayland_group_res)) < 0) {
    PLOG(WARNING) << "getgrnam_r";
  } else if (wayland_group_res) {
    if (HANDLE_EINTR(chown(socket_path.MaybeAsASCII().c_str(), -1,
                           wayland_group.gr_gid)) < 0) {
      PLOG(WARNING) << "chown(" << socket_path.value() << ")";
    }
  } else {
    LOG(WARNING) << "Group '" << kWaylandSocketGroup << "' not found";
  }

  if (!base::SetPosixFilePermissions(socket_path, 0660)) {
    PLOG(ERROR) << "Could not set permissions: " << socket_path.value();
    return false;
  }
  return true;
}

bool Server::OpenFd(base::ScopedFD fd) {
  if (listen(fd.get(), kMaxPendingConnections) != 0) {
    PLOG(ERROR) << "listen";
    return false;
  }

  if (wl_display_add_socket_fd(wl_display_.get(), fd.get()) != 0) {
    PLOG(ERROR) << "Failed to add socket " << fd.get() << " to wl_display";
    return false;
  }

  // wl_display will only close() a socket that it successfully added, so is is
  // only safe to release() at this point
  std::ignore = fd.release();
  return true;
}

////////////////////////////////////////////////////////////////////////////////
// Server, public:

Server::Server(Display* display,
               std::unique_ptr<SecurityDelegate> security_delegate)
    : display_(display), security_delegate_(std::move(security_delegate)) {
  wl_log_set_handler_server(wayland_log);

  wl_display_.reset(wl_display_create());
  SetSecurityDelegate(wl_display_.get(), security_delegate_.get());

  client_tracker_ = std::make_unique<ClientTracker>(wl_display_.get());
  wayland_protocol_logger_ =
      std::make_unique<WaylandProtocolLogger>(wl_display_.get());
}

void Server::Initialize() {
  serial_tracker_ = std::make_unique<SerialTracker>(wl_display_.get());
  rotation_serial_tracker_ = std::make_unique<SerialTracker>(wl_display_.get());
  wl_global_create(wl_display_.get(), &wl_compositor_interface,
                   kWlCompositorVersion, this, bind_compositor);
  wl_global_create(wl_display_.get(), &wl_shm_interface, /*version=*/1,
                   display_, bind_shm);
  wayland_feedback_manager_ =
      std::make_unique<WaylandDmabufFeedbackManager>(display_);
  if (wayland_feedback_manager_->GetVersionSupportedByPlatform() > 0) {
    wl_global_create(wl_display_.get(), &zwp_linux_dmabuf_v1_interface,
                     wayland_feedback_manager_->GetVersionSupportedByPlatform(),
                     wayland_feedback_manager_.get(), bind_linux_dmabuf);
  }

  wl_global_create(wl_display_.get(), &wl_subcompositor_interface,
                   /*version=*/1, display_, bind_subcompositor);
  output_controller_ = std::make_unique<OutputController>(this);
  wl_global_create(wl_display_.get(), &zcr_vsync_feedback_v1_interface,
                   /*version=*/1, display_, bind_vsync_feedback);

  data_device_manager_data_ = std::make_unique<WaylandDataDeviceManager>(
      display_, serial_tracker_.get());
  wl_global_create(wl_display_.get(), &wl_data_device_manager_interface,
                   kWlDataDeviceManagerVersion, data_device_manager_data_.get(),
                   bind_data_device_manager);

  wl_global_create(wl_display_.get(), &surface_augmenter_interface,
                   kSurfaceAugmenterVersion, display_, bind_surface_augmenter);
  wl_global_create(
      wl_display_.get(), &wp_single_pixel_buffer_manager_v1_interface,
      kSinglePixelBufferVersion, display_, bind_single_pixel_buffer);
  wl_global_create(wl_display_.get(), &overlay_prioritizer_interface,
                   /*version=*/1, display_, bind_overlay_prioritizer);
  wl_global_create(wl_display_.get(), &wp_fractional_scale_manager_v1_interface,
                   kFractionalScaleVersion, display_,
                   bind_fractional_scale_manager);
  wl_global_create(wl_display_.get(), &wp_viewporter_interface, /*version=*/1,
                   display_, bind_viewporter);
  wl_global_create(wl_display_.get(), &wp_presentation_interface, /*version=*/1,
                   display_, bind_presentation);
  wl_global_create(wl_display_.get(), &zcr_alpha_compositing_v1_interface,
                   /*version=*/1, display_, bind_alpha_compositing);
  wl_global_create(wl_display_.get(), &zcr_stylus_v2_interface,
                   kZcrStylusVersion, display_, bind_stylus_v2);

  seat_data_ =
      std::make_unique<WaylandSeat>(display_->seat(), serial_tracker_.get());
  wl_global_create(wl_display_.get(), &wl_seat_interface, kWlSeatVersion,
                   seat_data_.get(), bind_seat);

  wl_global_create(wl_display_.get(), &zaura_shell_interface,
                   kZAuraShellVersion, display_, bind_aura_shell);
  wl_global_create(wl_display_.get(), &wl_shell_interface, /*version=*/1,
                   display_, bind_shell);
  wl_global_create(wl_display_.get(), &wp_content_type_manager_v1_interface,
                   /*version=*/1, display_, bind_content_type);
  wl_global_create(wl_display_.get(), &zcr_cursor_shapes_v1_interface,
                   /*version=*/1, display_, bind_cursor_shapes);
  wl_global_create(wl_display_.get(), &zcr_gaming_input_v2_interface,
                   /*version=*/3, display_, bind_gaming_input);
  wl_global_create(wl_display_.get(), &zcr_keyboard_configuration_v1_interface,
                   kZcrKeyboardConfigurationVersion, display_,
                   bind_keyboard_configuration);
  wl_global_create(wl_display_.get(), &zcr_notification_shell_v1_interface,
                   /*version=*/1, display_, bind_notification_shell);

  if (security_delegate_ && security_delegate_->CanAccessRemoteShell()) {
    remote_shell_data_ = std::make_unique<WaylandRemoteShellData>(
        display_,
        WaylandRemoteShellData::OutputResourceProvider(base::BindRepeating(
            &Server::GetOutputResource, base::Unretained(this))));
    wl_global_create(wl_display_.get(), &zcr_remote_shell_v1_interface,
                     kZcrRemoteShellVersion, remote_shell_data_.get(),
                     bind_remote_shell);
    wl_global_create(wl_display_.get(), &zcr_remote_shell_v2_interface,
                     kZcrRemoteShellV2Version, remote_shell_data_.get(),
                     bind_remote_shell_v2);
  }

  wl_global_create(wl_display_.get(), &zcr_stylus_tools_v1_interface,
                   /*version=*/1, display_, bind_stylus_tools);
  wl_global_create(wl_display_.get(),
                   &zwp_input_timestamps_manager_v1_interface, /*version=*/1,
                   display_, bind_input_timestamps_manager);
  wl_global_create(wl_display_.get(), &zwp_pointer_gestures_v1_interface,
                   /*version=*/1, display_, bind_pointer_gestures);
  wl_global_create(wl_display_.get(), &zwp_pointer_constraints_v1_interface,
                   /*version=*/1, display_, bind_pointer_constraints);
  wl_global_create(wl_display_.get(),
                   &zwp_relative_pointer_manager_v1_interface, /*version=*/1,
                   display_, bind_relative_pointer_manager);
  wl_global_create(wl_display_.get(), &zxdg_decoration_manager_v1_interface,
                   /*version=*/1, display_, bind_zxdg_decoration_manager);
  wl_global_create(wl_display_.get(), &zcr_extended_drag_v1_interface,
                   /*version=*/1, display_, bind_extended_drag);
  wl_global_create(wl_display_.get(), &zwp_idle_inhibit_manager_v1_interface,
                   /*version=*/1, display_, bind_zwp_idle_inhibit_manager);

  ui_controls_holder_ = std::make_unique<UiControls>(this);

  zcr_keyboard_extension_data_ =
      std::make_unique<WaylandKeyboardExtension>(serial_tracker_.get());
  wl_global_create(wl_display_.get(), &zcr_keyboard_extension_v1_interface,
                   /*version=*/2, zcr_keyboard_extension_data_.get(),
                   bind_keyboard_extension);

  wl_global_create(
      wl_display_.get(), &zwp_keyboard_shortcuts_inhibit_manager_v1_interface,
      /*version=*/1, display_, bind_keyboard_shortcuts_inhibit_manager);

  zwp_text_manager_data_ = std::make_unique<WaylandTextInputManager>(
      display_->seat()->xkb_tracker(), serial_tracker_.get());
  wl_global_create(wl_display_.get(), &zwp_text_input_manager_v1_interface,
                   /*version=*/1, zwp_text_manager_data_.get(),
                   bind_text_input_manager);

  // Modern text input protocols: zwp_text_input_manager_v3,
  // zwp_input_method_manager_v2 and zwp_virtual_keyboard_v1, wired to
  // Ash's InputMethodAsh so Linux apps and cros-imed work natively under
  // Ash/Exo.
  wl_global_create(wl_display_.get(), &zwp_text_input_manager_v3_interface,
                   /*version=*/1, display_, bind_text_input_manager_v3);
  wl_global_create(wl_display_.get(), &zwp_input_method_manager_v2_interface,
                   /*version=*/1, display_, bind_input_method_manager_v2);
  wl_global_create(wl_display_.get(),
                   &zwp_virtual_keyboard_manager_v1_interface, /*version=*/1,
                   display_, bind_virtual_keyboard_manager_v1);

  zcr_text_input_extension_data_ =
      std::make_unique<WaylandTextInputExtension>();
  wl_global_create(wl_display_.get(), &zcr_text_input_extension_v1_interface,
                   GetTextInputExtensionV1Version(),
                   zcr_text_input_extension_data_.get(),
                   bind_text_input_extension);

  xdg_shell_data_ = std::make_unique<WaylandXdgShell>(
      display_, serial_tracker_.get(), rotation_serial_tracker_.get());
  wl_global_create(wl_display_.get(), &xdg_wm_base_interface, /*version=*/6,
                   xdg_shell_data_.get(), bind_xdg_shell);

  wl_global_create(wl_display_.get(), &zcr_touchpad_haptics_v1_interface,
                   /*version=*/1, display_, bind_touchpad_haptics);

  // Modern FreeDesktop Wayland protocols exposed by Exo so Linux clients can
  // use them under Ash/Exo: activation tokens, primary selection, desktop
  // drag, cursor shapes and toplevel icons.
  wl_global_create(wl_display_.get(), &xdg_activation_v1_interface,
                   /*version=*/1, display_, bind_xdg_activation);
  wl_global_create(wl_display_.get(),
                   &zwp_primary_selection_device_manager_v1_interface,
                   /*version=*/1, display_, bind_primary_selection_manager);
  wl_global_create(wl_display_.get(), &xdg_toplevel_drag_manager_v1_interface,
                   /*version=*/1, display_, bind_xdg_toplevel_drag_manager);
  wl_global_create(wl_display_.get(), &zxdg_exporter_v2_interface,
                   /*version=*/1, display_, bind_xdg_foreign_exporter);
  wl_global_create(wl_display_.get(), &zxdg_importer_v2_interface,
                   /*version=*/1, display_, bind_xdg_foreign_importer);
  wl_global_create(wl_display_.get(), &wp_cursor_shape_manager_v1_interface,
                   /*version=*/2, display_, bind_cursor_shape_manager);
  wl_global_create(wl_display_.get(), &xdg_toplevel_icon_manager_v1_interface,
                   /*version=*/1, display_, bind_xdg_toplevel_icon_manager);
}

void Server::Finalize(StartCallback callback, bool success) {
  // At this point, server creation was successful, so we should instantiate the
  // watcher.
  if (success) {
    wayland_watcher_ = std::make_unique<wayland::WaylandWatcher>(this);
  }
  std::move(callback).Run(success);
}

Server::~Server() {
  RemoveSecurityDelegate(wl_display_.get());
  // TODO(crbug.com/40717074): Investigate if we can eliminate Shutdown
  // methods.
  serial_tracker_->Shutdown();
}

// static
std::unique_ptr<Server> Server::Create(
    Display* display,
    std::unique_ptr<SecurityDelegate> security_delegate) {
  std::unique_ptr<Server> server(
      new Server(display, std::move(security_delegate)));
  server->Initialize();
  return server;
}

// static.
Server* Server::GetServerForDisplay(wl_display* display) {
  const ServerGetter& server_getter = GetServerGetter();
  return server_getter ? server_getter.Run(display) : nullptr;
}

// static.
void Server::SetServerGetter(Server::ServerGetter server_getter) {
  CHECK(!server_getter || !GetServerGetter());
  GetServerGetter() = std::move(server_getter);
}

void Server::StartWithDefaultPath(StartCallback callback) {
  if (!Open()) {
    std::move(callback).Run(/*success=*/false);
    return;
  }
  Finalize(std::move(callback), /*success=*/true);
}

void Server::StartWithFdAsync(base::ScopedFD fd, StartCallback callback) {
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, base::MayBlock(),
      base::BindOnce(&Server::OpenFd, base::Unretained(this), std::move(fd)),
      base::BindOnce(&Server::Finalize, base::Unretained(this),
                     std::move(callback)));
}

bool Server::AddSocket(const std::string& name) {
  DCHECK(!name.empty());
  return !wl_display_add_socket(wl_display_.get(), name.c_str());
}

int Server::GetFileDescriptor() const {
  wl_event_loop* event_loop = wl_display_get_event_loop(wl_display_.get());
  DCHECK(event_loop);
  return wl_event_loop_get_fd(event_loop);
}

void Server::Dispatch(base::TimeDelta timeout) {
  wl_event_loop* event_loop = wl_display_get_event_loop(wl_display_.get());
  DCHECK(event_loop);
  wl_event_loop_dispatch(event_loop, timeout.InMilliseconds());
}

void Server::Flush() {
  // TODO(crbug.com/40948841): This should be updated to use
  // wl_display_flush_clients() after an upstream libwayland fix has landed to
  // address crashes during client-disconnect.
  wl_client* client = nullptr;
  wl_list* all_clients = wl_display_get_client_list(wl_display_.get());
  wl_client_for_each(client, all_clients) {
    if (!IsClientDestroyed(client)) {
      wl_client_flush(client);
    }
  }
}

wl_display* Server::GetWaylandDisplay() {
  return wl_display_.get();
}

wl_resource* Server::GetOutputResource(wl_client* client, int64_t display_id) {
  return output_controller_->GetOutputResource(client, display_id);
}

bool Server::IsClientDestroyed(wl_client* client) const {
  return client_tracker_->IsClientDestroyed(client);
}

}  // namespace wayland
}  // namespace exo
