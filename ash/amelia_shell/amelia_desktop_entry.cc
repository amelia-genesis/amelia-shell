// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ash/amelia_shell/amelia_desktop_entry.h"

#include "ash/amelia_shell/amelia_icon_resolver.h"

#if defined(AMELIA_USE_GDK_PIXBUF)
#include <gdk-pixbuf/gdk-pixbuf.h>
#endif

#include <unistd.h>

#include <algorithm>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/environment.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/json/json_reader.h"
#include "base/logging.h"
#include "base/process/kill.h"
#include "base/process/launch.h"
#include "base/strings/cstring_view.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/values.h"
#include "third_party/skia/include/core/SkImageInfo.h"
#include "third_party/skia/include/core/SkPixmap.h"

namespace ash::amelia {
namespace {

constexpr std::array<std::string_view, 9> kTerminalCandidates = {
    "ptyxis",         "foot",           "x-terminal-emulator",
    "alacritty",      "kitty",          "gnome-terminal",
    "xfce4-terminal", "konsole",        "xterm",
};

constexpr std::array<std::string_view, 11> kIconSizes = {
    "scalable", "192x192", "128x128", "96x96", "64x64", "48x48",
    "256x256",  "512x512", "32x32",   "24x24", "16x16",
};

constexpr std::array<std::string_view, 5> kIconThemes = {
    "Amelia-Icons", "Amelia-Icons-Dark", "Adwaita", "breeze", "hicolor",
};

constexpr std::array<std::string_view, 6> kIconContexts = {
    "apps", "categories", "places", "devices", "mimetypes", "status",
};

std::string UnescapeDesktopString(std::string_view value) {
  std::string out;
  out.reserve(value.size());
  for (size_t i = 0; i < value.size(); ++i) {
    if (value[i] == '\\' && i + 1 < value.size()) {
      switch (value[++i]) {
        case 's':
          out.push_back(' ');
          break;
        case 'n':
          out.push_back('\n');
          break;
        case 't':
          out.push_back('\t');
          break;
        case 'r':
          out.push_back('\r');
          break;
        case '\\':
          out.push_back('\\');
          break;
        default:
          out.push_back('\\');
          out.push_back(value[i]);
          break;
      }
    } else {
      out.push_back(value[i]);
    }
  }
  return out;
}

bool ParseBoolValue(std::string_view value) {
  return value == "true" || value == "1";
}

std::vector<std::string> SplitDesktopList(std::string_view value) {
  return base::SplitString(value, ";", base::TRIM_WHITESPACE,
                           base::SPLIT_WANT_NONEMPTY);
}

struct ParsedLocale {
  std::string lang;
  std::string country;
  std::string modifier;
};

ParsedLocale ParseLocaleSpec(std::string_view raw_locale) {
  ParsedLocale out;
  if (raw_locale.empty() || raw_locale == "C" || raw_locale == "POSIX") {
    return out;
  }
  size_t at_pos = raw_locale.find('@');
  if (at_pos != std::string_view::npos) {
    out.modifier = std::string(raw_locale.substr(at_pos + 1));
    raw_locale = raw_locale.substr(0, at_pos);
  }
  size_t dot_pos = raw_locale.find('.');
  if (dot_pos != std::string_view::npos) {
    raw_locale = raw_locale.substr(0, dot_pos);
  }
  if (raw_locale == "C" || raw_locale == "POSIX") {
    out.modifier.clear();
    return out;
  }
  size_t sep = raw_locale.find('_');
  if (sep != std::string_view::npos) {
    out.lang = std::string(raw_locale.substr(0, sep));
    out.country = std::string(raw_locale.substr(sep + 1));
  } else {
    out.lang = std::string(raw_locale);
  }
  return out;
}

int LocaleMatchRank(std::string_view key_locale,
                    const ParsedLocale& active) {
  if (key_locale.empty()) {
    return 1;
  }
  if (active.lang.empty()) {
    return 0;
  }
  ParsedLocale key = ParseLocaleSpec(key_locale);
  if (key.lang.empty() || key.lang != active.lang) {
    return 0;
  }
  if (!key.modifier.empty() && key.modifier != active.modifier) {
    return 0;
  }
  if (!key.country.empty() && key.country != active.country) {
    return 0;
  }
  const bool has_country = !key.country.empty();
  const bool has_modifier = !key.modifier.empty();
  if (has_country && has_modifier) {
    return 5;
  }
  if (has_country) {
    return 4;
  }
  if (has_modifier) {
    return 3;
  }
  return 2;
}

void UpdateLocalizedField(std::string_view raw_val,
                          int rank,
                          int* current_rank,
                          std::string* target) {
  if (rank > *current_rank) {
    *target = UnescapeDesktopString(raw_val);
    *current_rank = rank;
  }
}

std::string GetEnvOr(base::Environment* env,
                     base::cstring_view name,
                     std::string_view fallback) {
  if (std::optional<std::string> val = env->GetVar(name)) {
    if (!val->empty()) {
      return *val;
    }
  }
  return std::string(fallback);
}

std::vector<std::string> GetXdgDataDirs(base::Environment* env) {
  std::vector<std::string> dirs;
  if (std::optional<std::string> home_data = env->GetVar("XDG_DATA_HOME");
      home_data && !home_data->empty()) {
    dirs.push_back(*home_data);
  } else if (std::optional<std::string> home = env->GetVar("HOME");
             home && !home->empty()) {
    dirs.push_back(
        base::FilePath(*home).Append(".local").Append("share").value());
  }

  std::string sys_dirs =
      GetEnvOr(env, "XDG_DATA_DIRS", "/usr/local/share:/usr/share");
  for (std::string& dir : base::SplitString(sys_dirs, ":", base::TRIM_WHITESPACE,
                                            base::SPLIT_WANT_NONEMPTY)) {
    if (std::find(dirs.begin(), dirs.end(), dir) == dirs.end()) {
      dirs.push_back(std::move(dir));
    }
  }
  if (std::optional<std::string> home = env->GetVar("HOME");
      home && !home->empty()) {
    std::string user_flatpak =
        base::FilePath(*home).Append(".local/share/flatpak/exports/share").value();
    if (std::find(dirs.begin(), dirs.end(), user_flatpak) == dirs.end()) {
      dirs.push_back(std::move(user_flatpak));
    }
  }
  const std::string sys_flatpak = "/var/lib/flatpak/exports/share";
  if (std::find(dirs.begin(), dirs.end(), sys_flatpak) == dirs.end()) {
    dirs.push_back(sys_flatpak);
  }
  return dirs;
}

std::vector<std::string> GetCurrentDesktops(base::Environment* env) {
  std::string raw = GetEnvOr(env, "XDG_CURRENT_DESKTOP", "Amelia");
  std::vector<std::string> desktops = base::SplitString(
      raw, ":", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY);
  if (desktops.empty()) {
    desktops.push_back("Amelia");
  }
  return desktops;
}

std::string GetActiveLocale(base::Environment* env) {
  constexpr std::array<base::cstring_view, 3> kLocaleVars = {
      "LC_ALL", "LC_MESSAGES", "LANG"};
  for (base::cstring_view var : kLocaleVars) {
    if (std::optional<std::string> val = env->GetVar(var);
        val && !val->empty()) {
      return std::string(*val);
    }
  }
  return "";
}

std::optional<std::string> FindExecutableInPath(std::string_view executable,
                                                std::string_view path_env) {
  if (executable.empty()) {
    return std::nullopt;
  }
  if (executable.find('/') != std::string_view::npos) {
    std::string full(executable);
    if (access(full.c_str(), X_OK) == 0) {
      return full;
    }
    return std::nullopt;
  }
  std::string_view effective_path =
      path_env.empty() ? "/usr/local/bin:/usr/bin:/bin" : path_env;
  for (const std::string& dir :
       base::SplitString(effective_path, ":", base::TRIM_WHITESPACE,
                         base::SPLIT_WANT_NONEMPTY)) {
    std::string candidate = base::FilePath(dir).Append(executable).value();
    if (access(candidate.c_str(), X_OK) == 0) {
      return candidate;
    }
  }
  return std::nullopt;
}

void ResolveProgramForLaunch(std::vector<std::string>* argv,
                             std::string_view path_env) {
  if (argv == nullptr || argv->empty()) {
    return;
  }
  if (std::optional<std::string> resolved =
          FindExecutableInPath((*argv)[0], path_env)) {
    (*argv)[0] = std::move(*resolved);
  }
}

std::string ExpandExecFieldCodes(std::string_view token,
                                 std::string_view app_name,
                                 bool* had_dropped_field_code) {
  std::string out;
  out.reserve(token.size());
  for (size_t i = 0; i < token.size(); ++i) {
    if (token[i] == '%' && i + 1 < token.size()) {
      char code = token[++i];
      switch (code) {
        case '%':
          out.push_back('%');
          break;
        case 'c':
          if (!app_name.empty()) {
            out.append(app_name);
          } else {
            *had_dropped_field_code = true;
          }
          break;
        case 'f':
        case 'F':
        case 'u':
        case 'U':
        case 'd':
        case 'D':
        case 'n':
        case 'N':
        case 'i':
        case 'k':
        case 'v':
        case 'm':
          *had_dropped_field_code = true;
          break;
        default:
          out.push_back('%');
          out.push_back(code);
          break;
      }
    } else {
      out.push_back(token[i]);
    }
  }
  return out;
}

}  // namespace

DesktopAppEntry::DesktopAppEntry() = default;
DesktopAppEntry::DesktopAppEntry(const DesktopAppEntry&) = default;
DesktopAppEntry& DesktopAppEntry::operator=(const DesktopAppEntry&) = default;
DesktopAppEntry::DesktopAppEntry(DesktopAppEntry&&) = default;
DesktopAppEntry& DesktopAppEntry::operator=(DesktopAppEntry&&) = default;
DesktopAppEntry::~DesktopAppEntry() = default;

std::optional<DesktopAppEntry> ParseDesktopEntryContent(
    std::string_view content,
    std::string_view desktop_id,
    std::string_view locale) {
  DesktopAppEntry entry;
  entry.desktop_id = std::string(desktop_id);

  ParsedLocale active_locale = ParseLocaleSpec(locale);
  bool in_desktop_entry = false;
  bool seen_desktop_entry = false;
  int name_rank = 0;
  int generic_rank = 0;
  int comment_rank = 0;

  for (std::string_view line :
       base::SplitStringPiece(content, "\n", base::KEEP_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    std::string_view trimmed =
        base::TrimWhitespaceASCII(line, base::TRIM_LEADING);
    if (trimmed.empty() || trimmed.front() == '#') {
      continue;
    }
    if (trimmed.front() == '[') {
      std::string_view header =
          base::TrimWhitespaceASCII(trimmed, base::TRIM_ALL);
      if (header == "[Desktop Entry]") {
        in_desktop_entry = true;
        seen_desktop_entry = true;
      } else {
        // Stop before [Desktop Action ...] overrides the primary entry.
        if (seen_desktop_entry) {
          break;
        }
        in_desktop_entry = false;
      }
      continue;
    }
    if (!in_desktop_entry) {
      continue;
    }

    size_t eq = line.find('=');
    if (eq == std::string_view::npos) {
      continue;
    }
    std::string_view raw_key =
        base::TrimWhitespaceASCII(line.substr(0, eq), base::TRIM_ALL);
    std::string_view raw_val =
        base::TrimWhitespaceASCII(line.substr(eq + 1), base::TRIM_LEADING);

    std::string_view key = raw_key;
    std::string_view key_locale;
    if (size_t lbr = raw_key.find('[');
        lbr != std::string_view::npos && raw_key.back() == ']') {
      key = raw_key.substr(0, lbr);
      key_locale = raw_key.substr(lbr + 1, raw_key.size() - lbr - 2);
    }

    if (key == "Type") {
      entry.is_application = (base::TrimWhitespaceASCII(raw_val, base::TRIM_ALL) ==
                              "Application");
    } else if (key == "Name") {
      UpdateLocalizedField(
          raw_val, LocaleMatchRank(key_locale, active_locale), &name_rank,
          &entry.name);
    } else if (key == "GenericName") {
      UpdateLocalizedField(
          raw_val, LocaleMatchRank(key_locale, active_locale), &generic_rank,
          &entry.generic_name);
    } else if (key == "Comment") {
      UpdateLocalizedField(
          raw_val, LocaleMatchRank(key_locale, active_locale), &comment_rank,
          &entry.comment);
    } else if (key_locale.empty()) {
      if (key == "Exec") {
        entry.exec = UnescapeDesktopString(raw_val);
      } else if (key == "TryExec") {
        entry.try_exec = UnescapeDesktopString(raw_val);
      } else if (key == "Icon") {
        entry.icon = UnescapeDesktopString(raw_val);
      } else if (key == "Path") {
        entry.working_dir = UnescapeDesktopString(raw_val);
      } else if (key == "StartupWMClass") {
        entry.startup_wm_class = UnescapeDesktopString(
            base::TrimWhitespaceASCII(raw_val, base::TRIM_ALL));
      } else if (key == "Terminal") {
        entry.terminal =
            ParseBoolValue(base::TrimWhitespaceASCII(raw_val, base::TRIM_ALL));
      } else if (key == "NoDisplay") {
        entry.no_display =
            ParseBoolValue(base::TrimWhitespaceASCII(raw_val, base::TRIM_ALL));
      } else if (key == "Hidden") {
        entry.hidden =
            ParseBoolValue(base::TrimWhitespaceASCII(raw_val, base::TRIM_ALL));
      } else if (key == "OnlyShowIn") {
        entry.only_show_in = SplitDesktopList(raw_val);
      } else if (key == "NotShowIn") {
        entry.not_show_in = SplitDesktopList(raw_val);
      }
    }
  }

  if (!seen_desktop_entry) {
    return std::nullopt;
  }
  return entry;
}

bool ShouldIncludeDesktopEntry(
    const DesktopAppEntry& entry,
    const std::vector<std::string>& current_desktops) {
  if (!entry.is_application || entry.no_display || entry.hidden ||
      entry.name.empty() || entry.exec.empty()) {
    return false;
  }
  if (!entry.only_show_in.empty()) {
    bool matched = false;
    for (const std::string& desktop : entry.only_show_in) {
      if (std::find(current_desktops.begin(), current_desktops.end(),
                    desktop) != current_desktops.end()) {
        matched = true;
        break;
      }
    }
    if (!matched) {
      return false;
    }
  }
  for (const std::string& desktop : entry.not_show_in) {
    if (std::find(current_desktops.begin(), current_desktops.end(), desktop) !=
        current_desktops.end()) {
      return false;
    }
  }
  return true;
}

std::vector<std::string> ParseExecCommand(std::string_view exec,
                                          std::string_view app_name) {
  std::vector<std::string> argv;
  size_t i = 0;
  while (i < exec.size()) {
    while (i < exec.size() && base::IsAsciiWhitespace(exec[i])) {
      ++i;
    }
    if (i >= exec.size()) {
      break;
    }

    std::string raw_token;
    bool was_quoted = false;
    while (i < exec.size() && !base::IsAsciiWhitespace(exec[i])) {
      char ch = exec[i];
      if (ch == '"') {
        was_quoted = true;
        ++i;
        while (i < exec.size() && exec[i] != '"') {
          if (exec[i] == '\\' && i + 1 < exec.size()) {
            char next = exec[i + 1];
            if (next == '"' || next == '`' || next == '$' || next == '\\') {
              raw_token.push_back(next);
              i += 2;
              continue;
            }
          }
          raw_token.push_back(exec[i++]);
        }
        if (i < exec.size() && exec[i] == '"') {
          ++i;
        }
      } else if (ch == '\'') {
        was_quoted = true;
        ++i;
        while (i < exec.size() && exec[i] != '\'') {
          raw_token.push_back(exec[i++]);
        }
        if (i < exec.size() && exec[i] == '\'') {
          ++i;
        }
      } else {
        raw_token.push_back(exec[i++]);
      }
    }

    bool dropped_field_code = false;
    std::string expanded =
        ExpandExecFieldCodes(raw_token, app_name, &dropped_field_code);
    if (expanded.empty() && (dropped_field_code || !was_quoted)) {
      continue;
    }
    argv.push_back(std::move(expanded));
  }
  return argv;
}

std::vector<std::string> BuildLaunchCommand(const DesktopAppEntry& entry,
                                            std::string_view path_env) {
  std::vector<std::string> argv = ParseExecCommand(entry.exec, entry.name);
  if (argv.empty()) {
    return argv;
  }
  if (entry.terminal) {
    for (std::string_view term : kTerminalCandidates) {
      if (FindExecutableInPath(term, path_env)) {
        std::vector<std::string> wrapped;
        wrapped.reserve(argv.size() + 2);
        wrapped.emplace_back(term);
        wrapped.emplace_back(
            (term == "gnome-terminal" || term == "ptyxis") ? "--" : "-e");
        for (std::string& arg : argv) {
          wrapped.push_back(std::move(arg));
        }
        argv = std::move(wrapped);
        break;
      }
    }
  }
  ResolveProgramForLaunch(&argv, path_env);
  return argv;
}

bool IsExecutableAvailable(std::string_view executable,
                           std::string_view path_env) {
  return FindExecutableInPath(executable, path_env).has_value();
}

std::vector<base::FilePath> GetXdgApplicationDirs() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  std::vector<base::FilePath> result;
  for (const std::string& base_dir : GetXdgDataDirs(env.get())) {
    result.push_back(base::FilePath(base_dir).Append("applications"));
  }
  return result;
}

std::vector<base::FilePath> GetXdgIconSearchDirs() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  std::vector<base::FilePath> icon_roots = GetXdgIconBaseDirs();
  std::vector<std::string> data_dirs = GetXdgDataDirs(env.get());

