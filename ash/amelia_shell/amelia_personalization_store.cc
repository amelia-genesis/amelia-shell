#include "ash/amelia_shell/amelia_personalization_store.h"

#include <algorithm>
#include <array>
#include <set>
#include <unordered_set>

#include "ash/amelia_shell/amelia_desktop_entry.h"
#include "ash/public/cpp/amelia_launcher_logo_registry.h"
#include "base/environment.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/path_service.h"
#include "base/process/launch.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/gfx/image/image_skia.h"

namespace ash::amelia {
namespace {

base::FilePath GetXdgConfigHome() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  if (auto cfg = env->GetVar("XDG_CONFIG_HOME"); cfg && !cfg->empty()) {
    return base::FilePath(*cfg);
  }
  base::FilePath home;
  if (base::PathService::Get(base::DIR_HOME, &home)) {
    return home.Append(".config");
  }
  return base::FilePath("/tmp/.config");
}

base::FilePath GetXdgDataHome() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  if (auto data = env->GetVar("XDG_DATA_HOME"); data && !data->empty()) {
    return base::FilePath(*data);
  }
  base::FilePath home;
  if (base::PathService::Get(base::DIR_HOME, &home)) {
    return home.Append(".local").Append("share");
  }
  return base::FilePath("/tmp/.local/share");
}

bool WriteAtomicString(const base::FilePath& target,
                       const std::string& content) {
  if (!base::CreateDirectory(target.DirName())) {
    return false;
  }
  base::FilePath tmp = target.AddExtension(".tmp");
  if (!base::WriteFile(tmp, content)) {
    return false;
  }
  return base::Move(tmp, target);
}

bool IsSupportedImageExt(const base::FilePath& path) {
  const std::string ext = base::ToLowerASCII(path.Extension());
  return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".webp" ||
         ext == ".bmp";
}

bool IsSupportedLogoExt(const base::FilePath& path) {
  const std::string ext = base::ToLowerASCII(path.Extension());
  return ext == ".svg" || ext == ".png" || ext == ".webp" || ext == ".jpg" ||
         ext == ".jpeg";
}

