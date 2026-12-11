#include "ash/public/cpp/amelia_launcher_logo_registry.h"

#include "base/no_destructor.h"

namespace ash {

AmeliaLauncherLogoRegistry* AmeliaLauncherLogoRegistry::Get() {
  static base::NoDestructor<AmeliaLauncherLogoRegistry> instance;
  return instance.get();
}

AmeliaLauncherLogoRegistry::AmeliaLauncherLogoRegistry() = default;

AmeliaLauncherLogoRegistry::~AmeliaLauncherLogoRegistry() = default;

void AmeliaLauncherLogoRegistry::AddObserver(Observer* observer) {
  observers_.AddObserver(observer);
}

void AmeliaLauncherLogoRegistry::RemoveObserver(Observer* observer) {
  observers_.RemoveObserver(observer);
}

void AmeliaLauncherLogoRegistry::SetCustomLogo(const gfx::ImageSkia& image) {
  custom_logo_ = image;
  for (Observer& observer : observers_) {
    observer.OnLauncherLogoChanged();
  }
}

}
