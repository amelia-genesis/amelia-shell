#include "ash/amelia_shell/settings/about_panel.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "ash/amelia_shell/amelia_desktop_entry.h"
#include "ash/amelia_shell/amelia_settings_parsers.h"
#include "ash/resources/vector_icons/vector_icons.h"
#include "ash/style/pill_button.h"
#include "ash/style/rounded_container.h"
#include "ash/style/system_textfield.h"
#include "ash/style/typography.h"
#include "base/functional/bind.h"
#include "base/memory/weak_ptr.h"
#include "base/process/launch.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "ui/base/clipboard/clipboard_buffer.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/models/image_model.h"
#include "ui/chromeos/styles/cros_tokens_color_mappings.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/gfx/image/image_skia_operations.h"
#include "ui/views/background.h"
#include "ui/views/controls/button/button.h"
#include "ui/views/controls/image_view.h"
#include "ui/views/controls/label.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/layout/box_layout_view.h"
#include "ui/views/view_tracker.h"

namespace ash::amelia {

namespace {

constexpr char kAmeliaShellHomepage[] =
    "https://github.com/amelia-genesis/amelia-shell";

void LaunchExternalUrl(const std::string& url) {
  if (!url.starts_with("https://") && !url.starts_with("http://")) {
    return;
  }
  base::ThreadPool::PostTask(
      FROM_HERE, {base::MayBlock()},
      base::BindOnce(
          [](std::string target) {
            base::LaunchOptions opts;
            ApplySessionDisplayEnv(&opts);
            base::LaunchProcess(std::vector<std::string>{"xdg-open", target},
                                opts);
          },
          url));
}

class ClickableLinkRow final : public views::Button {
  METADATA_HEADER(ClickableLinkRow, views::Button)

 public:
  ClickableLinkRow(const std::u16string& title, PressedCallback callback)
      : views::Button(std::move(callback)) {
    auto* layout = SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kHorizontal, gfx::Insets::VH(8, 6), 12));
    layout->set_cross_axis_alignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);
    auto* lbl = AddChildView(MakeSingleLineText(title, false));
    layout->SetFlexForView(lbl, 1);
    auto* arrow = AddChildView(std::make_unique<views::ImageView>());
    arrow->SetImage(ui::ImageModel::FromVectorIcon(
        ash::kQuickSettingsRightArrowIcon, cros_tokens::kCrosSysOnSurfaceVariant,
        18));
  }

  void StateChanged(ButtonState old_state) override {
    views::Button::StateChanged(old_state);
    if (GetState() == STATE_HOVERED || GetState() == STATE_PRESSED) {
      SetBackground(views::CreateRoundedRectBackground(
          cros_tokens::kCrosSysHoverOnSubtle, 10));
    } else {
      SetBackground(nullptr);
    }
    SchedulePaint();
  }
};

BEGIN_METADATA(ClickableLinkRow)
END_METADATA

std::u16string BuildCopyableSystemReport(const SystemSnapshot& snap) {
  std::string txt =
      "Operating system name: " + snap.os_pretty_name + "\n" +
      "Amelia Shell version: 0.1.0\n" +
      "Linux Kernel: " + snap.kernel_version + "\n" +
      "Processor: " + snap.cpu_model + "\n" +
      "Memory: " + snap.memory_total + "\n" +
      "Hard drive capacity: " + snap.disk_capacity + "\n" +
      "Graphics card: " + snap.gpu_model + "\n" +
      "Display server: " + snap.windowing_system + "\n" +
      "Hardware model: " + snap.hardware_model + "\n" +
      "Device name: " + snap.hostname + "\n";
  return base::UTF8ToUTF16(txt);
}

}

