#include "ash/amelia_shell/amelia_theme_sync.h"

#include <optional>
#include <string>

#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/json/json_reader.h"
#include "base/values.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "third_party/skia/include/core/SkColor.h"

namespace ash::amelia {
namespace {

ThemeTokensPayload BuildSamplePayload(uint64_t generation, bool dark) {
  ThemeTokensPayload p;
  p.generation = generation;
  p.updated_at_ms = 1766640000000 + static_cast<int64_t>(generation);
  p.dark = dark;
  p.ui_font = "Roboto";
  p.ui_font_size = 13;
  p.mono_font = "JetBrains Mono";
  p.mono_font_size = 11;
  p.icon_theme = dark ? "Amelia-Icons-Dark" : "Amelia-Icons";
  p.primary = SkColorSetRGB(0xA8, 0xC7, 0xFA);
  p.on_primary = SkColorSetRGB(0x06, 0x2E, 0x6F);
  p.primary_container = SkColorSetRGB(0x08, 0x42, 0xA0);
  p.on_primary_container = SkColorSetRGB(0xD3, 0xE3, 0xFD);
  p.secondary_container = SkColorSetRGB(0x3A, 0x48, 0x5E);
  p.app_base = dark ? SkColorSetRGB(0x13, 0x13, 0x14)
                    : SkColorSetRGB(0xFF, 0xFF, 0xFF);
  p.app_base_shaded = dark ? SkColorSetRGB(0x1E, 0x1F, 0x20)
                           : SkColorSetRGB(0xF0, 0xF4, 0xF9);
  p.base_elevated = dark ? SkColorSetRGB(0x28, 0x2A, 0x2C)
                         : SkColorSetRGB(0xF8, 0xFA, 0xFD);
  p.system_base_elevated_opaque = p.base_elevated;
  p.system_on_base = dark ? SkColorSetRGB(0xE3, 0xE3, 0xE3)
                          : SkColorSetRGB(0x1F, 0x1F, 0x1F);
  p.header = p.app_base_shaded;
  p.header_unfocused = p.app_base;
  p.on_surface = p.system_on_base;
  p.on_surface_variant = SkColorSetRGB(0xC4, 0xC7, 0xC5);
  p.outline = SkColorSetRGB(0x8E, 0x91, 0x8F);
  p.separator = SkColorSetRGB(0x44, 0x47, 0x46);
  p.hover_on_subtle = SkColorSetRGB(0x37, 0x39, 0x3B);
  p.error = SkColorSetRGB(0xF2, 0xB8, 0xB5);
  p.on_error = SkColorSetRGB(0x60, 0x14, 0x10);
  p.positive = SkColorSetRGB(0x6D, 0xD5, 0x8C);
  p.warning = SkColorSetRGB(0xFD, 0xD6, 0x63);
  p.ansi_palette = DeriveAnsiPalette(dark, p.app_base, p.on_surface, p.primary,
                                     p.error, p.positive, p.warning);
  return p;
}

TEST(AmeliaThemeSyncTest, SerializesRequiredSchemaFields) {
  ThemeTokensPayload payload = BuildSamplePayload(7, true);
  std::string json = SerializeThemeTokensJson(payload);
  std::optional<base::DictValue> dict =
      base::JSONReader::ReadDict(json, base::JSON_PARSE_RFC);
  ASSERT_TRUE(dict.has_value());
  EXPECT_EQ(dict->FindInt("schema_version"), 1);
  EXPECT_EQ(dict->FindInt("generation"), 7);
  ASSERT_NE(dict->FindDouble("updated_at_ms"), std::nullopt);
  EXPECT_EQ(dict->FindBool("dark"), true);
  EXPECT_EQ(dict->Find("dark_mode"), nullptr);
  ASSERT_NE(dict->FindString("ui_font"), nullptr);
  EXPECT_EQ(*dict->FindString("ui_font"), "Roboto");
  EXPECT_EQ(dict->FindInt("ui_font_size"), 13);
  ASSERT_NE(dict->FindString("mono_font"), nullptr);
  EXPECT_EQ(*dict->FindString("mono_font"), "JetBrains Mono");
  EXPECT_EQ(dict->FindInt("mono_font_size"), 11);
  ASSERT_NE(dict->FindString("icon_theme"), nullptr);
  EXPECT_EQ(*dict->FindString("icon_theme"), "Amelia-Icons-Dark");

  const base::DictValue* colors = dict->FindDict("colors");
  ASSERT_NE(colors, nullptr);
  EXPECT_EQ(colors->size(), 21u);
  const char* required_keys[] = {
      "primary",
      "on_primary",
      "primary_container",
      "on_primary_container",
      "secondary_container",
      "app_base",
      "app_base_shaded",
      "base_elevated",
      "system_base_elevated_opaque",
      "system_on_base",
      "header",
      "header_unfocused",
      "on_surface",
      "on_surface_variant",
      "outline",
      "separator",
      "hover_on_subtle",
      "error",
      "on_error",
      "positive",
      "warning",
  };
  for (const char* key : required_keys) {
    const std::string* val = colors->FindString(key);
    ASSERT_NE(val, nullptr) << key;
    EXPECT_EQ(val->size(), 7u) << key;
    EXPECT_EQ((*val)[0], '#') << key;
  }
  EXPECT_EQ(*colors->FindString("primary"), "#a8c7fa");
  EXPECT_EQ(*colors->FindString("outline"), "#8e918f");
  EXPECT_EQ(*colors->FindString("error"), "#f2b8b5");

  const base::ListValue* ansi = dict->FindList("ansi_palette");
  ASSERT_NE(ansi, nullptr);
  EXPECT_EQ(ansi->size(), 16u);
  for (const base::Value& entry : *ansi) {
    ASSERT_TRUE(entry.is_string());
    EXPECT_EQ(entry.GetString().size(), 7u);
    EXPECT_EQ(entry.GetString()[0], '#');
  }
}

TEST(AmeliaThemeSyncTest, WritesThemeTokensAtomicallyAndIncrements) {
  base::ScopedTempDir temp_dir;
  ASSERT_TRUE(temp_dir.CreateUniqueTempDir());
  base::FilePath target = temp_dir.GetPath().Append("theme-tokens.json");

  ASSERT_TRUE(WriteThemeTokensFile(target, BuildSamplePayload(1, false)));
  EXPECT_TRUE(base::PathExists(target));
  EXPECT_FALSE(base::PathExists(target.AddExtension(".tmp")));

  std::string first_raw;
  ASSERT_TRUE(base::ReadFileToString(target, &first_raw));
  auto first_dict = base::JSONReader::ReadDict(first_raw, base::JSON_PARSE_RFC);
  ASSERT_TRUE(first_dict.has_value());
  EXPECT_EQ(first_dict->FindInt("generation"), 1);
  EXPECT_EQ(first_dict->FindBool("dark"), false);

  ASSERT_TRUE(WriteThemeTokensFile(target, BuildSamplePayload(2, true)));
  std::string second_raw;
  ASSERT_TRUE(base::ReadFileToString(target, &second_raw));
  auto second_dict =
      base::JSONReader::ReadDict(second_raw, base::JSON_PARSE_RFC);
  ASSERT_TRUE(second_dict.has_value());
  EXPECT_EQ(second_dict->FindInt("generation"), 2);
  EXPECT_EQ(second_dict->FindBool("dark"), true);
}

TEST(AmeliaThemeSyncTest, CompositesSemiTransparentTokensOverAppBase) {
  ThemeTokensPayload dark_payload = BuildSamplePayload(3, true);
  dark_payload.app_base = SkColorSetRGB(0x13, 0x13, 0x14);
  dark_payload.separator = SkColorSetARGB(0x24, 0xFF, 0xFF, 0xFF);
  dark_payload.hover_on_subtle = SkColorSetARGB(0x1A, 0xFF, 0xFF, 0xFF);

  auto dark_dict = base::JSONReader::ReadDict(
      SerializeThemeTokensJson(dark_payload), base::JSON_PARSE_RFC);
  ASSERT_TRUE(dark_dict.has_value());
  const base::DictValue* dark_colors = dark_dict->FindDict("colors");
  ASSERT_NE(dark_colors, nullptr);
  EXPECT_NE(*dark_colors->FindString("separator"), "#ffffff");
  EXPECT_NE(*dark_colors->FindString("hover_on_subtle"), "#ffffff");
  EXPECT_EQ(*dark_colors->FindString("separator"), "#343435");
  EXPECT_EQ(*dark_colors->FindString("hover_on_subtle"), "#2b2b2b");

  ThemeTokensPayload light_payload = BuildSamplePayload(4, false);
  light_payload.app_base = SkColorSetRGB(0xFF, 0xFF, 0xFF);
  light_payload.hover_on_subtle = SkColorSetARGB(0x1A, 0x00, 0x00, 0x00);

  auto light_dict = base::JSONReader::ReadDict(
      SerializeThemeTokensJson(light_payload), base::JSON_PARSE_RFC);
  ASSERT_TRUE(light_dict.has_value());
  const base::DictValue* light_colors = light_dict->FindDict("colors");
  ASSERT_NE(light_colors, nullptr);
  EXPECT_NE(*light_colors->FindString("hover_on_subtle"), "#000000");
  EXPECT_EQ(*light_colors->FindString("hover_on_subtle"), "#e5e5e5");
}

}
}
