#include "ash/amelia_shell/amelia_settings_window.h"

#include <array>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "ash/accessibility/accessibility_controller.h"
#include "ash/amelia_shell/amelia_network_config.h"
#include "ash/amelia_shell/amelia_personalization_store.h"
#include "ash/amelia_shell/amelia_settings_client.h"
#include "ash/amelia_shell/amelia_wifi_dialog.h"
#include "ash/amelia_shell/settings/about_panel.h"
#include "ash/amelia_shell/settings/device_apps_panels.h"
#include "ash/amelia_shell/settings/privacy_panel.h"
#include "ash/amelia_shell/settings/settings_ui_helpers.h"
#include "ash/amelia_shell/settings/system_panel.h"
#include "ash/public/cpp/window_properties.h"
#include "ash/resources/vector_icons/vector_icons.h"
#include "ash/shell.h"
#include "ash/style/pill_button.h"
#include "ash/style/system_textfield.h"
#include "ash/style/typography.h"
#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "ui/aura/window.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/models/image_model.h"
#include "ui/chromeos/styles/cros_tokens_color_mappings.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/vector_icon_types.h"
#include "ui/views/background.h"
#include "ui/views/border.h"
#include "ui/views/controls/button/button.h"
#include "ui/views/controls/image_view.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/scroll_view.h"
#include "ui/views/controls/textfield/textfield_controller.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/layout/box_layout_view.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_delegate.h"

namespace ash::amelia {
namespace {

struct SectionMeta {
  const char* id;
  const char16_t* title;
  const char16_t* subtitle;
  const char* keywords;
  const gfx::VectorIcon* icon;
};

const std::array<SectionMeta, 9>& GetSections() {
  static const std::array<SectionMeta, 9> kSections = {{
      {"network", u"Network", u"Wi-Fi, Ethernet, and saved connections",
       "network wifi wireless ethernet vpn internet ip dns",
       &ash::kUnifiedMenuWifi100PercentIcon},
      {"bluetooth", u"Bluetooth", u"Adapter power, scanning, and devices",
       "bluetooth bt wireless headphones audio pair",
       &ash::kSystemMenuBluetoothIcon},
      {"device", u"Device", u"Display, sound, mouse & touchpad, keyboard, power",
       "device display night light mouse touchpad keyboard sound audio volume power battery",
       &ash::kSystemMenuKeyboardIcon},
      {"personalization", u"Personalization",
       u"Wallpaper, theme, typography, launcher logo, and icon packs",
       "personalization wallpaper dark theme material you logo papirus icon font",
       &ash::kPaintBrushIcon},
      {"apps", u"Apps", u"Notifications, default apps, and Amelia Store",
       "apps notifications dnd do not disturb store install default browser",
       &ash::kShelfAppsButtonIcon},
      {"accessibility", u"Accessibility",
       u"Large cursor, high contrast, and display aids",
       "accessibility a11y cursor contrast vision",
       &ash::kUnifiedMenuAccessibilityIcon},
      {"privacy", u"Privacy and security",
       u"Screen lock, permissions, file history, trash, and firewall",
       "privacy security lock screen microphone location trash history firewall",
       &ash::kSecurityIcon},
      {"system", u"System preferences",
       u"Date & time, language, users, storage, multitasking, startup",
       "system date time timezone ntp language locale keymap users storage disk shelf startup",
       &ash::kSystemMenuSettingsIcon},
      {"about", u"About", u"Distro info, device name, hardware, and updates",
       "about distro os version kernel cpu ram gpu hardware model updates hostname",
       &ash::kSystemMenuInfoIcon},
  }};
  return kSections;
}

std::string NormalizeSectionId(const std::string& id) {
  for (const SectionMeta& meta : GetSections()) {
    if (id == meta.id) {
      return id;
    }
  }
  return "network";
}

class SidebarNavButton : public views::Button {
  METADATA_HEADER(SidebarNavButton, views::Button)

