#ifndef ASH_AMELIA_SHELL_SETTINGS_SETTINGS_UI_HELPERS_H_
#define ASH_AMELIA_SHELL_SETTINGS_SETTINGS_UI_HELPERS_H_

#include <memory>
#include <string>
#include <vector>

#include "ash/style/rounded_container.h"
#include "ash/style/switch.h"
#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "ui/views/controls/label.h"
#include "ui/views/layout/box_layout_view.h"
#include "ui/views/view.h"

namespace ash {
class Combobox;
}

namespace ash::amelia {

class SettingsHostDelegate {
 public:
  virtual ~SettingsHostDelegate() = default;
  virtual void RefreshSnapshot(bool rescan_wifi) = 0;
  virtual void SelectSection(const std::string& section_id) = 0;
  virtual void OpenStore(const std::string& app_id) = 0;
  virtual base::WeakPtr<SettingsHostDelegate> GetWeakDelegate() = 0;
};

std::unique_ptr<views::Label> MakeSectionTitle(const std::u16string& text);
std::unique_ptr<views::Label> MakeCardHeading(const std::u16string& text);
std::unique_ptr<views::Label> MakeBodyText(const std::u16string& text,
                                           bool muted = false);
std::unique_ptr<views::Label> MakeSingleLineText(const std::u16string& text,
                                                 bool muted = false);
std::unique_ptr<views::View> MakeDivider();
ash::RoundedContainer* AddSettingsCard(views::View* parent,
                                       const std::u16string& title);
views::BoxLayoutView* AddActionRow(views::View* parent);
ash::Switch* AddToggleRow(views::View* card,
                          const std::u16string& title,
                          const std::u16string& subtitle,
                          bool initial_value,
                          base::RepeatingCallback<void(bool)> on_toggle,
                          bool add_divider_above = false);
void AddInfoRow(views::View* card,
                const std::u16string& label,
                const std::u16string& value,
                bool add_divider_above = false);
ash::Combobox* AddComboboxRow(views::View* card,
                              const std::u16string& title,
                              const std::u16string& subtitle,
                              std::vector<std::u16string> items,
                              size_t selected_index,
                              base::RepeatingCallback<void(size_t)> on_selected,
                              bool add_divider_above = false);
void AddSliderRow(views::View* card,
                  const std::u16string& title,
                  const std::u16string& subtitle,
                  float initial_value_01,
                  base::RepeatingCallback<void(float)> on_changed,
                  bool add_divider_above = false);

}

#endif
