#include "ash/amelia_shell/amelia_settings_window.h"

#include <array>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "ash/accessibility/accessibility_controller.h"
#include "ash/amelia_shell/amelia_personalization_store.h"
#include "ash/amelia_shell/amelia_settings_client.h"
#include "ash/public/cpp/shelf_prefs.h"
#include "ash/session/session_controller_impl.h"
#include "ash/shell.h"
#include "ash/style/pill_button.h"
#include "ash/style/rounded_container.h"
#include "ash/style/switch.h"
#include "ash/style/system_textfield.h"
#include "ash/style/typography.h"
#include "ash/system/night_light/night_light_controller_impl.h"
#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/process/kill.h"
#include "base/process/launch.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "components/prefs/pref_service.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/chromeos/styles/cros_tokens_color_mappings.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/size.h"
#include "ui/message_center/message_center.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/button/button.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/scroll_view.h"
#include "ui/views/controls/textfield/textfield_controller.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/layout/box_layout_view.h"
#include "ui/views/layout/fill_layout.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_delegate.h"

namespace ash::amelia {
namespace {

struct SectionMeta {
  const char* id;
  const char16_t* title;
  const char16_t* subtitle;
  const char* keywords;
};

constexpr std::array<SectionMeta, 9> kSections = {{
    {"network", u"Network", u"Wi-Fi, Ethernet, and VPN",
     "network wifi wireless ethernet vpn internet"},
    {"bluetooth", u"Bluetooth", u"Adapter power and paired devices",
     "bluetooth bt wireless headphones audio"},
    {"device", u"Device", u"Display, mouse & touchpad, keyboard, audio, power",
     "device display night light scale mouse touchpad tap scroll keyboard audio volume power battery"},
    {"personalization", u"Personalization",
     u"Wallpaper, Material You, launcher logo, icon packs, system font",
     "personalization wallpaper dark theme material you logo papirus icon pack font roboto"},
    {"apps", u"Apps", u"Notifications, Do Not Disturb, and Amelia Store",
     "apps notifications dnd do not disturb store install"},
    {"accessibility", u"Accessibility",
     u"Large cursor, high contrast, and display aids",
     "accessibility a11y cursor contrast vision"},
    {"privacy", u"Privacy and security",
     u"Lock screen and GNOME desktop isolation",
     "privacy security lock screen gnome isolation restore"},
    {"system", u"System preferences",
     u"Date & time, language, storage, and shelf workspace button",
     "system date time timezone language locale storage disk workspace shelf desk"},
    {"about", u"About Amelia", u"OS version, kernel, and Ash MD3 build info",
     "about os version kernel amelia chromeos ash"},
}};

class SidebarNavButton : public views::Button {
  METADATA_HEADER(SidebarNavButton, views::Button)

 public:
  SidebarNavButton(const std::u16string& title,
                   bool selected,
                   PressedCallback callback)
      : views::Button(std::move(callback)) {
    SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kHorizontal, gfx::Insets::VH(10, 14),
        10));
    SetBackground(views::CreateRoundedRectBackground(
        selected ? cros_tokens::kCrosSysPrimaryContainer
                 : cros_tokens::kCrosSysAppBase,
        20));
    auto* lbl = AddChildView(std::make_unique<views::Label>(title));
    lbl->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    ash::TypographyProvider::Get()->StyleLabel(
        selected ? ash::TypographyToken::kCrosButton1
                 : ash::TypographyToken::kCrosBody1,
        *lbl);
    lbl->SetEnabledColor(selected ? cros_tokens::kCrosSysOnPrimaryContainer
                                  : cros_tokens::kCrosSysOnSurface);
  }
};

BEGIN_METADATA(SidebarNavButton)
END_METADATA

std::unique_ptr<views::Label> MakeSectionTitle(const std::u16string& text) {
  auto lbl = std::make_unique<views::Label>(text);
  lbl->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  ash::TypographyProvider::Get()->StyleLabel(ash::TypographyToken::kCrosDisplay7,
                                             *lbl);
  lbl->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
  return lbl;
}

std::unique_ptr<views::Label> MakeCardHeading(const std::u16string& text) {
  auto lbl = std::make_unique<views::Label>(text);
  lbl->SetHorizontalAlignment(gfx::ALIGN_LEFT);
  ash::TypographyProvider::Get()->StyleLabel(ash::TypographyToken::kCrosTitle1,
                                             *lbl);
  lbl->SetEnabledColor(cros_tokens::kCrosSysOnSurface);
  return lbl;
}