 public:
  SidebarNavButton(const gfx::VectorIcon& icon,
                   const std::u16string& title,
                   bool selected,
                   PressedCallback callback)
      : views::Button(std::move(callback)) {
    auto* layout = SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kHorizontal, gfx::Insets::VH(10, 14),
        12));
    layout->set_cross_axis_alignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);
    if (selected) {
      SetBackground(views::CreateRoundedRectBackground(
          cros_tokens::kCrosSysPrimaryContainer, 20));
    } else {
      SetBackground(views::CreateSolidBackground(cros_tokens::kCrosSysAppBase));
    }

    auto* icon_view = AddChildView(std::make_unique<views::ImageView>());
    icon_view->SetImage(ui::ImageModel::FromVectorIcon(
        icon,
        selected ? cros_tokens::kCrosSysOnPrimaryContainer
                 : cros_tokens::kCrosSysOnSurfaceVariant,
        18));

    auto* lbl = AddChildView(std::make_unique<views::Label>(title));
    lbl->SetHorizontalAlignment(gfx::ALIGN_LEFT);
    lbl->SetElideBehavior(gfx::ELIDE_TAIL);
    ash::TypographyProvider::Get()->StyleLabel(
        selected ? ash::TypographyToken::kCrosButton1
                 : ash::TypographyToken::kCrosBody1,
        *lbl);
    lbl->SetEnabledColor(selected ? cros_tokens::kCrosSysOnPrimaryContainer
                                  : cros_tokens::kCrosSysOnSurface);
    layout->SetFlexForView(lbl, 1);
  }
};

BEGIN_METADATA(SidebarNavButton)
END_METADATA

class AmeliaSettingsWindowView;
views::Widget* g_settings_widget = nullptr;
AmeliaSettingsWindowView* g_settings_view = nullptr;

