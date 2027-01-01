#ifndef ASH_AMELIA_SHELL_AMELIA_PORTAL_BRIDGE_H_
#define ASH_AMELIA_SHELL_AMELIA_PORTAL_BRIDGE_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "ash/amelia_shell/amelia_theme_sync.h"
#include "base/files/file_path.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "dbus/exported_object.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/display/display_observer.h"
#include "ui/views/widget/widget_observer.h"

namespace dbus {
class Bus;
class MethodCall;
class Signal;
}

namespace viz::mojom {
class FrameSinkManager;
}

namespace views {
class Widget;
class WidgetDelegate;
}

namespace ash::amelia {

class AmeliaWallpaperManager;

class AmeliaPortalBridge final : public views::WidgetObserver,
                                 public display::DisplayObserver {
 public:
  AmeliaPortalBridge();
  AmeliaPortalBridge(const AmeliaPortalBridge&) = delete;
  AmeliaPortalBridge& operator=(const AmeliaPortalBridge&) = delete;
  ~AmeliaPortalBridge() override;

  void Start(scoped_refptr<dbus::Bus> session_bus,
             viz::mojom::FrameSinkManager* frame_sink_manager,
             AmeliaThemeSync* theme_sync,
             AmeliaWallpaperManager* wallpaper_manager);
  void Stop();
  void SetLocked(bool locked);
  void NotifyAppearanceChanged(const AppearanceState& state);

  void OnWidgetDestroying(views::Widget* widget) override;
  void OnDisplayAdded(const display::Display& new_display) override;
  void OnDisplaysRemoved(const display::Displays& removed_displays) override;
  void OnDisplayMetricsChanged(const display::Display& display,
                               uint32_t changed_metrics) override;

 private:
  struct ActivePickColor;
  struct ActiveWallpaper;

  void OnMethodExported(const std::string& interface_name,
                        const std::string& method_name,
                        bool success);
  void OnOwnership(const std::string& service_name, bool success);
  void OnNameOwnerChanged(dbus::Signal* signal);

  void OnGetAppearance(dbus::MethodCall* method_call,
                       dbus::ExportedObject::ResponseSender sender);
  void OnPickColor(dbus::MethodCall* method_call,
                   dbus::ExportedObject::ResponseSender sender);
  void OnSetWallpaper(dbus::MethodCall* method_call,
                      dbus::ExportedObject::ResponseSender sender);
  void OnCancelRequest(dbus::MethodCall* method_call,
                       dbus::ExportedObject::ResponseSender sender);

  void OnPickColorSnapshotReady(uint64_t serial, size_t index);
  void OnPickColorCaptureTimeout(uint64_t serial);
  void ShowPickColorOverlays(uint64_t serial);
  void CompletePickColor(uint64_t serial, SkColor color);
  void CancelPickColor(uint64_t serial);
  void FinishPickColor(uint32_t response, double r, double g, double b);

  void OnWallpaperDecoded(uint64_t serial,
                          bool ok,
                          SkBitmap normalized,
                          SkBitmap thumbnail);
  void OnWallpaperTimeout(uint64_t serial);
  void ShowWallpaperConsentDialog(uint64_t serial,
                                  SkBitmap normalized,
                                  SkBitmap thumbnail);
  void AcceptWallpaper(uint64_t serial);
  void CancelWallpaper(uint64_t serial);
  void OnWallpaperSaved(uint64_t serial,
                        std::optional<base::FilePath> tmp_path);
  void FinishWallpaper(uint32_t response);
  void CloseWallpaperDialog();

  scoped_refptr<dbus::Bus> session_bus_;
  raw_ptr<dbus::ExportedObject> exported_object_ = nullptr;
  raw_ptr<viz::mojom::FrameSinkManager> frame_sink_manager_ = nullptr;
  raw_ptr<AmeliaThemeSync> theme_sync_ = nullptr;
  raw_ptr<AmeliaWallpaperManager> wallpaper_manager_ = nullptr;

  int exported_methods_count_ = 0;
  bool ownership_requested_ = false;
  bool bus_ready_ = false;
  bool stopping_ = false;
  bool locked_ = false;
  uint64_t request_serial_ = 0;

  std::unique_ptr<ActivePickColor> active_pick_color_;
  std::unique_ptr<ActiveWallpaper> active_wallpaper_;
  std::optional<display::ScopedDisplayObserver> display_observer_;

  std::unique_ptr<views::WidgetDelegate> wallpaper_delegate_;
  std::unique_ptr<views::Widget> wallpaper_widget_;

  base::WeakPtrFactory<AmeliaPortalBridge> weak_factory_{this};
};

}

#endif
