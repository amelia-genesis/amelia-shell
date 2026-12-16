#include "ash/amelia_store/store_appstream_provider.h"

#include "ash/amelia_shell/amelia_icon_resolver.h"

#include <algorithm>
#include <array>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "ash/amelia_store/store_appstream_parser.h"
#include "base/containers/span.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/no_destructor.h"
#include "base/path_service.h"
#include "base/process/launch.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/synchronization/lock.h"
#include "third_party/zlib/google/compression_utils.h"

namespace ash::amelia_store {

namespace {

base::Lock& GetCatalogCacheLock() {
  static base::NoDestructor<base::Lock> lock;
  return *lock;
}

StoreCatalogResult& GetCachedCatalog() {
  static base::NoDestructor<StoreCatalogResult> cached;
  return *cached;
}

bool& HasCachedCatalog() {
  static bool has = false;
  return has;
}

bool IsDecodableIconFile(const base::FilePath& path) {
  std::string lower = base::ToLowerASCII(path.Extension());
  return (lower == ".png" || lower == ".jpg" || lower == ".jpeg") &&
         base::PathExists(path);
}

std::string ResolveFlatpakCachedIcon(
    const base::FilePath& active_dir,
    const std::vector<std::pair<int, std::string>>& cached) {
  if (active_dir.empty() || cached.empty()) {
    return "";
  }
  std::vector<std::pair<int, std::string>> sorted = cached;
  std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
    auto rank = [](int sz) {
      if (sz == 128) return 0;
      if (sz == 64) return 1;
      if (sz == 48) return 2;
      return 3;
    };
    return rank(a.first) < rank(b.first);
  });
  constexpr std::array<const char*, 3> kSizeDirs = {"128x128", "64x64",
                                                    "48x48"};
  for (const auto& [sz, name] : sorted) {
    if (name.empty() || name.find("..") != std::string::npos) {
      continue;
    }
    base::FilePath exact =
        active_dir.Append("icons")
            .Append(std::to_string(sz) + "x" + std::to_string(sz))
            .Append(name);
    if (IsDecodableIconFile(exact)) {
      return "file://" + exact.value();
    }
    for (const char* sdir : kSizeDirs) {
      base::FilePath p = active_dir.Append("icons").Append(sdir).Append(name);
      if (IsDecodableIconFile(p)) {
        return "file://" + p.value();
      }
    }
  }
  return "";
}

