// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ash/amelia_store/store_client.h"

#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <utility>

#include "base/environment.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/no_destructor.h"
#include "base/path_service.h"
#include "base/posix/eintr_wrapper.h"
#include "base/process/kill.h"
#include "base/process/launch.h"
#include "base/strings/string_util.h"
#include "base/synchronization/lock.h"
#include "base/task/bind_post_task.h"
#include "base/task/thread_pool.h"
#include "base/threading/platform_thread.h"
#include "base/time/time.h"
#include "base/values.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/gfx/codec/jpeg_codec.h"
#include "ui/gfx/codec/png_codec.h"

namespace ash::amelia_store {

namespace {

base::FilePath GetSocketPath() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  std::optional<std::string> xdg_cache = env->GetVar("XDG_CACHE_HOME");
  if (xdg_cache && !xdg_cache->empty()) {
    return base::FilePath(*xdg_cache).Append("amelia-shell/store.sock");
  }
  base::FilePath home;
  if (base::PathService::Get(base::DIR_HOME, &home)) {
    return home.Append(".cache/amelia-shell/store.sock");
  }
  return base::FilePath("/tmp/amelia-shell-store.sock");
}

int ConnectOrSpawnDaemon() {
  const base::FilePath sock_path = GetSocketPath();
  auto try_connect = [&sock_path]() -> int {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
      return -1;
    }
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    if (sock_path.value().size() >= sizeof(addr.sun_path)) {
      close(fd);
      return -1;
    }
    std::memcpy(addr.sun_path, sock_path.value().c_str(),
                sock_path.value().size() + 1);
    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0) {
      return fd;
    }
    close(fd);
    return -1;
  };

  int fd = try_connect();
  if (fd >= 0) {
    return fd;
  }

  // Serialize spawning so concurrent workers do not launch duplicate daemons.
  static base::NoDestructor<base::Lock> spawn_lock;
  base::AutoLock auto_lock(*spawn_lock);
  fd = try_connect();
  if (fd >= 0) {
    return fd;
  }

  // Spawn amelia-stored if not already running.
  base::LaunchOptions opts;
  opts.new_process_group = true;
  base::Process proc =
      base::LaunchProcess(std::vector<std::string>{"amelia-stored"}, opts);
  if (proc.IsValid()) {
    base::EnsureProcessGetsReaped(std::move(proc));
  }

  for (int i = 0; i < 20; ++i) {
    base::PlatformThread::Sleep(base::Milliseconds(100));
    fd = try_connect();
    if (fd >= 0) {
      return fd;
    }
  }
  return -1;
}

std::optional<base::DictValue> CallRpc(const std::string& method,
                                       base::DictValue params,
                                       int timeout_sec = 15) {
  int fd = ConnectOrSpawnDaemon();
  if (fd < 0) {
    return std::nullopt;
  }

  if (timeout_sec > 0) {
    timeval tv{};
    tv.tv_sec = timeout_sec;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
  }

  base::DictValue req;
  req.Set("jsonrpc", "2.0");
  req.Set("id", 1);
  req.Set("method", method);
  req.Set("params", std::move(params));

  std::string line;
  if (!base::JSONWriter::Write(req, &line)) {
    close(fd);
    return std::nullopt;
  }
  line.push_back('\n');

  size_t written = 0;
  while (written < line.size()) {
    ssize_t n = HANDLE_EINTR(
        write(fd, line.data() + written, line.size() - written));
    if (n <= 0) {
      close(fd);
      return std::nullopt;
    }
    written += static_cast<size_t>(n);
  }

  // Read lines until we get the response with "id": 1 (skipping notifications).
  std::string buf;
  char chunk[4096];
  while (true) {
    ssize_t n = HANDLE_EINTR(read(fd, chunk, sizeof(chunk)));
    if (n <= 0) {
      break;
    }
    buf.append(chunk, static_cast<size_t>(n));
    size_t nl = std::string::npos;
    while ((nl = buf.find('\n')) != std::string::npos) {
      std::string resp_line = buf.substr(0, nl);
      buf.erase(0, nl + 1);
      auto parsed = base::JSONReader::ReadDict(
          resp_line, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
      if (parsed && parsed->FindInt("id") == 1) {
        close(fd);
        return parsed;
      }
    }
  }

  close(fd);
  return std::nullopt;
}

StoreCatalogResult LoadCatalogOnWorker(bool force_refresh) {
  StoreCatalogResult out;
  base::DictValue params;
  params.Set("force_refresh", force_refresh);
  auto resp = CallRpc("catalog.list", std::move(params));
  if (!resp) {
    out.error = "Unable to connect to amelia-stored.";
    return out;
  }
  if (const base::DictValue* err = resp->FindDict("error")) {
    const std::string* msg = err->FindString("message");
    out.error = msg ? *msg : "RPC error";
    return out;
  }
  const base::DictValue* res = resp->FindDict("result");
  if (!res) {
    out.error = "Empty RPC result";
    return out;
  }

  if (const base::ListValue* providers = res->FindList("providers")) {
    for (const auto& item : *providers) {
      const base::DictValue* d = item.GetIfDict();
      if (!d) {
        continue;
      }
      StoreProviderInfo info;
      if (const std::string* s = d->FindString("id")) {
        info.id = *s;
      }
      if (const std::string* s = d->FindString("display_name")) {
        info.display_name = *s;
      }
      if (!info.id.empty()) {
        out.providers.push_back(std::move(info));
      }
    }
  }

  if (const base::ListValue* apps = res->FindList("apps")) {
    out.apps.reserve(apps->size());
    for (const auto& item : *apps) {
      const base::DictValue* d = item.GetIfDict();
      if (!d) {
        continue;
      }
      StoreAppEntry e;
      auto get_str = [d](const char* k) -> std::string {
        const std::string* s = d->FindString(k);
        return s ? *s : std::string();
      };
      e.app_id = get_str("app_id");
      e.name = get_str("name");
      e.summary = get_str("summary");
      e.description = get_str("description");
      e.developer = get_str("developer");
      e.source = get_str("source");
      e.package_name = get_str("package_name");
      e.icon_name = get_str("icon_name");
      e.icon_url = get_str("icon_url");
      e.version = get_str("version");
      e.desktop_id = get_str("desktop_id");
      e.installed = d->FindBool("installed").value_or(false);
      e.update_available = d->FindBool("update_available").value_or(false);

      if (const base::ListValue* cats = d->FindList("categories")) {
        for (const auto& c : *cats) {
          if (c.is_string()) {
            e.categories.push_back(c.GetString());
          }
        }
      }
      if (const base::ListValue* scs = d->FindList("screenshots")) {
        for (const auto& s : *scs) {
          if (s.is_string()) {
            e.screenshots.push_back(s.GetString());
          }
        }
      }
      if (!e.app_id.empty() && !e.name.empty()) {
        out.apps.push_back(std::move(e));
      }
    }
  }
  out.ok = true;
  return out;
}

gfx::ImageSkia FetchImageOnWorker(std::string url) {
  if (url.empty()) {
    return gfx::ImageSkia();
  }
  base::DictValue params;
  params.Set("url", url);
  auto resp = CallRpc("media.fetch", std::move(params));
  if (!resp) {
    return gfx::ImageSkia();
  }
  const base::DictValue* res = resp->FindDict("result");
  const std::string* path = res ? res->FindString("path") : nullptr;
  if (!path || path->empty()) {
    return gfx::ImageSkia();
  }
  std::optional<std::vector<uint8_t>> bytes =
      base::ReadFileToBytes(base::FilePath(*path));
  if (!bytes || bytes->empty()) {
    return gfx::ImageSkia();
  }
  SkBitmap bmp = gfx::PNGCodec::Decode(*bytes);
  if (bmp.isNull()) {
    bmp = gfx::JPEGCodec::Decode(*bytes);
  }
  if (bmp.isNull()) {
    return gfx::ImageSkia();
  }
  return gfx::ImageSkia::CreateFrom1xBitmap(bmp);
}

std::pair<bool, std::string> RunAppOpOnWorker(std::string method,
                                              std::string app_id) {
  base::DictValue params;
  params.Set("app_id", app_id);
  auto resp = CallRpc(method, std::move(params), /*timeout_sec=*/600);
  if (!resp) {
    return {false, "Failed to reach amelia-stored."};
  }
  if (const base::DictValue* err = resp->FindDict("error")) {
    const std::string* msg = err->FindString("message");
    return {false, msg ? *msg : "RPC error"};
  }
  const base::DictValue* res = resp->FindDict("result");
  bool ok = res ? res->FindBool("ok").value_or(false) : false;
  const std::string* msg = res ? res->FindString("message") : nullptr;
  return {ok, msg ? *msg : (ok ? "Done" : "Failed")};
}

}  // namespace

