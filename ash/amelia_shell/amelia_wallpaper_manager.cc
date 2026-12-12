// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ash/amelia_shell/amelia_wallpaper_manager.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ash/amelia_shell/amelia_desktop_entry.h"
#include "ash/wallpaper/wallpaper_controller_impl.h"
#include "base/auto_reset.h"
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
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkCanvas.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkRect.h"
#include "third_party/skia/include/core/SkSamplingOptions.h"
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

SkBitmap NormalizeWallpaperBitmap(const SkBitmap& src) {
  if (src.drawsNothing() || src.width() <= 0 || src.height() <= 0) {
    return SkBitmap();
  }
  int target_w = src.width();
  int target_h = src.height();
  if (target_w > kMaxWallpaperDimension || target_h > kMaxWallpaperDimension) {
    const double scale =
        static_cast<double>(kMaxWallpaperDimension) /
        static_cast<double>(std::max(target_w, target_h));
    target_w = std::max(1, static_cast<int>(std::lround(target_w * scale)));
    target_h = std::max(1, static_cast<int>(std::lround(target_h * scale)));
  }
  SkBitmap normalized;
  if (!normalized.tryAllocN32Pixels(target_w, target_h, false)) {
    return SkBitmap();
  }
  normalized.eraseColor(SK_ColorBLACK);
  SkCanvas canvas(normalized);
  if (target_w == src.width() && target_h == src.height()) {
    canvas.drawImage(src.asImage(), 0, 0);
  } else {
    canvas.drawImageRect(
        src.asImage(), SkRect::MakeIWH(src.width(), src.height()),
        SkRect::MakeIWH(target_w, target_h),
        SkSamplingOptions(SkFilterMode::kLinear), nullptr,
        SkCanvas::kFast_SrcRectConstraint);
  }
  normalized.setImmutable();
  return normalized;
}

SkBitmap DecodeWallpaperBitmap(const base::FilePath& path) {
  std::optional<std::vector<uint8_t>> bytes = base::ReadFileToBytes(path);
  if (bytes && !bytes->empty()) {
    const std::string ext = base::ToLowerASCII(path.Extension());
    if (ext == ".png") {
      SkBitmap bmp = gfx::PNGCodec::Decode(*bytes);
      if (!bmp.drawsNothing()) {
        return NormalizeWallpaperBitmap(bmp);
      }
    } else if (ext == ".jpg" || ext == ".jpeg") {
      SkBitmap bmp = gfx::JPEGCodec::Decode(*bytes);
      if (!bmp.drawsNothing()) {
        return NormalizeWallpaperBitmap(bmp);
      }
    }
  }

  return NormalizeWallpaperBitmap(
      DecodeImageViaGdkPixbuf(path, 0, kMaxWallpaperDimension));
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
  reapply_attempts_ = 0;

  if (controller_) {
    controller_->AddObserver(this);
  }

  ReloadFromConfig();
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(
          [](base::WeakPtr<AmeliaWallpaperManager> self) {
            if (!self || !self->controller_) {
              return;
            }
            if (self->controller_->GetWallpaperType() ==
                ash::WallpaperType::kCustomized) {
              return;
            }
            self->ForceReloadFromConfig();
          },
          weak_factory_.GetWeakPtr()),
      base::Milliseconds(350));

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
  weak_factory_.InvalidateWeakPtrs();
  watcher_.reset();
  if (controller_) {
    controller_->RemoveObserver(this);
    controller_ = nullptr;
  }
}

void AmeliaWallpaperManager::ForceReloadFromConfig() {
  last_applied_path_.clear();
  fallback_applied_ = false;
  ReloadFromConfig();
}

void AmeliaWallpaperManager::OnWallpaperChanged() {
  if (!controller_ || applying_wallpaper_) {
    return;
  }
  if (controller_->GetWallpaperType() != ash::WallpaperType::kCustomized &&
      reapply_attempts_ < 4) {
    ++reapply_attempts_;
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&AmeliaWallpaperManager::ForceReloadFromConfig,
                       weak_factory_.GetWeakPtr()));
  }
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

  if (last_applied_path_.empty() && !fallback_applied_) {
    fallback_applied_ = true;
    base::AutoReset<bool> applying(&applying_wallpaper_, true);
    controller_->SetDecodedCustomWallpaper(
        account_id_, "amelia-fallback.png",
        ash::WALLPAPER_LAYOUT_CENTER_CROPPED, false, base::DoNothing(),
        std::string(), CreateFallbackWallpaperImage());
  }
}

void AmeliaWallpaperManager::SetOpenPickerCallback(
    base::RepeatingClosure callback) {
  open_picker_callback_ = std::move(callback);
}

void AmeliaWallpaperManager::OpenWallpaperPicker() {
  if (open_picker_callback_) {
    open_picker_callback_.Run();
    return;
  }
  LOG(WARNING) << "Native wallpaper picker callback is not configured.";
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
  fallback_applied_ = false;
  base::AutoReset<bool> applying(&applying_wallpaper_, true);
  controller_->SetDecodedCustomWallpaper(
      account_id_, image_path.BaseName().value(), layout, false,
      base::DoNothing(), image_path.value(), image);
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
