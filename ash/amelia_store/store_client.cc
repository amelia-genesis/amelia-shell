#include "ash/amelia_store/store_client.h"

#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <map>
#include <set>
#include <utility>

#include "base/command_line.h"
#include "base/containers/span.h"
#include "base/environment.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/no_destructor.h"
#include "base/path_service.h"
#include "base/posix/eintr_wrapper.h"
#include "base/process/kill.h"
#include "base/process/launch.h"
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

bool IsSafeToken(const std::string& token) {
  if (token.empty() || token.size() > 128 || token[0] == '-') {
    return false;
  }
  for (char c : token) {
    if (!base::IsAsciiAlpha(c) && !base::IsAsciiDigit(c) && c != '.' &&
        c != '-' && c != '_' && c != '+') {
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

  constexpr size_t kMaxRpcResponseBytes = 4 * 1024 * 1024;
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

std::string ResolveLocalPngIconUrl(const std::string& icon_name) {
  if (icon_name.empty()) {
    return "";
  }
  if (icon_name[0] == '/') {
    if (base::PathExists(base::FilePath(icon_name)) &&
        base::EndsWith(base::ToLowerASCII(icon_name), ".png")) {
      return "file://" + icon_name;
    }
    return "";
  }
  if (icon_name.find('/') != std::string::npos ||
      icon_name.find('\\') != std::string::npos ||
      icon_name.find("..") != std::string::npos) {
    return "";
  }
  constexpr std::array<const char*, 9> kIconDirs = {
      "/usr/share/icons/hicolor/128x128/apps",
      "/usr/share/icons/hicolor/64x64/apps",
      "/usr/share/icons/hicolor/48x48/apps",
      "/usr/share/icons/Papirus/64x64/apps",
      "/usr/share/icons/Papirus/48x48/apps",
      "/usr/share/pixmaps",
      "/var/lib/flatpak/exports/share/icons/hicolor/128x128/apps",
      "/var/lib/flatpak/exports/share/icons/hicolor/64x64/apps",
      "/usr/share/icons/Adwaita/64x64/apps",
  };
  for (const char* dir : kIconDirs) {
    base::FilePath candidate = base::FilePath(dir).Append(icon_name + ".png");
    if (base::PathExists(candidate)) {
      return "file://" + candidate.value();
    }
  }
  return "";
}

std::map<std::string, std::string> QueryInstalledDpkgVersions() {
  std::map<std::string, std::string> installed;
  std::string out;
  if (!base::GetAppOutput(
          {"dpkg-query", "-W", "-f=${Status}\t${Package}\t${Version}\n"},
          &out)) {
    return installed;
  }
  for (std::string_view line :
       base::SplitStringPiece(out, "\n", base::TRIM_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    auto parts = base::SplitStringPiece(line, "\t", base::KEEP_WHITESPACE,
                                        base::SPLIT_WANT_ALL);
    if (parts.size() >= 3 &&
        parts[0].find("install ok installed") != std::string_view::npos) {
      installed[std::string(parts[1])] = std::string(parts[2]);
    }
  }
  return installed;
}

std::set<std::string> QueryUpgradableAptPackages() {
  std::set<std::string> upgradable;
  std::string out;
  if (!base::GetAppOutput({"apt", "list", "--upgradable"}, &out)) {
    return upgradable;
  }
  for (std::string_view line :
       base::SplitStringPiece(out, "\n", base::TRIM_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    size_t slash = line.find('/');
    if (slash != std::string_view::npos && slash > 0) {
      upgradable.emplace(line.substr(0, slash));
    }
  }
  return upgradable;
}

struct CuratedAptApp {
  const char* pkg;
  const char* name;
  const char* summary;
  const char* developer;
  const char* category;
  const char* icon;
  const char* desktop_id;
};

constexpr std::array<CuratedAptApp, 20> kCuratedAptApps = {{
    {"firefox-esr", "Firefox ESR", "Fast, private open-source web browser",
     "Mozilla", "Network", "firefox-esr", "firefox-esr.desktop"},
    {"vlc", "VLC Media Player", "Play almost any audio or video format",
     "VideoLAN", "AudioVideo", "vlc", "vlc.desktop"},
    {"gimp", "GIMP", "Create images and edit photographs", "The GIMP Team",
     "Graphics", "gimp", "gimp.desktop"},
    {"inkscape", "Inkscape", "Vector graphics editor for SVG illustration",
     "Inkscape Project", "Graphics", "org.inkscape.Inkscape",
     "org.inkscape.Inkscape.desktop"},
    {"obs-studio", "OBS Studio", "Live streaming and screen recording",
     "OBS Project", "AudioVideo", "com.obsproject.Studio",
     "com.obsproject.Studio.desktop"},
    {"libreoffice", "LibreOffice", "Complete open-source office suite",
     "The Document Foundation", "Office", "libreoffice-startcenter",
     "libreoffice-startcenter.desktop"},
    {"audacity", "Audacity", "Multi-track audio editor and recorder",
     "Audacity Team", "AudioVideo", "audacity", "audacity.desktop"},
    {"blender", "Blender", "3D modeling, animation, and rendering suite",
     "Blender Foundation", "Graphics", "blender", "blender.desktop"},
    {"kdenlive", "Kdenlive", "Non-linear video editor", "KDE", "AudioVideo",
     "kdenlive", "org.kde.kdenlive.desktop"},
    {"qbittorrent", "qBittorrent", "Lightweight BitTorrent client",
     "qBittorrent Project", "Network", "qbittorrent",
     "org.qbittorrent.qBittorrent.desktop"},
    {"keepassxc", "KeePassXC", "Offline cross-platform password manager",
     "KeePassXC Team", "Utility", "keepassxc",
     "org.keepassxc.KeePassXC.desktop"},
    {"thunderbird", "Thunderbird", "Email, calendar, and contacts client",
     "MZLA Technologies", "Office", "thunderbird", "thunderbird.desktop"},
    {"neovim", "Neovim", "Hyperextensible Vim-based text editor",
     "Neovim Contributors", "Development", "nvim", "nvim.desktop"},
    {"geany", "Geany", "Fast and lightweight code editor and IDE",
     "Geany Team", "Development", "geany", "geany.desktop"},
    {"gparted", "GParted", "Disk partition editor", "GNOME", "System",
     "gparted", "gparted.desktop"},
    {"foot", "Foot Terminal", "Fast, lightweight Wayland terminal emulator",
     "Codeberg / dnkl", "Development", "foot", "foot.desktop"},
    {"supertuxkart", "SuperTuxKart", "3D open-source kart racing game",
     "SuperTuxKart Team", "Game", "supertuxkart", "supertuxkart.desktop"},
    {"0ad", "0 A.D.", "Real-time strategy game of ancient warfare",
     "Wildfire Games", "Game", "0ad", "0ad.desktop"},
    {"wesnoth", "Battle for Wesnoth", "Turn-based tactical fantasy strategy",
     "Wesnoth Team", "Game", "wesnoth-icon", "wesnoth.desktop"},
    {"luanti", "Luanti (Minetest)", "Open-source voxel sandbox game engine",
     "Luanti Team", "Game", "luanti", "net.minetest.Minetest.desktop"},
}};

std::string LookupCuratedAptDesktopId(const std::string& pkg) {
  for (const CuratedAptApp& item : kCuratedAptApps) {
    if (pkg == item.pkg && item.desktop_id && *item.desktop_id) {
      return item.desktop_id;
    }
  }
  return pkg + ".desktop";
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

StoreCatalogResult LoadLocalFallbackCatalog() {
  StoreCatalogResult out;
  out.ok = true;
  out.providers.push_back({"apt", "Debian APT"});
  out.providers.push_back({"desktop", "System"});

  const bool has_flatpak =
      base::PathExists(base::FilePath("/usr/bin/flatpak"));
  if (has_flatpak) {
    out.providers.push_back({"flatpak", "Flatpak"});
  }

  std::map<std::string, std::string> dpkg_installed =
      QueryInstalledDpkgVersions();
  std::set<std::string> apt_upgradable = QueryUpgradableAptPackages();

  std::set<std::string> seen_desktop_ids;
  for (const CuratedAptApp& item : kCuratedAptApps) {
    StoreAppEntry e;
    e.app_id = std::string("apt:") + item.pkg;
    e.name = item.name;
    e.summary = item.summary;
    e.description = std::string(item.summary) +
                    "\n\nManaged via Debian APT package `" + item.pkg + "`.";
    e.developer = item.developer;
    e.source = "apt";
    e.package_name = item.pkg;
    e.categories = {item.category};
    e.icon_name = item.icon;
    e.icon_url = ResolveLocalPngIconUrl(item.icon);
    e.desktop_id = item.desktop_id;
    auto it = dpkg_installed.find(item.pkg);
    if (it != dpkg_installed.end()) {
      e.installed = true;
      e.version = it->second;
    } else {
      e.version = "Debian repo";
    }
    e.update_available = apt_upgradable.count(item.pkg) > 0;
    if (e.installed && !e.desktop_id.empty()) {
      seen_desktop_ids.insert(e.desktop_id);
    }
    out.apps.push_back(std::move(e));
  }

  if (has_flatpak) {
    std::string fp_out;
    if (base::GetAppOutput(
            {"flatpak", "list", "--app", "--columns=application,name,version"},
            &fp_out)) {
      for (std::string_view line :
           base::SplitStringPiece(fp_out, "\n", base::TRIM_WHITESPACE,
                                  base::SPLIT_WANT_NONEMPTY)) {
        auto cols = base::SplitStringPiece(line, "\t", base::KEEP_WHITESPACE,
                                           base::SPLIT_WANT_ALL);
        if (cols.size() < 2 || cols[0].empty()) {
          continue;
        }
        StoreAppEntry e;
        e.app_id = "flatpak:" + std::string(cols[0]);
        e.package_name = std::string(cols[0]);
        e.name = std::string(cols[1]);
        e.summary = "Installed Flatpak application";
        e.description = "Sandboxed Flatpak application (" + e.package_name + ")";
        e.developer = "Flatpak";
        e.source = "flatpak";
        e.version = cols.size() >= 3 ? std::string(cols[2]) : "";
        e.categories = {"Utility"};
        e.icon_name = e.package_name;
        e.icon_url = ResolveLocalPngIconUrl(e.package_name);
        e.installed = true;
        out.apps.push_back(std::move(e));
      }
    }
  }

  std::vector<base::FilePath> desktop_dirs;
  base::FilePath home;
  if (base::PathService::Get(base::DIR_HOME, &home)) {
    desktop_dirs.push_back(home.Append(".local/share/applications"));
  }
  desktop_dirs.push_back(base::FilePath("/usr/share/applications"));
  for (const base::FilePath& dir : desktop_dirs) {
    if (!base::DirectoryExists(dir)) {
      continue;
    }
    base::FileEnumerator fe(dir, false, base::FileEnumerator::FILES,
                            "*.desktop");
    for (base::FilePath p = fe.Next(); !p.empty(); p = fe.Next()) {
      std::string filename = p.BaseName().value();
      if (!seen_desktop_ids.insert(filename).second) {
        continue;
      }
      std::string raw;
      if (!base::ReadFileToString(p, &raw)) {
        continue;
      }
      bool in_entry = false;
      bool no_display = false;
      bool is_app = false;
      std::string name;
      std::string comment;
      std::string icon;
      std::string cats;
      for (std::string_view line :
           base::SplitStringPiece(raw, "\n", base::TRIM_WHITESPACE,
                                  base::SPLIT_WANT_NONEMPTY)) {
        if (line.front() == '#') {
          continue;
        }
        if (line.front() == '[') {
          in_entry = (line == "[Desktop Entry]");
          continue;
        }
        if (!in_entry) {
          continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string_view::npos) {
          continue;
        }
        std::string_view k = line.substr(0, eq);
        std::string_view v = line.substr(eq + 1);
        if (k == "Type" && v == "Application") {
          is_app = true;
        } else if ((k == "NoDisplay" || k == "Hidden") && v == "true") {
          no_display = true;
        } else if (k == "Name" && name.empty()) {
          name = std::string(v);
        } else if (k == "Comment" && comment.empty()) {
          comment = std::string(v);
        } else if (k == "Icon" && icon.empty()) {
          icon = std::string(v);
        } else if (k == "Categories" && cats.empty()) {
          cats = std::string(v);
        }
      }
      if (!is_app || no_display || name.empty()) {
        continue;
      }
      StoreAppEntry e;
      e.app_id = "desktop:" + filename;
      e.name = name;
      e.summary = comment.empty() ? "Installed desktop application" : comment;
      e.description = e.summary;
      e.developer = "System";
      e.source = "desktop";
      e.desktop_id = filename;
      e.icon_name = icon;
      e.icon_url = ResolveLocalPngIconUrl(icon);
      e.installed = true;
      for (std::string_view c :
           base::SplitStringPiece(cats, ";", base::TRIM_WHITESPACE,
                                  base::SPLIT_WANT_NONEMPTY)) {
        e.categories.emplace_back(c);
      }
      if (e.categories.empty()) {
        e.categories.push_back("Utility");
      }
      out.apps.push_back(std::move(e));
    }
  }

  return out;
}

StoreCatalogResult LoadCatalogOnWorker(bool force_refresh) {
  StoreCatalogResult out;
  base::DictValue params;
  params.Set("force_refresh", force_refresh);
  auto resp = CallRpc("catalog.list", std::move(params));
  if (!resp) {
    return LoadLocalFallbackCatalog();
  }
  if (const base::DictValue* err = resp->FindDict("error")) {
    const std::string* msg = err->FindString("message");
    out.error = msg ? *msg : "RPC error";
    return out;
  }
  const base::DictValue* res = resp->FindDict("result");
  if (!res) {
    return LoadLocalFallbackCatalog();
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
  if (!resp) {
    return gfx::ImageSkia();
  }
  const base::DictValue* res = resp->FindDict("result");
  const std::string* path = res ? res->FindString("path") : nullptr;
  if (!path || path->empty()) {
    return gfx::ImageSkia();
  }
  return DecodeImageFile(base::FilePath(*path));
}

std::pair<bool, std::string> RunLocalAppOp(const std::string& method,
                                           const std::string& app_id) {
  const bool is_install = (method == "app.install");
  std::string out;
  if (app_id.starts_with("apt:")) {
    std::string pkg = app_id.substr(4);
    if (!IsSafeToken(pkg)) {
      return {false, "Invalid APT package name."};
    }
    bool ok = base::GetAppOutputAndError(
        {"pkexec", "env", "DEBIAN_FRONTEND=noninteractive", "apt-get", "-o",
         "Dpkg::Options::=--force-confdef", "-o",
         "Dpkg::Options::=--force-confold",
         is_install ? "install" : "remove", "-y", pkg},
        &out);
    return {ok, ok ? (is_install ? "Installed " + pkg : "Removed " + pkg)
                   : "APT operation failed. Check polkit/network."};
  }
  if (app_id.starts_with("flatpak:")) {
    std::string id = app_id.substr(8);
    if (!IsSafeToken(id)) {
      return {false, "Invalid Flatpak ID."};
    }
    bool ok = base::GetAppOutputAndError(
        {"flatpak", is_install ? "install" : "uninstall", "--noninteractive",
         "-y", id},
        &out);
    return {ok, ok ? (is_install ? "Installed " + id : "Removed " + id)
                   : "Flatpak operation failed."};
  }
  return {false, "Manage system apps via Debian APT."};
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
  return {ok, msg ? *msg : (ok ? "Done" : "Failed")};
}

}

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
  read_worker_->PostTask(
      FROM_HERE,
      base::BindOnce(
          [](std::string id) {
            base::DictValue params;
            params.Set("app_id", id);
            if (CallRpc("app.launch", std::move(params)).has_value()) {
              return;
            }
            base::LaunchOptions opts;
            opts.new_process_group = true;
            ApplyStoreLaunchEnv(&opts);
            std::vector<std::string> argv;
            if (id.starts_with("desktop:")) {
              std::string desktop_id = id.substr(8);
              if (IsSafeToken(desktop_id)) {
                argv = {"gtk-launch", "--", desktop_id};
              }
            } else if (id.starts_with("flatpak:")) {
              std::string fp = id.substr(8);
              if (IsSafeToken(fp)) {
                argv = {"flatpak", "run", fp};
              }
            } else if (id.starts_with("apt:")) {
              std::string pkg = id.substr(4);
              if (IsSafeToken(pkg)) {
                std::string desktop_id = LookupCuratedAptDesktopId(pkg);
                if (IsSafeToken(desktop_id)) {
                  argv = {"gtk-launch", "--", desktop_id};
                }
              }
            }
            if (!argv.empty()) {
              base::Process proc = base::LaunchProcess(argv, opts);
              if (proc.IsValid()) {
                base::EnsureProcessGetsReaped(std::move(proc));
              }
            }
          },
          app_id));
}

}
