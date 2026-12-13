#include "ash/amelia_shell/settings/about_panel.h"

#include <string>
#include <utility>

#include "ash/amelia_shell/amelia_settings_parsers.h"
#include "ash/resources/vector_icons/vector_icons.h"
#include "ash/style/pill_button.h"
#include "ash/style/system_textfield.h"
#include "ash/style/typography.h"
#include "base/functional/bind.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "ui/base/clipboard/clipboard_buffer.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/base/models/image_model.h"
#include "ui/chromeos/styles/cros_tokens_color_mappings.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/gfx/image/image_skia_operations.h"
#include "ui/views/background.h"
#include "ui/views/controls/image_view.h"
#include "ui/views/controls/label.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/layout/box_layout_view.h"
#include "ui/views/view_tracker.h"

namespace ash::amelia {

namespace {

std::u16string BuildCopyableSystemReport(const SystemSnapshot& snap) {
  std::string txt =
      "OS: " + snap.os_pretty_name + " (" + snap.os_type + ")\n" +
      "Kernel: " + snap.kernel_version + "\n" +
      "Desktop Environment: Amelia Shell 0.1.0 (Ash)\n" +
      "Windowing System: " + snap.windowing_system + "\n" +
      "Hardware Model: " + snap.hardware_model + "\n" +
      "Processor: " + snap.cpu_model + "\n" +
      "Memory: " + snap.memory_total + "\n" +
      "Graphics: " + snap.gpu_model + "\n" +
      "Disk Capacity: " + snap.disk_capacity + "\n" +
      "Device Name: " + snap.hostname + "\n";
  return base::UTF8ToUTF16(txt);
}

}

void BuildAboutSettingsPanel(views::View* content_box,
                             const SystemSnapshot& snapshot,
                             SettingsHostDelegate* host) {
  content_box->AddChildView(MakeSectionTitle(u"About"));

  auto* hero = AddSettingsCard(content_box, u"");
  auto* hero_row =
      hero->AddChildView(std::make_unique<views::BoxLayoutView>());
  hero_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  hero_row->SetBetweenChildSpacing(18);
  hero_row->SetCrossAxisAlignment(
      views::BoxLayout::CrossAxisAlignment::kCenter);

  auto* logo_badge =
      hero_row->AddChildView(std::make_unique<views::BoxLayoutView>());
  logo_badge->SetPreferredSize(gfx::Size(72, 72));
  logo_badge->SetMainAxisAlignment(
      views::BoxLayout::MainAxisAlignment::kCenter);
  logo_badge->SetCrossAxisAlignment(
      views::BoxLayout::CrossAxisAlignment::kCenter);
  logo_badge->SetBackground(views::CreateRoundedRectBackground(
      cros_tokens::kCrosSysSystemOnBase, 20));
  auto* logo = logo_badge->AddChildView(std::make_unique<views::ImageView>());
  if (!snapshot.distro_logo_bitmap.drawsNothing()) {
    gfx::ImageSkia raw =
        gfx::ImageSkia::CreateFrom1xBitmap(snapshot.distro_logo_bitmap);
    gfx::ImageSkia scaled = gfx::ImageSkiaOperations::CreateResizedImage(
        raw, skia::ImageOperations::RESIZE_GOOD, gfx::Size(52, 52));
    logo->SetImage(ui::ImageModel::FromImageSkia(scaled));
    logo->SetImageSize(gfx::Size(52, 52));
  } else {
    logo->SetImage(ui::ImageModel::FromVectorIcon(
        ash::kSystemMenuInfoIcon, cros_tokens::kCrosSysPrimary, 40));
  }

  auto* hero_text =
      hero_row->AddChildView(std::make_unique<views::BoxLayoutView>());
  hero_text->SetOrientation(views::BoxLayout::Orientation::kVertical);
  hero_text->SetBetweenChildSpacing(4);
  auto* title = hero_text->AddChildView(std::make_unique<views::Label>(
      base::UTF8ToUTF16(snapshot.os_pretty_name)));
  title->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  title->SetElideBehavior(gfx::ELIDE_TAIL);
  ash::TypographyProvider::Get()->StyleLabel(ash::TypographyToken::kCrosDisplay6,
                                             *title);
  title->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
  hero_text->AddChildView(MakeSingleLineText(
      base::UTF8ToUTF16(snapshot.os_type + " • Amelia Shell 0.1.0"), true));
  hero_row->SetFlexForView(hero_text, 1);

  auto* copy_status = hero->AddChildView(MakeSingleLineText(u"", true));
  copy_status->SetVisible(false);

  auto* hero_actions = AddActionRow(hero);
  hero_actions->AddChildView(std::make_unique<ash::PillButton>(
      base::BindRepeating(
          [](std::u16string report, views::View* status_view) {
            ui::ScopedClipboardWriter writer(ui::ClipboardBuffer::kCopyPaste);
            writer.WriteText(report);
            if (status_view) {
              static_cast<views::Label*>(status_view)
                  ->SetText(u"System details copied to clipboard.");
              status_view->SetVisible(true);
            }
          },
          BuildCopyableSystemReport(snapshot), copy_status),
      u"Copy System Details", ash::PillButton::Type::kSecondaryWithoutIcon));
  hero_actions->AddChildView(std::make_unique<ash::PillButton>(
      base::BindRepeating(&SettingsHostDelegate::OpenStore,
                          host->GetWeakDelegate(), std::string("updates")),
      u"Check for Updates", ash::PillButton::Type::kPrimaryWithoutIcon));

  auto* device_card = AddSettingsCard(content_box, u"Device Name");
  auto* rename_row =
      device_card->AddChildView(std::make_unique<views::BoxLayoutView>());
  rename_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  rename_row->SetBetweenChildSpacing(10);
  rename_row->SetCrossAxisAlignment(
      views::BoxLayout::CrossAxisAlignment::kCenter);
  auto* hostname_field =
      rename_row->AddChildView(std::make_unique<ash::SystemTextfield>(
          ash::SystemTextfield::Type::kMedium));
  hostname_field->SetBackgroundMode(
      ash::SystemTextfield::BackgroundMode::kAlways);
  hostname_field->SetText(base::UTF8ToUTF16(snapshot.hostname));
  rename_row->SetFlexForView(hostname_field, 1);

  auto* rename_status =
      device_card->AddChildView(MakeSingleLineText(u"", true));
  rename_status->SetVisible(false);

  base::WeakPtr<SettingsHostDelegate> weak_host = host->GetWeakDelegate();
  rename_row->AddChildView(std::make_unique<ash::PillButton>(
      base::BindRepeating(
          [](ash::SystemTextfield* field, views::Label* status_lbl,
             base::WeakPtr<SettingsHostDelegate> delegate) {
            if (!field) {
              return;
            }
            std::string next_name = base::UTF16ToUTF8(
                base::TrimWhitespace(field->GetText(), base::TRIM_ALL));
            if (!IsValidHostname(next_name)) {
              if (status_lbl) {
                status_lbl->SetText(
                    u"Use 1-63 letters, digits, or hyphens (no leading/trailing hyphen).");
                status_lbl->SetVisible(true);
              }
              return;
            }
            if (status_lbl) {
              status_lbl->SetText(u"Updating device name…");
              status_lbl->SetVisible(true);
            }
            auto tracker = std::make_unique<views::ViewTracker>(status_lbl);
            base::ThreadPool::PostTaskAndReplyWithResult(
                FROM_HERE, {base::MayBlock()},
                base::BindOnce(
                    [](std::string name) {
                      AmeliaSettingsClient client;
                      return client.SetHostname(name);
                    },
                    next_name),
                base::BindOnce(
                    [](base::WeakPtr<SettingsHostDelegate> del,
                       std::unique_ptr<views::ViewTracker> st_cb, bool ok) {
                      if (views::View* s = st_cb->view()) {
                        static_cast<views::Label*>(s)->SetText(
                            ok ? u"Device name updated."
                               : u"Could not update device name (check authorization).");
                        s->SetVisible(true);
                      }
                      if (ok && del) {
                        del->RefreshSnapshot(false);
                      }
                    },
                    delegate, std::move(tracker)));
          },
          hostname_field, rename_status, weak_host),
      u"Rename", ash::PillButton::Type::kSecondaryWithoutIcon));

  auto* details_card = AddSettingsCard(content_box, u"System Details");
  AddInfoRow(details_card, u"Hardware Model",
             base::UTF8ToUTF16(snapshot.hardware_model), false);
  AddInfoRow(details_card, u"Memory",
             base::UTF8ToUTF16(snapshot.memory_total), true);
  AddInfoRow(details_card, u"Processor",
             base::UTF8ToUTF16(snapshot.cpu_model), true);
  AddInfoRow(details_card, u"Graphics",
             base::UTF8ToUTF16(snapshot.gpu_model), true);
  AddInfoRow(details_card, u"Disk Capacity",
             base::UTF8ToUTF16(snapshot.disk_capacity), true);
  AddInfoRow(details_card, u"OS Name",
             base::UTF8ToUTF16(snapshot.os_pretty_name), true);
  AddInfoRow(details_card, u"OS Type",
             base::UTF8ToUTF16(snapshot.os_type), true);
  AddInfoRow(details_card, u"Desktop Environment",
             u"Amelia Shell 0.1.0 (Ash)", true);
  AddInfoRow(details_card, u"Windowing System",
             base::UTF8ToUTF16(snapshot.windowing_system), true);
  AddInfoRow(details_card, u"Kernel Version",
             base::UTF8ToUTF16(snapshot.kernel_version), true);
}

}
