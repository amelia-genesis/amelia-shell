#ifndef ASH_AMELIA_SHELL_AMELIA_PERSONALIZATION_STORE_H_
#define ASH_AMELIA_SHELL_AMELIA_PERSONALIZATION_STORE_H_

#include <string>
#include <vector>

#include "ash/amelia_shell/amelia_icon_resolver.h"
#include "base/files/file_path.h"
#include "base/values.h"

namespace ash::amelia {

struct IconPackInfo {
  std::string dir_name;
  std::string display_name;
  std::string comment;
  base::FilePath path;
  bool is_user_installed = false;
};

struct ThemeIconEntry {
  std::string name;
  base::FilePath path;
  std::string theme_name;
};

using PapirusIconEntry = ThemeIconEntry;

base::FilePath GetAmeliaConfigDir();
base::FilePath GetAmeliaSettingsStatePath();
base::FilePath GetAmeliaWallpaperConfigPath();
base::FilePath GetUserIconsDir();

base::DictValue LoadAmeliaSettingsState();
bool SaveAmeliaSettingsState(const base::DictValue& state);
std::string GetAmeliaStringSetting(const std::string& key,
                                   const std::string& default_value);
bool GetAmeliaBoolSetting(const std::string& key, bool default_value);
int GetAmeliaIntSetting(const std::string& key, int default_value);
bool SetAmeliaStringSetting(const std::string& key, const std::string& value);
bool SetAmeliaBoolSetting(const std::string& key, bool value);
bool SetAmeliaIntSetting(const std::string& key, int value);

void ApplyLauncherLogoFromSettings();
bool SetLauncherLogoAmelia();
bool SetLauncherLogoThemeIcon(const std::string& icon_name);
bool ImportCustomLauncherLogo(const base::FilePath& source_path,
                              std::string* error_out);
std::vector<ThemeIconEntry> ListThemeIcons(const std::string& query,
                                           size_t max_results = 96);

std::vector<IconPackInfo> ListInstalledIconPacks();
bool ImportIconPackFromPath(const base::FilePath& source_path,
                            std::string* installed_name_out,
                            std::string* error_out);
bool RemoveUserIconPack(const std::string& dir_name, std::string* error_out);

std::vector<std::string> ListInstalledUiFonts();

void ReadAmeliaWallpaperConfig(std::string* path_out, std::string* layout_out);
bool WriteAmeliaWallpaperConfig(const base::FilePath& image_path,
                                const std::string& layout);
std::vector<base::FilePath> DiscoverAvailableWallpapers(
    const base::FilePath& current_path,
    size_t max_results = 120);

}

#endif
