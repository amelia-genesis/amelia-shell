#include "ash/amelia_shell/amelia_portal_bridge.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ash/amelia_shell/amelia_desktop_entry.h"
#include "ash/amelia_shell/amelia_personalization_store.h"
#include "ash/amelia_shell/amelia_wallpaper_manager.h"
#include "ash/public/cpp/shell_window_ids.h"
#include "ash/public/cpp/window_properties.h"
#include "ash/shell.h"
#include "ash/style/pill_button.h"
#include "ash/style/typography.h"
#include "base/environment.h"
#include "base/files/file.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_file.h"
#include "base/functional/bind.h"
#include "base/logging.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "cc/paint/paint_flags.h"
#include "components/viz/common/frame_sinks/copy_output_request.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "dbus/bus.h"
#include "dbus/message.h"
#include "dbus/object_path.h"
#include "services/viz/privileged/mojom/compositing/frame_sink_manager.mojom.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkCanvas.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkRect.h"
#include "third_party/skia/include/core/SkSamplingOptions.h"
#include "ui/aura/window.h"
#include "ui/base/cursor/cursor.h"
#include "ui/base/cursor/mojom/cursor_type.mojom-shared.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/models/image_model.h"
#include "ui/base/mojom/ui_base_types.mojom-shared.h"
#include "ui/chromeos/styles/cros_tokens_color_mappings.h"
#include "ui/display/display.h"
#include "ui/display/screen.h"
#include "ui/events/event.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/codec/jpeg_codec.h"
#include "ui/gfx/codec/png_codec.h"
#include "ui/gfx/font_list.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/image_view.h"
#include "ui/views/controls/label.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_delegate.h"

namespace ash::amelia {
namespace {

constexpr char kServiceName[] = "org.amelia.Shell.PortalBridge";
constexpr char kObjectPath[] = "/org/amelia/Shell/PortalBridge";
constexpr char kInterface[] = "org.amelia.Shell.PortalBridge";
constexpr size_t kMaxWallpaperFileBytes = 32ULL * 1024ULL * 1024ULL;
constexpr uint32_t kMaxWallpaperSide = 16384;
constexpr uint64_t kMaxWallpaperPixels = 64ULL * 1024ULL * 1024ULL;
constexpr int kMaxWallpaperNormalizedSide = 3840;
constexpr int kPreviewWidth = 360;
constexpr int kPreviewHeight = 200;

constexpr uint32_t kPortalSuccess = 0;
constexpr uint32_t kPortalCancelled = 1;
constexpr uint32_t kPortalFailed = 2;

base::FilePath GetWallpapersDir() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  if (auto data_home = env->GetVar("XDG_DATA_HOME");
      data_home && !data_home->empty() &&
      base::FilePath(*data_home).IsAbsolute()) {
    return base::FilePath(*data_home).Append("amelia-shell").Append("wallpapers");
  }
  if (auto home = env->GetVar("HOME");
      home && !home->empty() && base::FilePath(*home).IsAbsolute()) {
    return base::FilePath(*home)
        .Append(".local")
        .Append("share")
        .Append("amelia-shell")
        .Append("wallpapers");
  }
  return base::FilePath();
}

int HexValue(char c) {
  if (c >= '0' && c <= '9') {
    return c - '0';
  }
  if (c >= 'a' && c <= 'f') {
    return 10 + (c - 'a');
  }
  if (c >= 'A' && c <= 'F') {
    return 10 + (c - 'A');
  }
  return -1;
}

std::optional<std::string> ParseLocalFileUri(std::string_view uri) {
  if (!uri.starts_with("file://")) {
    return std::nullopt;
  }
  std::string_view rest = uri.substr(7);
  if (size_t cut = rest.find_first_of("?#"); cut != std::string_view::npos) {
    rest = rest.substr(0, cut);
  }
  if (rest.starts_with("localhost/")) {
    rest = rest.substr(9);
  }
  if (rest.empty() || rest.front() != '/') {
    return std::nullopt;
  }
  std::string path;
  path.reserve(rest.size());
  for (size_t i = 0; i < rest.size(); ++i) {
    if (rest[i] == '%') {
      if (i + 2 >= rest.size()) {
        return std::nullopt;
      }
      int hi = HexValue(rest[i + 1]);
      int lo = HexValue(rest[i + 2]);
      if (hi < 0 || lo < 0) {
        return std::nullopt;
      }
      char decoded = static_cast<char>((hi << 4) | lo);
      if (decoded == '\0' || decoded == '\n' || decoded == '\r') {
        return std::nullopt;
      }
      path.push_back(decoded);
      i += 2;
      continue;
    }
    if (rest[i] == '\0' || rest[i] == '\n' || rest[i] == '\r') {
      return std::nullopt;
    }
    path.push_back(rest[i]);
  }
  if (path.empty() || path.front() != '/') {
    return std::nullopt;
  }
  return path;
}

uint32_t ReadBE32(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 24) |
         (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) | static_cast<uint32_t>(p[3]);
}

uint16_t ReadBE16(const uint8_t* p) {
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t ReadLE32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

uint32_t ReadLE24(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16);
}

bool ValidateImageDimensions(uint32_t width, uint32_t height) {
  if (width == 0 || height == 0 || width > kMaxWallpaperSide ||
      height > kMaxWallpaperSide) {
    return false;
  }
  return static_cast<uint64_t>(width) * static_cast<uint64_t>(height) <=
         kMaxWallpaperPixels;
}