bool StoreAppEntry::IsGame() const {
  for (const auto& c : categories) {
    if (c == "Game" || base::EndsWith(c, "Game", base::CompareCase::SENSITIVE)) {
      return true;
    }
  }
  return false;
}

StoreCatalogResult::StoreCatalogResult() = default;
StoreCatalogResult::StoreCatalogResult(const StoreCatalogResult&) = default;
StoreCatalogResult::StoreCatalogResult(StoreCatalogResult&&) = default;
StoreCatalogResult& StoreCatalogResult::operator=(const StoreCatalogResult&) =
    default;
StoreCatalogResult& StoreCatalogResult::operator=(StoreCatalogResult&&) =
    default;
StoreCatalogResult::~StoreCatalogResult() = default;

StoreRpcClient::StoreRpcClient()
    : read_worker_(base::ThreadPool::CreateTaskRunner(
          {base::MayBlock(), base::TaskPriority::USER_VISIBLE})),
      op_worker_(base::ThreadPool::CreateSequencedTaskRunner(
          {base::MayBlock(), base::TaskPriority::USER_VISIBLE})) {}

StoreRpcClient::~StoreRpcClient() = default;

void StoreRpcClient::LoadCatalog(bool force_refresh, CatalogCallback callback) {
  read_worker_->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&LoadCatalogOnWorker, force_refresh),
      std::move(callback));
}

void StoreRpcClient::FetchImage(const std::string& url,
                                ImageCallback callback) {
  read_worker_->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&FetchImageOnWorker, url), std::move(callback));
}

void StoreRpcClient::InstallApp(const std::string& app_id,
                                OpCallback callback) {
  op_worker_->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&RunAppOpOnWorker, "app.install", app_id),
      base::BindOnce(
          [](OpCallback cb, std::pair<bool, std::string> res) {
            std::move(cb).Run(res.first, std::move(res.second));
          },
          std::move(callback)));
}

void StoreRpcClient::UninstallApp(const std::string& app_id,
                                  OpCallback callback) {
  op_worker_->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&RunAppOpOnWorker, "app.uninstall", app_id),
      base::BindOnce(
          [](OpCallback cb, std::pair<bool, std::string> res) {
            std::move(cb).Run(res.first, std::move(res.second));
          },
          std::move(callback)));
}

void StoreRpcClient::LaunchApp(const std::string& app_id) {
  op_worker_->PostTask(FROM_HERE,
                       base::BindOnce(
                           [](std::string id) {
                             base::DictValue params;
                             params.Set("app_id", id);
                             CallRpc("app.launch", std::move(params));
                           },
                           app_id));
}

}  // namespace ash::amelia_store