class AmeliaSettingsWindowView final : public views::WidgetDelegate,
                                       public views::View,
                                       public views::TextfieldController,
                                       public ash::TypographyProvider::Observer,
                                       public SettingsHostDelegate {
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
        active_section_(NormalizeSectionId(initial_section)) {
    SetTitle(u"Settings");
    SetCanResize(true);
    SetCanMaximize(true);
    SetCanMinimize(true);
    SetHasWindowSizeControls(true);
    SetBackground(views::CreateSolidBackground(cros_tokens::kCrosSysAppBase));

    auto* root_layout = SetLayoutManager(std::make_unique<views::BoxLayout>(
        views::BoxLayout::Orientation::kVertical, gfx::Insets::VH(12, 16), 12));

    auto* top_bar = AddChildView(std::make_unique<views::BoxLayoutView>());
    top_bar->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    top_bar->SetBetweenChildSpacing(12);
    top_bar->SetCrossAxisAlignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);

    auto* brand_row =
        top_bar->AddChildView(std::make_unique<views::BoxLayoutView>());
    brand_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    brand_row->SetBetweenChildSpacing(10);
    brand_row->SetCrossAxisAlignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);
    brand_row->SetPreferredSize(gfx::Size(236, 36));
    auto* brand_icon =
        brand_row->AddChildView(std::make_unique<views::ImageView>());
    brand_icon->SetImage(ui::ImageModel::FromVectorIcon(
        ash::kAmeliaLogoIcon, cros_tokens::kCrosSysPrimary, 22));
    brand_row->AddChildView(MakeCardHeading(u"Settings"));

    search_field_ = top_bar->AddChildView(std::make_unique<ash::SystemTextfield>(
        ash::SystemTextfield::Type::kMedium));
    search_field_->SetBackgroundMode(
        ash::SystemTextfield::BackgroundMode::kAlways);
    search_field_->SetPlaceholderText(u"Search settings");
    search_field_->set_controller(this);
    top_bar->SetFlexForView(search_field_, 1);

    top_bar->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&AmeliaSettingsWindowView::RefreshSystemSnapshot,
                            base::Unretained(this), false),
        u"Refresh", ash::PillButton::Type::kSecondaryWithIconLeading,
        &ash::kOverviewRefreshIcon));

    auto* split = AddChildView(std::make_unique<views::BoxLayoutView>());
    split->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    split->SetBetweenChildSpacing(20);
    root_layout->SetFlexForView(split, 1);

    auto* nav_scroll = split->AddChildView(std::make_unique<views::ScrollView>(
        views::ScrollView::ScrollWithLayers::kEnabled));
    nav_scroll->SetPreferredSize(gfx::Size(236, 600));
    nav_scroll->SetHorizontalScrollBarMode(
        views::ScrollView::ScrollBarMode::kDisabled);
    nav_scroll->SetBackgroundColor(std::nullopt);
    nav_scroll->ClipHeightTo(0, 10000);
    sidebar_box_ =
        nav_scroll->SetContents(std::make_unique<views::BoxLayoutView>());
    sidebar_box_->SetOrientation(views::BoxLayout::Orientation::kVertical);
    sidebar_box_->SetBetweenChildSpacing(4);

    auto* content_scroll = split->AddChildView(
        std::make_unique<views::ScrollView>(
            views::ScrollView::ScrollWithLayers::kEnabled));
    content_scroll->SetHorizontalScrollBarMode(
        views::ScrollView::ScrollBarMode::kDisabled);
    content_scroll->SetBackgroundColor(std::nullopt);
    content_scroll->ClipHeightTo(0, 10000);
    split->SetFlexForView(content_scroll, 1);

    auto* center_wrapper = content_scroll->SetContents(
        std::make_unique<views::BoxLayoutView>());
    center_wrapper->SetOrientation(views::BoxLayout::Orientation::kVertical);
    center_wrapper->SetCrossAxisAlignment(
        views::BoxLayout::CrossAxisAlignment::kStretch);
    center_wrapper->SetBorder(
        views::CreateEmptyBorder(gfx::Insets::TLBR(4, 8, 24, 16)));

    content_box_ = center_wrapper->AddChildView(
        std::make_unique<views::BoxLayoutView>());
    content_box_->SetOrientation(views::BoxLayout::Orientation::kVertical);
    content_box_->SetBetweenChildSpacing(14);

    ash::TypographyProvider::AddObserver(this);
    g_settings_view = this;
    RebuildSidebar();
    RebuildContent();
    RefreshSystemSnapshot(false);
  }

  ~AmeliaSettingsWindowView() override {
    ash::TypographyProvider::RemoveObserver(this);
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

  void OnTypographyChanged() override {
    RebuildSidebar();
    if (active_section_ != "personalization") {
      RebuildContent();
    }
  }

  gfx::Size CalculatePreferredSize(
      const views::SizeBounds& available_size) const override {
    return gfx::Size(1060, 720);
  }

  gfx::Size GetMinimumSize() const override { return gfx::Size(760, 500); }

  void RefreshSnapshot(bool rescan_wifi) override {
    RefreshSystemSnapshot(rescan_wifi);
  }

  void SelectSection(const std::string& section_id) override {
    if (section_id.empty()) {
      return;
    }
    for (const SectionMeta& meta : GetSections()) {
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

  void OpenStore(const std::string& app_id) override {
    ShowAmeliaStoreWindow(app_id);
  }

  base::WeakPtr<SettingsHostDelegate> GetWeakDelegate() override {
    return host_weak_factory_.GetWeakPtr();
  }

  void ContentsChanged(views::Textfield* sender,
                       const std::u16string& new_contents) override {
    if (sender == search_field_) {
      search_query_ = base::ToLowerASCII(base::UTF16ToUTF8(new_contents));
      RebuildContent();
    }
  }

 private:
  void RefreshSystemSnapshot(bool rescan_wifi) {
    const uint64_t gen = ++snapshot_generation_;
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce(
            [](bool rescan) {
              AmeliaSettingsClient client;
              return client.CollectSystemSnapshot(rescan);
            },
            rescan_wifi),
        base::BindOnce(&AmeliaSettingsWindowView::OnSnapshotLoaded,
                       weak_factory_.GetWeakPtr(), gen));
  }

  void OnSnapshotLoaded(uint64_t gen, SystemSnapshot snap) {
    if (gen != snapshot_generation_) {
      return;
    }
    snapshot_ = std::move(snap);
    if (search_query_.empty() && active_section_ != "personalization") {
      RebuildContent();
    }
  }

  void NotifyQuickSettingsNetworkChanged() {
    if (auto* cfg = AmeliaCrosNetworkConfig::Get()) {
      cfg->RefreshNow(false);
    }
  }

  void RebuildSidebar() {
    sidebar_box_->RemoveAllChildViews();
    for (const SectionMeta& meta : GetSections()) {
      const bool selected = (active_section_ == meta.id);
      sidebar_box_->AddChildView(std::make_unique<SidebarNavButton>(
          *meta.icon, meta.title, selected,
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
      BuildDeviceSettingsPanel(content_box_, snapshot_, this);
    } else if (active_section_ == "personalization") {
      content_box_->AddChildView(MakeSectionTitle(u"Personalization"));
      content_box_->AddChildView(CreateAmeliaPersonalizationPanel(callbacks_));
    } else if (active_section_ == "apps") {
      BuildAppsSettingsPanel(content_box_, snapshot_, this);
    } else if (active_section_ == "accessibility") {
      BuildAccessibilitySection();
    } else if (active_section_ == "privacy") {
      BuildPrivacySettingsPanel(content_box_, snapshot_, this);
    } else if (active_section_ == "system") {
      BuildSystemSettingsPanel(content_box_, snapshot_, this);
    } else {
      BuildAboutSettingsPanel(content_box_, snapshot_, this);
    }
    content_box_->InvalidateLayout();
  }

  void BuildSearchResults() {
    content_box_->AddChildView(MakeSectionTitle(u"Search Results"));
    auto* card = AddSettingsCard(content_box_, u"Matching Sections");
    bool any = false;
    for (const SectionMeta& meta : GetSections()) {
      std::string hay = base::ToLowerASCII(base::UTF16ToUTF8(meta.title) + " " +
                                           base::UTF16ToUTF8(meta.subtitle) +
                                           " " + meta.keywords);
      if (hay.find(search_query_) != std::string::npos) {
        if (any) {
          card->AddChildView(MakeDivider());
        }
        any = true;
        auto* row = card->AddChildView(std::make_unique<views::BoxLayoutView>());
        row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
        row->SetBetweenChildSpacing(12);
        row->SetCrossAxisAlignment(
            views::BoxLayout::CrossAxisAlignment::kCenter);
        auto* icon = row->AddChildView(std::make_unique<views::ImageView>());
        icon->SetImage(ui::ImageModel::FromVectorIcon(
            *meta.icon, cros_tokens::kCrosSysPrimary, 20));
        auto* txt = row->AddChildView(std::make_unique<views::BoxLayoutView>());
        txt->SetOrientation(views::BoxLayout::Orientation::kVertical);
        txt->AddChildView(MakeSingleLineText(meta.title, false));
        txt->AddChildView(MakeSingleLineText(meta.subtitle, true));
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

    auto* wifi_card = AddSettingsCard(content_box_, u"Wi-Fi");
    if (!snapshot_.has_wifi_device) {
      wifi_card->AddChildView(
          MakeBodyText(u"No Wi-Fi adapter detected on this system.", true));
    } else {
      std::u16string wifi_sub =
          snapshot_.wifi_enabled
              ? (snapshot_.active_wifi.ssid.empty()
                     ? u"On — Not connected"
                     : base::UTF8ToUTF16("Connected to " +
                                         snapshot_.active_wifi.ssid))
              : u"Wi-Fi is turned off";
      AddToggleRow(
          wifi_card, u"Wi-Fi", wifi_sub, snapshot_.wifi_enabled,
          base::BindRepeating(
              [](base::WeakPtr<AmeliaSettingsWindowView> self, bool on) {
                base::ThreadPool::PostTaskAndReply(
                    FROM_HERE, {base::MayBlock()},
                    base::BindOnce(
                        [](bool val) {
                          AmeliaSettingsClient c;
                          c.SetWifiEnabled(val);
                        },
                        on),
                    base::BindOnce(
                        [](base::WeakPtr<AmeliaSettingsWindowView> s) {
                          if (s) {
                            s->NotifyQuickSettingsNetworkChanged();
                            s->RefreshSystemSnapshot(false);
                          }
                        },
                        self));
              },
              weak_factory_.GetWeakPtr()));

      if (snapshot_.wifi_enabled) {
        auto* scan_row = AddActionRow(wifi_card);
        scan_row->AddChildView(std::make_unique<ash::PillButton>(
            base::BindRepeating(&AmeliaSettingsWindowView::RefreshSystemSnapshot,
                                base::Unretained(this), true),
            u"Scan for networks",
            ash::PillButton::Type::kSecondaryWithIconLeading,
            &ash::kOverviewRefreshIcon));
      }
    }

    if (!snapshot_.active_wifi.ssid.empty()) {
      auto* active_card = AddSettingsCard(content_box_, u"Connected Network");
      AddInfoRow(active_card, u"Network name (SSID)",
                 base::UTF8ToUTF16(snapshot_.active_wifi.ssid), false);
      AddInfoRow(
          active_card, u"Signal strength",
          base::UTF8ToUTF16(std::to_string(snapshot_.active_wifi.signal) + "%"),
          true);
      AddInfoRow(active_card, u"Security",
                 base::UTF8ToUTF16(snapshot_.active_wifi.security), true);
      if (!snapshot_.active_wifi.ipv4.empty()) {
        AddInfoRow(active_card, u"IPv4 address",
                   base::UTF8ToUTF16(snapshot_.active_wifi.ipv4), true);
      }
      if (!snapshot_.active_wifi.gateway.empty()) {
        AddInfoRow(active_card, u"Gateway",
                   base::UTF8ToUTF16(snapshot_.active_wifi.gateway), true);
      }
      if (!snapshot_.active_wifi.dns.empty()) {
        AddInfoRow(active_card, u"DNS server",
                   base::UTF8ToUTF16(snapshot_.active_wifi.dns), true);
      }
      auto* btns = AddActionRow(active_card);
      btns->AddChildView(std::make_unique<ash::PillButton>(
          base::BindRepeating(&AmeliaSettingsWindowView::OnDisconnectWifi,
                              base::Unretained(this),
                              snapshot_.active_wifi.device,
                              snapshot_.active_wifi.ssid),
          u"Disconnect", ash::PillButton::Type::kSecondaryWithoutIcon));
      btns->AddChildView(std::make_unique<ash::PillButton>(
          base::BindRepeating(&AmeliaSettingsWindowView::OnForgetWifi,
                              base::Unretained(this),
                              snapshot_.active_wifi.ssid),
          u"Forget", ash::PillButton::Type::kAlertWithoutIcon));
    }

    if (snapshot_.has_wifi_device && snapshot_.wifi_enabled) {
      auto* list_card = AddSettingsCard(content_box_, u"Available Networks");
      if (snapshot_.wifi_networks.empty()) {
        list_card->AddChildView(MakeBodyText(
            u"No Wi-Fi networks in range. Click Scan to search again.", true));
      } else {
        bool first = true;
        for (const WifiNetworkInfo& net : snapshot_.wifi_networks) {
          if (!first) {
            list_card->AddChildView(MakeDivider());
          }
          first = false;
          auto* row =
              list_card->AddChildView(std::make_unique<views::BoxLayoutView>());
          row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
          row->SetBetweenChildSpacing(12);
          row->SetCrossAxisAlignment(
              views::BoxLayout::CrossAxisAlignment::kCenter);

          auto* icon = row->AddChildView(std::make_unique<views::ImageView>());
          icon->SetImage(ui::ImageModel::FromVectorIcon(
              ash::kUnifiedMenuWifi100PercentIcon,
              net.active ? cros_tokens::kCrosSysPrimary
                         : cros_tokens::kCrosSysOnSurfaceVariant,
              20));

          auto* meta =
              row->AddChildView(std::make_unique<views::BoxLayoutView>());
          meta->SetOrientation(views::BoxLayout::Orientation::kVertical);
          meta->AddChildView(
              MakeSingleLineText(base::UTF8ToUTF16(net.ssid), false));
          std::string sub = std::to_string(net.signal) + "% · " + net.security;
          if (net.active) {
            sub = "Connected · " + sub;
          } else if (net.saved) {
            sub = "Saved · " + sub;
          }
          meta->AddChildView(MakeSingleLineText(base::UTF8ToUTF16(sub), true));
          row->SetFlexForView(meta, 1);

          if (net.active) {
            row->AddChildView(std::make_unique<ash::PillButton>(
                base::BindRepeating(&AmeliaSettingsWindowView::OnDisconnectWifi,
                                    base::Unretained(this), net.device,
                                    net.ssid),
                u"Disconnect", ash::PillButton::Type::kSecondaryWithoutIcon));
          } else {
            row->AddChildView(std::make_unique<ash::PillButton>(
                base::BindRepeating(&AmeliaSettingsWindowView::OnConnectWifi,
                                    base::Unretained(this), net),
                u"Connect", ash::PillButton::Type::kPrimaryWithoutIcon));
          }
        }
      }
    }

    if (!snapshot_.ethernet_devices.empty()) {
      auto* eth_card = AddSettingsCard(content_box_, u"Ethernet");
      bool first = true;
      for (const EthernetDeviceInfo& eth : snapshot_.ethernet_devices) {
        if (!first) {
          eth_card->AddChildView(MakeDivider());
        }
        first = false;
        std::string val = eth.state;
        if (!eth.ipv4.empty()) {
          val += " · " + eth.ipv4;
        }
        AddInfoRow(eth_card, base::UTF8ToUTF16("Wired (" + eth.device + ")"),
                   base::UTF8ToUTF16(val), false);
      }
    }

    if (!snapshot_.saved_wifi_ssids.empty()) {
      auto* saved_card = AddSettingsCard(content_box_, u"Saved Networks");
      bool first = true;
      for (const std::string& ssid : snapshot_.saved_wifi_ssids) {
        if (!first) {
          saved_card->AddChildView(MakeDivider());
        }
        first = false;
        auto* row =
            saved_card->AddChildView(std::make_unique<views::BoxLayoutView>());
        row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
        row->SetBetweenChildSpacing(12);
        row->SetCrossAxisAlignment(
            views::BoxLayout::CrossAxisAlignment::kCenter);
        auto* lbl = row->AddChildView(
            MakeSingleLineText(base::UTF8ToUTF16(ssid), false));
        row->SetFlexForView(lbl, 1);
        row->AddChildView(std::make_unique<ash::PillButton>(
            base::BindRepeating(&AmeliaSettingsWindowView::OnForgetWifi,
                                base::Unretained(this), ssid),
            u"Forget", ash::PillButton::Type::kSecondaryWithoutIcon));
      }
    }
  }

  void BuildBluetoothSection() {
    content_box_->AddChildView(MakeSectionTitle(u"Bluetooth"));
    auto* bt_card = AddSettingsCard(content_box_, u"Bluetooth Adapter");
    if (!snapshot_.has_bluetooth_adapter) {
      bt_card->AddChildView(MakeBodyText(
          u"No Bluetooth adapter detected on this device.", true));
      return;
    }

    AddToggleRow(
        bt_card, u"Bluetooth",
        snapshot_.bluetooth_enabled ? u"On — Discoverable to nearby devices"
                                    : u"Off",
        snapshot_.bluetooth_enabled,
        base::BindRepeating(
            [](base::WeakPtr<AmeliaSettingsWindowView> self, bool on) {
              base::ThreadPool::PostTaskAndReply(
                  FROM_HERE, {base::MayBlock()},
                  base::BindOnce(
                      [](bool val) {
                        AmeliaSettingsClient c;
                        c.SetBluetoothEnabled(val);
                      },
                      on),
                  base::BindOnce(
                      [](base::WeakPtr<AmeliaSettingsWindowView> s) {
                        if (s) {
                          s->RefreshSystemSnapshot(false);
                        }
                      },
                      self));
            },
            weak_factory_.GetWeakPtr()));

    if (snapshot_.bluetooth_enabled) {
      auto* scan_row = AddActionRow(bt_card);
      scan_row->AddChildView(std::make_unique<ash::PillButton>(
          base::BindRepeating(&AmeliaSettingsWindowView::OnScanBluetooth,
                              base::Unretained(this)),
          u"Scan for devices", ash::PillButton::Type::kSecondaryWithIconLeading,
          &ash::kOverviewRefreshIcon));
    }

    auto* dev_card = AddSettingsCard(content_box_, u"Devices");
    if (snapshot_.bluetooth_devices.empty()) {
      dev_card->AddChildView(MakeBodyText(
          u"No paired or discovered Bluetooth devices yet.", true));
    } else {
      bool first = true;
      for (const BluetoothDeviceInfo& dev : snapshot_.bluetooth_devices) {
        if (!first) {
          dev_card->AddChildView(MakeDivider());
        }
        first = false;
        auto* row =
            dev_card->AddChildView(std::make_unique<views::BoxLayoutView>());
        row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
        row->SetBetweenChildSpacing(10);
        row->SetCrossAxisAlignment(
            views::BoxLayout::CrossAxisAlignment::kCenter);

        auto* meta =
            row->AddChildView(std::make_unique<views::BoxLayoutView>());
        meta->SetOrientation(views::BoxLayout::Orientation::kVertical);
        meta->AddChildView(
            MakeSingleLineText(base::UTF8ToUTF16(dev.name), false));
        std::string status = dev.connected
                                 ? "Connected"
                                 : (dev.paired ? "Paired" : "Available");
        meta->AddChildView(
            MakeSingleLineText(base::UTF8ToUTF16(status + " · " + dev.mac),
                               true));
        row->SetFlexForView(meta, 1);

        if (dev.connected) {
          row->AddChildView(std::make_unique<ash::PillButton>(
              base::BindRepeating(&AmeliaSettingsWindowView::OnBtAction,
                                  base::Unretained(this), dev.mac, 1),
              u"Disconnect", ash::PillButton::Type::kSecondaryWithoutIcon));
        } else if (dev.paired) {
          row->AddChildView(std::make_unique<ash::PillButton>(
              base::BindRepeating(&AmeliaSettingsWindowView::OnBtAction,
                                  base::Unretained(this), dev.mac, 0),
              u"Connect", ash::PillButton::Type::kPrimaryWithoutIcon));
        } else {
          row->AddChildView(std::make_unique<ash::PillButton>(
              base::BindRepeating(&AmeliaSettingsWindowView::OnBtAction,
                                  base::Unretained(this), dev.mac, 2),
              u"Pair", ash::PillButton::Type::kPrimaryWithoutIcon));
        }
        if (dev.paired) {
          row->AddChildView(std::make_unique<ash::PillButton>(
              base::BindRepeating(&AmeliaSettingsWindowView::OnBtAction,
                                  base::Unretained(this), dev.mac, 3),
              u"Forget", ash::PillButton::Type::kAlertWithoutIcon));
        }
      }
    }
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
          SetAmeliaBoolSetting("ash.accessibility.large_cursor", on);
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
          SetAmeliaBoolSetting("ash.accessibility.high_contrast", on);
        }),
        true);
  }

  void OnConnectWifi(const WifiNetworkInfo& net) {
    const bool needs_password = (!net.saved && net.security != "Open");
    if (needs_password) {
      ShowAmeliaWifiPasswordDialog(
          net.ssid,
          base::BindOnce(
              [](base::WeakPtr<AmeliaSettingsWindowView> self, bool connected) {
                if (self && connected) {
                  self->NotifyQuickSettingsNetworkChanged();
                  self->RefreshSystemSnapshot(false);
                }
              },
              weak_factory_.GetWeakPtr()));
      return;
    }
    const bool is_open = (net.security == "Open");
    base::ThreadPool::PostTaskAndReplyWithResult(
        FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE},
        base::BindOnce(
            [](std::string ssid, bool saved) {
              AmeliaSettingsClient c;
              return c.ConnectSavedOrOpenWifi(ssid, saved);
            },
            net.ssid, net.saved),
        base::BindOnce(
            [](base::WeakPtr<AmeliaSettingsWindowView> self, std::string ssid,
               bool open_network, bool ok) {
              if (!self) {
                return;
              }
              if (ok) {
                self->NotifyQuickSettingsNetworkChanged();
                self->RefreshSystemSnapshot(false);
              } else if (!open_network) {
                ShowAmeliaWifiPasswordDialog(
                    ssid,
                    base::BindOnce(
                        [](base::WeakPtr<AmeliaSettingsWindowView> s,
                           bool connected) {
                          if (s && connected) {
                            s->NotifyQuickSettingsNetworkChanged();
                            s->RefreshSystemSnapshot(false);
                          }
                        },
                        self));
              } else {
                self->RefreshSystemSnapshot(false);
              }
            },
            weak_factory_.GetWeakPtr(), net.ssid, is_open));
  }

  void OnDisconnectWifi(const std::string& device, const std::string& ssid) {
    base::ThreadPool::PostTaskAndReply(
        FROM_HERE, {base::MayBlock()},
        base::BindOnce(
            [](std::string dev, std::string s) {
              AmeliaSettingsClient c;
              c.DisconnectWifi(dev, s);
            },
            device, ssid),
        base::BindOnce(
            [](base::WeakPtr<AmeliaSettingsWindowView> self) {
              if (self) {
                self->NotifyQuickSettingsNetworkChanged();
                self->RefreshSystemSnapshot(false);
              }
            },
            weak_factory_.GetWeakPtr()));
  }

  void OnForgetWifi(const std::string& ssid) {
    base::ThreadPool::PostTaskAndReply(
        FROM_HERE, {base::MayBlock()},
        base::BindOnce(
            [](std::string s) {
              AmeliaSettingsClient c;
              c.ForgetWifi(s);
            },
            ssid),
        base::BindOnce(
            [](base::WeakPtr<AmeliaSettingsWindowView> self) {
              if (self) {
                self->NotifyQuickSettingsNetworkChanged();
                self->RefreshSystemSnapshot(false);
              }
            },
            weak_factory_.GetWeakPtr()));
  }

  void OnScanBluetooth() {
    base::ThreadPool::PostTaskAndReply(
        FROM_HERE, {base::MayBlock()},
        base::BindOnce([]() {
          AmeliaSettingsClient c;
          c.ScanBluetooth();
        }),
        base::BindOnce(&AmeliaSettingsWindowView::RefreshSystemSnapshot,
                       weak_factory_.GetWeakPtr(), false));
  }

  void OnBtAction(const std::string& mac, int action) {
    base::ThreadPool::PostTaskAndReply(
        FROM_HERE, {base::MayBlock()},
        base::BindOnce(
            [](std::string addr, int act) {
              AmeliaSettingsClient c;
              if (act == 0) {
                c.ConnectBluetooth(addr);
              } else if (act == 1) {
                c.DisconnectBluetooth(addr);
              } else if (act == 2) {
                c.PairAndConnectBluetooth(addr);
              } else if (act == 3) {
                c.RemoveBluetooth(addr);
              }
            },
            mac, action),
        base::BindOnce(&AmeliaSettingsWindowView::RefreshSystemSnapshot,
                       weak_factory_.GetWeakPtr(), false));
  }

  PersonalizationCallbacks callbacks_;
  uint64_t snapshot_generation_ = 0;
  std::string active_section_;
  std::string search_query_;
  SystemSnapshot snapshot_;
  raw_ptr<ash::SystemTextfield> search_field_ = nullptr;
  raw_ptr<views::BoxLayoutView> sidebar_box_ = nullptr;
  raw_ptr<views::BoxLayoutView> content_box_ = nullptr;
  base::WeakPtrFactory<AmeliaSettingsWindowView> weak_factory_{this};
  base::WeakPtrFactory<SettingsHostDelegate> host_weak_factory_{this};
};

BEGIN_METADATA(AmeliaSettingsWindowView)
END_METADATA

}

void ShowAmeliaSettingsWindow(const PersonalizationCallbacks& callbacks,
                              const std::string& section_id) {
  if (!ash::Shell::HasInstance()) {
    return;
  }
  const std::string target = NormalizeSectionId(section_id);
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
      gfx::Rect(100, 50, 1060, 720));
  if (aura::Window* win = g_settings_widget->GetNativeWindow()) {
    win->SetProperty(ash::kAppIDKey, std::string("amelia-settings.desktop"));
  }
  g_settings_widget->Show();
}

}
