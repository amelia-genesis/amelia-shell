#ifndef ASH_AMELIA_SHELL_AMELIA_ICON_RESOLVER_H_
#define ASH_AMELIA_SHELL_AMELIA_ICON_RESOLVER_H_

#include <string>
#include <vector>

#include "base/files/file_path.h"

namespace ash::amelia {

std::vector<base::FilePath> GetXdgIconBaseDirs();

std::vector<std::string> ResolveIconThemeChain(
    const std::string& start_theme,
    const std::vector<base::FilePath>& base_dirs);

base::FilePath FindThemeIconFile(const std::string& icon_name,
                                 const std::string& active_theme,
                                 const std::vector<base::FilePath>& base_dirs);

}

#endif