  std::string start_theme = "Amelia-Icons";
  std::string cfg_home = GetEnvOr(env.get(), "XDG_CONFIG_HOME", "");
  if (cfg_home.empty()) {
    std::string home = GetEnvOr(env.get(), "HOME", "");
    if (!home.empty()) {
      cfg_home = home + "/.config";
    }
  }
  if (!cfg_home.empty()) {
    base::FilePath state_file = base::FilePath(cfg_home)
                                    .Append("amelia-shell")
                                    .Append("settings-state.json");
    std::string raw;
    if (base::PathExists(state_file) &&
        base::ReadFileToString(state_file, &raw)) {
      if (std::optional<base::DictValue> dict =
              base::JSONReader::ReadDict(raw, base::JSON_PARSE_RFC)) {
        if (const std::string* theme =
                dict->FindString("ash.personalization.icon_theme");
            theme && !theme->empty()) {
          start_theme = *theme;
        }
      }
    }
  }
  std::vector<std::string> ordered_themes =
      ResolveIconThemeChain(start_theme, icon_roots);
  for (std::string_view theme : kIconThemes) {
    if (std::find(ordered_themes.begin(), ordered_themes.end(), theme) ==
        ordered_themes.end()) {
      ordered_themes.emplace_back(theme);
    }
  }

