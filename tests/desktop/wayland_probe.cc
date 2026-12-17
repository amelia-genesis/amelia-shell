#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <poll.h>
#include <sys/mman.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "wayland-client.h"
#include "xdg-shell-client-protocol.h"

namespace {

constexpr int kDefaultTimeoutMs = 8000;
constexpr int kBufferCount = 2;
constexpr uint32_t kShmFormat = WL_SHM_FORMAT_ARGB8888;

struct Probe;

struct BufferTag {
  Probe* probe;
  int index;
};

struct Probe {
  wl_display* display = nullptr;
  wl_registry* registry = nullptr;
  wl_compositor* compositor = nullptr;
  wl_shm* shm = nullptr;
  xdg_wm_base* wm_base = nullptr;
  wl_surface* surface = nullptr;
  xdg_surface* xdg_surf = nullptr;
  xdg_toplevel* toplevel = nullptr;
  wl_shm_pool* pool = nullptr;
  wl_buffer* buffers[kBufferCount] = {nullptr, nullptr};
  wl_callback* frame = nullptr;
  BufferTag tags[kBufferCount] = {};
  void* pixels = nullptr;
  size_t mapped = 0;
  int fd = -1;
  int width = 128;
  int height = 128;
  int frames = 0;
  int presented = 0;
  bool configured = false;
  bool first_released = false;
  bool closed = false;
};

bool Finished(const Probe* probe) {
  return probe->configured && probe->frames >= 2 && probe->first_released;
}

void OnBufferRelease(void* data, wl_buffer*) {
  auto* tag = static_cast<BufferTag*>(data);
  if (tag->index == 0) {
    tag->probe->first_released = true;
  }
}

const wl_buffer_listener kBufferListener = {OnBufferRelease};

void Present(Probe* probe);

void OnFrameDone(void* data, wl_callback* callback, uint32_t) {
  auto* probe = static_cast<Probe*>(data);
  probe->frame = nullptr;
  wl_callback_destroy(callback);
  ++probe->frames;
  if (probe->frames == 1) {
    probe->presented = 1;
    Present(probe);
  }
}

const wl_callback_listener kFrameListener = {OnFrameDone};

void Present(Probe* probe) {
  if (probe->frame) {
    return;
  }
  wl_surface_attach(probe->surface, probe->buffers[probe->presented], 0, 0);
  wl_surface_damage(probe->surface, 0, 0, probe->width, probe->height);
  probe->frame = wl_surface_frame(probe->surface);
  wl_callback_add_listener(probe->frame, &kFrameListener, probe);
  wl_surface_commit(probe->surface);
}

void OnXdgSurfaceConfigure(void* data, xdg_surface* surface, uint32_t serial) {
  auto* probe = static_cast<Probe*>(data);
  xdg_surface_ack_configure(surface, serial);
  if (!probe->configured) {
    probe->configured = true;
    Present(probe);
  }
}

const xdg_surface_listener kXdgSurfaceListener = {OnXdgSurfaceConfigure};

void OnToplevelConfigure(void*, xdg_toplevel*, int32_t, int32_t, wl_array*) {}

void OnToplevelClose(void* data, xdg_toplevel*) {
  static_cast<Probe*>(data)->closed = true;
}

void OnWmBasePing(void*, xdg_wm_base* wm_base, uint32_t serial) {
  xdg_wm_base_pong(wm_base, serial);
}

const xdg_wm_base_listener kWmBaseListener = {OnWmBasePing};

void OnGlobal(void* data, wl_registry* registry, uint32_t name, const char* interface, uint32_t version) {
  auto* probe = static_cast<Probe*>(data);
  if (std::strcmp(interface, wl_compositor_interface.name) == 0) {
    uint32_t bind_version = version < 4 ? version : 4;
    probe->compositor = static_cast<wl_compositor*>(
        wl_registry_bind(registry, name, &wl_compositor_interface, bind_version));
  } else if (std::strcmp(interface, wl_shm_interface.name) == 0) {
    probe->shm = static_cast<wl_shm*>(wl_registry_bind(registry, name, &wl_shm_interface, 1));
  } else if (std::strcmp(interface, xdg_wm_base_interface.name) == 0) {
    probe->wm_base = static_cast<xdg_wm_base*>(wl_registry_bind(registry, name, &xdg_wm_base_interface, 1));
    xdg_wm_base_add_listener(probe->wm_base, &kWmBaseListener, probe);
  }
}

void OnGlobalRemove(void*, wl_registry*, uint32_t) {}

const wl_registry_listener kRegistryListener = {OnGlobal, OnGlobalRemove};

int Dispatch(Probe* probe, int timeout_ms) {
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  int fd = wl_display_get_fd(probe->display);
  while (!Finished(probe)) {
    if (probe->closed) {
      std::fprintf(stderr, "wayland_probe: compositor closed the probe surface early\n");
      return -1;
    }
    while (wl_display_prepare_read(probe->display) != 0) {
      if (wl_display_dispatch_pending(probe->display) < 0) {
        return -1;
      }
    }
    if (wl_display_flush(probe->display) < 0 && errno != EAGAIN) {
      wl_display_cancel_read(probe->display);
      return -1;
    }
    auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
                         deadline - std::chrono::steady_clock::now())
                         .count();
    if (remaining <= 0) {
      wl_display_cancel_read(probe->display);
      return 0;
    }
    struct pollfd pfd = {fd, POLLIN, 0};
    int ready = poll(&pfd, 1, static_cast<int>(remaining));
    if (ready > 0) {
      if (wl_display_read_events(probe->display) < 0) {
        return -1;
      }
    } else {
      wl_display_cancel_read(probe->display);
      if (ready == 0) {
        return 0;
      }
      if (errno != EINTR) {
        return -1;
      }
    }
    if (wl_display_dispatch_pending(probe->display) < 0) {
      return -1;
    }
  }
  return 1;
}

