// Copyright 2018 The ChromiumOS Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "sommelier.h"          // NOLINT(build/include_directory)
#include "sommelier-tracing.h"  // NOLINT(build/include_directory)

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>

static void sl_registry_bind(struct wl_client* client,
                             struct wl_resource* resource,
                             uint32_t name,
                             const char* interface,
                             uint32_t version,
                             uint32_t id) {
  TRACE_EVENT("display", "sl_registry_bind");
  struct sl_host_registry* host =
      static_cast<sl_host_registry*>(wl_resource_get_user_data(resource));
  struct sl_global* global;

  wl_list_for_each(global, &host->ctx->globals, link) {
    if (global->name == name) {
      break;
    }
  }

  // matches the behavior of libwayland's `registry_bind()`
  if (!sl_client_supports_interface(host->ctx, client, global->interface)) {
    wl_resource_post_error(resource, WL_DISPLAY_ERROR_IMPLEMENTATION,
                           "client doesn't support interface %s", interface);
  } else if (&global->link == &host->ctx->globals) {
    wl_resource_post_error(resource, WL_DISPLAY_ERROR_INVALID_OBJECT,
                           "invalid global %s (%d)", interface, name);
  } else if (strcmp(global->interface->name, interface) != 0) {
    wl_resource_post_error(resource, WL_DISPLAY_ERROR_INVALID_OBJECT,
                           "invalid interface for global %u: "
                           "have %s, wanted %s",
                           name, interface, global->interface->name);
  } else if (version == 0) {
    wl_resource_post_error(
        resource, WL_DISPLAY_ERROR_INVALID_OBJECT,
        "invalid version for global %s (%d): 0 is not a valid version",
        interface, name);
  } else if (global->version < version) {
    wl_resource_post_error(
        resource, WL_DISPLAY_ERROR_INVALID_OBJECT,
        "invalid version for global %s (%d): have %d, wanted %d", interface,
        name, global->version, version);
  } else {
    global->bind(client, global->data, version, id);
    return;
  }

  // flush immediately on error before tearing down the session, otherwise
  // client may never receive the descriptive error event.
  wl_client_flush(client);
}

static const struct wl_registry_interface sl_registry_implementation = {
    sl_registry_bind};

static void sl_sync_callback_done(void* data,
                                  struct wl_callback* callback,
                                  uint32_t serial) {
  TRACE_EVENT("display", "sl_sync_callback_done");
  struct sl_host_callback* host =
      static_cast<sl_host_callback*>(wl_callback_get_user_data(callback));

  wl_callback_send_done(host->resource, serial);
  wl_resource_destroy(host->resource);
}

static const struct wl_callback_listener sl_sync_callback_listener = {
    sl_sync_callback_done};

static void sl_host_callback_destroy(struct wl_resource* resource) {
  struct sl_host_callback* host =
      static_cast<sl_host_callback*>(wl_resource_get_user_data(resource));

  wl_callback_destroy(host->proxy);
  wl_resource_set_user_data(resource, nullptr);
  delete host;
}

static void sl_display_sync(struct wl_client* client,
                            struct wl_resource* resource,
                            uint32_t id) {
  struct sl_context* ctx =
      static_cast<sl_context*>(wl_resource_get_user_data(resource));
  struct sl_host_callback* host_callback = new sl_host_callback();

  host_callback->resource =
      wl_resource_create(client, &wl_callback_interface, 1, id);
  wl_resource_set_implementation(host_callback->resource, nullptr,
                                 host_callback, sl_host_callback_destroy);
  host_callback->proxy = wl_display_sync(ctx->display);
  wl_callback_add_listener(host_callback->proxy, &sl_sync_callback_listener,
                           host_callback);
}

static void sl_destroy_host_registry(struct wl_resource* resource) {
  struct sl_host_registry* host =
      static_cast<sl_host_registry*>(wl_resource_get_user_data(resource));

  wl_list_remove(&host->link);
  delete host;
}

static void sl_display_get_registry(struct wl_client* client,
                                    struct wl_resource* resource,
                                    uint32_t id) {
  struct sl_context* ctx =
      static_cast<sl_context*>(wl_resource_get_user_data(resource));
  struct sl_global* global;

  struct sl_host_registry* host_registry = new sl_host_registry();

  host_registry->ctx = ctx;
  host_registry->resource =
      wl_resource_create(client, &wl_registry_interface, 1, id);
  wl_list_insert(&ctx->registries, &host_registry->link);
  wl_resource_set_implementation(host_registry->resource,
                                 &sl_registry_implementation, host_registry,
                                 sl_destroy_host_registry);

  wl_list_for_each(global, &ctx->globals, link) {
    if (sl_client_supports_interface(ctx, client, global->interface)) {
      wl_resource_post_event(host_registry->resource, WL_REGISTRY_GLOBAL,
                             global->name, global->interface->name,
                             global->version);
    }
  }
}

static const struct wl_display_interface sl_display_implementation = {
    sl_display_sync, sl_display_get_registry};

static enum wl_iterator_result sl_set_implementation(
    struct wl_resource* resource, void* user_data) {
  struct sl_context* ctx = (struct sl_context*)user_data;

  if (strcmp(wl_resource_get_class(resource), "wl_display") == 0) {
    wl_resource_set_implementation(resource, &sl_display_implementation, ctx,
                                   nullptr);
    return WL_ITERATOR_STOP;
  }

  return WL_ITERATOR_CONTINUE;
}

struct sl_display_client_destroy_listener {
  struct wl_listener listener;
};

static enum wl_iterator_result sl_find_non_display_resource(
    struct wl_resource* resource, void* user_data) {
  if (wl_resource_get_id(resource) != 1) {
    *static_cast<struct wl_resource**>(user_data) = resource;
    return WL_ITERATOR_STOP;
  }
  return WL_ITERATOR_CONTINUE;
}

static void sl_display_client_destroy(struct wl_listener* listener,
                                      void* data) {
  struct wl_client* client = static_cast<struct wl_client*>(data);
  struct sl_display_client_destroy_listener* destroy_listener =
      wl_container_of(listener, destroy_listener, listener);

  // Destroy all non-display resources before wl_client_destroy() frees object
  // id 1 (wl_display). sl_set_display_implementation() replaces libwayland's
  // internal display_resource destructor (which clears client->display_resource),
  // so destroying id 1 while other objects remain triggers a use-after-free in
  // libwayland >= 1.24 when emitting WL_DISPLAY_DELETE_ID for subsequent objects.
  while (true) {
    struct wl_resource* resource = nullptr;
    wl_client_for_each_resource(client, sl_find_non_display_resource,
                                &resource);
    if (!resource) {
      break;
    }
    wl_resource_destroy(resource);
  }

  wl_list_remove(&destroy_listener->listener.link);
  delete destroy_listener;
}

void sl_set_display_implementation(struct sl_context* ctx,
                                   struct wl_client* client) {
  // Find display resource and set implementation.
  wl_client_for_each_resource(client, sl_set_implementation, ctx);

  if (!wl_client_get_destroy_listener(client, sl_display_client_destroy)) {
    auto* destroy_listener = new sl_display_client_destroy_listener();
    destroy_listener->listener.notify = sl_display_client_destroy;
    wl_client_add_destroy_listener(client, &destroy_listener->listener);
  }
}
