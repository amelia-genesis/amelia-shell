// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef ASH_AMELIA_SHELL_AMELIA_DESKTOP_ENTRY_H_
#define ASH_AMELIA_SHELL_AMELIA_DESKTOP_ENTRY_H_

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/files/file_path.h"
#include "third_party/skia/include/core/SkBitmap.h"

namespace base {
struct LaunchOptions;
}

namespace ash::amelia {

struct DesktopAppEntry {
  DesktopAppEntry();
  DesktopAppEntry(const DesktopAppEntry&);
  DesktopAppEntry& operator=(const DesktopAppEntry&);
  DesktopAppEntry(DesktopAppEntry&&);
  DesktopAppEntry& operator=(DesktopAppEntry&&);
  ~DesktopAppEntry();

  std::string desktop_id;
  std::string name;
  std::string generic_name;
  std::string comment;
  std::string exec;
  std::string try_exec;
  std::string icon;
  std::string working_dir;
  std::string startup_wm_class;
  std::vector<std::string> only_show_in;
  std::vector<std::string> not_show_in;
  bool terminal = false;
  bool no_display = false;
  bool hidden = false;
  bool is_application = false;
};

// Parses the `[Desktop Entry]` group from |content|. Uses |locale| (e.g.
// "vi_VN.UTF-8") to prefer localized Name/GenericName/Comment keys when set.
std::optional<DesktopAppEntry> ParseDesktopEntryContent(
    std::string_view content,
    std::string_view desktop_id,
    std::string_view locale = {});

// Returns true if |entry| should appear in the app drawer for
// |current_desktops| (ignoring TryExec disk checks).
bool ShouldIncludeDesktopEntry(
    const DesktopAppEntry& entry,
    const std::vector<std::string>& current_desktops);

// Parses an XDG Exec string into unquoted argv tokens with field codes stripped.
std::vector<std::string> ParseExecCommand(std::string_view exec,
                                          std::string_view app_name = {});

// Builds the final argv to execute for |entry|, wrapping terminal apps using
// the first terminal found in |path_env|.
std::vector<std::string> BuildLaunchCommand(const DesktopAppEntry& entry,
                                            std::string_view path_env);

// Returns true if |executable| exists as an executable path or under |path_env|.
bool IsExecutableAvailable(std::string_view executable,
                           std::string_view path_env);

// Returns XDG application directories ordered from highest to lowest priority.
std::vector<base::FilePath> GetXdgApplicationDirs();

// Returns existing XDG icon subdirectories ordered by descending icon size.
std::vector<base::FilePath> GetXdgIconSearchDirs();

// Resolves |icon_name| to a readable PNG icon path under |search_dirs|, if any.
base::FilePath ResolveDesktopIconPath(
    std::string_view icon_name,
    const std::vector<base::FilePath>& search_dirs);

// Scans XDG application directories and returns visible, launchable entries
// sorted by display name.
std::vector<DesktopAppEntry> LoadDesktopAppEntries();

// Populates WAYLAND_DISPLAY / DISPLAY on |options| from
// AMELIA_CHILD_WAYLAND_DISPLAY / AMELIA_CHILD_DISPLAY (or the active Exo
// Wayland socket if WAYLAND_DISPLAY is unset) so child GUI apps connect to
// Amelia Shell's compositor instead of an outer desktop or an empty display.
void ApplySessionDisplayEnv(base::LaunchOptions* options);

// Launches |entry| as a detached background process.
bool LaunchDesktopApp(const DesktopAppEntry& entry);

// Decodes an image file via GdkPixbuf into an immutable SkBitmap.
// If |exact_size| > 0, scales to fit |exact_size|x|exact_size|; otherwise
// downscales only if either dimension exceeds |max_dimension|.
SkBitmap DecodeImageViaGdkPixbuf(const base::FilePath& path,
                                 int exact_size,
                                 int max_dimension);

}  // namespace ash::amelia

#endif  // ASH_AMELIA_SHELL_AMELIA_DESKTOP_ENTRY_H_
