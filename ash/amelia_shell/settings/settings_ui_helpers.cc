#include "ash/amelia_shell/settings/settings_ui_helpers.h"

#include <algorithm>
#include <utility>

#include "ash/style/combobox.h"
#include "ash/style/typography.h"
#include "base/functional/bind.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/models/simple_combobox_model.h"
#include "ui/chromeos/styles/cros_tokens_color_mappings.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/size.h"
#include "ui/views/background.h"
#include "ui/views/controls/slider.h"
#include "ui/views/layout/box_layout.h"

namespace ash::amelia {

namespace {

class SettingsSliderRow final : public views::BoxLayoutView,
                                public views::SliderListener {
  METADATA_HEADER(SettingsSliderRow, views::BoxLayoutView)

 public:
  SettingsSliderRow(const std::u16string& title,
                    const std::u16string& subtitle,
                    float initial_value_01,
                    base::RepeatingCallback<void(float)> on_changed)
      : on_changed_(std::move(on_changed)) {
    SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    SetBetweenChildSpacing(12);
    SetCrossAxisAlignment(views::BoxLayout::CrossAxisAlignment::kCenter);

    auto* text_col = AddChildView(std::make_unique<views::BoxLayoutView>());
    text_col->SetOrientation(views::BoxLayout::Orientation::kVertical);
    text_col->SetBetweenChildSpacing(2);
    text_col->AddChildView(MakeBodyText(title, false));
    if (!subtitle.empty()) {
      text_col->AddChildView(MakeBodyText(subtitle, true));
    }
    SetFlexForView(text_col, 1);

    slider_ = AddChildView(std::make_unique<views::Slider>(this));
    slider_->SetPreferredSize(gfx::Size(180, 32));
    slider_->SetValue(std::clamp(initial_value_01, 0.0f, 1.0f));
  }

  void SliderValueChanged(views::Slider* sender,
                          float value,
                          float old_value,
                          views::SliderChangeReason reason) override {
    if (reason == views::SliderChangeReason::kByUser && on_changed_) {
      on_changed_.Run(value);
    }
  }

 private:
  base::RepeatingCallback<void(float)> on_changed_;
  raw_ptr<views::Slider> slider_ = nullptr;
};

BEGIN_METADATA(SettingsSliderRow)
END_METADATA

}

std::unique_ptr<views::Label> MakeSectionTitle(const std::u16string& text) {
  auto lbl = std::make_unique<views::Label>(text);
  lbl->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  lbl->SetElideBehavior(gfx::ELIDE_TAIL);
  ash::TypographyProvider::Get()->StyleLabel(ash::TypographyToken::kCrosDisplay7,
                                             *lbl);
  lbl->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
  return lbl;
}

std::unique_ptr<views::Label> MakeCardHeading(const std::u16string& text) {
  auto lbl = std::make_unique<views::Label>(text);
  lbl->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  lbl->SetElideBehavior(gfx::ELIDE_TAIL);
  ash::TypographyProvider::Get()->StyleLabel(ash::TypographyToken::kCrosTitle1,
                                             *lbl);
  lbl->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
  return lbl;
}

std::unique_ptr<views::Label> MakeBodyText(const std::u16string& text,
                                           bool muted) {
  auto lbl = std::make_unique<views::Label>(text);
  lbl->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  lbl->SetMultiLine(true);
  ash::TypographyProvider::Get()->StyleLabel(
      muted ? ash::TypographyToken::kCrosBody2 : ash::TypographyToken::kCrosBody1,
      *lbl);
  lbl->SetEnabledColor(muted ? cros_tokens::kCrosSysOnSurfaceVariant
                             : cros_tokens::kCrosSysOnSurface);
  return lbl;
}

std::unique_ptr<views::Label> MakeSingleLineText(const std::u16string& text,
                                                 bool muted) {
  auto lbl = std::make_unique<views::Label>(text);
  lbl->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  lbl->SetElideBehavior(gfx::ELIDE_TAIL);
  ash::TypographyProvider::Get()->StyleLabel(
      muted ? ash::TypographyToken::kCrosBody2 : ash::TypographyToken::kCrosBody1,
      *lbl);
  lbl->SetEnabledColor(muted ? cros_tokens::kCrosSysOnSurfaceVariant
                             : cros_tokens::kCrosSysOnSurface);
  return lbl;
}

std::unique_ptr<views::View> MakeDivider() {
  auto div = std::make_unique<views::View>();
  div->SetPreferredSize(gfx::Size(1, 1));
  div->SetBackground(
      views::CreateSolidBackground(cros_tokens::kCrosSysSeparator));
  return div;
}

ash::RoundedContainer* AddSettingsCard(views::View* parent,
                                       const std::u16string& title) {
  auto* card = parent->AddChildView(std::make_unique<ash::RoundedContainer>(
      ash::RoundedContainer::Behavior::kAllRounded));
  card->SetLayoutManager(std::make_unique<views::BoxLayout>(
      views::BoxLayout::Orientation::kVertical, gfx::Insets(16), 10));
  if (!title.empty()) {
    card->AddChildView(MakeCardHeading(title));
  }
  return card;
}

views::BoxLayoutView* AddActionRow(views::View* parent) {
  auto* row = parent->AddChildView(std::make_unique<views::BoxLayoutView>());
  row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  row->SetMainAxisAlignment(views::BoxLayout::MainAxisAlignment::kStart);
  row->SetCrossAxisAlignment(views::BoxLayout::CrossAxisAlignment::kCenter);
  row->SetBetweenChildSpacing(10);
  return row;
}

ash::Switch* AddToggleRow(views::View* card,
                          const std::u16string& title,
                          const std::u16string& subtitle,
                          bool initial_value,
                          base::RepeatingCallback<void(bool)> on_toggle,
                          bool add_divider_above) {
  if (add_divider_above) {
    card->AddChildView(MakeDivider());
  }
  auto* row = card->AddChildView(std::make_unique<views::BoxLayoutView>());
  row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  row->SetBetweenChildSpacing(12);
  row->SetCrossAxisAlignment(views::BoxLayout::CrossAxisAlignment::kCenter);

  auto* text_col = row->AddChildView(std::make_unique<views::BoxLayoutView>());
  text_col->SetOrientation(views::BoxLayout::Orientation::kVertical);
  text_col->SetBetweenChildSpacing(2);
  text_col->AddChildView(MakeBodyText(title, false));
  if (!subtitle.empty()) {
    text_col->AddChildView(MakeBodyText(subtitle, true));
  }
  row->SetFlexForView(text_col, 1);

  ash::Switch* sw = row->AddChildView(std::make_unique<ash::Switch>());
  sw->SetIsOn(initial_value);
  sw->SetCallback(base::BindRepeating(
      [](ash::Switch* button, base::RepeatingCallback<void(bool)> cb) {
        cb.Run(button->GetIsOn());
      },
      base::Unretained(sw), std::move(on_toggle)));
  return sw;
}

void AddInfoRow(views::View* card,
                const std::u16string& label,
                const std::u16string& value,
                bool add_divider_above) {
  if (add_divider_above) {
    card->AddChildView(MakeDivider());
  }
  auto* row = card->AddChildView(std::make_unique<views::BoxLayoutView>());
  row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  row->SetBetweenChildSpacing(12);
  row->SetCrossAxisAlignment(views::BoxLayout::CrossAxisAlignment::kCenter);
  auto* left = row->AddChildView(MakeSingleLineText(label, false));
  auto* right = row->AddChildView(MakeSingleLineText(value, true));
  right->SetHorizontalAlignment(gfx::ALIGN_RIGHT);
  row->SetFlexForView(left, 0);
  row->SetFlexForView(right, 1);
}

ash::Combobox* AddComboboxRow(views::View* card,
                              const std::u16string& title,
                              const std::u16string& subtitle,
                              std::vector<std::u16string> items,
                              size_t selected_index,
                              base::RepeatingCallback<void(size_t)> on_selected,
                              bool add_divider_above) {
  if (add_divider_above) {
    card->AddChildView(MakeDivider());
  }
  auto* row = card->AddChildView(std::make_unique<views::BoxLayoutView>());
  row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  row->SetBetweenChildSpacing(12);
  row->SetCrossAxisAlignment(views::BoxLayout::CrossAxisAlignment::kCenter);

  auto* text_col = row->AddChildView(std::make_unique<views::BoxLayoutView>());
  text_col->SetOrientation(views::BoxLayout::Orientation::kVertical);
  text_col->SetBetweenChildSpacing(2);
  text_col->AddChildView(MakeBodyText(title, false));
  if (!subtitle.empty()) {
    text_col->AddChildView(MakeBodyText(subtitle, true));
  }
  row->SetFlexForView(text_col, 1);

  std::vector<ui::SimpleComboboxModel::Item> model_items;
  model_items.reserve(items.size());
  for (auto& s : items) {
    model_items.emplace_back(std::move(s));
  }
  if (model_items.empty()) {
    model_items.emplace_back(u"Unavailable");
    selected_index = 0;
  } else if (selected_index >= model_items.size()) {
    selected_index = 0;
  }

  auto* combo = row->AddChildView(std::make_unique<ash::Combobox>(
      std::make_unique<ui::SimpleComboboxModel>(std::move(model_items))));
  combo->SetSelectedIndex(selected_index);
  combo->SetSelectionChangedCallback(base::BindRepeating(
      [](ash::Combobox* cb, base::RepeatingCallback<void(size_t)> fn) {
        if (auto idx = cb->GetSelectedIndex()) {
          fn.Run(*idx);
        }
      },
      base::Unretained(combo), std::move(on_selected)));
  return combo;
}

void AddSliderRow(views::View* card,
                  const std::u16string& title,
                  const std::u16string& subtitle,
                  float initial_value_01,
                  base::RepeatingCallback<void(float)> on_changed,
                  bool add_divider_above) {
  if (add_divider_above) {
    card->AddChildView(MakeDivider());
  }
  card->AddChildView(std::make_unique<SettingsSliderRow>(
      title, subtitle, initial_value_01, std::move(on_changed)));
}

}