bool SniffImageDimensions(const std::vector<uint8_t>& bytes,
                          std::string* ext_out) {
  if (bytes.size() >= 24 && bytes[0] == 0x89 && bytes[1] == 'P' &&
      bytes[2] == 'N' && bytes[3] == 'G' && bytes[4] == 0x0D &&
      bytes[5] == 0x0A && bytes[6] == 0x1A && bytes[7] == 0x0A &&
      bytes[12] == 'I' && bytes[13] == 'H' && bytes[14] == 'D' &&
      bytes[15] == 'R') {
    *ext_out = ".png";
    return ValidateImageDimensions(ReadBE32(&bytes[16]), ReadBE32(&bytes[20]));
  }
  if (bytes.size() >= 26 && bytes[0] == 'B' && bytes[1] == 'M') {
    uint32_t dib_size = ReadLE32(&bytes[14]);
    if (dib_size >= 40) {
      int32_t w = static_cast<int32_t>(ReadLE32(&bytes[18]));
      int32_t h = static_cast<int32_t>(ReadLE32(&bytes[22]));
      uint32_t abs_w = w > 0 ? static_cast<uint32_t>(w) : 0;
      uint32_t abs_h =
          h == INT32_MIN ? 0 : static_cast<uint32_t>(h < 0 ? -h : h);
      *ext_out = ".bmp";
      return ValidateImageDimensions(abs_w, abs_h);
    }
    return false;
  }
  if (bytes.size() >= 4 && bytes[0] == 0xFF && bytes[1] == 0xD8 &&
      bytes[2] == 0xFF) {
    size_t i = 2;
    while (i + 3 < bytes.size()) {
      if (bytes[i] != 0xFF) {
        return false;
      }
      while (i < bytes.size() && bytes[i] == 0xFF) {
        ++i;
      }
      if (i >= bytes.size()) {
        return false;
      }
      uint8_t marker = bytes[i++];
      if (marker == 0xD8 || marker == 0xD9 || marker == 0x01 ||
          (marker >= 0xD0 && marker <= 0xD7)) {
        continue;
      }
      if (i + 1 >= bytes.size()) {
        return false;
      }
      uint16_t seg_len = ReadBE16(&bytes[i]);
      if (seg_len < 2 || i + seg_len > bytes.size()) {
        return false;
      }
      if ((marker >= 0xC0 && marker <= 0xC3) ||
          (marker >= 0xC5 && marker <= 0xC7) ||
          (marker >= 0xC9 && marker <= 0xCB) ||
          (marker >= 0xCD && marker <= 0xCF)) {
        if (seg_len < 7) {
          return false;
        }
        uint16_t h = ReadBE16(&bytes[i + 3]);
        uint16_t w = ReadBE16(&bytes[i + 5]);
        *ext_out = ".jpg";
        return ValidateImageDimensions(w, h);
      }
      i += seg_len;
    }
    return false;
  }
  if (bytes.size() >= 30 && bytes[0] == 'R' && bytes[1] == 'I' &&
      bytes[2] == 'F' && bytes[3] == 'F' && bytes[8] == 'W' &&
      bytes[9] == 'E' && bytes[10] == 'B' && bytes[11] == 'P') {
    std::string_view chunk(reinterpret_cast<const char*>(&bytes[12]), 4);
    if (chunk == "VP8X" && bytes.size() >= 30) {
      *ext_out = ".webp";
      return ValidateImageDimensions(ReadLE24(&bytes[24]) + 1,
                                     ReadLE24(&bytes[27]) + 1);
    }
    if (chunk == "VP8 " && bytes.size() >= 30 && bytes[23] == 0x9D &&
        bytes[24] == 0x01 && bytes[25] == 0x2A) {
      uint32_t w = (bytes[26] | (static_cast<uint32_t>(bytes[27]) << 8)) & 0x3FFF;
      uint32_t h = (bytes[28] | (static_cast<uint32_t>(bytes[29]) << 8)) & 0x3FFF;
      *ext_out = ".webp";
      return ValidateImageDimensions(w, h);
    }
    if (chunk == "VP8L" && bytes.size() >= 25 && bytes[20] == 0x2F) {
      uint32_t bits = ReadLE32(&bytes[21]);
      *ext_out = ".webp";
      return ValidateImageDimensions((bits & 0x3FFF) + 1,
                                     ((bits >> 14) & 0x3FFF) + 1);
    }
  }
  return false;
}

SkBitmap ScaleBitmapBounded(const SkBitmap& src, int max_w, int max_h) {
  if (src.drawsNothing() || src.width() <= 0 || src.height() <= 0) {
    return SkBitmap();
  }
  int target_w = src.width();
  int target_h = src.height();
  if (target_w > max_w || target_h > max_h) {
    const double scale =
        std::min(static_cast<double>(max_w) / static_cast<double>(target_w),
                 static_cast<double>(max_h) / static_cast<double>(target_h));
    target_w = std::max(1, static_cast<int>(std::lround(target_w * scale)));
    target_h = std::max(1, static_cast<int>(std::lround(target_h * scale)));
  }
  SkBitmap out;
  if (!out.tryAllocN32Pixels(target_w, target_h, false)) {
    return SkBitmap();
  }
  out.eraseColor(SK_ColorBLACK);
  SkCanvas canvas(out);
  canvas.drawImageRect(
      src.asImage(), SkRect::MakeIWH(src.width(), src.height()),
      SkRect::MakeIWH(target_w, target_h),
      SkSamplingOptions(SkFilterMode::kLinear), nullptr,
      SkCanvas::kFast_SrcRectConstraint);
  out.setImmutable();
  return out;
}

struct DecodeWallpaperOutput {
  bool ok = false;
  std::string ext;
  SkBitmap normalized;
  SkBitmap thumbnail;
};

