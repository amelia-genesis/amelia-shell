#ifndef ASH_PUBLIC_CPP_AMELIA_LAUNCHER_LOGO_REGISTRY_H_
#define ASH_PUBLIC_CPP_AMELIA_LAUNCHER_LOGO_REGISTRY_H_

#include "ash/public/cpp/ash_public_export.h"
#include "base/observer_list.h"
#include "base/observer_list_types.h"
#include "ui/gfx/image/image_skia.h"

namespace ash {

class ASH_PUBLIC_EXPORT AmeliaLauncherLogoRegistry {
 public:
  class Observer : public base::CheckedObserver {
   public:
    virtual void OnLauncherLogoChanged() = 0;
  };

  static AmeliaLauncherLogoRegistry* Get();

  AmeliaLauncherLogoRegistry();
  AmeliaLauncherLogoRegistry(const AmeliaLauncherLogoRegistry&) = delete;
  AmeliaLauncherLogoRegistry& operator=(const AmeliaLauncherLogoRegistry&) =
      delete;
  ~AmeliaLauncherLogoRegistry();

  void AddObserver(Observer* observer);
  void RemoveObserver(Observer* observer);

  void SetCustomLogo(const gfx::ImageSkia& image);
  const gfx::ImageSkia& GetCustomLogo() const { return custom_logo_; }

 private:
  gfx::ImageSkia custom_logo_;
  base::ObserverList<Observer> observers_;
};

}

#endif
