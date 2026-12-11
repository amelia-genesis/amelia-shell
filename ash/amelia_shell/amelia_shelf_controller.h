// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef ASH_AMELIA_SHELL_AMELIA_SHELF_CONTROLLER_H_
#define ASH_AMELIA_SHELL_AMELIA_SHELF_CONTROLLER_H_

#include <memory>
#include <string>

#include "ash/public/cpp/shelf_model.h"
#include "ash/public/cpp/shelf_model_observer.h"
#include "base/files/file_path.h"
#include "base/memory/raw_ptr.h"

namespace ash::amelia {

class AmeliaAppListClient;

// Manages pinned desktop apps on Ash's ShelfModel, provides the
// ShelfItemFactory required for drag-to-pin from the App Drawer, and persists
// pinned desktop IDs under ~/.config/amelia-shell/shelf_pins.conf.
class AmeliaShelfController final : public ash::ShelfModel::ShelfItemFactory,
                                    public ash::ShelfModelObserver {
 public:
  AmeliaShelfController();
  AmeliaShelfController(const AmeliaShelfController&) = delete;
  AmeliaShelfController& operator=(const AmeliaShelfController&) = delete;
  ~AmeliaShelfController() override;

  void Initialize(AmeliaAppListClient* app_list_client,
                  const base::FilePath& config_dir);
  void Shutdown();
  void RefreshIcons();

  // ash::ShelfModel::ShelfItemFactory:
  std::unique_ptr<ash::ShelfItem> CreateShelfItemForApp(
      const ash::ShelfID& app_id,
      ash::ShelfItemStatus status,
      ash::ShelfItemType shelf_item_type,
      const std::u16string& title) override;
  std::unique_ptr<ash::ShelfItemDelegate> CreateShelfItemDelegateForAppId(
      const std::string& app_id) override;

  // ash::ShelfModelObserver:
  void ShelfItemAdded(int index) override;
  void ShelfItemRemoved(int index, const ash::ShelfItem& old_item) override;
  void ShelfItemMoved(int start_index, int target_index) override;

 private:
  void LoadOrPopulateDefaultPins();
  void SavePins() const;
  bool PinDesktopApp(const std::string& desktop_id);

  raw_ptr<AmeliaAppListClient> app_list_client_ = nullptr;
  raw_ptr<ash::ShelfModel> shelf_model_ = nullptr;
  base::FilePath pins_file_;
  bool loading_pins_ = false;
};

}  // namespace ash::amelia

#endif  // ASH_AMELIA_SHELL_AMELIA_SHELF_CONTROLLER_H_
