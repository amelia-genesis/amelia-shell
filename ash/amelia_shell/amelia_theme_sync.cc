// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ash/amelia_shell/amelia_theme_sync.h"

#include <string>
#include <vector>

#include "ash/amelia_shell/amelia_desktop_entry.h"
#include "ash/shell.h"
#include "ash/style/color_util.h"
#include "ash/style/dark_light_mode_controller_impl.h"
#include "ash/style/typography.h"
#include "base/environment.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/no_destructor.h"
#include "base/path_service.h"
#include "base/process/kill.h"
#include "base/process/launch.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/values.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/aura/window.h"
#include "ui/chromeos/styles/cros_tokens_color_mappings.h"
#include "ui/color/color_provider.h"
#include "ui/color/color_provider_source.h"

namespace ash::amelia {
namespace {

std::string ToHexRgb(SkColor c) {
  return base::StringPrintf("#%02x%02x%02x", SkColorGetR(c), SkColorGetG(c),
                            SkColorGetB(c));
}

std::string ToBareHexRgb(SkColor c) {
  return base::StringPrintf("%02x%02x%02x", SkColorGetR(c), SkColorGetG(c),
                            SkColorGetB(c));
}

void WriteAtomicFile(const base::FilePath& target, const std::string& content) {
  base::CreateDirectory(target.DirName());
  base::FilePath tmp = target.AddExtension(".tmp");
  if (base::WriteFile(tmp, content)) {
    base::Move(tmp, target);
  }
}

void RunGSettingsBatch(const std::vector<std::vector<std::string>>& commands) {
  if (commands.empty()) {
    return;
  }
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  std::string path_env =
      env->GetVar("PATH").value_or("/usr/local/bin:/usr/bin:/bin");
  if (!IsExecutableAvailable("gsettings", path_env)) {
    return;
  }
  for (const auto& argv : commands) {
    if (argv.empty()) {
      continue;
    }
    base::LaunchOptions opts;
    opts.environment["GSETTINGS_BACKEND"] = "keyfile";
    base::Process proc = base::LaunchProcess(argv, opts);
    if (proc.IsValid()) {
      int exit_code = 0;
      proc.WaitForExitWithTimeout(base::Seconds(2), &exit_code);
    }
  }
}

base::SequencedTaskRunner* GetGSettingsRunner() {
  static base::NoDestructor<scoped_refptr<base::SequencedTaskRunner>> runner(
      base::ThreadPool::CreateSequencedTaskRunner(
          {base::MayBlock(), base::TaskPriority::BEST_EFFORT}));
  return runner->get();
}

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

std::string EscapeXml(const std::string& input) {
  std::string out;
  out.reserve(input.size());
  for (char c : input) {
    switch (c) {
      case '&':
        out += "&amp;";
        break;
      case '<':
        out += "&lt;";
        break;
      case '>':
        out += "&gt;";
        break;
      case '"':
        out += "&quot;";
        break;
      case '\'':
        out += "&apos;";
        break;
      default:
        out.push_back(c);
        break;
    }
  }
  return out;
}

std::string EscapeCssString(const std::string& input) {
  std::string out;
  out.reserve(input.size());
  for (char c : input) {
    if (c == '"' || c == '\\') {
      out.push_back('\\');
    }
    if (c != '\n' && c != '\r') {
      out.push_back(c);
    }
  }
  return out;
}

void ReadAmeliaThemePrefs(const base::FilePath& config_home,
                          std::string* out_ui_font,
                          int* out_ui_font_size,
                          std::string* out_icon_theme) {
  base::FilePath state_path =
      config_home.Append("amelia-shell").Append("settings-state.json");
  std::string raw;
  if (!base::PathExists(state_path) ||
      !base::ReadFileToString(state_path, &raw)) {
    return;
  }
  std::optional<base::DictValue> dict =
      base::JSONReader::ReadDict(raw, base::JSON_PARSE_RFC);
  if (!dict) {
    return;
  }
  if (const std::string* font = dict->FindString("ash.personalization.ui_font");
      font && !font->empty()) {
    *out_ui_font = *font;
  }
  if (std::optional<int> sz = dict->FindInt("ash.personalization.ui_font_size");
      sz && *sz >= 10 && *sz <= 18) {
    *out_ui_font_size = *sz;
  }
  if (const std::string* icon =
          dict->FindString("ash.personalization.icon_theme");
      icon && !icon->empty()) {
    *out_icon_theme = *icon;
  }
}

void WriteIsolatedFontconfig(const base::FilePath& config_home,
                             const std::string& ui_font) {
  const std::string xml_font = EscapeXml(ui_font.empty() ? "Roboto" : ui_font);
  const std::string fallback_roboto =
      (ui_font == "Roboto" || ui_font.empty())
          ? ""
          : "      <family>Roboto</family>\n";
  std::string match_rules;
  for (const char* family : {"Noto Sans", "Adwaita Sans", "Cantarell"}) {
    if (ui_font == family) {
      continue;
    }
    match_rules += std::string("  <match target=\"pattern\">\n"
                               "    <test name=\"family\" compare=\"eq\"><string>") +
                   family +
                   "</string></test>\n"
                   "    <edit name=\"family\" mode=\"prepend\" binding=\"strong\"><string>" +
                   xml_font +
                   "</string></edit>\n"
                   "  </match>\n";
  }
  const std::string content =
      "<?xml version=\"1.0\"?>\n"
      "<!DOCTYPE fontconfig SYSTEM \"urn:fontconfig:fonts.dtd\">\n"
      "<fontconfig>\n"
      "  <include ignore_missing=\"yes\">/etc/fonts/fonts.conf</include>\n"
      "  <alias>\n"
      "    <family>sans-serif</family>\n"
      "    <prefer>\n"
      "      <family>" + xml_font + "</family>\n" + fallback_roboto +
      "    </prefer>\n"
      "  </alias>\n"
      "  <alias>\n"
      "    <family>system-ui</family>\n"
      "    <prefer>\n"
      "      <family>" + xml_font + "</family>\n" + fallback_roboto +
      "    </prefer>\n"
      "  </alias>\n" +
      match_rules +
      "</fontconfig>\n";
  WriteAtomicFile(
      config_home.Append("amelia-shell").Append("fontconfig").Append("fonts.conf"),
      content);
}

}  // namespace

AmeliaThemeSync::AmeliaThemeSync() = default;

AmeliaThemeSync::~AmeliaThemeSync() {
  Shutdown();
}

void AmeliaThemeSync::Initialize() {
  if (!ash::Shell::HasInstance()) {
    return;
  }
  if (aura::Window* root = ash::Shell::GetPrimaryRootWindow()) {
    if (ui::ColorProviderSource* source =
            ash::ColorUtil::GetColorProviderSourceForWindow(root)) {
      Observe(source);
    }
  }
  palette_controller_ = ash::Shell::Get()->color_palette_controller();
  if (palette_controller_) {
    palette_controller_->AddObserver(this);
  }
  dark_light_controller_ = ash::DarkLightModeControllerImpl::Get();
  if (dark_light_controller_) {
    dark_light_controller_->AddObserver(this);
  }
  ScheduleSync();
}

void AmeliaThemeSync::Shutdown() {
  Observe(nullptr);
  if (palette_controller_) {
    palette_controller_->RemoveObserver(this);
    palette_controller_ = nullptr;
  }
  if (dark_light_controller_) {
    dark_light_controller_->RemoveObserver(this);
    dark_light_controller_ = nullptr;
  }
}

void AmeliaThemeSync::ForceSync() {
  SyncNow();
}

void AmeliaThemeSync::OnColorProviderChanged() {
  ScheduleSync();
}

void AmeliaThemeSync::OnColorPaletteChanging(
    const ash::ColorPaletteSeed& seed) {
  ScheduleSync();
}

void AmeliaThemeSync::OnColorModeChanged(bool dark_mode_enabled) {
  ScheduleSync();
}

void AmeliaThemeSync::ScheduleSync() {
  if (sync_scheduled_) {
    return;
  }
  sync_scheduled_ = true;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&AmeliaThemeSync::SyncNow, weak_factory_.GetWeakPtr()));
}