  std::vector<base::FilePath> search_dirs;
  for (const std::string& theme : ordered_themes) {
    for (const base::FilePath& root : icon_roots) {
      base::FilePath theme_dir = root.Append(theme);
      if (!base::DirectoryExists(theme_dir)) {
        continue;
      }
      for (std::string_view size : kIconSizes) {
        base::FilePath size_dir = theme_dir.Append(size);
        if (!base::DirectoryExists(size_dir)) {
          continue;
        }
        for (std::string_view ctx : kIconContexts) {
          base::FilePath ctx_dir = size_dir.Append(ctx);
          if (base::DirectoryExists(ctx_dir)) {
            search_dirs.push_back(std::move(ctx_dir));
          }
        }
      }
    }
  }
  for (const base::FilePath& root : icon_roots) {
    if (base::DirectoryExists(root)) {
      search_dirs.push_back(root);
    }
  }
  for (const std::string& data_dir : data_dirs) {
    base::FilePath pixmaps = base::FilePath(data_dir).Append("pixmaps");
    if (base::DirectoryExists(pixmaps)) {
      search_dirs.push_back(std::move(pixmaps));
    }
  }
  return search_dirs;
}

base::FilePath ResolveDesktopIconPath(
    std::string_view icon_name,
    const std::vector<base::FilePath>& search_dirs) {
  if (icon_name.empty()) {
    return base::FilePath();
  }
  auto is_supported_ext = [](std::string_view p) {
    return base::EndsWith(p, ".svg", base::CompareCase::INSENSITIVE_ASCII) ||
           base::EndsWith(p, ".png", base::CompareCase::INSENSITIVE_ASCII) ||
           base::EndsWith(p, ".webp", base::CompareCase::INSENSITIVE_ASCII) ||
           base::EndsWith(p, ".xpm", base::CompareCase::INSENSITIVE_ASCII);
  };
  if (icon_name.find('/') != std::string_view::npos) {
    base::FilePath direct(icon_name);
    if (is_supported_ext(icon_name) && base::PathExists(direct)) {
      return direct;
    }
    return base::FilePath();
  }

  std::vector<std::string> candidates;
  if (is_supported_ext(icon_name)) {
    candidates.emplace_back(icon_name);
  } else {
    candidates.push_back(std::string(icon_name) + ".svg");
    candidates.push_back(std::string(icon_name) + ".png");
    candidates.push_back(std::string(icon_name) + ".webp");
    candidates.push_back(std::string(icon_name) + ".xpm");
  }
  for (const base::FilePath& dir : search_dirs) {
    for (const std::string& filename : candidates) {
      base::FilePath candidate = dir.Append(filename);
      if (base::PathExists(candidate)) {
        return candidate;
      }
    }
  }
  return base::FilePath();
}

