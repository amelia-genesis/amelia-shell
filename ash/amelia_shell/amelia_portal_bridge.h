#ifndef ASH_AMELIA_SHELL_AMELIA_PORTAL_BRIDGE_H_
#define ASH_AMELIA_SHELL_AMELIA_PORTAL_BRIDGE_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "ash/amelia_shell/amelia_theme_sync.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "dbus/exported_object.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "ui/views/widget/widget_observer.h"

namespace dbus {
class Bus;
class MethodCall;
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

class AmeliaPortalBridge final : public views::WidgetObserver {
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

 private:
  struct ActivePickColor;
  struct ActiveWallpaper;

  void OnMethodExported(const std::string& interface_name,
                        const std::string& method_name,
                        bool success);
  void OnOwnership(const std::string& service_name, bool success);

  void OnGetAppearance(dbus::MethodCall* method_call,
                       dbus::ExportedObject::ResponseSender sender);
  void OnPickColor(dbus::MethodCall* method_call,
                   dbus::ExportedObject::ResponseSender sender);
  void OnSetWallpaper(dbus::MethodCall* method_call,
                      dbus::ExportedObject::ResponseSender sender);
  void OnCancelRequest(dbus::MethodCall* method_call,
                       dbus::ExportedObject::ResponseSender sender);

  void OnPickColorSnapshotReady(uint64_t serial, size_t index, bool ok);
  void ShowPickColorOverlays(uint64_t serial);
  void FinishPickColor(uint32_t response, double r, double g, double b);

  void OnWallpaperDecoded(uint64_t serial,
                          bool ok,
                          std::string ext,
                          SkBitmap normalized,
                          SkBitmap thumbnail);
  void ShowWallpaperConsentDialog(uint64_t serial,
                                  SkBitmap normalized,
                                  SkBitmap thumbnail);
  void AcceptWallpaper(uint64_t serial);
  void OnWallpaperSaved(uint64_t serial, bool ok);
  void FinishWallpaper(uint32_t response);
  void CloseWallpaperDialog();

  scoped_refptr<dbus::Bus> session_bus_;
  raw_ptr<dbus::ExportedObject> exported_object_ = nullptr;
  raw_ptr<viz::mojom::FrameSinkManager> frame_sink_manager_ = nullptr;
  raw_ptr<AmeliaThemeSync> theme_sync_ = nullptr;
  raw_ptr<AmeliaWallpaperManager> wallpaper_manager_ = nullptr;

  int exported_methods_count_ = 0;
  bool ownership_requested_ = false;
  bool stopping_ = false;
  bool locked_ = false;
  uint64_t request_serial_ = 0;

  std::unique_ptr<ActivePickColor> active_pick_color_;
  std::unique_ptr<ActiveWallpaper> active_wallpaper_;
  bool closing_wallpaper_dialog_ = false;

  std::unique_ptr<views::WidgetDelegate> wallpaper_delegate_;
  std::unique_ptr<views::Widget> wallpaper_widget_;

  base::WeakPtrFactory<AmeliaPortalBridge> weak_factory_{this};
};

}

#endif