std::unique_ptr<views::Label> MakeBodyText(const std::u16string& text,
                                           bool muted = false) {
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

ash::RoundedContainer* AddSettingsCard(views::View* parent,
                                       const std::u16string& title) {
  auto* card = parent->AddChildView(std::make_unique<ash::RoundedContainer>(
      ash::RoundedContainer::Behavior::kAllRounded));
  card->SetLayoutManager(std::make_unique<views::BoxLayout>(
      views::BoxLayout::Orientation::kVertical, gfx::Insets(16), 12));
  if (!title.empty()) {
    card->AddChildView(MakeCardHeading(title));
  }
  return card;
}

ash::Switch* AddToggleRow(views::View* card,
                          const std::u16string& title,
                          const std::u16string& subtitle,
                          bool initial_value,
                          base::RepeatingCallback<void(bool)> on_toggle) {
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

  auto sw_holder = std::make_unique<ash::Switch>();
  ash::Switch* sw = row->AddChildView(std::move(sw_holder));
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
                const std::u16string& value) {
  auto* row = card->AddChildView(std::make_unique<views::BoxLayoutView>());
  row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  row->SetBetweenChildSpacing(12);
  auto* left = row->AddChildView(MakeBodyText(label, false));
  row->SetFlexForView(left, 1);
  row->AddChildView(MakeBodyText(value, true));
}

class AmeliaSettingsWindowView;
views::Widget* g_settings_widget = nullptr;
AmeliaSettingsWindowView* g_settings_view = nullptr;

class AmeliaSettingsWindowView final : public views::WidgetDelegate,
                                       public views::View,
                                       public views::TextfieldController {
  METADATA_HEADER(AmeliaSettingsWindowView, views::View)

 public:
  views::Widget* GetWidget() override { return views::View::GetWidget(); }
  const views::Widget* GetWidget() const override {
    return views::View::GetWidget();
  }
  views::View* GetContentsView() override { return this; }
  AmeliaSettingsWindowView(const PersonalizationCallbacks& callbacks,
                           const std::string& initial_section)
      : callbacks_(callbacks),
        active_section_(initial_section.empty() ? "network" : initial_section) {
    SetTitle(u"Settings");
    SetCanResize(true);
    SetCanMaximize(true);
    SetCanMinimize(true);
    SetHasWindowSizeControls(true);
    SetBackground(views::CreateSolidBackground(cros_tokens::kCrosSysAppBase));

    auto* root_layout = SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets(16), 12));

    auto* top_bar = AddChildView(std::make_unique<views::BoxLayoutView>());
    top_bar->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    top_bar->SetBetweenChildSpacing(12);
    top_bar->SetCrossAxisAlignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);

    auto* brand = top_bar->AddChildView(MakeCardHeading(u"Amelia Settings"));
    brand->SetPreferredSize(gfx::Size(224, 32));

    search_field_ = top_bar->AddChildView(std::make_unique<ash::SystemTextfield>(
        ash::SystemTextfield::Type::kMedium));
    search_field_->SetPlaceholderText(u"Search settings");
    search_field_->set_controller(this);
    top_bar->SetFlexForView(search_field_, 1);

    top_bar->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaSettingsWindowView::RefreshSystemSnapshot,
                            base::Unretained(this)),
        u"Refresh", ash::PillButton::Type::kSecondaryWithoutIcon));

    auto* split = AddChildView(std::make_unique<views::BoxLayoutView>());
    split->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    split->SetBetweenChildSpacing(16);
    root_layout->SetFlexForView(split, 1);

    auto* nav_scroll = split->AddChildView(std::make_unique<views::ScrollView>());
    nav_scroll->SetPreferredSize(gfx::Size(232, 600));
    nav_scroll->SetBackgroundColor(std::nullopt);
    nav_scroll->ClipHeightTo(0, 10000);
    sidebar_box_ =
        nav_scroll->SetContents(std::make_unique<views::BoxLayoutView>());
    sidebar_box_->SetOrientation(views::BoxLayout::Orientation::kVertical);
    sidebar_box_->SetBetweenChildSpacing(4);

    auto* content_scroll =
        split->AddChildView(std::make_unique<views::ScrollView>());
    content_scroll->SetBackgroundColor(std::nullopt);
    content_scroll->ClipHeightTo(0, 10000);
    split->SetFlexForView(content_scroll, 1);
    content_box_ =
        content_scroll->SetContents(std::make_unique<views::BoxLayoutView>());
    content_box_->SetOrientation(views::BoxLayout::Orientation::kVertical);
    content_box_->SetBetweenChildSpacing(14);
    content_box_->SetBorder(views::CreateEmptyBorder(gfx::Insets::VH(4, 8)));

    g_settings_view = this;
    RebuildSidebar();
    RebuildContent();
    RefreshSystemSnapshot();
  }

  ~AmeliaSettingsWindowView() override {
    if (g_settings_view == this) {
      g_settings_view = nullptr;
      g_settings_widget = nullptr;
    }
  }

  void WindowClosing() override {
    if (g_settings_view == this) {
      g_settings_view = nullptr;
      g_settings_widget = nullptr;
    }
  }

  gfx::Size CalculatePreferredSize(
      const views::SizeBounds& available_size) const override {
    return gfx::Size(1080, 720);
  }

  void SelectSection(const std::string& section_id) {
    if (section_id.empty()) {
      return;
    }
    for (const SectionMeta& meta : kSections) {
      if (section_id == meta.id) {
        active_section_ = section_id;
        search_query_.clear();
        if (search_field_) {
          search_field_->SetText(u"");
        }
        RebuildSidebar();
        RebuildContent();
        return;
      }
    }
  }

  void ContentsChanged(views::Textfield* sender,
                       const std::u16string& new_contents) override {
    if (sender == search_field_) {
      search_query_ = base::ToLowerASCII(base::UTF16ToUTF8(new_contents));
      RebuildContent();
    }
  }

 private:
  void RefreshSystemSnapshot() {
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce([]() {
          AmeliaSettingsClient client;
          return client.CollectSystemSnapshot();
        }),
        base::BindOnce(&AmeliaSettingsWindowView::OnSnapshotLoaded,
                       weak_factory_.GetWeakPtr()));
  }

  void OnSnapshotLoaded(SystemSnapshot snap) {
    snapshot_ = std::move(snap);
    if (search_query_.empty() && active_section_ != "personalization") {
      RebuildContent();
    }
  }

  void RebuildSidebar() {
    sidebar_box_->RemoveAllChildViews();
    for (const SectionMeta& meta : kSections) {
      const bool selected = (active_section_ == meta.id);
      sidebar_box_->AddChildView(std::make_unique<SidebarNavButton>(
          meta.title, selected,
          base::BindRepeating(&AmeliaSettingsWindowView::SelectSection,
                              base::Unretained(this), std::string(meta.id))));
    }
    sidebar_box_->InvalidateLayout();
  }

  void RebuildContent() {
    content_box_->RemoveAllChildViews();
    if (!search_query_.empty()) {
      BuildSearchResults();
      content_box_->InvalidateLayout();
      return;
    }
    if (active_section_ == "network") {
      BuildNetworkSection();
    } else if (active_section_ == "bluetooth") {
      BuildBluetoothSection();
    } else if (active_section_ == "device") {
      BuildDeviceSection();
    } else if (active_section_ == "personalization") {
      content_box_->AddChildView(MakeSectionTitle(u"Personalization"));
      content_box_->AddChildView(CreateAmeliaPersonalizationPanel(callbacks_));
    } else if (active_section_ == "apps") {
      BuildAppsSection();
    } else if (active_section_ == "accessibility") {
      BuildAccessibilitySection();
    } else if (active_section_ == "privacy") {
      BuildPrivacySection();
    } else if (active_section_ == "system") {
      BuildSystemSection();
    } else {
      BuildAboutSection();
    }
    content_box_->InvalidateLayout();
  }

  void BuildSearchResults() {
    content_box_->AddChildView(MakeSectionTitle(u"Search Results"));
    auto* card = AddSettingsCard(content_box_, u"Matching Categories");
    bool any = false;
    for (const SectionMeta& meta : kSections) {
      std::string hay = base::ToLowerASCII(base::UTF16ToUTF8(meta.title) + " " +
                                           base::UTF16ToUTF8(meta.subtitle) +
                                           " " + meta.keywords);
      if (hay.find(search_query_) != std::string::npos) {
        any = true;
        auto* row = card->AddChildView(std::make_unique<views::BoxLayoutView>());
        row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
        row->SetBetweenChildSpacing(12);
        row->SetCrossAxisAlignment(
            views::BoxLayout::CrossAxisAlignment::kCenter);
        auto* txt = row->AddChildView(std::make_unique<views::BoxLayoutView>());
        txt->SetOrientation(views::BoxLayout::Orientation::kVertical);
        txt->AddChildView(MakeBodyText(meta.title, false));
        txt->AddChildView(MakeBodyText(meta.subtitle, true));
        row->SetFlexForView(txt, 1);
        row->AddChildView(std::make_unique<ash::PillButton>(
            base::BindRepeating(&AmeliaSettingsWindowView::SelectSection,
                                base::Unretained(this), std::string(meta.id)),
            u"Open", ash::PillButton::Type::kSecondaryWithoutIcon));
      }
    }
    if (!any) {
      card->AddChildView(
          MakeBodyText(u"No settings matched your query.", true));
    }
  }

  void BuildNetworkSection() {
    content_box_->AddChildView(MakeSectionTitle(u"Network"));
    auto* wifi_card = AddSettingsCard(content_box_, u"Wi-Fi & Connectivity");
    AddToggleRow(
        wifi_card, u"Wi-Fi", u"Enable wireless networking via NetworkManager",
        snapshot_.wifi_enabled,
        base::BindRepeating([](base::WeakPtr<AmeliaSettingsWindowView> self,
                               bool on) {
          base::ThreadPool::PostTaskAndReply(
              FROM_HERE, {base::MayBlock()},
              base::BindOnce([](bool val) {
                AmeliaSettingsClient c;
                c.SetWifiEnabled(val);
              }, on),
              base::BindOnce(
                  [](base::WeakPtr<AmeliaSettingsWindowView> s) {
                    if (s) {
                      s->RefreshSystemSnapshot();
                    }
                  },
                  self));
        }, weak_factory_.GetWeakPtr()));

    auto* conn_card = AddSettingsCard(content_box_, u"Active Connections");
    if (snapshot_.active_connections.empty()) {
      conn_card->AddChildView(
          MakeBodyText(u"No active NetworkManager connections detected.", true));
    } else {
      for (const std::string& conn : snapshot_.active_connections) {
        conn_card->AddChildView(MakeBodyText(base::UTF8ToUTF16(conn), false));
      }
    }
  }

  void BuildBluetoothSection() {
    content_box_->AddChildView(MakeSectionTitle(u"Bluetooth"));
    auto* bt_card = AddSettingsCard(content_box_, u"Bluetooth Adapter");
    AddToggleRow(
        bt_card, u"Bluetooth", u"Enable Bluetooth adapter via BlueZ",
        snapshot_.bluetooth_enabled,
        base::BindRepeating([](base::WeakPtr<AmeliaSettingsWindowView> self,
                               bool on) {
          base::ThreadPool::PostTaskAndReply(
              FROM_HERE, {base::MayBlock()},
              base::BindOnce([](bool val) {
                AmeliaSettingsClient c;
                c.SetBluetoothEnabled(val);
              }, on),
              base::BindOnce(
                  [](base::WeakPtr<AmeliaSettingsWindowView> s) {
                    if (s) {
                      s->RefreshSystemSnapshot();
                    }
                  },
                  self));
        }, weak_factory_.GetWeakPtr()));

    auto* dev_card = AddSettingsCard(content_box_, u"Known Devices");
    if (snapshot_.bluetooth_devices.empty()) {
      dev_card->AddChildView(
          MakeBodyText(u"No paired Bluetooth devices found.", true));
    } else {
      for (const std::string& dev : snapshot_.bluetooth_devices) {
        dev_card->AddChildView(MakeBodyText(base::UTF8ToUTF16(dev), false));
      }
    }
  }

  void BuildDeviceSection() {
    content_box_->AddChildView(MakeSectionTitle(u"Device"));

    auto* disp_card = AddSettingsCard(content_box_, u"Display");
    const bool nl_on =
        ash::Shell::HasInstance() &&
        ash::Shell::Get()->night_light_controller() &&
        ash::Shell::Get()->night_light_controller()->IsNightLightEnabled();
    AddToggleRow(
        disp_card, u"Night Light",
        u"Make the display easier on your eyes at night", nl_on,
        base::BindRepeating([](bool on) {
          if (ash::Shell::HasInstance() &&
              ash::Shell::Get()->night_light_controller()) {
            auto* nl = ash::Shell::Get()->night_light_controller();
            if (nl->IsNightLightEnabled() != on) {
              nl->Toggle();
            }
          }
          SetAmeliaBoolSetting("ash.display.night_light.enabled", on);
        }));

    auto* ptr_card = AddSettingsCard(content_box_, u"Mouse and Touchpad");
    AddToggleRow(
        ptr_card, u"Enable tap-to-click", u"Tap touchpad lightly to click",
        GetAmeliaBoolSetting("ash.touchpad.tap_to_click", true),
        base::BindRepeating([](bool on) {
          SetAmeliaBoolSetting("ash.touchpad.tap_to_click", on);
        }));
    AddToggleRow(
        ptr_card, u"Reverse scrolling",
        u"Move content in the same direction as your fingers",
        GetAmeliaBoolSetting("ash.touchpad.natural_scroll", false),
        base::BindRepeating([](bool on) {
          SetAmeliaBoolSetting("ash.touchpad.natural_scroll", on);
        }));

    auto* kbd_card = AddSettingsCard(content_box_, u"Keyboard");
    AddToggleRow(
        kbd_card, u"Enable auto-repeat",
        u"Repeat characters when holding down a key",
        GetAmeliaBoolSetting("ash.keyboard.auto_repeat", true),
        base::BindRepeating([](bool on) {
          SetAmeliaBoolSetting("ash.keyboard.auto_repeat", on);
        }));

    auto* audio_card = AddSettingsCard(content_box_, u"Audio");
    AddInfoRow(audio_card, u"Output volume",
               base::UTF8ToUTF16(snapshot_.audio_volume));
    auto* audio_btns =
        audio_card->AddChildView(std::make_unique<views::BoxLayoutView>());
    audio_btns->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    audio_btns->SetBetweenChildSpacing(8);
    audio_btns->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaSettingsWindowView::OnAudioAdjust,
                            base::Unretained(this), std::string("-5%")),
        u"Volume -5%", ash::PillButton::Type::kSecondaryWithoutIcon));
    audio_btns->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaSettingsWindowView::OnAudioAdjust,
                            base::Unretained(this), std::string("+5%")),
        u"Volume +5%", ash::PillButton::Type::kSecondaryWithoutIcon));
    audio_btns->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaSettingsWindowView::OnAudioMute,
                            base::Unretained(this)),
        u"Toggle Mute", ash::PillButton::Type::kSecondaryWithoutIcon));

    auto* power_card = AddSettingsCard(content_box_, u"Power");
    AddInfoRow(power_card, u"Active power profile",
               base::UTF8ToUTF16(snapshot_.power_profile));
    auto* pwr_btns =
        power_card->AddChildView(std::make_unique<views::BoxLayoutView>());
    pwr_btns->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    pwr_btns->SetBetweenChildSpacing(8);
    constexpr std::array<std::pair<const char*, const char16_t*>, 3> kProfiles =
        {{
            {"power-saver", u"Power Saver"},
            {"balanced", u"Balanced"},
            {"performance", u"Performance"},
        }};
    for (const auto& [key, label] : kProfiles) {
      pwr_btns->AddChildView(std::make_unique<ash::PillButton>(
          base::BindRepeating(&AmeliaSettingsWindowView::OnPowerProfile,
                              base::Unretained(this), std::string(key)),
          label,
          snapshot_.power_profile == key
              ? ash::PillButton::Type::kPrimaryWithoutIcon
              : ash::PillButton::Type::kSecondaryWithoutIcon));
    }
  }

  void BuildAppsSection() {
    content_box_->AddChildView(MakeSectionTitle(u"Apps"));
    auto* notif_card = AddSettingsCard(content_box_, u"Notifications");
    const bool dnd =
        message_center::MessageCenter::Get() &&
        message_center::MessageCenter::Get()->IsQuietMode();
    AddToggleRow(
        notif_card, u"Do Not Disturb", u"Silence desktop notification popups",
        dnd, base::BindRepeating([](bool on) {
          if (auto* mc = message_center::MessageCenter::Get()) {
            mc->SetQuietMode(on);
          }
          SetAmeliaBoolSetting("ash.apps.dnd", on);
        }));

    auto* store_card = AddSettingsCard(content_box_, u"Software & Store");
    store_card->AddChildView(MakeBodyText(
        u"Install, update, and manage APT, Flatpak, and Linux apps in Amelia Store.",
        true));
    store_card->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating([]() { ShowAmeliaStoreWindow(); }),
        u"Open Amelia Store", ash::PillButton::Type::kPrimaryWithoutIcon));
  }

  void BuildAccessibilitySection() {
    content_box_->AddChildView(MakeSectionTitle(u"Accessibility"));
    auto* a11y_card = AddSettingsCard(content_box_, u"Display & Pointer");
    auto* ctrl = ash::Shell::HasInstance()
                     ? ash::Shell::Get()->accessibility_controller()
                     : nullptr;
    AddToggleRow(
        a11y_card, u"Large mouse cursor",
        u"Increase pointer cursor size for better visibility",
        ctrl ? ctrl->large_cursor().enabled() : false,
        base::BindRepeating([](bool on) {
          if (ash::Shell::HasInstance() &&
              ash::Shell::Get()->accessibility_controller()) {
            ash::Shell::Get()
                ->accessibility_controller()
                ->large_cursor()
                .SetEnabled(on);
          }
          SetAmeliaBoolSetting("ash.a11y.large_cursor", on);
        }));
    AddToggleRow(
        a11y_card, u"High contrast mode",
        u"Invert and boost UI contrast for readability",
        ctrl ? ctrl->high_contrast().enabled() : false,
        base::BindRepeating([](bool on) {
          if (ash::Shell::HasInstance() &&
              ash::Shell::Get()->accessibility_controller()) {
            ash::Shell::Get()
                ->accessibility_controller()
                ->high_contrast()
                .SetEnabled(on);
          }
          SetAmeliaBoolSetting("ash.a11y.high_contrast", on);
        }));
  }

  void BuildPrivacySection() {
    content_box_->AddChildView(MakeSectionTitle(u"Privacy and Security"));
    auto* lock_card = AddSettingsCard(content_box_, u"Lock Screen & Isolation");
    AddToggleRow(
        lock_card, u"Show lock screen when waking from sleep",
        u"Require re-authentication after suspend",
        GetAmeliaBoolSetting("ash.privacy.lock_on_sleep", true),
        base::BindRepeating([](bool on) {
          SetAmeliaBoolSetting("ash.privacy.lock_on_sleep", on);
        }));
    AddInfoRow(
        lock_card, u"GNOME environment isolation",
        u"Active (keyfile GSettings, isolated GTK theme & Fontconfig)");
    lock_card->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating([]() {
          base::LaunchOptions opts;
          opts.new_process_group = true;
          base::Process proc = base::LaunchProcess(
              std::vector<std::string>{"amelia-session", "--restore-gnome"},
              opts);
          if (proc.IsValid()) {
            base::EnsureProcessGetsReaped(std::move(proc));
          }
        }),
        u"Restore GNOME Defaults",
        ash::PillButton::Type::kSecondaryWithoutIcon));
  }

  void BuildSystemSection() {
    content_box_->AddChildView(MakeSectionTitle(u"System Preferences"));

    auto* dt_card = AddSettingsCard(content_box_, u"Date, Time & Language");
    AddInfoRow(dt_card, u"Time zone", base::UTF8ToUTF16(snapshot_.timezone));
    AddInfoRow(dt_card, u"System locale", base::UTF8ToUTF16(snapshot_.locale));

    auto* st_card = AddSettingsCard(content_box_, u"Storage");
    AddInfoRow(st_card, u"Root filesystem (/)",
               base::UTF8ToUTF16(snapshot_.storage_summary));

    auto* shelf_card = AddSettingsCard(content_box_, u"Shelf & Workspaces");
    PrefService* prefs =
        ash::Shell::HasInstance()
            ? ash::Shell::Get()
                  ->session_controller()
                  ->GetLastActiveUserPrefService()
            : nullptr;
    const bool ws_visible = prefs ? ash::GetDeskButtonVisibility(prefs) : true;
    AddToggleRow(
        shelf_card, u"Show Workspace button on shelf",
        u"Keep the Workspace switcher anchored beside the App Drawer",
        ws_visible, base::BindRepeating([](bool on) {
          if (!ash::Shell::HasInstance()) {
            return;
          }
          if (PrefService* p = ash::Shell::Get()
                                   ->session_controller()
                                   ->GetLastActiveUserPrefService()) {
            ash::SetShowDeskButtonInShelfPref(p, on);
          }
        }));
  }

  void BuildAboutSection() {
    content_box_->AddChildView(MakeSectionTitle(u"About Amelia"));
    auto* info_card = AddSettingsCard(content_box_, u"System Details");
    AddInfoRow(info_card, u"Operating system",
               base::UTF8ToUTF16(snapshot_.os_pretty_name));
    AddInfoRow(info_card, u"Kernel",
               base::UTF8ToUTF16(snapshot_.kernel_version));
    AddInfoRow(info_card, u"Hostname", base::UTF8ToUTF16(snapshot_.hostname));
    AddInfoRow(info_card, u"Desktop shell",
               u"Amelia Shell (ChromiumOS Ash Material Design 3)");
    AddInfoRow(info_card, u"UI font",
               base::UTF8ToUTF16(ash::TypographyProvider::GetUiFontFamily()));
    AddInfoRow(info_card, u"Settings daemon (amelia-settingsd)",
               snapshot_.daemon_connected ? u"Connected" : u"Built-in backend");
  }

  void OnAudioAdjust(const std::string& delta) {
    base::ThreadPool::PostTaskAndReply(
        FROM_HERE, {base::MayBlock()},
        base::BindOnce(
            [](std::string d) {
              AmeliaSettingsClient c;
              c.AdjustAudioVolume(d);
            },
            delta),
        base::BindOnce(&AmeliaSettingsWindowView::RefreshSystemSnapshot,
                       weak_factory_.GetWeakPtr()));
  }

  void OnAudioMute() {
    base::ThreadPool::PostTaskAndReply(
        FROM_HERE, {base::MayBlock()},
        base::BindOnce([]() {
          AmeliaSettingsClient c;
          c.ToggleAudioMute();
        }),
        base::BindOnce(&AmeliaSettingsWindowView::RefreshSystemSnapshot,
                       weak_factory_.GetWeakPtr()));
  }

  void OnPowerProfile(const std::string& profile) {
    base::ThreadPool::PostTaskAndReply(
        FROM_HERE, {base::MayBlock()},
        base::BindOnce(
            [](std::string p) {
              AmeliaSettingsClient c;
              c.SetPowerProfile(p);
            },
            profile),
        base::BindOnce(&AmeliaSettingsWindowView::RefreshSystemSnapshot,
                       weak_factory_.GetWeakPtr()));
  }

  PersonalizationCallbacks callbacks_;
  std::string active_section_;
  std::string search_query_;
  SystemSnapshot snapshot_;
  raw_ptr<ash::SystemTextfield> search_field_ = nullptr;
  raw_ptr<views::BoxLayoutView> sidebar_box_ = nullptr;
  raw_ptr<views::BoxLayoutView> content_box_ = nullptr;
  base::WeakPtrFactory<AmeliaSettingsWindowView> weak_factory_{this};
};

BEGIN_METADATA(AmeliaSettingsWindowView)
END_METADATA

}

void ShowAmeliaSettingsWindow(const PersonalizationCallbacks& callbacks,
                              const std::string& section_id,
                              const std::string& subpage_id) {
  if (!ash::Shell::HasInstance()) {
    return;
  }
  const std::string target =
      section_id.empty() ? std::string("network") : section_id;
  if (g_settings_widget && !g_settings_widget->IsClosed()) {
    if (g_settings_view && !section_id.empty()) {
      g_settings_view->SelectSection(target);
    }
    g_settings_widget->Show();
    g_settings_widget->Activate();
    return;
  }
  auto* delegate = new AmeliaSettingsWindowView(callbacks, target);
  g_settings_widget = views::Widget::CreateWindowWithContext(
      delegate, ash::Shell::GetPrimaryRootWindow(),
      gfx::Rect(100, 50, 1080, 720));
  g_settings_widget->Show();
}

}