std::vector<DesktopAppEntry> LoadDesktopAppEntries() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  const std::vector<std::string> desktops = GetCurrentDesktops(env.get());
  const std::string locale = GetActiveLocale(env.get());
  const std::string path_env =
      GetEnvOr(env.get(), "PATH", "/usr/local/bin:/usr/bin:/bin");

  std::unordered_set<std::string> seen_ids;
  std::vector<DesktopAppEntry> entries;

  for (const base::FilePath& app_dir : GetXdgApplicationDirs()) {
    if (!base::DirectoryExists(app_dir)) {
      continue;
    }
    base::FileEnumerator enumerator(
        app_dir, /*recursive=*/true, base::FileEnumerator::FILES,
        FILE_PATH_LITERAL("*.desktop"),
        base::FileEnumerator::FolderSearchPolicy::ALL);
    for (base::FilePath path = enumerator.Next(); !path.empty();
         path = enumerator.Next()) {
      base::FilePath rel;
      std::string desktop_id;
      if (app_dir.AppendRelativePath(path, &rel)) {
        desktop_id = rel.value();
        std::replace(desktop_id.begin(), desktop_id.end(), '/', '-');
      } else {
        desktop_id = path.BaseName().value();
      }
      // Higher-priority XDG dirs mask later files even when Hidden/NoDisplay.
      if (!seen_ids.insert(desktop_id).second) {
        continue;
      }

      std::string content;
      if (!base::ReadFileToString(path, &content)) {
        continue;
      }
      std::optional<DesktopAppEntry> parsed =
          ParseDesktopEntryContent(content, desktop_id, locale);
      if (!parsed || !ShouldIncludeDesktopEntry(*parsed, desktops)) {
        continue;
      }
      if (!parsed->try_exec.empty() &&
          !IsExecutableAvailable(parsed->try_exec, path_env)) {
        continue;
      }
      entries.push_back(std::move(*parsed));
    }
  }

  std::sort(entries.begin(), entries.end(),
            [](const DesktopAppEntry& a, const DesktopAppEntry& b) {
              const std::string al = base::ToLowerASCII(a.name);
              const std::string bl = base::ToLowerASCII(b.name);
              if (al != bl) {
                return al < bl;
              }
              return a.desktop_id < b.desktop_id;
            });
  return entries;
}