void ParseIndexThemeMeta(const base::FilePath& index_file,
                         std::string* name_out,
                         std::string* comment_out) {
  std::string raw;
  if (!base::ReadFileToString(index_file, &raw)) {
    return;
  }
  bool in_icon_theme = false;
  for (std::string_view line :
       base::SplitStringPiece(raw, "\n", base::TRIM_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    if (line.front() == '#') {
      continue;
    }
    if (line.front() == '[') {
      in_icon_theme = (line == "[Icon Theme]");
      continue;
    }
    if (!in_icon_theme) {
      continue;
    }
    size_t eq = line.find('=');
    if (eq == std::string_view::npos) {
      continue;
    }
    std::string_view k =
        base::TrimWhitespaceASCII(line.substr(0, eq), base::TRIM_ALL);
    std::string_view v =
        base::TrimWhitespaceASCII(line.substr(eq + 1), base::TRIM_ALL);
    if (k == "Name" && !v.empty()) {
      *name_out = std::string(v);
    } else if (k == "Comment" && !v.empty()) {
      *comment_out = std::string(v);
    }
  }
}

bool HasUnsafeArchiveEntry(const std::string& listing) {
  for (std::string_view raw_line :
       base::SplitStringPiece(listing, "\n", base::TRIM_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    if (raw_line.starts_with("/") || raw_line.starts_with("\\")) {
      return true;
    }
    for (std::string_view seg :
         base::SplitStringPiece(raw_line, "/\\", base::KEEP_WHITESPACE,
                                base::SPLIT_WANT_NONEMPTY)) {
      if (seg == "..") {
        return true;
      }
    }
  }
  return false;
}

bool HasArchiveLinks(const std::string& verbose_listing, bool is_zip) {
  for (std::string_view line :
       base::SplitStringPiece(verbose_listing, "\n", base::TRIM_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    if (is_zip) {
      if (line.size() >= 10 && line[0] == 'l' &&
          (line[1] == 'r' || line[1] == '-')) {
        return true;
      }
    } else {
      if (!line.empty() && (line[0] == 'l' || line[0] == 'h')) {
        return true;
      }
    }
  }
  return false;
}

bool ContainsSymlink(const base::FilePath& root) {
  if (base::IsLink(root)) {
    return true;
  }
  base::FileEnumerator en(
      root, true,
      base::FileEnumerator::FILES | base::FileEnumerator::DIRECTORIES |
          base::FileEnumerator::SHOW_SYM_LINKS);
  for (base::FilePath entry = en.Next(); !entry.empty(); entry = en.Next()) {
    if (base::IsLink(entry)) {
      return true;
    }
  }
  return false;
}

std::string SanitizeDirName(const std::string& raw) {
  std::string out;
  out.reserve(raw.size());
  for (char c : raw) {
    if (base::IsAsciiAlpha(c) || base::IsAsciiDigit(c) || c == '-' ||
        c == '_' || c == '.') {
      out.push_back(c);
    } else if (c == ' ') {
      out.push_back('-');
    }
  }
  while (!out.empty() && out.front() == '.') {
    out.erase(out.begin());
  }
  return out.empty() ? "Custom-Icons" : out;
}

base::FilePath FindPapirusIconFile(const std::string& icon_name) {
  if (icon_name.empty()) {
    return base::FilePath();
  }
  base::FilePath direct(icon_name);
  if (icon_name.find('/') != std::string::npos && base::PathExists(direct)) {
    return direct;
  }
  const std::vector<base::FilePath> roots = {
      base::FilePath("/usr/share/icons/Papirus"),
      base::FilePath("/usr/share/icons/Papirus-Dark"),
      base::FilePath("/usr/share/icons/Papirus-Light"),
      GetUserIconsDir().Append("Papirus"),
  };
  constexpr std::array<const char*, 5> kSizes = {"64x64", "48x48", "32x32",
                                                 "scalable", "24x24"};
  constexpr std::array<const char*, 5> kContexts = {
      "apps", "places", "categories", "emblems", "devices"};
  constexpr std::array<const char*, 2> kExts = {".svg", ".png"};
  for (const base::FilePath& root : roots) {
    if (!base::DirectoryExists(root)) {
      continue;
    }
    for (const char* sz : kSizes) {
      for (const char* ctx : kContexts) {
        base::FilePath dir = root.Append(sz).Append(ctx);
        if (!base::DirectoryExists(dir)) {
          continue;
        }
        for (const char* ext : kExts) {
          base::FilePath candidate = dir.Append(icon_name + ext);
          if (base::PathExists(candidate)) {
            return candidate;
          }
        }
      }
    }
  }
  return base::FilePath();
}

}

base::FilePath GetAmeliaConfigDir() {
  return GetXdgConfigHome().Append("amelia-shell");
}

base::FilePath GetAmeliaSettingsStatePath() {
  return GetAmeliaConfigDir().Append("settings-state.json");
}

base::FilePath GetAmeliaWallpaperConfigPath() {
  return GetAmeliaConfigDir().Append("wallpaper.conf");
}

base::FilePath GetUserIconsDir() {
  return GetXdgDataHome().Append("icons");
}

base::DictValue LoadAmeliaSettingsState() {
  std::string raw;
  base::FilePath path = GetAmeliaSettingsStatePath();
  if (!base::PathExists(path) || !base::ReadFileToString(path, &raw)) {
    return base::DictValue();
  }
  std::optional<base::DictValue> parsed =
      base::JSONReader::ReadDict(raw, base::JSON_PARSE_RFC);
  if (!parsed) {
    return base::DictValue();
  }
  return std::move(*parsed);
}

bool SaveAmeliaSettingsState(const base::DictValue& state) {
  std::optional<std::string> json =
      base::WriteJsonWithOptions(state, base::OPTIONS_PRETTY_PRINT);
  if (!json) {
    return false;
  }
  return WriteAtomicString(GetAmeliaSettingsStatePath(), *json);
}

std::string GetAmeliaStringSetting(const std::string& key,
                                   const std::string& default_value) {
  base::DictValue state = LoadAmeliaSettingsState();
  if (const std::string* val = state.FindString(key)) {
    return *val;
  }
  return default_value;
}

bool GetAmeliaBoolSetting(const std::string& key, bool default_value) {
  base::DictValue state = LoadAmeliaSettingsState();
  if (std::optional<bool> val = state.FindBool(key)) {
    return *val;
  }
  return default_value;
}

int GetAmeliaIntSetting(const std::string& key, int default_value) {
  base::DictValue state = LoadAmeliaSettingsState();
  if (std::optional<int> val = state.FindInt(key)) {
    return *val;
  }
  return default_value;
}

bool SetAmeliaStringSetting(const std::string& key, const std::string& value) {
  base::DictValue state = LoadAmeliaSettingsState();
  state.Set(key, value);
  return SaveAmeliaSettingsState(state);
}

bool SetAmeliaIntSetting(const std::string& key, int value) {
  base::DictValue state = LoadAmeliaSettingsState();
  state.Set(key, value);
  return SaveAmeliaSettingsState(state);
}

bool SetAmeliaBoolSetting(const std::string& key, bool value) {
  base::DictValue state = LoadAmeliaSettingsState();
  state.Set(key, value);
  return SaveAmeliaSettingsState(state);
}

void ApplyLauncherLogoFromSettings() {
  const std::string mode =
      GetAmeliaStringSetting("ash.personalization.launcher_logo_mode", "amelia");
  const std::string value =
      GetAmeliaStringSetting("ash.personalization.launcher_logo_value", "");
  if (mode == "amelia" || value.empty()) {
    ash::AmeliaLauncherLogoRegistry::Get()->SetCustomLogo(gfx::ImageSkia());
    return;
  }
  base::FilePath icon_path;
  if (mode == "papirus") {
    icon_path = FindPapirusIconFile(value);
  } else if (mode == "custom") {
    base::FilePath candidate(value);
    if (base::PathExists(candidate)) {
      icon_path = candidate;
    }
  }
  if (icon_path.empty()) {
    ash::AmeliaLauncherLogoRegistry::Get()->SetCustomLogo(gfx::ImageSkia());
    return;
  }
  SkBitmap bmp = DecodeImageViaGdkPixbuf(icon_path, 48, 48);
  if (bmp.drawsNothing()) {
    ash::AmeliaLauncherLogoRegistry::Get()->SetCustomLogo(gfx::ImageSkia());
    return;
  }
  ash::AmeliaLauncherLogoRegistry::Get()->SetCustomLogo(
      gfx::ImageSkia::CreateFrom1xBitmap(bmp));
}

bool SetLauncherLogoAmelia() {
  base::DictValue state = LoadAmeliaSettingsState();
  state.Set("ash.personalization.launcher_logo_mode", "amelia");
  state.Set("ash.personalization.launcher_logo_value", "");
  if (!SaveAmeliaSettingsState(state)) {
    return false;
  }
  ApplyLauncherLogoFromSettings();
  return true;
}

bool SetLauncherLogoPapirus(const std::string& icon_name) {
  base::FilePath resolved = FindPapirusIconFile(icon_name);
  if (resolved.empty()) {
    return false;
  }
  base::DictValue state = LoadAmeliaSettingsState();
  state.Set("ash.personalization.launcher_logo_mode", "papirus");
  state.Set("ash.personalization.launcher_logo_value", icon_name);
  if (!SaveAmeliaSettingsState(state)) {
    return false;
  }
  ApplyLauncherLogoFromSettings();
  return true;
}

bool ImportCustomLauncherLogo(const base::FilePath& source_path,
                              std::string* error_out) {
  if (source_path.empty() || !base::PathExists(source_path) ||
      base::DirectoryExists(source_path)) {
    if (error_out) {
      *error_out = "Selected file does not exist.";
    }
    return false;
  }
  if (!IsSupportedLogoExt(source_path)) {
    if (error_out) {
      *error_out = "Logo must be SVG, PNG, WEBP, or JPG.";
    }
    return false;
  }
  SkBitmap preview = DecodeImageViaGdkPixbuf(source_path, 48, 48);
  if (preview.drawsNothing()) {
    if (error_out) {
      *error_out = "Failed to decode selected image.";
    }
    return false;
  }
  base::FilePath cfg_dir = GetAmeliaConfigDir();
  if (!base::CreateDirectory(cfg_dir)) {
    if (error_out) {
      *error_out = "Cannot create Amelia config directory.";
    }
    return false;
  }
  std::string ext = base::ToLowerASCII(source_path.Extension());
  base::FilePath dest = cfg_dir.Append("custom-logo" + ext);
  if (!base::CopyFile(source_path, dest)) {
    if (error_out) {
      *error_out = "Failed to copy logo into Amelia config.";
    }
    return false;
  }
  base::DictValue state = LoadAmeliaSettingsState();
  state.Set("ash.personalization.launcher_logo_mode", "custom");
  state.Set("ash.personalization.launcher_logo_value", dest.value());
  if (!SaveAmeliaSettingsState(state)) {
    if (error_out) {
      *error_out = "Failed to persist logo setting.";
    }
    return false;
  }
  ApplyLauncherLogoFromSettings();
  return true;
}

std::vector<PapirusIconEntry> ListPapirusIcons(const std::string& query,
                                               size_t max_results) {
  std::vector<PapirusIconEntry> results;
  std::unordered_set<std::string> seen;
  const std::string needle = base::ToLowerASCII(query);
  const std::vector<base::FilePath> roots = {
      base::FilePath("/usr/share/icons/Papirus"),
      base::FilePath("/usr/share/icons/Papirus-Dark"),
      GetUserIconsDir().Append("Papirus"),
  };
  constexpr std::array<const char*, 3> kSizes = {"64x64", "48x48", "scalable"};
  constexpr std::array<const char*, 3> kContexts = {"apps", "places",
                                                    "categories"};
  for (const base::FilePath& root : roots) {
    if (!base::DirectoryExists(root)) {
      continue;
    }
    for (const char* sz : kSizes) {
      for (const char* ctx : kContexts) {
        base::FilePath dir = root.Append(sz).Append(ctx);
        if (!base::DirectoryExists(dir)) {
          continue;
        }
        base::FileEnumerator en(dir, false, base::FileEnumerator::FILES);
        for (base::FilePath f = en.Next(); !f.empty(); f = en.Next()) {
          std::string ext = base::ToLowerASCII(f.Extension());
          if (ext != ".svg" && ext != ".png") {
            continue;
          }
          std::string stem = f.BaseName().RemoveExtension().value();
          if (stem.empty() || !seen.insert(stem).second) {
            continue;
          }
          if (!needle.empty() &&
              base::ToLowerASCII(stem).find(needle) == std::string::npos) {
            continue;
          }
          results.push_back({stem, f});
        }
      }
    }
  }
  std::sort(results.begin(), results.end(),
            [](const PapirusIconEntry& a, const PapirusIconEntry& b) {
              return base::ToLowerASCII(a.name) < base::ToLowerASCII(b.name);
            });
  if (results.size() > max_results) {
    results.resize(max_results);
  }
  return results;
}

std::vector<IconPackInfo> ListInstalledIconPacks() {
  std::vector<IconPackInfo> packs;
  std::unordered_set<std::string> seen;
  struct RootSpec {
    base::FilePath dir;
    bool is_user;
  };
  std::vector<RootSpec> roots = {
      {GetUserIconsDir(), true},
      {base::FilePath("/usr/share/icons"), false},
      {base::FilePath("/usr/local/share/icons"), false},
  };
  for (const RootSpec& root : roots) {
    if (!base::DirectoryExists(root.dir)) {
      continue;
    }
    base::FileEnumerator en(root.dir, false, base::FileEnumerator::DIRECTORIES);
    for (base::FilePath d = en.Next(); !d.empty(); d = en.Next()) {
      base::FilePath idx = d.Append("index.theme");
      if (!base::PathExists(idx)) {
        continue;
      }
      std::string dir_name = d.BaseName().value();
      if (dir_name == "default" || dir_name == "hicolor" ||
          dir_name == "locolor" || !seen.insert(dir_name).second) {
        continue;
      }
      IconPackInfo info;
      info.dir_name = dir_name;
      info.display_name = dir_name;
      info.path = d;
      info.is_user_installed = root.is_user;
      ParseIndexThemeMeta(idx, &info.display_name, &info.comment);
      packs.push_back(std::move(info));
    }
  }
  std::sort(packs.begin(), packs.end(),
            [](const IconPackInfo& a, const IconPackInfo& b) {
              if (a.is_user_installed != b.is_user_installed) {
                return a.is_user_installed;
              }
              return base::ToLowerASCII(a.display_name) <
                     base::ToLowerASCII(b.display_name);
            });
  return packs;
}

bool ImportIconPackFromPath(const base::FilePath& source_path,
                            std::string* installed_name_out,
                            std::string* error_out) {
  if (source_path.empty() || !base::PathExists(source_path)) {
    if (error_out) {
      *error_out = "Selected path does not exist.";
    }
    return false;
  }
  base::FilePath icons_dir = GetUserIconsDir();
  if (!base::CreateDirectory(icons_dir)) {
    if (error_out) {
      *error_out = "Failed to create ~/.local/share/icons.";
    }
    return false;
  }

  if (base::DirectoryExists(source_path)) {
    if (!base::PathExists(source_path.Append("index.theme"))) {
      if (error_out) {
        *error_out = "Directory does not contain index.theme.";
      }
      return false;
    }
    std::string pack_name = SanitizeDirName(source_path.BaseName().value());
    base::FilePath target = icons_dir.Append(pack_name);
    base::FilePath abs_source = base::MakeAbsoluteFilePath(source_path);
    base::FilePath abs_target = base::MakeAbsoluteFilePath(target);
    if (!abs_source.empty() && abs_source == abs_target) {
      if (installed_name_out) {
        *installed_name_out = pack_name;
      }
      return true;
    }
    if (base::PathExists(target)) {
      base::DeletePathRecursively(target);
    }
    if (!base::CopyDirectory(source_path, target, true)) {
      if (error_out) {
        *error_out = "Failed to copy icon pack directory.";
      }
      return false;
    }
    if (installed_name_out) {
      *installed_name_out = pack_name;
    }
    return true;
  }

  const std::string lower = base::ToLowerASCII(source_path.value());
  const bool is_zip = base::EndsWith(lower, ".zip");
  const bool is_tar = base::EndsWith(lower, ".tar") ||
                      base::EndsWith(lower, ".tar.gz") ||
                      base::EndsWith(lower, ".tgz") ||
                      base::EndsWith(lower, ".tar.xz") ||
                      base::EndsWith(lower, ".tar.bz2") ||
                      base::EndsWith(lower, ".tar.zst");
  if (!is_zip && !is_tar) {
    if (error_out) {
      *error_out = "Unsupported format. Pick a folder, .tar.gz, .tar.xz, or .zip.";
    }
    return false;
  }

  std::string listing;
  std::string verbose_listing;
  bool listed = false;
  if (is_zip) {
    listed = base::GetAppOutput(
                 std::vector<std::string>{"unzip", "-Z1", "--",
                                          source_path.value()},
                 &listing) &&
             base::GetAppOutput(
                 std::vector<std::string>{"unzip", "-Z", "--",
                                          source_path.value()},
                 &verbose_listing);
  } else {
    listed = base::GetAppOutput(
                 std::vector<std::string>{"tar", "--force-local", "-tf",
                                          source_path.value()},
                 &listing) &&
             base::GetAppOutput(
                 std::vector<std::string>{"tar", "--force-local", "-tvf",
                                          source_path.value()},
                 &verbose_listing);
  }
  if (!listed) {
    if (error_out) {
      *error_out = "Failed to inspect archive contents.";
    }
    return false;
  }
  if (HasUnsafeArchiveEntry(listing) ||
      HasArchiveLinks(verbose_listing, is_zip)) {
    if (error_out) {
      *error_out = "Archive rejected due to unsafe paths or links.";
    }
    return false;
  }

  base::ScopedTempDir temp_dir;
  if (!temp_dir.CreateUniqueTempDir()) {
    if (error_out) {
      *error_out = "Failed to create staging directory.";
    }
    return false;
  }

  std::string extract_out;
  bool extracted = false;
  if (is_zip) {
    extracted = base::GetAppOutput(
        std::vector<std::string>{"unzip", "-qq", "-o", "--",
                                 source_path.value(), "-d",
                                 temp_dir.GetPath().value()},
        &extract_out);
  } else {
    extracted = base::GetAppOutput(
        std::vector<std::string>{"tar", "--force-local", "-xf",
                                 source_path.value(), "-C",
                                 temp_dir.GetPath().value()},
        &extract_out);
  }
  if (!extracted) {
    if (error_out) {
      *error_out = "Failed to extract icon pack archive.";
    }
    return false;
  }
  if (ContainsSymlink(temp_dir.GetPath())) {
    if (error_out) {
      *error_out = "Archive rejected due to symbolic links.";
    }
    return false;
  }

  base::FilePath found_theme_dir;
  if (base::PathExists(temp_dir.GetPath().Append("index.theme"))) {
    found_theme_dir = temp_dir.GetPath();
  } else {
    base::FileEnumerator en(temp_dir.GetPath(), false,
                            base::FileEnumerator::DIRECTORIES);
    for (base::FilePath d = en.Next(); !d.empty(); d = en.Next()) {
      if (base::PathExists(d.Append("index.theme"))) {
        found_theme_dir = d;
        break;
      }
    }
  }
  if (found_theme_dir.empty()) {
    if (error_out) {
      *error_out = "Archive does not contain a valid index.theme.";
    }
    return false;
  }

  std::string pack_name =
      found_theme_dir == temp_dir.GetPath()
          ? SanitizeDirName(source_path.BaseName().RemoveExtension().value())
          : SanitizeDirName(found_theme_dir.BaseName().value());
  base::FilePath target = icons_dir.Append(pack_name);
  if (base::PathExists(target)) {
    base::DeletePathRecursively(target);
  }
  if (!base::CopyDirectory(found_theme_dir, target, true)) {
    if (error_out) {
      *error_out = "Failed to install extracted icon pack.";
    }
    return false;
  }
  if (installed_name_out) {
    *installed_name_out = pack_name;
  }
  return true;
}

bool RemoveUserIconPack(const std::string& dir_name, std::string* error_out) {
  if (dir_name.empty() || dir_name.find('/') != std::string::npos ||
      dir_name.find('\\') != std::string::npos || dir_name == "." ||
      dir_name == "..") {
    if (error_out) {
      *error_out = "Invalid icon pack name.";
    }
    return false;
  }
  base::FilePath target = GetUserIconsDir().Append(dir_name);
  if (!base::DirectoryExists(target)) {
    if (error_out) {
      *error_out = "Icon pack is not installed in user directory.";
    }
    return false;
  }
  if (!base::DeletePathRecursively(target)) {
    if (error_out) {
      *error_out = "Failed to delete icon pack directory.";
    }
    return false;
  }
  return true;
}

std::vector<std::string> ListInstalledUiFonts() {
  std::set<std::string> unique_fonts;
  std::string output;
  if (base::GetAppOutput(
          std::vector<std::string>{"fc-list", ":", "family"}, &output)) {
    for (std::string_view line :
         base::SplitStringPiece(output, "\n", base::TRIM_WHITESPACE,
                                base::SPLIT_WANT_NONEMPTY)) {
      for (std::string_view part :
           base::SplitStringPiece(line, ",", base::TRIM_WHITESPACE,
                                  base::SPLIT_WANT_NONEMPTY)) {
        if (!part.empty()) {
          unique_fonts.emplace(part);
        }
      }
    }
  }
  std::vector<std::string> fonts;
  fonts.push_back("Roboto");
  for (const std::string& f : unique_fonts) {
    if (f != "Roboto") {
      fonts.push_back(f);
    }
  }
  return fonts;
}

void ReadAmeliaWallpaperConfig(std::string* path_out, std::string* layout_out) {
  if (path_out) {
    path_out->clear();
  }
  if (layout_out) {
    *layout_out = "fill";
  }
  std::string raw;
  base::FilePath cfg = GetAmeliaWallpaperConfigPath();
  if (!base::PathExists(cfg) || !base::ReadFileToString(cfg, &raw)) {
    return;
  }
  for (std::string_view line :
       base::SplitStringPiece(raw, "\n", base::TRIM_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    if (line.front() == '#') {
      continue;
    }
    size_t eq = line.find('=');
    if (eq == std::string_view::npos) {
      continue;
    }
    std::string_view k =
        base::TrimWhitespaceASCII(line.substr(0, eq), base::TRIM_ALL);
    std::string_view v =
        base::TrimWhitespaceASCII(line.substr(eq + 1), base::TRIM_ALL);
    if (k == "path" && path_out) {
      *path_out = std::string(v);
    } else if (k == "layout" && layout_out && !v.empty()) {
      *layout_out = std::string(v);
    }
  }
}

bool WriteAmeliaWallpaperConfig(const base::FilePath& image_path,
                                const std::string& layout) {
  if (image_path.empty() ||
      image_path.value().find('\n') != std::string::npos ||
      image_path.value().find('\r') != std::string::npos ||
      !base::PathExists(image_path)) {
    return false;
  }
  const std::string content = "path=" + image_path.value() + "\nlayout=" +
                              (layout.empty() ? "fill" : layout) + "\n";
  return WriteAtomicString(GetAmeliaWallpaperConfigPath(), content);
}

std::vector<base::FilePath> DiscoverAvailableWallpapers(
    const base::FilePath& current_path,
    size_t max_results) {
  std::vector<base::FilePath> results;
  std::unordered_set<std::string> seen;
  if (!current_path.empty() && base::PathExists(current_path) &&
      !base::DirectoryExists(current_path)) {
    seen.insert(current_path.value());
    results.push_back(current_path);
  }
  base::FilePath home;
  std::vector<base::FilePath> search_dirs;
  if (base::PathService::Get(base::DIR_HOME, &home)) {
    search_dirs.push_back(home.Append("Pictures").Append("Wallpapers"));
    search_dirs.push_back(home.Append("Pictures"));
  }
  search_dirs.push_back(base::FilePath("/usr/share/backgrounds/amelia"));
  search_dirs.push_back(base::FilePath(
      "/usr/share/desktop-base/active-theme/wallpaper/contents/images"));
  search_dirs.push_back(base::FilePath("/usr/share/backgrounds"));
  search_dirs.push_back(base::FilePath("/usr/share/images/desktop-base"));

  for (const base::FilePath& dir : search_dirs) {
    if (!base::DirectoryExists(dir)) {
      continue;
    }
    base::FileEnumerator en(dir, true, base::FileEnumerator::FILES);
    for (base::FilePath f = en.Next(); !f.empty(); f = en.Next()) {
      if (!IsSupportedImageExt(f)) {
        continue;
      }
      if (!seen.insert(f.value()).second) {
        continue;
      }
      results.push_back(f);
      if (results.size() >= max_results) {
        return results;
      }
    }
  }
  return results;
}

}