void Cleanup(Probe* probe) {
  if (probe->frame) {
    wl_callback_destroy(probe->frame);
    probe->frame = nullptr;
  }
  for (int index = 0; index < kBufferCount; ++index) {
    if (probe->buffers[index]) {
      wl_buffer_destroy(probe->buffers[index]);
      probe->buffers[index] = nullptr;
    }
  }
  if (probe->pool) {
    wl_shm_pool_destroy(probe->pool);
    probe->pool = nullptr;
  }
  if (probe->toplevel) {
    xdg_toplevel_destroy(probe->toplevel);
    probe->toplevel = nullptr;
  }
  if (probe->xdg_surf) {
    xdg_surface_destroy(probe->xdg_surf);
    probe->xdg_surf = nullptr;
  }
  if (probe->surface) {
    wl_surface_destroy(probe->surface);
    probe->surface = nullptr;
  }
  if (probe->wm_base) {
    xdg_wm_base_destroy(probe->wm_base);
    probe->wm_base = nullptr;
  }
  if (probe->pixels && probe->pixels != MAP_FAILED) {
    munmap(probe->pixels, probe->mapped);
    probe->pixels = nullptr;
  }
  if (probe->fd >= 0) {
    close(probe->fd);
    probe->fd = -1;
  }
  if (probe->shm) {
    wl_shm_destroy(probe->shm);
    probe->shm = nullptr;
  }
  if (probe->compositor) {
    wl_compositor_destroy(probe->compositor);
    probe->compositor = nullptr;
  }
  if (probe->registry) {
    wl_registry_destroy(probe->registry);
    probe->registry = nullptr;
  }
  if (probe->display) {
    wl_display_disconnect(probe->display);
    probe->display = nullptr;
  }
}

}