DecodeWallpaperOutput LoadAndValidateWallpaper(const std::string& path_str) {
  DecodeWallpaperOutput out;
  int raw_fd = ::open(path_str.c_str(),
                      O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
  if (raw_fd < 0) {
    return out;
  }
  base::ScopedFD fd(raw_fd);
  struct stat st {};
  if (::fstat(fd.get(), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
      static_cast<uint64_t>(st.st_size) > kMaxWallpaperFileBytes) {
    return out;
  }
  std::vector<uint8_t> bytes;
  bytes.reserve(static_cast<size_t>(st.st_size));
  uint8_t chunk[65536];
  while (true) {
    ssize_t n = ::read(fd.get(), chunk, sizeof(chunk));
    if (n < 0) {
      if (errno == EINTR) {
        continue;
      }
      return out;
    }
    if (n == 0) {
      break;
    }
    if (bytes.size() + static_cast<size_t>(n) > kMaxWallpaperFileBytes) {
      return out;
    }
    bytes.insert(bytes.end(), chunk, chunk + n);
  }
  if (bytes.empty() || !SniffImageDimensions(bytes, &out.ext)) {
    return out;
  }
  SkBitmap decoded;
  if (out.ext == ".png") {
    decoded = gfx::PNGCodec::Decode(bytes);
  } else if (out.ext == ".jpg") {
    decoded = gfx::JPEGCodec::Decode(bytes);
  }
#if defined(AMELIA_USE_GDK_PIXBUF)
  if (decoded.drawsNothing()) {
    base::FilePath temp_dir = GetWallpapersDir();
    if (!temp_dir.empty() && base::CreateDirectory(temp_dir)) {
      base::FilePath tmp_path;
      if (base::CreateTemporaryFileInDir(temp_dir, &tmp_path)) {
        chmod(tmp_path.value().c_str(), 0600);
        if (base::WriteFile(tmp_path, bytes)) {
          decoded =
              DecodeImageViaGdkPixbuf(tmp_path, 0, kMaxWallpaperNormalizedSide);
        }
        base::DeleteFile(tmp_path);
      }
    }
  }
#endif
  bytes.clear();
  bytes.shrink_to_fit();
  if (decoded.drawsNothing() ||
      !ValidateImageDimensions(static_cast<uint32_t>(decoded.width()),
                               static_cast<uint32_t>(decoded.height()))) {
    return out;
  }
  out.normalized = ScaleBitmapBounded(decoded, kMaxWallpaperNormalizedSide,
                                      kMaxWallpaperNormalizedSide);
  out.thumbnail =
      ScaleBitmapBounded(out.normalized, kPreviewWidth, kPreviewHeight);
  out.ok = !out.normalized.drawsNothing() && !out.thumbnail.drawsNothing();
  return out;
}

bool SaveNormalizedWallpaper(const SkBitmap& normalized, uint64_t serial) {
  std::optional<std::vector<uint8_t>> encoded =
      gfx::PNGCodec::EncodeBGRASkBitmap(normalized, false);
  if (!encoded || encoded->empty()) {
    return false;
  }
  base::FilePath dir = GetWallpapersDir();
  if (dir.empty() || !base::CreateDirectory(dir)) {
    return false;
  }
  chmod(dir.value().c_str(), 0700);
  const int64_t now_ms = base::Time::Now().InMillisecondsSinceUnixEpoch();
  const std::string filename =
      base::StringPrintf("portal-%lld-%llu.png", static_cast<long long>(now_ms),
                         static_cast<unsigned long long>(serial));
  base::FilePath dest = dir.Append(filename);
  base::FilePath tmp;
  if (!base::CreateTemporaryFileInDir(dir, &tmp)) {
    return false;
  }
  chmod(tmp.value().c_str(), 0600);
  if (!base::WriteFile(tmp, *encoded)) {
    base::DeleteFile(tmp);
    return false;
  }
  base::File::Error error = base::File::FILE_OK;
  if (!base::ReplaceFile(tmp, dest, &error)) {
    base::DeleteFile(tmp);
    return false;
  }
  base::FileEnumerator enumerator(dir, false, base::FileEnumerator::FILES,
                                  "portal-*.png");
  for (base::FilePath entry = enumerator.Next(); !entry.empty();
       entry = enumerator.Next()) {
    if (entry != dest) {
      base::DeleteFile(entry);
    }
  }
  return WriteAmeliaWallpaperConfig(dest, "center_cropped");
}

void ReplyPickColor(std::unique_ptr<dbus::Response> reply,
                    dbus::ExportedObject::ResponseSender sender,
                    uint32_t response,
                    double r,
                    double g,
                    double b) {
  if (!sender || !reply) {
    return;
  }
  dbus::MessageWriter writer(reply.get());
  writer.AppendUint32(response);
  writer.AppendDouble(r);
  writer.AppendDouble(g);
  writer.AppendDouble(b);
  std::move(sender).Run(std::move(reply));
}

void ReplyWallpaper(std::unique_ptr<dbus::Response> reply,
                    dbus::ExportedObject::ResponseSender sender,
                    uint32_t response) {
  if (!sender || !reply) {
    return;
  }
  dbus::MessageWriter writer(reply.get());
  writer.AppendUint32(response);
  std::move(sender).Run(std::move(reply));
}

class PickColorOverlayView final : public views::View {
  METADATA_HEADER(PickColorOverlayView, views::View)

 public:
  using PickCallback = base::RepeatingCallback<void(SkColor)>;
  using CancelCallback = base::RepeatingClosure;

  PickColorOverlayView(const SkBitmap& snapshot,
                       float scale_factor,
                       const std::string& app_id,
                       PickCallback on_pick,
                       CancelCallback on_cancel)
      : snapshot_(snapshot),
        scale_factor_(scale_factor > 0.0f ? scale_factor : 1.0f),
        app_label_(app_id.empty() ? "An application" : app_id),
        on_pick_(std::move(on_pick)),
        on_cancel_(std::move(on_cancel)) {
    SetFocusBehavior(FocusBehavior::ALWAYS);
    cursor_dip_ = gfx::Point(
        std::max(0, static_cast<int>(snapshot_.width() / (2.0f * scale_factor_))),
        std::max(0,
                 static_cast<int>(snapshot_.height() / (2.0f * scale_factor_))));
    SampleCurrent();
  }

  ~PickColorOverlayView() override = default;

  ui::Cursor GetCursor(const ui::MouseEvent& event) override {
    return ui::mojom::CursorType::kCross;
  }

  void OnMouseMoved(const ui::MouseEvent& event) override {
    cursor_dip_ = event.location();
    SampleCurrent();
    SchedulePaint();
  }

  bool OnMousePressed(const ui::MouseEvent& event) override {
    cursor_dip_ = event.location();
    SampleCurrent();
    if (event.IsOnlyRightMouseButton()) {
      if (on_cancel_) {
        on_cancel_.Run();
      }
      return true;
    }
    if (event.IsOnlyLeftMouseButton()) {
      if (on_pick_) {
        on_pick_.Run(sampled_color_);
      }
      return true;
    }
    return true;
  }

  bool OnKeyPressed(const ui::KeyEvent& event) override {
    if (event.key_code() == ui::VKEY_ESCAPE) {
      if (on_cancel_) {
        on_cancel_.Run();
      }
      return true;
    }
    if (event.key_code() == ui::VKEY_RETURN) {
      if (on_pick_) {
        on_pick_.Run(sampled_color_);
      }
      return true;
    }
    int dx = 0;
    int dy = 0;
    if (event.key_code() == ui::VKEY_LEFT) {
      dx = -1;
    } else if (event.key_code() == ui::VKEY_RIGHT) {
      dx = 1;
    } else if (event.key_code() == ui::VKEY_UP) {
      dy = -1;
    } else if (event.key_code() == ui::VKEY_DOWN) {
      dy = 1;
    }
    if (dx != 0 || dy != 0) {
      cursor_dip_.Offset(dx, dy);
      cursor_dip_.set_x(std::clamp(cursor_dip_.x(), 0, std::max(0, width() - 1)));
      cursor_dip_.set_y(std::clamp(cursor_dip_.y(), 0, std::max(0, height() - 1)));
      SampleCurrent();
      SchedulePaint();
      return true;
    }
    return false;
  }

  void OnPaint(gfx::Canvas* canvas) override {
    if (!snapshot_.drawsNothing()) {
      canvas->sk_canvas()->drawImageRect(
          snapshot_.asImage(),
          SkRect::MakeIWH(snapshot_.width(), snapshot_.height()),
          SkRect::MakeIWH(width(), height()),
          SkSamplingOptions(SkFilterMode::kNearest), nullptr,
          SkCanvas::kFast_SrcRectConstraint);
    }

    const int cx = cursor_dip_.x();
    const int cy = cursor_dip_.y();
    canvas->FillRect(gfx::Rect(cx - 14, cy, 29, 1), SkColorSetARGB(220, 255, 255, 255));
    canvas->FillRect(gfx::Rect(cx, cy - 14, 1, 29), SkColorSetARGB(220, 255, 255, 255));

    const int pill_w = 340;
    const int pill_h = 48;
    const int pill_x = std::max(12, (width() - pill_w) / 2);
    const int pill_y = 24;
    gfx::Rect pill_rect(pill_x, pill_y, pill_w, pill_h);
    cc::PaintFlags bg_flags;
    bg_flags.setAntiAlias(true);
    bg_flags.setColor(SkColorSetARGB(230, 24, 26, 30));
    canvas->DrawRoundRect(pill_rect, 24, bg_flags);

    gfx::Rect swatch(pill_x + 14, pill_y + 12, 24, 24);
    cc::PaintFlags swatch_flags;
    swatch_flags.setAntiAlias(true);
    swatch_flags.setColor(SkColorSetRGB(SkColorGetR(sampled_color_),
                                        SkColorGetG(sampled_color_),
                                        SkColorGetB(sampled_color_)));
    canvas->DrawRoundRect(swatch, 12, swatch_flags);

    const std::string hex = base::StringPrintf(
        "#%02X%02X%02X", SkColorGetR(sampled_color_),
        SkColorGetG(sampled_color_), SkColorGetB(sampled_color_));
    const std::u16string text = base::UTF8ToUTF16(
        hex + "  ·  " + app_label_ + "  ·  Click / Esc");
    gfx::FontList font_list;
    canvas->DrawStringRectWithFlags(
        text, font_list, SK_ColorWHITE,
        gfx::Rect(pill_x + 48, pill_y, pill_w - 62, pill_h),
        gfx::Canvas::TEXT_ALIGN_LEFT | gfx::Canvas::MULTI_LINE);
  }

 private:
  void SampleCurrent() {
    if (snapshot_.drawsNothing() || snapshot_.width() <= 0 ||
        snapshot_.height() <= 0) {
      sampled_color_ = SK_ColorBLACK;
      return;
    }
    const int px =
        std::clamp(static_cast<int>(std::lround(cursor_dip_.x() * scale_factor_)),
                   0, snapshot_.width() - 1);
    const int py =
        std::clamp(static_cast<int>(std::lround(cursor_dip_.y() * scale_factor_)),
                   0, snapshot_.height() - 1);
    sampled_color_ = snapshot_.getColor(px, py);
  }

  SkBitmap snapshot_;
  float scale_factor_ = 1.0f;
  std::string app_label_;
  gfx::Point cursor_dip_;
  SkColor sampled_color_ = SK_ColorBLACK;
  PickCallback on_pick_;
  CancelCallback on_cancel_;
};

BEGIN_METADATA(PickColorOverlayView)
END_METADATA

class WallpaperConsentView final : public views::View {
  METADATA_HEADER(WallpaperConsentView, views::View)

 public:
  WallpaperConsentView(const std::string& app_id,
                       const std::string& set_on,
                       const SkBitmap& thumbnail,
                       base::RepeatingClosure on_accept,
                       base::RepeatingClosure on_cancel) {
    SetBackground(views::CreateSolidBackground(
        cros_tokens::kCrosSysSystemBaseElevatedOpaque));
    SetBorder(views::CreateEmptyBorder(gfx::Insets::VH(20, 24)));

    auto* layout = SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets(), 12));
    layout->set_cross_axis_alignment(
        views::BoxLayout::CrossAxisAlignment::kStretch);

    auto* title = AddChildView(std::make_unique<views::Label>(u"Change Wallpaper?"));
    title->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    title->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
    ash::TypographyProvider::Get()->StyleLabel(
        ash::TypographyToken::kCrosTitle1, *title);

    std::string body_text =
        (app_id.empty() ? "An application" : app_id) +
        " wants to change your wallpaper.";
    if (set_on == "lockscreen" || set_on == "both") {
      body_text += " This applies to both the desktop and lock screen.";
    }
    auto* body =
        AddChildView(std::make_unique<views::Label>(base::UTF8ToUTF16(body_text)));
    body->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    body->SetMultiLine(true);
    body->SetEnabledColor(cros_tokens::kCrosSysOnSurfaceVariant);
    ash::TypographyProvider::Get()->StyleLabel(ash::TypographyToken::kCrosBody2,
                                               *body);

    auto* preview = AddChildView(std::make_unique<views::ImageView>());
    preview->SetImage(
        ui::ImageModel::FromImageSkia(gfx::ImageSkia::CreateFrom1xBitmap(thumbnail)));
    preview->SetPreferredSize(gfx::Size(kPreviewWidth, kPreviewHeight));

    auto* actions = AddChildView(std::make_unique<views::View>());
    auto* actions_layout =
        actions->SetLayoutManager(std::make_unique<views::BoxLayout>(
            views::BoxLayout::Orientation::kHorizontal, gfx::Insets(), 8));
    actions_layout->set_main_axis_alignment(
        views::BoxLayout::MainAxisAlignment::kEnd);

    actions->AddChildView(std::make_unique<ash::PillButton>(
        std::move(on_cancel), u"Cancel",
        ash::PillButton::Type::kSecondaryWithoutIcon));
    actions->AddChildView(std::make_unique<ash::PillButton>(
        std::move(on_accept), u"Set Wallpaper",
        ash::PillButton::Type::kPrimaryWithoutIcon));
  }

  ~WallpaperConsentView() override = default;
};

