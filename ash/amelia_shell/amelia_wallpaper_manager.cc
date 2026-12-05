// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ash/amelia_shell/amelia_wallpaper_manager.h"

#if defined(AMELIA_USE_GDK_PIXBUF)
#include <gdk-pixbuf/gdk-pixbuf.h>
#endif

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ash/amelia_shell/amelia_desktop_entry.h"
#include "ash/wallpaper/wallpaper_controller_impl.h"
#include "base/environment.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/logging.h"
#include "base/process/kill.h"
#include "base/process/launch.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkImageInfo.h"
#include "third_party/skia/include/core/SkPixmap.h"
#include "ui/gfx/codec/jpeg_codec.h"
#include "ui/gfx/codec/png_codec.h"

namespace ash::amelia {
namespace {

constexpr int kMaxWallpaperDimension = 3840;

ash::WallpaperLayout ParseLayout(std::string_view value) {
  std::string lower = base::ToLowerASCII(value);
  if (lower == "center" || lower == "fit") {
    return ash::WALLPAPER_LAYOUT_CENTER;
  }
  if (lower == "stretch") {
    return ash::WALLPAPER_LAYOUT_STRETCH;
  }
  if (lower == "tile") {
    return ash::WALLPAPER_LAYOUT_TILE;
  }
  return ash::WALLPAPER_LAYOUT_CENTER_CROPPED;
}

bool HasImageExtension(const base::FilePath& path) {
  const std::string ext = base::ToLowerASCII(path.Extension());
  return ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".webp" ||
         ext == ".bmp";
}

SkBitmap DecodeWallpaperBitmap(const base::FilePath& path) {
  std::optional<std::vector<uint8_t>> bytes = base::ReadFileToBytes(path);
  if (bytes && !bytes->empty()) {
    const std::string ext = base::ToLowerASCII(path.Extension());
    if (ext == ".png") {
      SkBitmap bmp = gfx::PNGCodec::Decode(*bytes);
      if (!bmp.drawsNothing()) {
        return bmp;
      }
    } else if (ext == ".jpg" || ext == ".jpeg") {
      SkBitmap bmp = gfx::JPEGCodec::Decode(*bytes);
      if (!bmp.drawsNothing()) {
        return bmp;
      }
    }
  }

#if defined(AMELIA_USE_GDK_PIXBUF)
  GError* error = nullptr;
  GdkPixbuf* pixbuf = gdk_pixbuf_new_from_file(path.value().c_str(), &error);
  if (error) {
    g_error_free(error);
  }
  if (!pixbuf) {
    return SkBitmap();
  }
  const int orig_w = gdk_pixbuf_get_width(pixbuf);
  const int orig_h = gdk_pixbuf_get_height(pixbuf);
  if (orig_w > kMaxWallpaperDimension || orig_h > kMaxWallpaperDimension) {
    double scale = std::min(static_cast<double>(kMaxWallpaperDimension) / orig_w,
                            static_cast<double>(kMaxWallpaperDimension) / orig_h);
    int dst_w = std::max(1, static_cast<int>(orig_w * scale));
    int dst_h = std::max(1, static_cast<int>(orig_h * scale));
    GdkPixbuf* scaled =
        gdk_pixbuf_scale_simple(pixbuf, dst_w, dst_h, GDK_INTERP_BILINEAR);
    g_object_unref(pixbuf);
    pixbuf = scaled;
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
      bmp.allocN32Pixels(w, h);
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

struct WallpaperConfig {
  base::FilePath path;
  ash::WallpaperLayout layout = ash::WALLPAPER_LAYOUT_CENTER_CROPPED;
};

std::optional<WallpaperConfig> ReadWallpaperConfig(
    const base::FilePath& config_file) {
  std::string content;
  if (!base::PathExists(config_file) ||
      !base::ReadFileToString(config_file, &content)) {
    return std::nullopt;
  }
  WallpaperConfig cfg;
  for (std::string_view raw_line :
       base::SplitStringPiece(content, "\n", base::TRIM_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    if (raw_line.empty() || raw_line.front() == '#') {
      continue;
    }
    size_t eq = raw_line.find('=');
    if (eq == std::string_view::npos) {
      continue;
    }
    std::string_view key =
        base::TrimWhitespaceASCII(raw_line.substr(0, eq), base::TRIM_ALL);
    std::string_view val =
        base::TrimWhitespaceASCII(raw_line.substr(eq + 1), base::TRIM_ALL);
    if (key == "path" && !val.empty()) {
      cfg.path = base::FilePath(val);
    } else if (key == "layout" && !val.empty()) {
      cfg.layout = ParseLayout(val);
    }
  }
  if (cfg.path.empty()) {
    return std::nullopt;
  }
  return cfg;
}

}  // namespace

AmeliaWallpaperManager::AmeliaWallpaperManager() = default;

AmeliaWallpaperManager::~AmeliaWallpaperManager() {
  Shutdown();
}

void AmeliaWallpaperManager::Initialize(
    ash::WallpaperControllerImpl* controller,
    const AccountId& account_id,
    const base::FilePath& config_dir) {
  controller_ = controller;
  account_id_ = account_id;
  config_dir_ = config_dir;
  config_file_ = config_dir.Append("wallpaper.conf");

  ReloadFromConfig();

  if (!config_dir_.empty()) {
    watcher_ = std::make_unique<base::FilePathWatcher>();
    if (!watcher_->Watch(
            config_dir_, base::FilePathWatcher::Type::kNonRecursive,
            base::BindRepeating(&AmeliaWallpaperManager::OnConfigDirChanged,
                                weak_factory_.GetWeakPtr()))) {
      LOG(WARNING) << "Failed to watch wallpaper config directory: "
                   << config_dir_.value();
      watcher_.reset();
    }
  }
}

void AmeliaWallpaperManager::Shutdown() {
  watcher_.reset();
  controller_ = nullptr;
}

void AmeliaWallpaperManager::ReloadFromConfig() {
  if (!controller_) {
    return;
  }

  if (std::optional<WallpaperConfig> cfg = ReadWallpaperConfig(config_file_)) {
    if (cfg->path == last_applied_path_ &&
        cfg->layout == last_applied_layout_) {
      return;
    }
    if (ApplyWallpaperFile(cfg->path, cfg->layout)) {
      return;
    }
    LOG(WARNING) << "Configured wallpaper could not be loaded: "
                 << cfg->path.value();
  }

  base::FilePath default_path = FindDefaultSystemWallpaper();
  if (!default_path.empty()) {
    if (default_path == last_applied_path_ &&
        last_applied_layout_ == ash::WALLPAPER_LAYOUT_CENTER_CROPPED) {
      return;
    }
    if (ApplyWallpaperFile(default_path,
                           ash::WALLPAPER_LAYOUT_CENTER_CROPPED)) {
      return;
    }
  }

  if (last_applied_path_.empty()) {
    controller_->SetDecodedCustomWallpaper(
        account_id_, "amelia-fallback.png",
        ash::WALLPAPER_LAYOUT_CENTER_CROPPED, /*preview_mode=*/false,
        base::DoNothing(), /*file_path=*/std::string(),
        CreateFallbackWallpaperImage());
  }
}

void AmeliaWallpaperManager::OpenWallpaperPicker() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  std::string path_env =
      env->GetVar("PATH").value_or("/usr/local/bin:/usr/bin:/bin");

  std::vector<std::string> argv;
  if (IsExecutableAvailable("amelia-wallpaper-picker", path_env)) {
    argv = {"amelia-wallpaper-picker"};
  } else if (base::PathExists(
                 base::FilePath("/usr/bin/amelia-wallpaper-picker"))) {
    argv = {"/usr/bin/amelia-wallpaper-picker"};
  } else if (IsExecutableAvailable("amelia-wallpaper", path_env)) {
    argv = {"amelia-wallpaper", "picker"};
  } else {
    LOG(WARNING) << "amelia-wallpaper-picker not found in PATH.";
    return;
  }

  base::LaunchOptions opts;
  opts.new_process_group = true;
  base::Process proc = base::LaunchProcess(argv, opts);
  if (proc.IsValid()) {
    base::EnsureProcessGetsReaped(std::move(proc));
  }
}

gfx::ImageSkia AmeliaWallpaperManager::CreateFallbackWallpaperImage() {
  constexpr int kWidth = 1920;
  constexpr int kHeight = 1080;
  SkBitmap bmp;
  bmp.allocN32Pixels(kWidth, kHeight);
  for (int y = 0; y < kHeight; ++y) {
    const float ty = static_cast<float>(y) / static_cast<float>(kHeight - 1);
    uint32_t* row = bmp.getAddr32(0, y);
    for (int x = 0; x < kWidth; ++x) {
      const float tx = static_cast<float>(x) / static_cast<float>(kWidth - 1);
      const float t = 0.55f * ty + 0.45f * tx;
      const uint8_t r = static_cast<uint8_t>(22.f + t * 38.f);
      const uint8_t g = static_cast<uint8_t>(34.f + t * 58.f);
      const uint8_t b = static_cast<uint8_t>(58.f + t * 84.f);
      row[x] = SkColorSetARGB(255, r, g, b);
    }
  }
  bmp.setImmutable();
  return gfx::ImageSkia::CreateFrom1xBitmap(bmp);
}

void AmeliaWallpaperManager::OnConfigDirChanged(const base::FilePath& path,
                                                bool error) {
  if (error) {
    return;
  }
  ReloadFromConfig();
}

bool AmeliaWallpaperManager::ApplyWallpaperFile(
    const base::FilePath& image_path,
    ash::WallpaperLayout layout) {
  if (!controller_ || image_path.empty() || !base::PathExists(image_path)) {
    return false;
  }
  SkBitmap bmp = DecodeWallpaperBitmap(image_path);
  if (bmp.drawsNothing()) {
    return false;
  }
  gfx::ImageSkia image = gfx::ImageSkia::CreateFrom1xBitmap(bmp);
  last_applied_path_ = image_path;
  last_applied_layout_ = layout;
  controller_->SetDecodedCustomWallpaper(
      account_id_, image_path.BaseName().value(), layout,
      /*preview_mode=*/false, base::DoNothing(), image_path.value(), image);
  return true;
}

base::FilePath AmeliaWallpaperManager::FindDefaultSystemWallpaper() const {
  constexpr std::array<const char*, 8> kDirectCandidates = {
      "/usr/share/backgrounds/amelia/default.png",
      "/usr/share/backgrounds/amelia/default.jpg",
      "/usr/share/backgrounds/amelia/default.webp",
      "/usr/share/desktop-base/active-theme/wallpaper/contents/images/"
      "3840x2160.png",
      "/usr/share/desktop-base/active-theme/wallpaper/contents/images/"
      "2560x1440.png",
      "/usr/share/desktop-base/active-theme/wallpaper/contents/images/"
      "1920x1080.png",
      "/usr/share/desktop-base/active-theme/wallpaper/contents/images/"
      "1920x1080.jpg",
      "/usr/share/images/desktop-base/default",
  };
  for (const char* candidate : kDirectCandidates) {
    base::FilePath path(candidate);
    if (base::PathExists(path) && !base::DirectoryExists(path)) {
      return path;
    }
  }

  constexpr std::array<const char*, 3> kSearchDirs = {
      "/usr/share/desktop-base/active-theme/wallpaper/contents/images",
      "/usr/share/backgrounds",
      "/usr/share/images/desktop-base",
  };
  for (const char* dir_str : kSearchDirs) {
    base::FilePath dir(dir_str);
    if (!base::DirectoryExists(dir)) {
      continue;
    }
    base::FileEnumerator enumerator(dir, /*recursive=*/true,
                                    base::FileEnumerator::FILES);
    for (base::FilePath file = enumerator.Next(); !file.empty();
         file = enumerator.Next()) {
      if (HasImageExtension(file)) {
        return file;
      }
    }
  }
  return base::FilePath();
}

}  // namespace ash::amelia