int main(int argc, char** argv) {
  int timeout_ms = kDefaultTimeoutMs;
  if (argc > 1) {
    timeout_ms = std::atoi(argv[1]) * 1000;
  }
  if (timeout_ms <= 0) {
    timeout_ms = kDefaultTimeoutMs;
  }

  Probe probe;
  probe.display = wl_display_connect(nullptr);
  if (!probe.display) {
    std::fprintf(stderr, "wayland_probe: cannot connect to a Wayland display\n");
    return 2;
  }

  probe.registry = wl_display_get_registry(probe.display);
  wl_registry_add_listener(probe.registry, &kRegistryListener, &probe);
  if (wl_display_roundtrip(probe.display) < 0) {
    std::fprintf(stderr, "wayland_probe: registry roundtrip failed\n");
    Cleanup(&probe);
    return 3;
  }
  if (!probe.compositor || !probe.shm || !probe.wm_base) {
    std::fprintf(stderr, "wayland_probe: required globals are missing (compositor=%d shm=%d xdg_wm_base=%d)\n",
                 probe.compositor != nullptr, probe.shm != nullptr, probe.wm_base != nullptr);
    Cleanup(&probe);
    return 3;
  }

  const int stride = probe.width * 4;
  const size_t slot = static_cast<size_t>(stride) * static_cast<size_t>(probe.height);
  const size_t size = slot * kBufferCount;
  probe.fd = memfd_create("amelia-wayland-probe", MFD_CLOEXEC);
  if (probe.fd < 0 || ftruncate(probe.fd, static_cast<off_t>(size)) != 0) {
    std::fprintf(stderr, "wayland_probe: cannot create shm buffer: %s\n", std::strerror(errno));
    Cleanup(&probe);
    return 4;
  }
  probe.pixels = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, probe.fd, 0);
  if (probe.pixels == MAP_FAILED) {
    std::fprintf(stderr, "wayland_probe: cannot map shm buffer: %s\n", std::strerror(errno));
    probe.pixels = nullptr;
    Cleanup(&probe);
    return 4;
  }
  probe.mapped = size;
  std::memset(probe.pixels, 0x40, size);

  probe.pool = wl_shm_create_pool(probe.shm, probe.fd, static_cast<int32_t>(size));
  if (!probe.pool) {
    std::fprintf(stderr, "wayland_probe: cannot create shm pool\n");
    Cleanup(&probe);
    return 4;
  }
  for (int index = 0; index < kBufferCount; ++index) {
    probe.tags[index] = BufferTag{&probe, index};
    probe.buffers[index] = wl_shm_pool_create_buffer(
        probe.pool, static_cast<int32_t>(slot * static_cast<size_t>(index)),
        probe.width, probe.height, stride, kShmFormat);
    if (!probe.buffers[index]) {
      std::fprintf(stderr, "wayland_probe: cannot allocate shm buffer %d\n", index);
      Cleanup(&probe);
      return 4;
    }
    wl_buffer_add_listener(probe.buffers[index], &kBufferListener, &probe.tags[index]);
  }

  probe.surface = wl_compositor_create_surface(probe.compositor);
  if (!probe.surface) {
    std::fprintf(stderr, "wayland_probe: cannot create wl_surface\n");
    Cleanup(&probe);
    return 4;
  }
  probe.xdg_surf = xdg_wm_base_get_xdg_surface(probe.wm_base, probe.surface);
  xdg_surface_add_listener(probe.xdg_surf, &kXdgSurfaceListener, &probe);
  probe.toplevel = xdg_surface_get_toplevel(probe.xdg_surf);
  xdg_toplevel_listener toplevel_listener = {};
  toplevel_listener.configure = OnToplevelConfigure;
  toplevel_listener.close = OnToplevelClose;
  xdg_toplevel_add_listener(probe.toplevel, &toplevel_listener, &probe);
  xdg_toplevel_set_title(probe.toplevel, "amelia-desktop-probe");
  xdg_toplevel_set_app_id(probe.toplevel, "org.amelia.desktop-probe");
  wl_surface_commit(probe.surface);

  int dispatched = Dispatch(&probe, timeout_ms);
  bool success = dispatched == 1 && Finished(&probe);
  if (success) {
    std::printf("wayland_probe: %d frame callbacks and shm buffer release received\n", probe.frames);
  } else if (!probe.configured) {
    std::fprintf(stderr, "wayland_probe: no xdg_surface configure within %d ms\n", timeout_ms);
  } else if (probe.frames < 2) {
    std::fprintf(stderr, "wayland_probe: only %d frame callbacks within %d ms\n", probe.frames, timeout_ms);
  } else {
    std::fprintf(stderr, "wayland_probe: no wl_buffer release for the committed shm buffer\n");
  }
  Cleanup(&probe);
  return success ? 0 : 1;
}