BEGIN_METADATA(WallpaperConsentView)
END_METADATA

}

struct AmeliaPortalBridge::ActivePickColor {
  struct DisplayEntry {
    raw_ptr<aura::Window> root = nullptr;
    float scale_factor = 1.0f;
    SkBitmap snapshot;
    bool done = false;
    std::unique_ptr<views::WidgetDelegate> delegate;
    std::unique_ptr<views::Widget> widget;
  };

  uint64_t serial = 0;
  std::string handle;
  std::string app_id;
  std::unique_ptr<dbus::Response> pending_reply;
  dbus::ExportedObject::ResponseSender sender;
  std::vector<std::unique_ptr<DisplayEntry>> displays;
};

struct AmeliaPortalBridge::ActiveWallpaper {
  uint64_t serial = 0;
  std::string handle;
  std::string app_id;
  std::string set_on;
  bool show_preview = true;
  bool saving = false;
  SkBitmap normalized;
  std::unique_ptr<dbus::Response> pending_reply;
  dbus::ExportedObject::ResponseSender sender;
};

AmeliaPortalBridge::AmeliaPortalBridge() = default;

AmeliaPortalBridge::~AmeliaPortalBridge() {
  Stop();
}

void AmeliaPortalBridge::Start(scoped_refptr<dbus::Bus> session_bus,
                               viz::mojom::FrameSinkManager* frame_sink_manager,
                               AmeliaThemeSync* theme_sync,
                               AmeliaWallpaperManager* wallpaper_manager) {
  if (!session_bus || session_bus_) {
    return;
  }
  stopping_ = false;
  exported_methods_count_ = 0;
  ownership_requested_ = false;
  session_bus_ = std::move(session_bus);
  frame_sink_manager_ = frame_sink_manager;
  theme_sync_ = theme_sync;
  wallpaper_manager_ = wallpaper_manager;

  exported_object_ =
      session_bus_->GetExportedObject(dbus::ObjectPath(kObjectPath));
  auto export_cb = base::BindOnce(&AmeliaPortalBridge::OnMethodExported,
                                  weak_factory_.GetWeakPtr());
  exported_object_->ExportMethod(
      kInterface, "GetAppearance",
      base::BindRepeating(&AmeliaPortalBridge::OnGetAppearance,
                          weak_factory_.GetWeakPtr()),
      base::BindOnce(&AmeliaPortalBridge::OnMethodExported,
                     weak_factory_.GetWeakPtr()));
  exported_object_->ExportMethod(
      kInterface, "PickColor",
      base::BindRepeating(&AmeliaPortalBridge::OnPickColor,
                          weak_factory_.GetWeakPtr()),
      base::BindOnce(&AmeliaPortalBridge::OnMethodExported,
                     weak_factory_.GetWeakPtr()));
  exported_object_->ExportMethod(
      kInterface, "SetWallpaper",
      base::BindRepeating(&AmeliaPortalBridge::OnSetWallpaper,
                          weak_factory_.GetWeakPtr()),
      base::BindOnce(&AmeliaPortalBridge::OnMethodExported,
                     weak_factory_.GetWeakPtr()));
  exported_object_->ExportMethod(
      kInterface, "CancelRequest",
      base::BindRepeating(&AmeliaPortalBridge::OnCancelRequest,
                          weak_factory_.GetWeakPtr()),
      std::move(export_cb));
}