std::string ResolveDep11CachedIcon(
    const std::string& origin,
    const std::vector<std::pair<int, std::string>>& cached) {
  if (origin.empty() || cached.empty() ||
      origin.find("..") != std::string::npos) {
    return "";
  }
  constexpr std::array<const char*, 3> kSizeDirs = {"128x128", "64x64",
                                                    "48x48"};
  constexpr std::array<const char*, 2> kCatalogRoots = {
      "/var/lib/swcatalog/icons", "/var/lib/app-info/icons"};
  for (const char* root : kCatalogRoots) {
    base::FilePath base_dir = base::FilePath(root).Append(origin);
    if (!base::DirectoryExists(base_dir)) {
      continue;
    }
    for (const auto& [sz, name] : cached) {
      if (name.empty() || name.find("..") != std::string::npos) {
        continue;
      }
      for (const char* sdir : kSizeDirs) {
        base::FilePath candidate = base_dir.Append(sdir).Append(name);
        if (IsDecodableIconFile(candidate)) {
          return "file://" + candidate.value();
        }
        if (base::EndsWith(base::ToLowerASCII(name), ".jxl")) {
          base::FilePath png_alt = candidate.ReplaceExtension(".png");
          if (IsDecodableIconFile(png_alt)) {
            return "file://" + png_alt.value();
          }
        }
      }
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

struct InstalledFlatpakInfo {
  std::string version;
  std::string origin;
};

std::map<std::string, InstalledFlatpakInfo> QueryInstalledFlatpaks() {
  std::map<std::string, InstalledFlatpakInfo> out_map;
  std::string out;
  if (!base::GetAppOutput(
          {"flatpak", "list", "--app", "--columns=application,version,origin"},
          &out)) {
    return out_map;
  }
  for (std::string_view line :
       base::SplitStringPiece(out, "\n", base::TRIM_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    auto cols = base::SplitStringPiece(line, "\t", base::KEEP_WHITESPACE,
                                       base::SPLIT_WANT_ALL);
    if (cols.size() >= 1 && !cols[0].empty()) {
      InstalledFlatpakInfo info;
      if (cols.size() >= 2) {
        info.version = std::string(cols[1]);
      }
      if (cols.size() >= 3) {
        info.origin = std::string(cols[2]);
      }
      out_map[std::string(cols[0])] = std::move(info);
    }
  }
  return out_map;
}

std::set<std::string> QueryUpdatableFlatpaks() {
  std::set<std::string> out_set;
  std::string out;
  if (!base::GetAppOutput(
          {"flatpak", "remote-ls", "--updates", "--app", "--columns=application"},
          &out)) {
    return out_set;
  }
  for (std::string_view line :
       base::SplitStringPiece(out, "\n", base::TRIM_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    if (!line.empty()) {
      out_set.emplace(line);
    }
  }
  return out_set;
}

bool ReadFileMaybeGzip(const base::FilePath& path,
                       bool is_gzip,
                       std::string* out) {
  std::string raw;
  if (!base::ReadFileToStringWithMaxSize(path, &raw, 128 * 1024 * 1024)) {
    return false;
  }
  if (!is_gzip) {
    *out = std::move(raw);
    return true;
  }
  return compression::GzipUncompress(raw, out);
}

struct ParsedCatalogItem {
  RawAppStreamComponent raw;
  std::string resolved_icon_url;
  std::string app_id;
  std::string installed_version;
  bool installed = false;
  bool update_available = false;
};

void CollectFlatpakStreams(
    const base::FilePath& root,
    const std::map<std::string, InstalledFlatpakInfo>& installed_fp,
    const std::set<std::string>& updatable_fp,
    std::vector<ParsedCatalogItem>* out) {
  if (!base::DirectoryExists(root)) {
    return;
  }
  base::FileEnumerator remote_enum(root, false,
                                   base::FileEnumerator::DIRECTORIES);
  for (base::FilePath remote_dir = remote_enum.Next(); !remote_dir.empty();
       remote_dir = remote_enum.Next()) {
    std::string remote_name = remote_dir.BaseName().value();
    base::FileEnumerator arch_enum(remote_dir, false,
                                   base::FileEnumerator::DIRECTORIES);
    for (base::FilePath arch_dir = arch_enum.Next(); !arch_dir.empty();
         arch_dir = arch_enum.Next()) {
      base::FilePath active_dir = arch_dir.Append("active");
      if (!base::DirectoryExists(active_dir)) {
        continue;
      }
      std::string xml;
      base::FilePath xml_path = active_dir.Append("appstream.xml");
      base::FilePath gz_path = active_dir.Append("appstream.xml.gz");
      if (base::PathExists(xml_path)) {
        ReadFileMaybeGzip(xml_path, false, &xml);
      } else if (base::PathExists(gz_path)) {
        ReadFileMaybeGzip(gz_path, true, &xml);
      }
      if (xml.empty()) {
        continue;
      }
      auto comps = ParseAppStreamXml(xml, remote_name);
      for (auto& comp : comps) {
        ParsedCatalogItem item;
        item.app_id = "flatpak:" + comp.id;
        auto it = installed_fp.find(comp.id);
        if (it != installed_fp.end()) {
          item.installed = true;
          item.installed_version =
              it->second.version.empty() ? comp.version : it->second.version;
          if (!it->second.origin.empty()) {
            comp.remote = it->second.origin;
          }
        }
        item.update_available = updatable_fp.count(comp.id) > 0;
        item.resolved_icon_url =
            ResolveFlatpakCachedIcon(active_dir, comp.cached_icons);
        if (item.resolved_icon_url.empty() && !comp.stock_icon.empty()) {
          item.resolved_icon_url = ResolveLocalPngIconUrl(comp.stock_icon);
        }
        if (item.resolved_icon_url.empty()) {
          item.resolved_icon_url = ResolveLocalPngIconUrl(comp.id);
        }
        if (item.resolved_icon_url.empty() && !comp.remote_icon_url.empty()) {
          item.resolved_icon_url = comp.remote_icon_url;
        }
        item.raw = std::move(comp);
        out->push_back(std::move(item));
      }
    }
  }
}

void CollectDep11Streams(
    const base::FilePath& yaml_dir,
    const std::map<std::string, std::string>& dpkg_installed,
    const std::set<std::string>& apt_upgradable,
    std::vector<ParsedCatalogItem>* out) {
  if (!base::DirectoryExists(yaml_dir)) {
    return;
  }
  base::FileEnumerator fe(yaml_dir, false, base::FileEnumerator::FILES,
                          "*.yml.gz");
  for (base::FilePath p = fe.Next(); !p.empty(); p = fe.Next()) {
    std::string yaml_text;
    if (!ReadFileMaybeGzip(p, true, &yaml_text) || yaml_text.empty()) {
      continue;
    }
    auto comps = ParseDep11Yaml(yaml_text);
    for (auto& comp : comps) {
      ParsedCatalogItem item;
      item.app_id = "apt:" + comp.package_name;
      auto it = dpkg_installed.find(comp.package_name);
      if (it != dpkg_installed.end()) {
        item.installed = true;
        item.installed_version = it->second;
      }
      item.update_available = apt_upgradable.count(comp.package_name) > 0;
      item.resolved_icon_url =
          ResolveDep11CachedIcon(comp.origin, comp.cached_icons);
      if (item.resolved_icon_url.empty() && !comp.stock_icon.empty()) {
        item.resolved_icon_url = ResolveLocalPngIconUrl(comp.stock_icon);
      }
      if (item.resolved_icon_url.empty()) {
        item.resolved_icon_url =
            ResolveLocalPngIconUrl(NormalizeAppStreamId(comp.id));
      }
      if (item.resolved_icon_url.empty()) {
        item.resolved_icon_url = ResolveLocalPngIconUrl(comp.package_name);
      }
      if (item.resolved_icon_url.empty() && !comp.remote_icon_url.empty()) {
        item.resolved_icon_url = comp.remote_icon_url;
      }
      item.raw = std::move(comp);
      out->push_back(std::move(item));
    }
  }
}

}

std::string ResolveLocalPngIconUrl(const std::string& icon_name) {
  if (icon_name.empty()) {
    return "";
  }
  if (icon_name[0] == '/') {
    if (IsDecodableIconFile(base::FilePath(icon_name))) {
      return "file://" + icon_name;
    }
    return "";
  }
  if (icon_name.find('/') != std::string::npos ||
      icon_name.find('\\') != std::string::npos ||
      icon_name.find("..") != std::string::npos) {
    return "";
  }
  std::vector<base::FilePath> base_dirs = ash::amelia::GetXdgIconBaseDirs();
  base_dirs.push_back(base::FilePath("/var/lib/flatpak/exports/share/icons"));
  std::vector<std::string> themes =
      ash::amelia::ResolveIconThemeChain("Amelia-Icons", base_dirs);
  if (std::find(themes.begin(), themes.end(), "Adwaita") == themes.end()) {
    themes.emplace_back("Adwaita");
  }
  constexpr std::array<const char*, 6> kSizes = {"192x192", "128x128", "64x64",
                                                 "48x48",   "256x256", "32x32"};
  for (const std::string& theme : themes) {
    for (const base::FilePath& root : base_dirs) {
      for (const char* sz : kSizes) {
        base::FilePath candidate =
            root.Append(theme).Append(sz).Append("apps").Append(icon_name +
                                                                ".png");
        if (base::PathExists(candidate)) {
          return "file://" + candidate.value();
        }
      }
    }
  }
  base::FilePath pixmap =
      base::FilePath("/usr/share/pixmaps").Append(icon_name + ".png");
  if (base::PathExists(pixmap)) {
    return "file://" + pixmap.value();
  }
  return "";
}

void InvalidateLocalAppStreamCatalogCache() {
  base::AutoLock lock(GetCatalogCacheLock());
  HasCachedCatalog() = false;
  GetCachedCatalog() = StoreCatalogResult();
}

StoreCatalogResult LoadLocalAppStreamCatalog(bool force_refresh) {
  if (!force_refresh) {
    base::AutoLock lock(GetCatalogCacheLock());
    if (HasCachedCatalog() && GetCachedCatalog().ok &&
        !GetCachedCatalog().apps.empty()) {
      return GetCachedCatalog();
    }
  }

  StoreCatalogResult out;
  out.ok = true;
  const bool has_flatpak =
      base::PathExists(base::FilePath("/usr/bin/flatpak"));
  if (has_flatpak) {
    out.providers.push_back({"flatpak", "Flatpak"});
  }
  out.providers.push_back({"apt", GetDistroPackageRepoLabel()});

  std::unordered_set<std::string> featured_ids;
  for (const char* feat_path :
       {"/usr/share/swcatalog/xml/org.gnome.Software.Featured.xml",
        "/usr/share/app-info/xmls/org.gnome.Software.Featured.xml"}) {
    std::string feat_xml;
    if (base::ReadFileToString(base::FilePath(feat_path), &feat_xml) &&
        !feat_xml.empty()) {
      auto parsed = ParseFeaturedComponentsXml(feat_xml);
      featured_ids.insert(parsed.begin(), parsed.end());
    }
  }

  std::vector<ParsedCatalogItem> collected;
  if (has_flatpak) {
    auto installed_fp = QueryInstalledFlatpaks();
    auto updatable_fp = QueryUpdatableFlatpaks();
    CollectFlatpakStreams(base::FilePath("/var/lib/flatpak/appstream"),
                          installed_fp, updatable_fp, &collected);
    base::FilePath home;
    if (base::PathService::Get(base::DIR_HOME, &home)) {
      CollectFlatpakStreams(home.Append(".local/share/flatpak/appstream"),
                            installed_fp, updatable_fp, &collected);
    }
  }

  auto dpkg_installed = QueryInstalledDpkgVersions();
  auto apt_upgradable = QueryUpgradableAptPackages();
  CollectDep11Streams(base::FilePath("/var/lib/swcatalog/yaml"),
                      dpkg_installed, apt_upgradable, &collected);
  CollectDep11Streams(base::FilePath("/var/lib/app-info/yaml"), dpkg_installed,
                      apt_upgradable, &collected);

  std::unordered_map<std::string, size_t> merged_index;
  merged_index.reserve(collected.size());

  for (auto& item : collected) {
    std::string key = NormalizeAppStreamId(item.raw.id);
    if (key.empty()) {
      continue;
    }

    StoreAppSourceOption src_opt;
    src_opt.source = item.raw.source;
    src_opt.app_id = item.app_id;
    src_opt.package_name = item.raw.package_name;
    src_opt.remote = item.raw.remote;
    src_opt.version = item.installed
                          ? item.installed_version
                          : (item.raw.version.empty() ? "Available"
                                                      : item.raw.version);
    src_opt.desktop_id = item.raw.desktop_id;
    src_opt.installed = item.installed;
    src_opt.update_available = item.update_available;

    auto existing_it = merged_index.find(key);
    if (existing_it == merged_index.end()) {
      StoreAppEntry e;
      e.app_id = src_opt.app_id;
      e.name = item.raw.name;
      e.summary = item.raw.summary;
      e.description = item.raw.description.empty() ? item.raw.summary
                                                  : item.raw.description;
      e.developer = item.raw.developer;
      e.license = item.raw.license;
      e.homepage_url = item.raw.homepage_url;
      e.source = src_opt.source;
      e.package_name = src_opt.package_name;
      e.categories = std::move(item.raw.categories);
      e.keywords = std::move(item.raw.keywords);
      e.icon_name = item.raw.stock_icon;
      e.icon_url = item.resolved_icon_url;
      e.screenshots = std::move(item.raw.screenshots);
      e.version = src_opt.version;
      e.desktop_id = src_opt.desktop_id;
      e.installed = src_opt.installed;
      e.update_available = src_opt.update_available;
      e.featured = featured_ids.count(key) > 0;
      e.sources.push_back(std::move(src_opt));

      merged_index[key] = out.apps.size();
      out.apps.push_back(std::move(e));
    } else {
      StoreAppEntry& e = out.apps[existing_it->second];
      bool duplicate_source = false;
      for (const auto& existing_src : e.sources) {
        if (existing_src.app_id == src_opt.app_id) {
          duplicate_source = true;
          break;
        }
      }
      if (!duplicate_source) {
        e.sources.push_back(src_opt);
      }

      if (e.icon_url.empty() ||
          (!e.icon_url.starts_with("file://") &&
           item.resolved_icon_url.starts_with("file://"))) {
        if (!item.resolved_icon_url.empty()) {
          e.icon_url = item.resolved_icon_url;
        }
      }
      if (e.screenshots.empty() && !item.raw.screenshots.empty()) {
        e.screenshots = std::move(item.raw.screenshots);
      }
      if (e.description.size() < item.raw.description.size()) {
        e.description = item.raw.description;
      }
      if (e.developer.empty() && !item.raw.developer.empty()) {
        e.developer = item.raw.developer;
      }
      if (e.license.empty() && !item.raw.license.empty()) {
        e.license = item.raw.license;
      }
      if (e.homepage_url.empty() && !item.raw.homepage_url.empty()) {
        e.homepage_url = item.raw.homepage_url;
      }
      if (src_opt.installed && !e.installed) {
        e.installed = true;
        e.app_id = src_opt.app_id;
        e.source = src_opt.source;
        e.package_name = src_opt.package_name;
        e.version = src_opt.version;
        e.desktop_id = src_opt.desktop_id;
      }
      e.update_available = e.update_available || src_opt.update_available;
    }
  }

  std::sort(out.apps.begin(), out.apps.end(),
            [](const StoreAppEntry& a, const StoreAppEntry& b) {
              if (a.update_available != b.update_available) {
                return a.update_available > b.update_available;
              }
              if (a.featured != b.featured) {
                return a.featured > b.featured;
              }
              bool a_has_art =
                  !a.screenshots.empty() && a.icon_url.starts_with("file://");
              bool b_has_art =
                  !b.screenshots.empty() && b.icon_url.starts_with("file://");
              if (a_has_art != b_has_art) {
                return a_has_art > b_has_art;
              }
              bool a_icon = !a.icon_url.empty();
              bool b_icon = !b.icon_url.empty();
              if (a_icon != b_icon) {
                return a_icon > b_icon;
              }
              return base::CompareCaseInsensitiveASCII(a.name, b.name) < 0;
            });

  if (!out.apps.empty()) {
    base::AutoLock lock(GetCatalogCacheLock());
    GetCachedCatalog() = out;
    HasCachedCatalog() = true;
  }
  return out;
}

}
