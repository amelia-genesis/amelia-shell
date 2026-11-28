// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ash/system/tray/imaged_tray_icon.h"

#include <memory>
#include <string>
#include <utility>

#include "ash/constants/tray_background_view_catalog.h"
#include "ash/public/cpp/session/session_observer.h"
#include "ash/session/session_controller_impl.h"
#include "ash/shelf/shelf.h"
#include "ash/shell.h"
#include "ash/system/tray/tray_background_view.h"
#include "ash/system/tray/tray_bubble_view.h"
#include "ash/system/tray/tray_constants.h"
#include "ash/system/tray/tray_container.h"
#include "ui/base/l10n/l10n_util.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/models/image_model.h"
#include "ui/compositor/layer.h"
#include "ui/events/event.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/controls/image_view.h"
#include "ui/menus/simple_menu_model.h"

namespace ash {

namespace {

std::u16string GetLocalizedString(const ImagedTrayIcon::StringVariant& value) {
  if (std::holds_alternative<int>(value)) {
    return l10n_util::GetStringUTF16(std::get<int>(value));
  }
  return std::get<std::u16string>(value);
}

}  // namespace

////////////////////////////////////////////////////////////////////////////////
// ImagedTrayIcon::IconVisibilityHandler

// A helper class that observes session state changes and updates the
// visibility of the tray icon based on a provided callback.
class ImagedTrayIcon::IconVisibilityHandler : public SessionObserver {
 public:
  explicit IconVisibilityHandler(ImagedTrayIcon* tray_icon)
      : tray_icon_(tray_icon) {
    CHECK(tray_icon_);
  }

  IconVisibilityHandler(const IconVisibilityHandler&) = delete;
  IconVisibilityHandler& operator=(const IconVisibilityHandler&) = delete;

  ~IconVisibilityHandler() override = default;

  void set_visibility_callback(IconVisibilityCallback callback) {
    visibility_callback_ = std::move(callback);
    if (!visibility_callback_.is_null()) {
      tray_icon_->SetVisiblePreferred(visibility_callback_.Run(
          Shell::Get()->session_controller()->GetSessionState()));
    }
  }

  // SessionObserver:
  void OnSessionStateChanged(session_manager::SessionState state) override {
    if (!visibility_callback_.is_null()) {
      tray_icon_->SetVisiblePreferred(visibility_callback_.Run(state));
    }
  }

 private:
  const raw_ptr<ImagedTrayIcon> tray_icon_;
  IconVisibilityCallback visibility_callback_;
  ScopedSessionObserver session_observer_{this};
};

////////////////////////////////////////////////////////////////////////////////
// ImagedTrayIcon

ImagedTrayIcon::ImagedTrayIcon(Shelf* shelf,
                               const ui::ImageModel& image_model,
                               const StringVariant& tooltip,
                               const StringVariant& accessibility_name,
                               const TrayBackgroundViewCatalogName catalog_name)
    : TrayBackgroundView(shelf,
                         catalog_name,
                         RoundedCornerBehavior::kAllRounded),
      tooltip_(tooltip),
      accessibility_name_(accessibility_name),
      session_visibility_handler_(
          std::make_unique<IconVisibilityHandler>(this)) {
  auto image_view =
      views::Builder<views::ImageView>()
          .SetHorizontalAlignment(views::ImageView::Alignment::kCenter)
          .SetVerticalAlignment(views::ImageView::Alignment::kCenter)
          .SetPreferredSize(gfx::Size(kTrayItemSize, kTrayItemSize))
          .SetImage(image_model)
          .SetTooltipText(GetLocalizedString(tooltip))
          .Build();

  image_view_ = tray_container()->AddChildView(std::move(image_view));
  image_view_->SetPaintToLayer();
  image_view_->layer()->SetFillsBoundsOpaquely(false);
  GetViewAccessibility().SetName(GetLocalizedString(accessibility_name));
}

ImagedTrayIcon::~ImagedTrayIcon() = default;

void ImagedTrayIcon::set_icon_visibility_callback(
    IconVisibilityCallback callback) {
  session_visibility_handler_->set_visibility_callback(std::move(callback));
}

void ImagedTrayIcon::SetTooltip(const StringVariant& tooltip) {
  if (tooltip_ == tooltip) {
    return;
  }

  tooltip_ = tooltip;
  image_view_->SetTooltipText(GetLocalizedString(tooltip_));
}

void ImagedTrayIcon::SetAccessibilityName(const StringVariant& name) {
  if (accessibility_name_ == name) {
    return;
  }

  accessibility_name_ = name;
  GetViewAccessibility().SetName(GetLocalizedString(accessibility_name_));
}

std::unique_ptr<ui::SimpleMenuModel> ImagedTrayIcon::CreateContextMenuModel() {
  if (!context_menu_model_) {
    return nullptr;
  }
  auto copy = std::make_unique<ui::SimpleMenuModel>(context_menu_delegate_);
  for (size_t i = 0; i < context_menu_model_->GetItemCount(); ++i) {
    ui::MenuModel::ItemType type = context_menu_model_->GetTypeAt(i);
    if (type == ui::MenuModel::TYPE_SEPARATOR) {
      copy->AddSeparator(context_menu_model_->GetSeparatorTypeAt(i));
    } else if (type == ui::MenuModel::TYPE_CHECK) {
      copy->AddCheckItem(context_menu_model_->GetCommandIdAt(i), context_menu_model_->GetLabelAt(i));
    } else if (type == ui::MenuModel::TYPE_RADIO) {
      copy->AddRadioItem(context_menu_model_->GetCommandIdAt(i), context_menu_model_->GetLabelAt(i), context_menu_model_->GetGroupIdAt(i));
    } else {
      copy->AddItem(context_menu_model_->GetCommandIdAt(i), context_menu_model_->GetLabelAt(i));
    }
  }
  return copy;
}

void ImagedTrayIcon::SetContextMenuModel(
    std::unique_ptr<ui::SimpleMenuModel> model,
    ui::SimpleMenuModel::Delegate* delegate) {
  context_menu_model_ = std::move(model);
  context_menu_delegate_ = delegate;
  SetContextMenuEnabled(context_menu_model_ != nullptr);
}

void ImagedTrayIcon::SetActivatedCallback(base::RepeatingClosure callback) {
  activated_callback_ = std::move(callback);
  views::Button::SetCallback(activated_callback_);
}

void ImagedTrayIcon::ClickedOutsideBubble(const ui::LocatedEvent& event) {}
void ImagedTrayIcon::UpdateTrayItemColor(bool is_active) {}
void ImagedTrayIcon::HideBubbleWithView(const TrayBubbleView* bubble_view) {}
void ImagedTrayIcon::HideBubble(const TrayBubbleView* bubble_view) {}

void ImagedTrayIcon::HandleLocaleChange() {
  image_view_->SetTooltipText(GetLocalizedString(tooltip_));
  GetViewAccessibility().SetName(GetLocalizedString(accessibility_name_));
}

BEGIN_METADATA(ImagedTrayIcon)
END_METADATA

}  // namespace ash