void AmeliaPortalBridge::Stop() {
  if (stopping_) {
    return;
  }
  stopping_ = true;
  weak_factory_.InvalidateWeakPtrs();
  FinishPickColor(kPortalCancelled, 0.0, 0.0, 0.0);
  FinishWallpaper(kPortalCancelled);
  if (session_bus_) {
    if (ownership_requested_) {
      session_bus_->ReleaseOwnership(kServiceName);
      ownership_requested_ = false;
    }
    if (exported_object_) {
      session_bus_->UnregisterExportedObject(dbus::ObjectPath(kObjectPath));
    }
  }
  exported_object_ = nullptr;
  session_bus_.reset();
  frame_sink_manager_ = nullptr;
  theme_sync_ = nullptr;
  wallpaper_manager_ = nullptr;
}

void AmeliaPortalBridge::SetLocked(bool locked) {
  locked_ = locked;
  if (locked) {
    FinishPickColor(kPortalCancelled, 0.0, 0.0, 0.0);
    FinishWallpaper(kPortalCancelled);
  }
}

void AmeliaPortalBridge::NotifyAppearanceChanged(const AppearanceState& state) {
  if (stopping_ || !exported_object_) {
    return;
  }
  dbus::Signal signal(kInterface, "AppearanceChanged");
  dbus::MessageWriter writer(&signal);
  writer.AppendUint32(state.color_scheme);
  writer.AppendDouble(state.accent_r);
  writer.AppendDouble(state.accent_g);
  writer.AppendDouble(state.accent_b);
  writer.AppendUint32(state.contrast);
  exported_object_->SendSignal(&signal);
}

void AmeliaPortalBridge::OnMethodExported(const std::string& interface_name,
                                          const std::string& method_name,
                                          bool success) {
  if (stopping_) {
    return;
  }
  if (!success) {
    LOG(WARNING) << "PortalBridge failed to export " << interface_name << "."
                 << method_name;
    return;
  }
  ++exported_methods_count_;
  if (exported_methods_count_ == 4 && session_bus_) {
    ownership_requested_ = true;
    session_bus_->RequestOwnership(
        kServiceName, dbus::Bus::REQUIRE_PRIMARY,
        base::BindOnce(&AmeliaPortalBridge::OnOwnership,
                       weak_factory_.GetWeakPtr()));
  }
}

void AmeliaPortalBridge::OnOwnership(const std::string& service_name,
                                     bool success) {
  if (stopping_) {
    return;
  }
  if (!success) {
    LOG(WARNING) << "PortalBridge failed to acquire bus name " << service_name;
    return;
  }
  if (theme_sync_) {
    NotifyAppearanceChanged(theme_sync_->GetCurrentAppearance());
  }
}

void AmeliaPortalBridge::OnGetAppearance(
    dbus::MethodCall* method_call,
    dbus::ExportedObject::ResponseSender sender) {
  if (stopping_) {
    std::move(sender).Run(dbus::ErrorResponse::FromMethodCall(
        method_call, "org.freedesktop.DBus.Error.Failed", "bridge stopping"));
    return;
  }
  AppearanceState state;
  if (theme_sync_) {
    state = theme_sync_->GetCurrentAppearance();
  }
  std::unique_ptr<dbus::Response> reply =
      dbus::Response::FromMethodCall(method_call);
  dbus::MessageWriter writer(reply.get());
  writer.AppendUint32(state.color_scheme);
  writer.AppendDouble(state.accent_r);
  writer.AppendDouble(state.accent_g);
  writer.AppendDouble(state.accent_b);
  writer.AppendUint32(state.contrast);
  std::move(sender).Run(std::move(reply));
}