void AmeliaThemeSync::SyncNow() {
  sync_scheduled_ = false;
  if (!ash::Shell::HasInstance()) {
    return;
  }
  aura::Window* root = ash::Shell::GetPrimaryRootWindow();
  if (!root) {
    return;
  }
  ui::ColorProviderSource* source =
      ash::ColorUtil::GetColorProviderSourceForWindow(root);
  const ui::ColorProvider* cp = source ? source->GetColorProvider() : nullptr;
  if (!cp) {
    return;
  }

  const bool is_dark =
      dark_light_controller_ && dark_light_controller_->IsDarkModeEnabled();
  const base::FilePath config_home = GetXdgConfigHome();
  std::string ui_font = "Roboto";
  int ui_font_size = 12;
  std::string icon_theme = is_dark ? "Amelia-Icons-Dark" : "Amelia-Icons";
  ReadAmeliaThemePrefs(config_home, &ui_font, &ui_font_size, &icon_theme);
  if (icon_theme.empty() || icon_theme == "Amelia-Icons" ||
      icon_theme == "Amelia-Icons-Dark") {
    icon_theme = is_dark ? "Amelia-Icons-Dark" : "Amelia-Icons";
  }
  ash::TypographyProvider::SetUiFont(ui_font, ui_font_size);
  WriteIsolatedFontconfig(config_home, ui_font);
  const std::string css_font = EscapeCssString(ui_font);
  const int gtk_pt = std::max(8, ui_font_size - 2);

  const SkColor primary = cp->GetColor(cros_tokens::kCrosSysPrimary);
  const SkColor on_primary = cp->GetColor(cros_tokens::kCrosSysOnPrimary);
  const SkColor primary_container =
      cp->GetColor(cros_tokens::kCrosSysPrimaryContainer);
  const SkColor on_primary_container =
      cp->GetColor(cros_tokens::kCrosSysOnPrimaryContainer);
  const SkColor app_base = cp->GetColor(cros_tokens::kCrosSysAppBase);
  const SkColor app_base_shaded =
      cp->GetColor(cros_tokens::kCrosSysAppBaseShaded);
  const SkColor base_elevated = cp->GetColor(cros_tokens::kCrosSysBaseElevated);
  const SkColor header = cp->GetColor(cros_tokens::kCrosSysHeader);
  const SkColor header_unfocused =
      cp->GetColor(cros_tokens::kCrosSysHeaderUnfocused);
  const SkColor on_surface = cp->GetColor(cros_tokens::kCrosSysOnSurface);
  const SkColor on_surface_variant =
      cp->GetColor(cros_tokens::kCrosSysOnSurfaceVariant);
  const SkColor error_color = cp->GetColor(cros_tokens::kCrosSysError);
  const SkColor on_error = cp->GetColor(cros_tokens::kCrosSysOnError);
  const SkColor positive = cp->GetColor(cros_tokens::kCrosSysPositive);
  const SkColor warning = cp->GetColor(cros_tokens::kCrosSysWarning);

  const base::FilePath theme_dir = GetXdgDataHome()
                                       .Append("amelia-shell")
                                       .Append("themes")
                                       .Append("Amelia-MD3");

  WriteAtomicFile(theme_dir.Append("index.theme"),
                  "[Desktop Entry]\n"
                  "Type=X-GNOME-Metatheme\n"
                  "Name=Amelia-MD3\n"
                  "Comment=Auto-generated Material Design 3 theme for Amelia Shell\n"
                  "Encoding=UTF-8\n\n"
                  "[X-GNOME-Metatheme]\n"
                  "GtkTheme=Amelia-MD3\n"
                  "IconTheme=" + icon_theme + "\n");

  const std::string gtk4_css = base::StringPrintf(
      "@import url(\"resource:///org/gtk/libgtk/theme/Default/%s\");\n"
      "@define-color accent_color %s;\n"
      "@define-color accent_bg_color %s;\n"
      "@define-color accent_fg_color %s;\n"
      "@define-color destructive_color %s;\n"
      "@define-color destructive_bg_color %s;\n"
      "@define-color destructive_fg_color %s;\n"
      "@define-color success_color %s;\n"
      "@define-color warning_color %s;\n"
      "@define-color error_color %s;\n"
      "@define-color window_bg_color %s;\n"
      "@define-color window_fg_color %s;\n"
      "@define-color view_bg_color %s;\n"
      "@define-color view_fg_color %s;\n"
      "@define-color headerbar_bg_color %s;\n"
      "@define-color headerbar_fg_color %s;\n"
      "@define-color headerbar_backdrop_color %s;\n"
      "@define-color sidebar_bg_color %s;\n"
      "@define-color sidebar_fg_color %s;\n"
      "@define-color secondary_sidebar_bg_color %s;\n"
      "@define-color secondary_sidebar_fg_color %s;\n"
      "@define-color card_bg_color %s;\n"
      "@define-color card_fg_color %s;\n"
      "@define-color dialog_bg_color %s;\n"
      "@define-color dialog_fg_color %s;\n"
      "@define-color shade_color %s;\n"
      "@define-color scrollbar_outline_color %s;\n"
      "@define-color popover_bg_color %s;\n"
      "@define-color popover_fg_color %s;\n"
      "* { font-family: \"%s\", \"Roboto\", sans-serif; }\n"
      "window, .background { border-radius: 12px; }\n"
      "button.suggested-action { border-radius: 9999px; }\n"
      "entry, searchbar entry { border-radius: 9999px; }\n"
      ".navigation-sidebar { background-color: %s; color: %s; }\n"
      "windowcontrols { color: %s; }\n",
      is_dark ? "Default-dark.css" : "Default-light.css",
      ToHexRgb(primary).c_str(), ToHexRgb(primary).c_str(),
      ToHexRgb(on_primary).c_str(), ToHexRgb(error_color).c_str(),
      ToHexRgb(error_color).c_str(), ToHexRgb(on_error).c_str(),
      ToHexRgb(positive).c_str(), ToHexRgb(warning).c_str(),
      ToHexRgb(error_color).c_str(), ToHexRgb(app_base).c_str(),
      ToHexRgb(on_surface).c_str(), ToHexRgb(app_base).c_str(),
      ToHexRgb(on_surface).c_str(), ToHexRgb(header).c_str(),
      ToHexRgb(on_surface).c_str(), ToHexRgb(header_unfocused).c_str(),
      ToHexRgb(app_base_shaded).c_str(), ToHexRgb(on_surface).c_str(),
      ToHexRgb(app_base_shaded).c_str(), ToHexRgb(on_surface_variant).c_str(),
      ToHexRgb(base_elevated).c_str(), ToHexRgb(on_surface).c_str(),
      ToHexRgb(base_elevated).c_str(), ToHexRgb(on_surface).c_str(),
      is_dark ? "rgba(0, 0, 0, 0.36)" : "rgba(0, 0, 0, 0.07)",
      ToHexRgb(app_base_shaded).c_str(),
      ToHexRgb(base_elevated).c_str(), ToHexRgb(on_surface).c_str(),
      css_font.c_str(), ToHexRgb(app_base_shaded).c_str(),
      ToHexRgb(on_surface).c_str(), ToHexRgb(on_surface).c_str());

  WriteAtomicFile(theme_dir.Append("gtk-4.0").Append("gtk.css"), gtk4_css);

  const std::string gtk3_css = base::StringPrintf(
      "@import url(\"resource:///org/gtk/libgtk/theme/Adwaita/%s\");\n"
      "@define-color theme_bg_color %s;\n"
      "@define-color theme_fg_color %s;\n"
      "@define-color theme_base_color %s;\n"
      "@define-color theme_text_color %s;\n"
      "@define-color theme_selected_bg_color %s;\n"
      "@define-color theme_selected_fg_color %s;\n"
      "@define-color insensitive_bg_color %s;\n"
      "@define-color insensitive_fg_color %s;\n"
      "@define-color borders %s;\n"
      "* { font-family: \"%s\", \"Roboto\", sans-serif; }\n"
      "headerbar { background-color: %s; color: %s; }\n"
      "button { border-radius: 10px; }\n"
      "entry { border-radius: 10px; }\n",
      is_dark ? "gtk-contained-dark.css" : "gtk-contained.css",
      ToHexRgb(app_base).c_str(), ToHexRgb(on_surface).c_str(),
      ToHexRgb(base_elevated).c_str(), ToHexRgb(on_surface).c_str(),
      ToHexRgb(primary_container).c_str(),
      ToHexRgb(on_primary_container).c_str(), ToHexRgb(app_base_shaded).c_str(),
      ToHexRgb(on_surface_variant).c_str(), ToHexRgb(app_base_shaded).c_str(),
      css_font.c_str(), ToHexRgb(header).c_str(), ToHexRgb(on_surface).c_str());

  WriteAtomicFile(theme_dir.Append("gtk-3.0").Append("gtk.css"), gtk3_css);
  base::DeleteFile(theme_dir.Append("gtk-3.0").Append("settings.ini"));
  base::DeleteFile(theme_dir.Append("gtk-4.0").Append("settings.ini"));

  const base::FilePath foot_dir =
      config_home.Append("amelia-shell").Append("foot");
  const std::string foot_palette = base::StringPrintf(
      "background=%s\n"
      "foreground=%s\n"
      "selection-background=%s\n"
      "selection-foreground=%s\n"
      "regular4=%s\n"
      "bright4=%s\n",
      ToBareHexRgb(app_base).c_str(), ToBareHexRgb(on_surface).c_str(),
      ToBareHexRgb(primary_container).c_str(),
      ToBareHexRgb(on_primary_container).c_str(), ToBareHexRgb(primary).c_str(),
      ToBareHexRgb(primary).c_str());
  const std::string foot_colors =
      std::string("[colors-dark]\n") + foot_palette + "\n[colors-light]\n" +
      foot_palette;
  WriteAtomicFile(foot_dir.Append("amelia-colors.ini"), foot_colors);

  const base::FilePath foot_ini = foot_dir.Append("foot.ini");
  if (!base::PathExists(foot_ini)) {
    WriteAtomicFile(foot_ini,
                    "include=" + foot_dir.Append("amelia-colors.ini").value() +
                        "\n\n[main]\nfont=monospace:size=11\npad=12x12\n");
  }

  const base::FilePath shell_config = config_home.Append("amelia-shell");
  auto join_palette = [](const std::vector<SkColor>& colors) {
    std::string out;
    for (size_t i = 0; i < colors.size(); ++i) {
      if (i) {
        out += ", ";
      }
      out += ToHexRgb(colors[i]);
    }
    return out;
  };
  const std::vector<SkColor> active_colors = {
      on_surface,         app_base_shaded,      base_elevated,
      base_elevated,      app_base_shaded,      app_base_shaded,
      on_surface,         on_primary,           on_surface,
      base_elevated,      app_base,             app_base_shaded,
      primary,            on_primary,           primary,
      primary,            app_base_shaded,      app_base,
      base_elevated,      on_surface,           on_surface_variant,
      primary};
  const std::vector<SkColor> disabled_colors = {
      on_surface_variant, app_base_shaded,      base_elevated,
      base_elevated,      app_base_shaded,      app_base_shaded,
      on_surface_variant, on_primary,           on_surface_variant,
      app_base,           app_base,             app_base_shaded,
      primary_container,  on_primary_container, on_surface_variant,
      on_surface_variant, app_base_shaded,      app_base,
      base_elevated,      on_surface_variant,   on_surface_variant,
      primary_container};
  const std::string active_palette = join_palette(active_colors);
  const std::string disabled_palette = join_palette(disabled_colors);
  const std::string qt_palette = "[ColorScheme]\nactive_colors=" +
                                 active_palette + "\ndisabled_colors=" +
                                 disabled_palette + "\ninactive_colors=" +
                                 active_palette + "\n";
  const std::string qt_font =
      ui_font + "," + std::to_string(gtk_pt) + ",-1,5,400,0,0,0,0,0";
  const std::string qt_fixed =
      "monospace," + std::to_string(gtk_pt) + ",-1,5,400,0,0,0,0,0";
  for (const std::string version : {"qt6ct", "qt5ct"}) {
    const base::FilePath qt_dir = shell_config.Append(version);
    WriteAtomicFile(qt_dir.Append("colors").Append("amelia-md3.conf"),
                    qt_palette);
    WriteAtomicFile(
        qt_dir.Append(version + ".conf"),
        "[Appearance]\nstyle=Fusion\ncustom_palette=true\ncolor_scheme_path=" +
            qt_dir.Append("colors").Append("amelia-md3.conf").value() +
            "\nicon_theme=" + icon_theme + "\n\n[Fonts]\ngeneral=\"" +
            qt_font + "\"\nfixed=\"" + qt_fixed + "\"\n");
  }
  auto rgb = [](SkColor color) {
    return base::StringPrintf("%d,%d,%d", SkColorGetR(color),
                              SkColorGetG(color), SkColorGetB(color));
  };
  const std::string kde_colors =
      "[General]\nColorScheme=Amelia-MD3\n\n[Icons]\nTheme=" + icon_theme +
      "\n\n[Colors:Window]\nBackgroundNormal=" + rgb(app_base) +
      "\nForegroundNormal=" + rgb(on_surface) +
      "\n\n[Colors:View]\nBackgroundNormal=" + rgb(base_elevated) +
      "\nForegroundNormal=" + rgb(on_surface) +
      "\n\n[Colors:Button]\nBackgroundNormal=" + rgb(app_base_shaded) +
      "\nForegroundNormal=" + rgb(on_surface) +
      "\n\n[Colors:Selection]\nBackgroundNormal=" + rgb(primary) +
      "\nForegroundNormal=" + rgb(on_primary) + "\n";
  WriteAtomicFile(shell_config.Append("kdeglobals"), kde_colors);

  std::vector<std::vector<std::string>> gsettings_cmds = {
      {"gsettings", "set", "org.gnome.desktop.interface", "color-scheme",
       is_dark ? "prefer-dark" : "default"},
      {"gsettings", "set", "org.gnome.desktop.interface", "gtk-theme",
       "Amelia-MD3"},
      {"gsettings", "set", "org.gnome.desktop.interface", "icon-theme",
       icon_theme},
      {"gsettings", "set", "org.gnome.desktop.interface", "font-name",
       ui_font + " " + std::to_string(gtk_pt)},
      {"gsettings", "set", "org.gnome.desktop.interface", "document-font-name",
       ui_font + " " + std::to_string(gtk_pt + 1)},
      {"gsettings", "set", "org.gnome.desktop.wm.preferences", "button-layout",
       ":minimize,maximize,close"},
  };
  GetGSettingsRunner()->PostTask(
      FROM_HERE,
      base::BindOnce(&RunGSettingsBatch, std::move(gsettings_cmds)));
}

}
