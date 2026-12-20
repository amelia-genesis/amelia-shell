#include "ash/amelia_store/store_client.h"

#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <string_view>
#include <utility>

#include "ash/amelia_store/store_appstream_provider.h"
#include "base/command_line.h"
#include "base/containers/span.h"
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
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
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

base::FilePath GetMediaCacheDir() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  std::optional<std::string> xdg_cache = env->GetVar("XDG_CACHE_HOME");
  base::FilePath base_dir;
  if (xdg_cache && !xdg_cache->empty()) {
    base_dir = base::FilePath(*xdg_cache);
  } else if (!base::PathService::Get(base::DIR_HOME, &base_dir)) {
    base_dir = base::FilePath("/tmp");
  } else {
    base_dir = base_dir.Append(".cache");
  }
  return base_dir.Append("amelia-shell/store-media");
}

std::string HashUrl(const std::string& url) {
  uint64_t h = 14695981039346656037ULL;
  for (unsigned char c : url) {
    h ^= c;
    h *= 1099511628211ULL;
  }
  return base::HexEncode(base::byte_span_from_ref(h));
}

bool IsSafeToken(const std::string& token) {
  if (token.empty() || token.size() > 160 || token[0] == '-') {
    return false;
  }
  for (char c : token) {
    if (!base::IsAsciiAlpha(c) && !base::IsAsciiDigit(c) && c != '.' &&
        c != '-' && c != '_' && c != '+' && c != ':') {
      return false;
    }
  }
  return true;
}

bool IsSafeRemoteUrl(const std::string& url) {
  if (url.size() > 1024 ||
      (!url.starts_with("https://") && !url.starts_with("http://"))) {
    return false;
  }
  for (unsigned char c : url) {
    if (c <= 32 || c == '"' || c == '\'' || c == '<' || c == '>' ||
        c == '\\') {
      return false;
    }
  }
  return true;
}

std::string FindStoreDaemonBinary() {
  constexpr std::array<const char*, 4> kPaths = {
      "/usr/lib/amelia-store/amelia-stored",
      "/usr/libexec/amelia-stored",
      "/usr/bin/amelia-stored",
      "/usr/local/bin/amelia-stored",
  };
  for (const char* p : kPaths) {
    if (base::PathExists(base::FilePath(p))) {
      return p;
    }
  }
  return "";
}