void AmeliaPortalBridge::OnPickColor(
    dbus::MethodCall* method_call,
    dbus::ExportedObject::ResponseSender sender) {
  dbus::MessageReader reader(method_call);
  std::string handle;
  std::string app_id;
  if (!reader.PopString(&handle) || !reader.PopString(&app_id)) {
    std::move(sender).Run(dbus::ErrorResponse::FromMethodCall(
        method_call, "org.freedesktop.DBus.Error.InvalidArgs",
        "expected handle and app_id"));
    return;
  }
  if (stopping_ || locked_) {
    ReplyPickColor(dbus::Response::FromMethodCall(method_call),
                   std::move(sender), kPortalCancelled, 0.0, 0.0, 0.0);
    return;
  }
  if (active_pick_color_ || !frame_sink_manager_ || !ash::Shell::HasInstance()) {
    ReplyPickColor(dbus::Response::FromMethodCall(method_call),
                   std::move(sender), kPortalFailed, 0.0, 0.0, 0.0);
    return;
  }
  aura::Window::Windows roots = ash::Shell::GetAllRootWindows();
  if (roots.empty()) {
    ReplyPickColor(dbus::Response::FromMethodCall(method_call),
                   std::move(sender), kPortalFailed, 0.0, 0.0, 0.0);
    return;
  }

  auto state = std::make_unique<ActivePickColor>();
  state->serial = ++request_serial_;
  state->handle = std::move(handle);
  state->app_id = std::move(app_id);
  state->pending_reply = dbus::Response::FromMethodCall(method_call);
  state->sender = std::move(sender);
  const uint64_t serial = state->serial;
  display::Screen* screen = display::Screen::Get();
  for (size_t i = 0; i < roots.size(); ++i) {
    auto entry = std::make_unique<ActivePickColor::DisplayEntry>();
    entry->root = roots[i];
    if (screen) {
      entry->scale_factor =
          screen->GetDisplayNearestWindow(roots[i]).device_scale_factor();
    }
    state->displays.push_back(std::move(entry));
  }
  active_pick_color_ = std::move(state);

  for (size_t i = 0; i < active_pick_color_->displays.size(); ++i) {
    aura::Window* root = active_pick_color_->displays[i]->root;
    auto req = std::make_unique<viz::CopyOutputRequest>(
        viz::CopyOutputRequest::ResultFormat::RGBA,
        viz::CopyOutputRequest::ResultDestination::kSystemMemory,
        base::BindOnce(
            [](base::WeakPtr<AmeliaPortalBridge> self, uint64_t req_serial,
               size_t idx, std::unique_ptr<viz::CopyOutputResult> result) {
              if (!self || !self->active_pick_color_ ||
                  self->active_pick_color_->serial != req_serial ||
                  idx >= self->active_pick_color_->displays.size()) {
                return;
              }
              bool ok = false;
              if (result && !result->IsEmpty()) {
                SkBitmap src =
                    result->ScopedAccessSkBitmap().GetOutScopedBitmap();
                if (!src.drawsNothing()) {
                  SkBitmap copy;
                  if (copy.tryAllocN32Pixels(src.width(), src.height(), false)) {
                    copy.eraseColor(SK_ColorBLACK);
                    SkCanvas c(copy);
                    c.drawImage(src.asImage(), 0, 0);
                    copy.setImmutable();
                    self->active_pick_color_->displays[idx]->snapshot =
                        std::move(copy);
                    ok = true;
                  }
                }
              }
              self->OnPickColorSnapshotReady(req_serial, idx, ok);
            },
            weak_factory_.GetWeakPtr(), serial, i));
    req->set_result_task_runner(base::SequencedTaskRunner::GetCurrentDefault());
    frame_sink_manager_->RequestCopyOfOutput(root->GetSurfaceId(),
                                             std::move(req), false,
                                             base::Seconds(5));
  }
}

void AmeliaPortalBridge::OnPickColorSnapshotReady(uint64_t serial,
                                                  size_t index,
                                                  bool ok) {
  if (!active_pick_color_ || active_pick_color_->serial != serial ||
      index >= active_pick_color_->displays.size()) {
    return;
  }
  active_pick_color_->displays[index]->done = true;
  (void)ok;
  for (const auto& entry : active_pick_color_->displays) {
    if (!entry->done) {
      return;
    }
  }
  bool any_snapshot = false;
  for (const auto& entry : active_pick_color_->displays) {
    if (!entry->snapshot.drawsNothing()) {
      any_snapshot = true;
      break;
    }
  }
  if (!any_snapshot) {
    FinishPickColor(kPortalFailed, 0.0, 0.0, 0.0);
    return;
  }
  ShowPickColorOverlays(serial);
}

