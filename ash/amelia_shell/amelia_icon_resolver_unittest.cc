#include "ash/amelia_shell/amelia_icon_resolver.h"

#include <algorithm>
#include <string>
#include <vector>

#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/test/scoped_environment_variable_override.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace ash::amelia {
namespace {

void WriteThemeIndex(const base::FilePath& root,
                     const std::string& theme,
                     const std::string& inherits) {
  base::FilePath dir = root.Append(theme);
  ASSERT_TRUE(base::CreateDirectory(dir));
  std::string content = "[Icon Theme]\nName=" + theme + "\n";
  if (!inherits.empty()) {
    content += "Inherits=" + inherits + "\n";
  }
  ASSERT_TRUE(base::WriteFile(dir.Append("index.theme"), content));
}

TEST(AmeliaIconResolverTest, ResolveChainHandlesCyclesAndEndsWithHicolor) {
  base::ScopedTempDir tmp;
  ASSERT_TRUE(tmp.CreateUniqueTempDir());
  WriteThemeIndex(tmp.GetPath(), "ThemeA", "ThemeB,Adwaita");
  WriteThemeIndex(tmp.GetPath(), "ThemeB", "ThemeA");
  WriteThemeIndex(tmp.GetPath(), "Adwaita", "");

  std::vector<std::string> chain =
      ResolveIconThemeChain("ThemeA", {tmp.GetPath()});
  EXPECT_EQ(chain, (std::vector<std::string>{"ThemeA", "ThemeB", "Adwaita",
                                             "hicolor"}));
}

TEST(AmeliaIconResolverTest, FindThemeIconFallsBackWhenPapirusAbsent) {
  base::ScopedTempDir tmp;
  ASSERT_TRUE(tmp.CreateUniqueTempDir());
  WriteThemeIndex(tmp.GetPath(), "Amelia-Icons", "Papirus,Adwaita,hicolor");
  WriteThemeIndex(tmp.GetPath(), "Adwaita", "hicolor");
  base::FilePath icon_dir = tmp.GetPath().Append("Adwaita/scalable/apps");
  ASSERT_TRUE(base::CreateDirectory(icon_dir));
  base::FilePath expected = icon_dir.Append("utilities-terminal.svg");
  ASSERT_TRUE(base::WriteFile(expected, "<svg/>"));

  base::FilePath found = FindThemeIconFile(
      "utilities-terminal", "Amelia-Icons", {tmp.GetPath()});
  EXPECT_EQ(found, expected);
}

TEST(AmeliaIconResolverTest, XdgDataDirsPrecedenceOrder) {
  base::ScopedTempDir first;
  base::ScopedTempDir second;
  ASSERT_TRUE(first.CreateUniqueTempDir());
  ASSERT_TRUE(second.CreateUniqueTempDir());
  base::test::ScopedEnvironmentVariableOverride env_override(
      "XDG_DATA_DIRS", first.GetPath().value() + ":" + second.GetPath().value());

  std::vector<base::FilePath> dirs = GetXdgIconBaseDirs();
  auto it_first =
      std::find(dirs.begin(), dirs.end(), first.GetPath().Append("icons"));
  auto it_second =
      std::find(dirs.begin(), dirs.end(), second.GetPath().Append("icons"));
  ASSERT_NE(it_first, dirs.end());
  ASSERT_NE(it_second, dirs.end());
  EXPECT_LT(it_first, it_second);
}

TEST(AmeliaIconResolverTest, BrokenSymlinkDoesNotCrashOrReturnInvalidPath) {
  base::ScopedTempDir tmp;
  ASSERT_TRUE(tmp.CreateUniqueTempDir());
  WriteThemeIndex(tmp.GetPath(), "Amelia-Icons", "hicolor");
  base::FilePath apps_dir = tmp.GetPath().Append("Amelia-Icons/scalable/apps");
  ASSERT_TRUE(base::CreateDirectory(apps_dir));
  ASSERT_TRUE(base::CreateSymbolicLink(
      tmp.GetPath().Append("nonexistent.svg"), apps_dir.Append("broken.svg")));

  base::FilePath found =
      FindThemeIconFile("broken", "Amelia-Icons", {tmp.GetPath()});
  EXPECT_TRUE(found.empty());
}

}
}