int ConnectOrSpawnDaemon() {
  const base::FilePath sock_path = GetSocketPath();
  auto try_connect = [&sock_path]() -> int {
    if (!base::PathExists(sock_path)) {
      return -1;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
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

  std::string daemon_bin = FindStoreDaemonBinary();
  if (daemon_bin.empty()) {
    return -1;
  }

  static base::NoDestructor<base::Lock> spawn_lock;
  base::AutoLock auto_lock(*spawn_lock);
  fd = try_connect();
  if (fd >= 0) {
    return fd;
  }

  static base::TimeTicks last_spawn_attempt;
  const base::TimeTicks now = base::TimeTicks::Now();
  if (!last_spawn_attempt.is_null() &&
      (now - last_spawn_attempt) < base::Seconds(10)) {
    return -1;
  }
  last_spawn_attempt = now;

  base::LaunchOptions opts;
  opts.new_process_group = true;
  base::Process proc =
      base::LaunchProcess(std::vector<std::string>{daemon_bin}, opts);
  if (!proc.IsValid()) {
    return -1;
  }
  base::EnsureProcessGetsReaped(std::move(proc));

  for (int i = 0; i < 6; ++i) {
    base::PlatformThread::Sleep(base::Milliseconds(80));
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
        send(fd, line.data() + written, line.size() - written, MSG_NOSIGNAL));
    if (n <= 0) {
      close(fd);
      return std::nullopt;
    }
    written += static_cast<size_t>(n);
  }

  constexpr size_t kMaxRpcResponseBytes = 8 * 1024 * 1024;
  std::string buf;
  char chunk[4096];
  while (true) {
    ssize_t n = HANDLE_EINTR(read(fd, chunk, sizeof(chunk)));
    if (n <= 0) {
      break;
    }
    if (buf.size() + static_cast<size_t>(n) > kMaxRpcResponseBytes) {
      close(fd);
      return std::nullopt;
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

StoreCatalogResult BuildEmergencyCuratedFallback() {
  StoreCatalogResult out;
  out.ok = true;
  out.providers.push_back({"apt", GetDistroPackageRepoLabel()});
  struct CuratedItem {
    const char* pkg;
    const char* name;
    const char* summary;
    const char* developer;
    const char* category;
    const char* icon;
    const char* desktop_id;
  };
  constexpr std::array<CuratedItem, 6> kEmergency = {{
      {"firefox-esr", "Firefox ESR", "Fast, private open-source web browser",
       "Mozilla", "Network", "firefox-esr", "firefox-esr.desktop"},
      {"vlc", "VLC Media Player", "Play almost any audio or video format",
       "VideoLAN", "AudioVideo", "vlc", "vlc.desktop"},
      {"gimp", "GIMP", "Create images and edit photographs", "The GIMP Team",
       "Graphics", "gimp", "gimp.desktop"},
      {"inkscape", "Inkscape", "Vector graphics editor", "Inkscape Project",
       "Graphics", "org.inkscape.Inkscape", "org.inkscape.Inkscape.desktop"},
      {"libreoffice", "LibreOffice", "Complete open-source office suite",
       "The Document Foundation", "Office", "libreoffice-startcenter",
       "libreoffice-startcenter.desktop"},
      {"nautilus", "Files", "Manage and organize files", "GNOME", "System",
       "org.gnome.Nautilus", "org.gnome.Nautilus.desktop"},
  }};
  for (const auto& item : kEmergency) {
    StoreAppEntry e;
    e.app_id = std::string("apt:") + item.pkg;
    e.name = item.name;
    e.summary = item.summary;
    e.description = item.summary;
    e.developer = item.developer;
    e.source = "apt";
    e.package_name = item.pkg;
    e.categories = {item.category};
    e.icon_name = item.icon;
    e.icon_url = ResolveLocalPngIconUrl(item.icon);
    e.desktop_id = item.desktop_id;
    e.version = GetDistroPackageRepoLabel();
    out.apps.push_back(std::move(e));
  }
  return out;
}

void ApplyStoreLaunchEnv(base::LaunchOptions* options) {
  if (!options) {
    return;
  }
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  if (auto child_wayland = env->GetVar("AMELIA_CHILD_WAYLAND_DISPLAY");
      child_wayland && !child_wayland->empty()) {
    options->environment["WAYLAND_DISPLAY"] = *child_wayland;
  } else if (auto cur_wayland = env->GetVar("WAYLAND_DISPLAY");
             !cur_wayland || cur_wayland->empty()) {
    std::string exo_socket =
        base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
            "wayland-server-socket");
    options->environment["WAYLAND_DISPLAY"] =
        exo_socket.empty() ? "wayland-0" : exo_socket;
  }
  if (auto child_display = env->GetVar("AMELIA_CHILD_DISPLAY");
      child_display && !child_display->empty()) {
    options->environment["DISPLAY"] = *child_display;
  }
  options->environment["GSETTINGS_BACKEND"] = "keyfile";
  if (auto gsk = env->GetVar("GSK_RENDERER"); !gsk || gsk->empty()) {
    options->environment["GSK_RENDERER"] = "gl";
  }
  if (auto gtk_theme = env->GetVar("GTK_THEME");
      !gtk_theme || gtk_theme->empty()) {
    options->environment["GTK_THEME"] = "Amelia-MD3";
  }
  base::FilePath cfg_dir;
  if (auto cfg = env->GetVar("XDG_CONFIG_HOME"); cfg && !cfg->empty()) {
    cfg_dir = base::FilePath(*cfg);
  } else if (base::PathService::Get(base::DIR_HOME, &cfg_dir)) {
    cfg_dir = cfg_dir.Append(".config");
  }
  if (!cfg_dir.empty()) {
    base::FilePath fc_file =
        cfg_dir.Append("amelia-shell").Append("fontconfig").Append("fonts.conf");
    if (base::PathExists(fc_file)) {
      options->environment["FONTCONFIG_FILE"] = fc_file.value();
    }
  }
}

StoreCatalogResult LoadCatalogOnWorker(bool force_refresh) {
  base::DictValue params;
  params.Set("force_refresh", force_refresh);
  auto resp = CallRpc("catalog.list", std::move(params));
  if (resp) {
    if (const base::DictValue* res = resp->FindDict("result")) {
      StoreCatalogResult out;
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
          if (!info.id.empty() && info.id != "desktop") {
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
          e.license = get_str("license");
          e.homepage_url = get_str("homepage_url");
          e.source = get_str("source");
          e.package_name = get_str("package_name");
          e.icon_name = get_str("icon_name");
          e.icon_url = get_str("icon_url");
          e.version = get_str("version");
          e.desktop_id = get_str("desktop_id");
          e.installed = d->FindBool("installed").value_or(false);
          e.update_available = d->FindBool("update_available").value_or(false);
          e.featured = d->FindBool("featured").value_or(false);
          if (e.source == "desktop") {
            continue;
          }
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
      if (!out.apps.empty()) {
        out.ok = true;
        return out;
      }
    }
  }

  StoreCatalogResult local = LoadLocalAppStreamCatalog(force_refresh);
  if (!local.apps.empty()) {
    return local;
  }
  return BuildEmergencyCuratedFallback();
}

gfx::ImageSkia DecodeImageFile(const base::FilePath& path) {
  std::string raw;
  if (!base::ReadFileToStringWithMaxSize(path, &raw, 16 * 1024 * 1024) ||
      raw.empty()) {
    return gfx::ImageSkia();
  }
  base::span<const uint8_t> bytes = base::as_byte_span(raw);
  SkBitmap bmp = gfx::PNGCodec::Decode(bytes);
  if (bmp.isNull()) {
    bmp = gfx::JPEGCodec::Decode(bytes);
  }
  if (bmp.isNull()) {
    return gfx::ImageSkia();
  }
  return gfx::ImageSkia::CreateFrom1xBitmap(bmp);
}

gfx::ImageSkia FetchImageOnWorker(std::string url) {
  if (url.empty()) {
    return gfx::ImageSkia();
  }
  if (url.starts_with("file://")) {
    return DecodeImageFile(base::FilePath(url.substr(7)));
  }
  base::DictValue params;
  params.Set("url", url);
  auto resp = CallRpc("media.fetch", std::move(params));
  if (resp) {
    const base::DictValue* res = resp->FindDict("result");
    const std::string* path = res ? res->FindString("path") : nullptr;
    if (path && !path->empty()) {
      return DecodeImageFile(base::FilePath(*path));
    }
  }
  if (!IsSafeRemoteUrl(url) ||
      !base::PathExists(base::FilePath("/usr/bin/curl"))) {
    return gfx::ImageSkia();
  }
  base::FilePath cache_dir = GetMediaCacheDir();
  if (!base::CreateDirectory(cache_dir)) {
    return gfx::ImageSkia();
  }
  base::FilePath cached_file = cache_dir.Append(HashUrl(url));
  if (base::PathExists(cached_file)) {
    gfx::ImageSkia existing = DecodeImageFile(cached_file);
    if (!existing.isNull()) {
      return existing;
    }
  }
  base::FilePath tmp_file = cached_file.AddExtension(".tmp");
  std::string out;
  bool ok = base::GetAppOutput(
      {"/usr/bin/curl", "-fsSL", "--max-time", "8", "-A", "amelia-store/1.0",
       "-o", tmp_file.value(), url},
      &out);
  if (!ok || !base::PathExists(tmp_file)) {
    base::DeleteFile(tmp_file);
    return gfx::ImageSkia();
  }
  base::ReplaceFile(tmp_file, cached_file, nullptr);
  return DecodeImageFile(cached_file);
}

std::pair<bool, std::string> RunLocalAppOp(const std::string& method,
                                           const std::string& app_id) {
  std::string out;
  if (method == "catalog.refresh") {
    bool any_ok = false;
    if (base::PathExists(base::FilePath("/usr/bin/flatpak"))) {
      if (base::GetAppOutputAndError(
              {"flatpak", "update", "--appstream", "-y"}, &out)) {
        any_ok = true;
      }
    }
    if (base::GetAppOutputAndError(
            {"pkexec", "env", "DEBIAN_FRONTEND=noninteractive", "apt-get",
             "update"},
            &out)) {
      any_ok = true;
    }
    InvalidateLocalAppStreamCatalogCache();
    return {any_ok, any_ok ? "Metadata refreshed"
                           : "Could not refresh all package metadata"};
  }

  if (method == "app.update_all") {
    bool apt_ok = true;
    bool fp_ok = true;
    if (base::GetAppOutput({"apt", "list", "--upgradable"}, &out) &&
        out.find('/') != std::string::npos) {
      apt_ok = base::GetAppOutputAndError(
          {"pkexec", "env", "DEBIAN_FRONTEND=noninteractive", "apt-get", "-o",
           "Dpkg::Options::=--force-confdef", "-o",
           "Dpkg::Options::=--force-confold", "upgrade", "-y"},
          &out);
    }
    if (base::PathExists(base::FilePath("/usr/bin/flatpak"))) {
      fp_ok = base::GetAppOutputAndError(
          {"flatpak", "update", "--noninteractive", "-y"}, &out);
    }
    InvalidateLocalAppStreamCatalogCache();
    bool ok = apt_ok && fp_ok;
    return {ok, ok ? "All packages updated" : "Some updates failed"};
  }

  const bool is_install = (method == "app.install");
  const bool is_update = (method == "app.update");
  if (app_id.starts_with("apt:")) {
    std::string pkg = app_id.substr(4);
    if (!IsSafeToken(pkg)) {
      return {false, "Invalid APT package name."};
    }
    std::vector<std::string> argv = {
        "pkexec", "env", "DEBIAN_FRONTEND=noninteractive",
        "apt-get", "-o", "Dpkg::Options::=--force-confdef",
        "-o", "Dpkg::Options::=--force-confold"};
    if (is_update) {
      argv.push_back("install");
      argv.push_back("--only-upgrade");
    } else {
      argv.push_back(is_install ? "install" : "remove");
    }
    argv.push_back("-y");
    argv.push_back(pkg);
    bool ok = base::GetAppOutputAndError(argv, &out);
    if (ok) {
      InvalidateLocalAppStreamCatalogCache();
    }
    return {ok, ok ? (is_update ? "Updated " + pkg
                                : (is_install ? "Installed " + pkg
                                              : "Removed " + pkg))
                   : "APT operation failed. Check authentication or network."};
  }
  if (app_id.starts_with("flatpak:")) {
    std::string id = app_id.substr(8);
    if (!IsSafeToken(id)) {
      return {false, "Invalid Flatpak ID."};
    }
    std::vector<std::string> argv = {
        "flatpak",
        is_update ? "update" : (is_install ? "install" : "uninstall"),
        "--noninteractive", "-y", id};
    bool ok = base::GetAppOutputAndError(argv, &out);
    if (ok) {
      InvalidateLocalAppStreamCatalogCache();
    }
    return {ok, ok ? (is_update ? "Updated " + id
                                : (is_install ? "Installed " + id
                                              : "Removed " + id))
                   : "Flatpak operation failed."};
  }
  return {false, "Unsupported package source."};
}

std::pair<bool, std::string> RunAppOpOnWorker(std::string method,
                                              std::string app_id) {
  base::DictValue params;
  params.Set("app_id", app_id);
  auto resp = CallRpc(method, std::move(params), 600);
  if (!resp) {
    return RunLocalAppOp(method, app_id);
  }
  if (const base::DictValue* err = resp->FindDict("error")) {
    const std::string* msg = err->FindString("message");
    return {false, msg ? *msg : "RPC error"};
  }
  const base::DictValue* res = resp->FindDict("result");
  bool ok = res ? res->FindBool("ok").value_or(false) : false;
  const std::string* msg = res ? res->FindString("message") : nullptr;
  if (ok) {
    InvalidateLocalAppStreamCatalogCache();
  }
  return {ok, msg ? *msg : (ok ? "Done" : "Failed")};
}

}

std::string GetDistroPackageRepoLabel() {
  static const std::string* cached_label = []() {
    std::string contents;
    if (base::ReadFileToString(base::FilePath("/etc/os-release"), &contents)) {
      for (const std::string& line :
           base::SplitString(contents, "\n", base::TRIM_WHITESPACE,
                             base::SPLIT_WANT_NONEMPTY)) {
        constexpr std::string_view kPrefix = "NAME=";
        if (!base::StartsWith(line, kPrefix)) {
          continue;
        }
        std::string name = line.substr(kPrefix.size());
        if (name.size() >= 2 &&
            ((name.front() == '"' && name.back() == '"') ||
             (name.front() == '\'' && name.back() == '\''))) {
          name = name.substr(1, name.size() - 2);
        }
        if (!name.empty()) {
          return new std::string(std::move(name));
        }
      }
    }
    return new std::string("System Packages");
  }();
  return *cached_label;
}

StoreAppEntry::StoreAppEntry() = default;
StoreAppEntry::StoreAppEntry(const StoreAppEntry&) = default;
StoreAppEntry::StoreAppEntry(StoreAppEntry&&) = default;
StoreAppEntry& StoreAppEntry::operator=(const StoreAppEntry&) = default;
StoreAppEntry& StoreAppEntry::operator=(StoreAppEntry&&) = default;
StoreAppEntry::~StoreAppEntry() = default;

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

void StoreRpcClient::UpdateApp(const std::string& app_id, OpCallback callback) {
  op_worker_->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&RunAppOpOnWorker, "app.update", app_id),
      base::BindOnce(
          [](OpCallback cb, std::pair<bool, std::string> res) {
            std::move(cb).Run(res.first, std::move(res.second));
          },
          std::move(callback)));
}

void StoreRpcClient::UpdateAll(OpCallback callback) {
  op_worker_->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&RunAppOpOnWorker, "app.update_all", ""),
      base::BindOnce(
          [](OpCallback cb, std::pair<bool, std::string> res) {
            std::move(cb).Run(res.first, std::move(res.second));
          },
          std::move(callback)));
}