void AmeliaPortalBridge::ShowPickColorOverlays(uint64_t serial) {
  if (!active_pick_color_ || active_pick_color_->serial != serial || locked_ ||
      !ash::Shell::HasInstance()) {
    FinishPickColor(kPortalCancelled, 0.0, 0.0, 0.0);
    return;
  }
  aura::Window::Windows current_roots = ash::Shell::GetAllRootWindows();
  size_t shown = 0;
  for (auto& entry : active_pick_color_->displays) {
    if (!entry->root || entry->snapshot.drawsNothing()) {
      continue;
    }
    if (std::find(current_roots.begin(), current_roots.end(),
                  entry->root.get()) == current_roots.end()) {
      continue;
    }
    aura::Window* container =
        entry->root->GetChildById(ash::kShellWindowId_OverlayContainer);
    if (!container) {
      continue;
    }
    auto view = std::make_unique<PickColorOverlayView>(
        entry->snapshot, entry->scale_factor, active_pick_color_->app_id,
        base::BindRepeating(
            [](base::WeakPtr<AmeliaPortalBridge> self, uint64_t req_serial,
               SkColor color) {
              base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
                  FROM_HERE,
                  base::BindOnce(
                      [](base::WeakPtr<AmeliaPortalBridge> s, uint64_t rs,
                         SkColor c) {
                        if (!s || !s->active_pick_color_ ||
                            s->active_pick_color_->serial != rs) {
                          return;
                        }
                        s->FinishPickColor(
                            kPortalSuccess,
                            static_cast<double>(SkColorGetR(c)) / 255.0,
                            static_cast<double>(SkColorGetG(c)) / 255.0,
                            static_cast<double>(SkColorGetB(c)) / 255.0);
                      },
                      self, req_serial, color));
            },
            weak_factory_.GetWeakPtr(), serial),
        base::BindRepeating(
            [](base::WeakPtr<AmeliaPortalBridge> self, uint64_t req_serial) {
              base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
                  FROM_HERE,
                  base::BindOnce(
                      [](base::WeakPtr<AmeliaPortalBridge> s, uint64_t rs) {
                        if (!s || !s->active_pick_color_ ||
                            s->active_pick_color_->serial != rs) {
                          return;
                        }
                        s->FinishPickColor(kPortalCancelled, 0.0, 0.0, 0.0);
                      },
                      self, req_serial));
            },
            weak_factory_.GetWeakPtr(), serial));
    entry->delegate = std::make_unique<views::WidgetDelegate>();
    PickColorOverlayView* raw_view =
        entry->delegate->SetContentsView(std::move(view));
    entry->delegate->SetInitiallyFocusedView(raw_view);
    views::Widget::InitParams params(
        views::Widget::InitParams::CLIENT_OWNS_WIDGET,
        views::Widget::InitParams::TYPE_WINDOW_FRAMELESS);
    params.delegate = entry->delegate.get();
    params.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
    params.parent = container;
    params.bounds = entry->root->GetBoundsInScreen();
    params.name = "AmeliaPickColorOverlay";
    entry->widget = std::make_unique<views::Widget>();
    entry->widget->Init(std::move(params));
    entry->widget->AddObserver(this);
    if (aura::Window* win = entry->widget->GetNativeWindow()) {
      win->SetProperty(ash::kHideInShelfKey, true);
    }
    entry->widget->SetCursor(ui::mojom::CursorType::kCross);
    entry->widget->Show();
    entry->widget->Activate();
    if (shown == 0) {
      raw_view->RequestFocus();
    }
    ++shown;
  }
  if (shown == 0) {
    FinishPickColor(kPortalFailed, 0.0, 0.0, 0.0);
  }
}

void AmeliaPortalBridge::FinishPickColor(uint32_t response,
                                         double r,
                                         double g,
                                         double b) {
  if (!active_pick_color_) {
    return;
  }
  auto state = std::move(active_pick_color_);
  for (auto& entry : state->displays) {
    if (entry->widget) {
      entry->widget->RemoveObserver(this);
      if (!entry->widget->IsClosed()) {
        entry->widget->CloseNow();
      }
      entry->widget.reset();
    }
    entry->delegate.reset();
    entry->snapshot.reset();
  }
  ReplyPickColor(std::move(state->pending_reply), std::move(state->sender),
                 response, r, g, b);
}

void AmeliaPortalBridge::OnSetWallpaper(
    dbus::MethodCall* method_call,
    dbus::ExportedObject::ResponseSender sender) {
  dbus::MessageReader reader(method_call);
  std::string handle;
  std::string app_id;
  std::string uri;
  std::string set_on;
  bool show_preview = true;
  if (!reader.PopString(&handle) || !reader.PopString(&app_id) ||
      !reader.PopString(&uri) || !reader.PopString(&set_on) ||
      !reader.PopBool(&show_preview)) {
    std::move(sender).Run(dbus::ErrorResponse::FromMethodCall(
        method_call, "org.freedesktop.DBus.Error.InvalidArgs",
        "expected handle, app_id, uri, set_on, show_preview"));
    return;
  }
  if (stopping_ || locked_) {
    ReplyWallpaper(dbus::Response::FromMethodCall(method_call),
                   std::move(sender), kPortalCancelled);
    return;
  }
  if (active_wallpaper_) {
    ReplyWallpaper(dbus::Response::FromMethodCall(method_call),
                   std::move(sender), kPortalFailed);
    return;
  }
  std::optional<std::string> path = ParseLocalFileUri(uri);
  if (!path.has_value()) {
    ReplyWallpaper(dbus::Response::FromMethodCall(method_call),
                   std::move(sender), kPortalFailed);
    return;
  }

  auto state = std::make_unique<ActiveWallpaper>();
  state->serial = ++request_serial_;
  state->handle = std::move(handle);
  state->app_id = std::move(app_id);
  state->set_on = std::move(set_on);
  state->show_preview = show_preview;
  state->pending_reply = dbus::Response::FromMethodCall(method_call);
  state->sender = std::move(sender);
  const uint64_t serial = state->serial;
  active_wallpaper_ = std::move(state);

  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock()},
      base::BindOnce(&LoadAndValidateWallpaper, *path),
      base::BindOnce(
          [](base::WeakPtr<AmeliaPortalBridge> self, uint64_t req_serial,
             DecodeWallpaperOutput decoded) {
            if (!self) {
              return;
            }
            self->OnWallpaperDecoded(req_serial, decoded.ok,
                                     std::move(decoded.ext),
                                     std::move(decoded.normalized),
                                     std::move(decoded.thumbnail));
          },
          weak_factory_.GetWeakPtr(), serial));
}

void AmeliaPortalBridge::OnWallpaperDecoded(uint64_t serial,
                                            bool ok,
                                            std::string ext,
                                            SkBitmap normalized,
                                            SkBitmap thumbnail) {
  (void)ext;
  if (!active_wallpaper_ || active_wallpaper_->serial != serial) {
    return;
  }
  if (stopping_ || locked_) {
    FinishWallpaper(kPortalCancelled);
    return;
  }
  if (!ok || normalized.drawsNothing()) {
    FinishWallpaper(kPortalFailed);
    return;
  }
  ShowWallpaperConsentDialog(serial, std::move(normalized),
                             std::move(thumbnail));
}