void ApplySessionDisplayEnv(base::LaunchOptions* options) {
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
  std::string data_home = GetEnvOr(env.get(), "XDG_DATA_HOME", "");
  if (data_home.empty()) {
    std::string home = GetEnvOr(env.get(), "HOME", "");
    if (!home.empty()) {
      data_home = home + "/.local/share";
    }
  }
  if (!data_home.empty()) {
    const std::string amelia_data = data_home + "/amelia-shell";
    const std::string cur_data_dirs =
        GetEnvOr(env.get(), "XDG_DATA_DIRS", "/usr/local/share:/usr/share");
    if ((":" + cur_data_dirs + ":").find(":" + amelia_data + ":") ==
        std::string::npos) {
      options->environment["XDG_DATA_DIRS"] = amelia_data + ":" + cur_data_dirs;
    }
  }
  std::string cfg_home = GetEnvOr(env.get(), "XDG_CONFIG_HOME", "");
  if (cfg_home.empty()) {
    std::string home = GetEnvOr(env.get(), "HOME", "");
    if (!home.empty()) {
      cfg_home = home + "/.config";
    }
  }
  if (!cfg_home.empty()) {
    base::FilePath fc_file = base::FilePath(cfg_home)
                                 .Append("amelia-shell")
                                 .Append("fontconfig")
                                 .Append("fonts.conf");
    if (base::PathExists(fc_file)) {
      options->environment["FONTCONFIG_FILE"] = fc_file.value();
    }
  }
}