void BuildAboutSettingsPanel(views::View* content_box,
                             const SystemSnapshot& snapshot,
                             SettingsHostDelegate* host) {
  const std::string distro_short =
      snapshot.os_name.empty() ? "System" : snapshot.os_name;
  content_box->AddChildView(
      MakeSectionTitle(base::UTF8ToUTF16("About " + distro_short)));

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
  hero_text->SetBetweenChildSpacing(6);
  auto* title = hero_text->AddChildView(std::make_unique<views::Label>(
      base::UTF8ToUTF16(snapshot.os_pretty_name)));
  title->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  title->SetElideBehavior(gfx::ELIDE_TAIL);
  ash::TypographyProvider::Get()->StyleLabel(ash::TypographyToken::kCrosTitle1,
                                             *title);
  title->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
  if (!snapshot.os_home_domain.empty()) {
    hero_text->AddChildView(
        MakeSingleLineText(base::UTF8ToUTF16(snapshot.os_home_domain), true));
  }
  auto* hero_btn_row = AddActionRow(hero_text);
  hero_btn_row->AddChildView(std::make_unique<ash::PillButton>(
      base::BindRepeating(&SettingsHostDelegate::OpenStore,
                          host->GetWeakDelegate(), std::string("updates")),
      u"Check for updates", ash::PillButton::Type::kPrimaryWithoutIcon));
  hero_row->SetFlexForView(hero_text, 1);

  auto* details_card = AddSettingsCard(content_box, u"");
  AddInfoRow(details_card, u"Operating system name",
             base::UTF8ToUTF16(snapshot.os_pretty_name), false);
  AddInfoRow(details_card, u"Amelia Shell version", u"0.1.0", true);
  AddInfoRow(details_card, u"Linux Kernel",
             base::UTF8ToUTF16(snapshot.kernel_version), true);
  AddInfoRow(details_card, u"Processor",
             base::UTF8ToUTF16(snapshot.cpu_model), true);
  AddInfoRow(details_card, u"Memory",
             base::UTF8ToUTF16(snapshot.memory_total), true);
  AddInfoRow(details_card, u"Hard drive capacity",
             base::UTF8ToUTF16(snapshot.disk_capacity), true);
  AddInfoRow(details_card, u"Graphics card",
             base::UTF8ToUTF16(snapshot.gpu_model), true);
  AddInfoRow(details_card, u"Display server",
             base::UTF8ToUTF16(snapshot.windowing_system), true);
  AddInfoRow(details_card, u"Hardware model",
             base::UTF8ToUTF16(snapshot.hardware_model), true);

  auto* links_card = AddSettingsCard(content_box, u"");
  bool first_link = true;
  if (snapshot.os_home_url.starts_with("https://") ||
      snapshot.os_home_url.starts_with("http://")) {
    links_card->AddChildView(std::make_unique<ClickableLinkRow>(
        base::UTF8ToUTF16("Link to " + distro_short + " homepage"),
        base::BindRepeating(&LaunchExternalUrl, snapshot.os_home_url)));
    first_link = false;
  }
  if (!first_link) {
    links_card->AddChildView(MakeDivider());
  }
  links_card->AddChildView(std::make_unique<ClickableLinkRow>(
      u"Link to Amelia Shell homepage",
      base::BindRepeating(&LaunchExternalUrl,
                          std::string(kAmeliaShellHomepage))));

  auto copy_status = MakeSingleLineText(u"", true);
  auto* copy_status_ptr = copy_status.get();
  copy_status_ptr->SetVisible(false);
  auto* copy_row = AddActionRow(content_box);
  copy_row->AddChildView(std::make_unique<ash::PillButton>(
      base::BindRepeating(
          [](std::u16string report, views::Label* status_view) {
            ui::ScopedClipboardWriter writer(ui::ClipboardBuffer::kCopyPaste);
            writer.WriteText(report);
            if (status_view) {
              status_view->SetText(u"Copied to clipboard.");
              status_view->SetVisible(true);
            }
          },
          BuildCopyableSystemReport(snapshot), copy_status_ptr),
      u"Copy to clipboard", ash::PillButton::Type::kSecondaryWithIconLeading,
      &ash::kCopyIcon));
  copy_row->AddChildView(std::move(copy_status));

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
              status_lbl->SetText(u"Updating device name\xe2\x80\xa6");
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
}

}