void AmeliaPortalBridge::ShowWallpaperConsentDialog(uint64_t serial,
                                                    SkBitmap normalized,
                                                    SkBitmap thumbnail) {
  if (!active_wallpaper_ || active_wallpaper_->serial != serial ||
      !ash::Shell::HasInstance() || !ash::Shell::GetPrimaryRootWindow()) {
    FinishWallpaper(kPortalFailed);
    return;
  }
  aura::Window* modal_container =
      ash::Shell::GetPrimaryRootWindow()->GetChildById(
          ash::kShellWindowId_SystemModalContainer);
  if (!modal_container) {
    FinishWallpaper(kPortalFailed);
    return;
  }
  active_wallpaper_->normalized = std::move(normalized);
  CloseWallpaperDialog();

  auto view = std::make_unique<WallpaperConsentView>(
      active_wallpaper_->app_id, active_wallpaper_->set_on, thumbnail,
      base::BindRepeating(
          [](base::WeakPtr<AmeliaPortalBridge> self, uint64_t req_serial) {
            base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
                FROM_HERE,
                base::BindOnce(&AmeliaPortalBridge::AcceptWallpaper, self,
                               req_serial));
          },
          weak_factory_.GetWeakPtr(), serial),
      base::BindRepeating(
          [](base::WeakPtr<AmeliaPortalBridge> self, uint64_t req_serial) {
            base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
                FROM_HERE,
                base::BindOnce(
                    [](base::WeakPtr<AmeliaPortalBridge> s, uint64_t rs) {
                      if (!s || !s->active_wallpaper_ ||
                          s->active_wallpaper_->serial != rs) {
                        return;
                      }
                      s->FinishWallpaper(kPortalCancelled);
                    },
                    self, req_serial));
          },
          weak_factory_.GetWeakPtr(), serial));
  wallpaper_delegate_ = std::make_unique<views::WidgetDelegate>();
  wallpaper_delegate_->SetModalType(ui::mojom::ModalType::kSystem);
  wallpaper_delegate_->SetContentsView(std::move(view));

  views::Widget::InitParams params(
      views::Widget::InitParams::CLIENT_OWNS_WIDGET,
      views::Widget::InitParams::TYPE_WINDOW_FRAMELESS);
  params.delegate = wallpaper_delegate_.get();
  params.parent = modal_container;
  params.name = "AmeliaWallpaperConsentDialog";
  gfx::Rect work_area(0, 0, 1280, 720);
  if (auto* screen = display::Screen::Get()) {
    work_area = screen->GetPrimaryDisplay().work_area();
  }
  const int width = 440;
  const int height = 390;
  params.bounds =
      gfx::Rect(work_area.x() + (work_area.width() - width) / 2,
                work_area.y() + (work_area.height() - height) / 2, width,
                height);
  wallpaper_widget_ = std::make_unique<views::Widget>();
  wallpaper_widget_->Init(std::move(params));
  wallpaper_widget_->AddObserver(this);
  if (aura::Window* win = wallpaper_widget_->GetNativeWindow()) {
    win->SetProperty(ash::kHideInShelfKey, true);
  }
  wallpaper_widget_->Show();
  wallpaper_widget_->Activate();
}

void AmeliaPortalBridge::AcceptWallpaper(uint64_t serial) {
  if (!active_wallpaper_ || active_wallpaper_->serial != serial ||
      active_wallpaper_->saving) {
    return;
  }
  active_wallpaper_->saving = true;
  SkBitmap normalized = active_wallpaper_->normalized;
  CloseWallpaperDialog();
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock()},
      base::BindOnce(&SaveNormalizedWallpaper, std::move(normalized), serial),
      base::BindOnce(&AmeliaPortalBridge::OnWallpaperSaved,
                     weak_factory_.GetWeakPtr(), serial));
}

void AmeliaPortalBridge::OnWallpaperSaved(uint64_t serial, bool ok) {
  if (!active_wallpaper_ || active_wallpaper_->serial != serial) {
    return;
  }
  if (!ok) {
    FinishWallpaper(kPortalFailed);
    return;
  }
  if (wallpaper_manager_) {
    wallpaper_manager_->ForceReloadFromConfig();
  }
  FinishWallpaper(kPortalSuccess);
}

void AmeliaPortalBridge::OnWidgetDestroying(views::Widget* widget) {
  if (active_pick_color_) {
    for (auto& entry : active_pick_color_->displays) {
      if (entry->widget.get() == widget) {
        widget->RemoveObserver(this);
        const uint64_t serial = active_pick_color_->serial;
        base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
            FROM_HERE,
            base::BindOnce(
                [](base::WeakPtr<AmeliaPortalBridge> self,
                   uint64_t req_serial) {
                  if (!self || !self->active_pick_color_ ||
                      self->active_pick_color_->serial != req_serial) {
                    return;
                  }
                  self->FinishPickColor(kPortalCancelled, 0.0, 0.0, 0.0);
                },
                weak_factory_.GetWeakPtr(), serial));
        return;
      }
    }
  }
  if (widget != wallpaper_widget_.get()) {
    return;
  }
  wallpaper_widget_->RemoveObserver(this);
  if (!closing_wallpaper_dialog_ && active_wallpaper_ &&
      !active_wallpaper_->saving) {
    const uint64_t serial = active_wallpaper_->serial;
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(
            [](base::WeakPtr<AmeliaPortalBridge> self, uint64_t req_serial) {
              if (!self || !self->active_wallpaper_ ||
                  self->active_wallpaper_->serial != req_serial ||
                  self->active_wallpaper_->saving) {
                return;
              }
              self->FinishWallpaper(kPortalCancelled);
            },
            weak_factory_.GetWeakPtr(), serial));
  }
}

void AmeliaPortalBridge::CloseWallpaperDialog() {
  closing_wallpaper_dialog_ = true;
  if (wallpaper_widget_) {
    wallpaper_widget_->RemoveObserver(this);
    if (!wallpaper_widget_->IsClosed()) {
      wallpaper_widget_->CloseNow();
    }
    wallpaper_widget_.reset();
  }
  wallpaper_delegate_.reset();
  closing_wallpaper_dialog_ = false;
}

void AmeliaPortalBridge::FinishWallpaper(uint32_t response) {
  if (!active_wallpaper_) {
    return;
  }
  auto state = std::move(active_wallpaper_);
  CloseWallpaperDialog();
  state->normalized.reset();
  ReplyWallpaper(std::move(state->pending_reply), std::move(state->sender),
                 response);
}

void AmeliaPortalBridge::OnCancelRequest(
    dbus::MethodCall* method_call,
    dbus::ExportedObject::ResponseSender sender) {
  dbus::MessageReader reader(method_call);
  std::string handle;
  if (!reader.PopString(&handle)) {
    std::move(sender).Run(dbus::Response::FromMethodCall(method_call));
    return;
  }
  std::move(sender).Run(dbus::Response::FromMethodCall(method_call));
  if (handle.empty()) {
    return;
  }
  if (active_pick_color_ && active_pick_color_->handle == handle) {
    FinishPickColor(kPortalCancelled, 0.0, 0.0, 0.0);
  }
  if (active_wallpaper_ && active_wallpaper_->handle == handle &&
      !active_wallpaper_->saving) {
    FinishWallpaper(kPortalCancelled);
  }
}

}