bool LaunchDesktopApp(const DesktopAppEntry& entry) {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  const std::string path_env =
      GetEnvOr(env.get(), "PATH", "/usr/local/bin:/usr/bin:/bin");
  std::vector<std::string> argv = BuildLaunchCommand(entry, path_env);
  if (argv.empty()) {
    LOG(WARNING) << "Desktop entry has empty launch command: "
                 << entry.desktop_id;
    return false;
  }

  if (base::FilePath(argv[0]).BaseName().value() == "foot") {
    bool has_config_flag = false;
    for (size_t i = 1; i < argv.size(); ++i) {
      if (argv[i] == "-c" || argv[i] == "--config" ||
          argv[i].starts_with("--config=")) {
        has_config_flag = true;
        break;
      }
    }
    if (!has_config_flag) {
      std::string cfg_home = GetEnvOr(env.get(), "XDG_CONFIG_HOME", "");
      if (cfg_home.empty()) {
        std::string home = GetEnvOr(env.get(), "HOME", "");
        if (!home.empty()) {
          cfg_home = home + "/.config";
        }
      }
      if (!cfg_home.empty()) {
        base::FilePath amelia_foot_ini = base::FilePath(cfg_home)
                                             .Append("amelia-shell")
                                             .Append("foot")
                                             .Append("foot.ini");
        if (base::PathExists(amelia_foot_ini)) {
          argv.insert(argv.begin() + 1, "--config=" + amelia_foot_ini.value());
        }
      }
    }
  }

  base::LaunchOptions options;
  options.new_process_group = true;
  ApplySessionDisplayEnv(&options);
  if (!entry.working_dir.empty()) {
    base::FilePath wd(entry.working_dir);
    if (base::DirectoryExists(wd)) {
      options.current_directory = wd;
    }
  }
  base::Process process = base::LaunchProcess(argv, options);
  if (!process.IsValid()) {
    LOG(WARNING) << "Failed to launch desktop entry " << entry.desktop_id
                 << " (" << argv[0] << ")";
    return false;
  }
  base::EnsureProcessGetsReaped(std::move(process));
  return true;
}

