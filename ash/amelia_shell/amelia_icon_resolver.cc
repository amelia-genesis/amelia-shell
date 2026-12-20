#include "ash/amelia_shell/amelia_icon_resolver.h"

#include <algorithm>
#include <array>
#include <deque>
#include <memory>
#include <optional>
#include <string_view>
#include <unordered_set>

#include "base/environment.h"
#include "base/files/file_util.h"
#include "base/path_service.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"

namespace ash::amelia {
namespace {

void AppendUniqueDir(const base::FilePath& dir,
                     std::unordered_set<std::string>* seen,
                     std::vector<base::FilePath>* out) {
  if (dir.empty()) {
    return;
  }
  if (seen->insert(dir.value()).second) {
    out->push_back(dir);
  }
}

std::vector<std::string> ReadThemeInherits(
    const std::string& theme,
    const std::vector<base::FilePath>& base_dirs) {
  std::vector<std::string> parents;
  for (const base::FilePath& root : base_dirs) {
    base::FilePath idx = root.Append(theme).Append("index.theme");
    if (!base::PathExists(idx)) {
      continue;
    }
    std::string raw;
    if (!base::ReadFileToString(idx, &raw)) {
      continue;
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
      std::string_view key =
          base::TrimWhitespaceASCII(line.substr(0, eq), base::TRIM_ALL);
      if (key != "Inherits") {
        continue;
      }
      std::string_view val =
          base::TrimWhitespaceASCII(line.substr(eq + 1), base::TRIM_ALL);
      for (std::string_view parent :
           base::SplitStringPiece(val, ",", base::TRIM_WHITESPACE,
                                  base::SPLIT_WANT_NONEMPTY)) {
        parents.emplace_back(parent);
      }
      return parents;
    }
    return parents;
  }
  return parents;
}

}

std::vector<base::FilePath> GetXdgIconBaseDirs() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  std::vector<base::FilePath> dirs;
  std::unordered_set<std::string> seen;

  if (std::optional<std::string> data_home = env->GetVar("XDG_DATA_HOME");
      data_home && !data_home->empty()) {
    AppendUniqueDir(base::FilePath(*data_home).Append("icons"), &seen, &dirs);
  } else {
    base::FilePath home;
    if (base::PathService::Get(base::DIR_HOME, &home)) {
      AppendUniqueDir(home.Append(".local").Append("share").Append("icons"),
                      &seen, &dirs);
    }
  }

  base::FilePath home;
  if (base::PathService::Get(base::DIR_HOME, &home)) {
    AppendUniqueDir(home.Append(".icons"), &seen, &dirs);
  }

  std::string data_dirs = env->GetVar("XDG_DATA_DIRS").value_or("");
  if (!data_dirs.empty()) {
    for (std::string_view entry :
         base::SplitStringPiece(data_dirs, ":", base::TRIM_WHITESPACE,
                                base::SPLIT_WANT_NONEMPTY)) {
      AppendUniqueDir(base::FilePath(entry).Append("icons"), &seen, &dirs);
    }
  }

  AppendUniqueDir(base::FilePath("/usr/local/share/icons"), &seen, &dirs);
  AppendUniqueDir(base::FilePath("/usr/share/icons"), &seen, &dirs);
  return dirs;
}

std::vector<std::string> ResolveIconThemeChain(
    const std::string& start_theme,
    const std::vector<base::FilePath>& base_dirs) {
  std::vector<std::string> chain;
  std::unordered_set<std::string> visited;
  std::deque<std::string> queue;

  if (!start_theme.empty()) {
    queue.push_back(start_theme);
    visited.insert(start_theme);
  }

  while (!queue.empty()) {
    std::string cur = std::move(queue.front());
    queue.pop_front();
    chain.push_back(cur);
    for (const std::string& parent : ReadThemeInherits(cur, base_dirs)) {
      if (!parent.empty() && visited.insert(parent).second) {
        queue.push_back(parent);
      }
    }
  }

  if (visited.insert("hicolor").second) {
    chain.emplace_back("hicolor");
  }
  return chain;
}

base::FilePath FindThemeIconFile(
    const std::string& icon_name,
    const std::string& active_theme,
    const std::vector<base::FilePath>& base_dirs) {
  if (icon_name.empty()) {
    return base::FilePath();
  }
  base::FilePath direct(icon_name);
  if (icon_name.find('/') != std::string::npos && base::PathExists(direct)) {
    return direct;
  }

  const std::vector<std::string> themes =
      ResolveIconThemeChain(active_theme, base_dirs);
  constexpr std::array<const char*, 6> kSizes = {"192x192", "64x64",   "48x48",
                                                 "32x32",   "scalable", "24x24"};
  constexpr std::array<const char*, 7> kContexts = {
      "apps", "places", "categories", "emblems", "devices", "mimetypes",
      "status"};
  constexpr std::array<const char*, 2> kExts = {".svg", ".png"};

  for (const std::string& theme : themes) {
    for (const base::FilePath& root : base_dirs) {
      base::FilePath theme_dir = root.Append(theme);
      if (!base::DirectoryExists(theme_dir)) {
        continue;
      }
      for (const char* sz : kSizes) {
        for (const char* ctx : kContexts) {
          base::FilePath dir = theme_dir.Append(sz).Append(ctx);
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
  }
  return base::FilePath();
}

}