void StoreRpcClient::RefreshMetadata(OpCallback callback) {
  op_worker_->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&RunAppOpOnWorker, "catalog.refresh", ""),
      base::BindOnce(
          [](OpCallback cb, std::pair<bool, std::string> res) {
            std::move(cb).Run(res.first, std::move(res.second));
          },
          std::move(callback)));
}

void StoreRpcClient::LaunchApp(const std::string& app_id,
                               const std::string& desktop_id) {
  read_worker_->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](std::string id, std::string desk) {
            base::DictValue params;
            params.Set("app_id", id);
            if (CallRpc("app.launch", std::move(params)).has_value()) {
              return;
            }
            base::LaunchOptions opts;
            opts.new_process_group = true;
            ApplyStoreLaunchEnv(&opts);
            std::vector<std::string> argv;
            if (id.starts_with("flatpak:")) {
              std::string fp = id.substr(8);
              if (IsSafeToken(fp)) {
                argv = {"flatpak", "run", fp};
              }
            } else if (id.starts_with("apt:")) {
              std::string target =
                  !desk.empty() ? desk : id.substr(4) + ".desktop";
              if (IsSafeToken(target)) {
                argv = {"gtk-launch", "--", target};
              }
            } else if (!desk.empty() && IsSafeToken(desk)) {
              argv = {"gtk-launch", "--", desk};
            }
            if (!argv.empty()) {
              base::Process proc = base::LaunchProcess(argv, opts);
              if (proc.IsValid()) {
                base::EnsureProcessGetsReaped(std::move(proc));
              }
            }
          },
          app_id, desktop_id));
}

}