SkBitmap DecodeImageViaGdkPixbuf(const base::FilePath& path,
                                 int exact_size,
                                 int max_dimension) {
#if defined(AMELIA_USE_GDK_PIXBUF)
  GError* error = nullptr;
  GdkPixbuf* pixbuf = nullptr;
  if (exact_size > 0) {
    pixbuf = gdk_pixbuf_new_from_file_at_scale(path.value().c_str(), exact_size,
                                               exact_size, TRUE, &error);
  } else if (max_dimension > 0) {
    int info_w = 0;
    int info_h = 0;
    if (gdk_pixbuf_get_file_info(path.value().c_str(), &info_w, &info_h) &&
        (info_w > max_dimension || info_h > max_dimension)) {
      pixbuf = gdk_pixbuf_new_from_file_at_scale(
          path.value().c_str(), max_dimension, max_dimension, TRUE, &error);
    } else {
      pixbuf = gdk_pixbuf_new_from_file(path.value().c_str(), &error);
    }
  } else {
    pixbuf = gdk_pixbuf_new_from_file(path.value().c_str(), &error);
  }
  if (error) {
    g_error_free(error);
  }
  if (!pixbuf) {
    return SkBitmap();
  }
  if (exact_size <= 0 && max_dimension > 0) {
    const int orig_w = gdk_pixbuf_get_width(pixbuf);
    const int orig_h = gdk_pixbuf_get_height(pixbuf);
    if (orig_w > max_dimension || orig_h > max_dimension) {
      double scale = std::min(static_cast<double>(max_dimension) / orig_w,
                              static_cast<double>(max_dimension) / orig_h);
      int dst_w = std::max(1, static_cast<int>(orig_w * scale));
      int dst_h = std::max(1, static_cast<int>(orig_h * scale));
      GdkPixbuf* scaled =
          gdk_pixbuf_scale_simple(pixbuf, dst_w, dst_h, GDK_INTERP_BILINEAR);
      g_object_unref(pixbuf);
      pixbuf = scaled;
    }
  }
  if (pixbuf && !gdk_pixbuf_get_has_alpha(pixbuf)) {
    GdkPixbuf* with_alpha = gdk_pixbuf_add_alpha(pixbuf, FALSE, 0, 0, 0);
    g_object_unref(pixbuf);
    pixbuf = with_alpha;
  }
  SkBitmap bmp;
  if (pixbuf) {
    const int w = gdk_pixbuf_get_width(pixbuf);
    const int h = gdk_pixbuf_get_height(pixbuf);
    const int rowstride = gdk_pixbuf_get_rowstride(pixbuf);
    const guchar* pixels = gdk_pixbuf_get_pixels(pixbuf);
    if (w > 0 && h > 0 && pixels) {
      SkImageInfo src_info =
          SkImageInfo::Make(w, h, kRGBA_8888_SkColorType, kUnpremul_SkAlphaType);
      SkPixmap src_pixmap(src_info, pixels, rowstride);
      if (!bmp.tryAllocN32Pixels(w, h)) {
        g_object_unref(pixbuf);
        return SkBitmap();
      }
      if (src_pixmap.readPixels(bmp.pixmap())) {
        bmp.setImmutable();
      } else {
        bmp.reset();
      }
    }
    g_object_unref(pixbuf);
  }
  return bmp;
#else
  return SkBitmap();
#endif
}

}  // namespace ash::amelia
