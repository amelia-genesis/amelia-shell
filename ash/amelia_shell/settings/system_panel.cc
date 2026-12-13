#include "ash/amelia_shell/settings/system_panel.h"

#include <algorithm>
#include <array>
#include <string>
#include <utility>
#include <vector>

#include "ash/amelia_shell/amelia_settings_parsers.h"
#include "ash/constants/ash_pref_names.h"
#include "ash/public/cpp/shelf_prefs.h"
#include "ash/public/cpp/shelf_types.h"
#include "ash/session/session_controller_impl.h"
#include "ash/shell.h"
#include "ash/style/combobox.h"
#include "ash/style/pill_button.h"
#include "ash/style/system_textfield.h"
#include "ash/style/typography.h"
#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "components/prefs/pref_service.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/models/simple_combobox_model.h"
#include "ui/chromeos/styles/cros_tokens_color_mappings.h"
#include "ui/display/screen.h"
#include "ui/gfx/geometry/insets.h"
#include "ui/gfx/geometry/size.h"
#include "ui/views/background.h"
#include "ui/views/controls/label.h"
#include "ui/views/controls/progress_bar.h"
#include "ui/views/controls/textfield/textfield_controller.h"
#include "ui/views/layout/box_layout.h"
#include "ui/views/layout/box_layout_view.h"

namespace ash::amelia {

namespace {

PrefService* GetActivePrefs() {
  if (!ash::Shell::HasInstance() || !ash::Shell::Get()->session_controller()) {
    return nullptr;
  }
  return ash::Shell::Get()
      ->session_controller()
      ->GetLastActiveUserPrefService();
}

int64_t GetPrimaryDisplayId() {
  if (auto* screen = display::Screen::Get()) {
    return screen->GetPrimaryDisplay().id();
  }
  return 1;
}

class TimezoneSelectorRow final : public views::BoxLayoutView,
                                  public views::TextfieldController {
  METADATA_HEADER(TimezoneSelectorRow, views::BoxLayoutView)

 public:
  TimezoneSelectorRow(std::string active_tz,
                      std::vector<std::string> all_tzs,
                      base::WeakPtr<SettingsHostDelegate> host)
      : active_tz_(std::move(active_tz)),
        all_tzs_(std::move(all_tzs)),
        host_(std::move(host)) {
    SetOrientation(views::BoxLayout::Orientation::kVertical);
    SetBetweenChildSpacing(8);

    auto* top_row = AddChildView(std::make_unique<views::BoxLayoutView>());
    top_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    top_row->SetBetweenChildSpacing(12);
    top_row->SetCrossAxisAlignment(
        views::BoxLayout::CrossAxisAlignment::kCenter);

    auto* txt = top_row->AddChildView(std::make_unique<views::BoxLayoutView>());
    txt->SetOrientation(views::BoxLayout::Orientation::kVertical);
    txt->SetBetweenChildSpacing(2);
    txt->AddChildView(MakeBodyText(u"Time zone", false));
    txt->AddChildView(MakeSingleLineText(base::UTF8ToUTF16(active_tz_), true));
    top_row->SetFlexForView(txt, 1);

    auto model = std::make_unique<ui::SimpleComboboxModel>(
        std::vector<ui::SimpleComboboxModel::Item>());
    model_ = model.get();
    combo_ = top_row->AddChildView(
        std::make_unique<ash::Combobox>(std::move(model)));
    combo_->SetSelectionChangedCallback(base::BindRepeating(
        &TimezoneSelectorRow::OnComboboxSelected, base::Unretained(this)));

    auto* filter_row = AddChildView(std::make_unique<views::BoxLayoutView>());
    filter_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
    filter_row->SetBetweenChildSpacing(8);
    filter_field_ = filter_row->AddChildView(
        std::make_unique<ash::SystemTextfield>(
            ash::SystemTextfield::Type::kMedium));
    filter_field_->SetBackgroundMode(
        ash::SystemTextfield::BackgroundMode::kAlways);
    filter_field_->SetPlaceholderText(
        u"Filter timezones (e.g. Asia/Ho_Chi_Minh, Europe/Berlin, UTC)…");
    filter_field_->set_controller(this);
    filter_row->SetFlexForView(filter_field_, 1);

    RebuildVisibleItems("");
  }

  void ContentsChanged(views::Textfield* sender,
                       const std::u16string& new_contents) override {
    if (sender == filter_field_) {
      RebuildVisibleItems(base::ToLowerASCII(base::UTF16ToUTF8(new_contents)));
    }
  }

 private:
  void RebuildVisibleItems(const std::string& filter) {
    visible_tzs_.clear();
    if (!active_tz_.empty() &&
        (filter.empty() ||
         base::ToLowerASCII(active_tz_).find(filter) != std::string::npos)) {
      visible_tzs_.push_back(active_tz_);
    }

    if (filter.empty()) {
      constexpr std::array<const char*, 24> kCommonTzs = {
          "UTC",
          "Asia/Ho_Chi_Minh",
          "Asia/Bangkok",
          "Asia/Singapore",
          "Asia/Tokyo",
          "Asia/Seoul",
          "Asia/Shanghai",
          "Asia/Hong_Kong",
          "Asia/Kolkata",
          "Asia/Dubai",
          "Europe/London",
          "Europe/Paris",
          "Europe/Berlin",
          "Europe/Amsterdam",
          "Europe/Warsaw",
          "America/New_York",
          "America/Chicago",
          "America/Denver",
          "America/Los_Angeles",
          "America/Toronto",
          "America/Sao_Paulo",
          "Australia/Sydney",
          "Pacific/Auckland",
          "Africa/Johannesburg",
      };
      for (const char* tz : kCommonTzs) {
        if (std::find(visible_tzs_.begin(), visible_tzs_.end(), tz) ==
            visible_tzs_.end()) {
          visible_tzs_.emplace_back(tz);
        }
      }
    }

    for (const std::string& tz : all_tzs_) {
      if (visible_tzs_.size() >= 36) {
        break;
      }
      if (!filter.empty() &&
          base::ToLowerASCII(tz).find(filter) == std::string::npos) {
        continue;
      }
      if (std::find(visible_tzs_.begin(), visible_tzs_.end(), tz) ==
          visible_tzs_.end()) {
        visible_tzs_.push_back(tz);
      }
    }

    if (visible_tzs_.empty()) {
      visible_tzs_.push_back(active_tz_.empty() ? "UTC" : active_tz_);
    }

    std::vector<ui::SimpleComboboxModel::Item> items;
    items.reserve(visible_tzs_.size());
    size_t selected = 0;
    for (size_t i = 0; i < visible_tzs_.size(); ++i) {
      items.emplace_back(base::UTF8ToUTF16(visible_tzs_[i]));
      if (visible_tzs_[i] == active_tz_) {
        selected = i;
      }
    }
    model_->UpdateItemList(std::move(items));
    combo_->SetSelectedIndex(selected);
  }

  void OnComboboxSelected() {
    auto idx = combo_->GetSelectedIndex();
    if (!idx || *idx >= visible_tzs_.size()) {
      return;
    }
    const std::string tz = visible_tzs_[*idx];
    if (tz == active_tz_) {
      return;
    }
    base::ThreadPool::PostTaskAndReply(
        FROM_HERE, {base::MayBlock()},
        base::BindOnce(
            [](std::string next_tz) {
              AmeliaSettingsClient c;
              c.SetTimezone(next_tz);
            },
            tz),
        base::BindOnce(
            [](base::WeakPtr<SettingsHostDelegate> d) {
              if (d) {
                d->RefreshSnapshot(false);
              }
            },
            host_));
  }

  std::string active_tz_;
  std::vector<std::string> all_tzs_;
  std::vector<std::string> visible_tzs_;
  base::WeakPtr<SettingsHostDelegate> host_;
  raw_ptr<ui::SimpleComboboxModel> model_ = nullptr;
  raw_ptr<ash::Combobox> combo_ = nullptr;
  raw_ptr<ash::SystemTextfield> filter_field_ = nullptr;
};

BEGIN_METADATA(TimezoneSelectorRow)
END_METADATA

}

void BuildSystemSettingsPanel(views::View* content_box,
                              const SystemSnapshot& snapshot,
                              SettingsHostDelegate* host) {
  content_box->AddChildView(MakeSectionTitle(u"System Preferences"));
  base::WeakPtr<SettingsHostDelegate> weak_host = host->GetWeakDelegate();

  auto* dt_card = AddSettingsCard(content_box, u"Date & Time");
  AddToggleRow(
      dt_card, u"Automatic date & time",
      u"Synchronize system clock automatically using network time (NTP)",
      snapshot.ntp_enabled,
      base::BindRepeating(
          [](base::WeakPtr<SettingsHostDelegate> del, bool on) {
            base::ThreadPool::PostTaskAndReply(
                FROM_HERE, {base::MayBlock()},
                base::BindOnce(
                    [](bool val) {
                      AmeliaSettingsClient c;
                      c.SetNtpEnabled(val);
                    },
                    on),
                base::BindOnce(
                    [](base::WeakPtr<SettingsHostDelegate> d) {
                      if (d) {
                        d->RefreshSnapshot(false);
                      }
                    },
                    del));
          },
          weak_host),
      false);

  dt_card->AddChildView(MakeDivider());
  dt_card->AddChildView(std::make_unique<TimezoneSelectorRow>(
      snapshot.timezone, snapshot.available_timezones, weak_host));

  PrefService* prefs = GetActivePrefs();
  const bool use_24h =
      prefs ? prefs->GetBoolean(ash::prefs::kUse24HourClock) : false;
  AddToggleRow(
      dt_card, u"24-hour clock format",
      u"Display time using 24-hour format instead of AM/PM", use_24h,
      base::BindRepeating([](bool on) {
        if (PrefService* p = GetActivePrefs()) {
          p->SetBoolean(ash::prefs::kUse24HourClock, on);
        }
      }),
      true);

  auto* reg_card = AddSettingsCard(content_box, u"Region & Language");
  std::vector<std::string> locale_opts;
  if (!snapshot.locale.empty()) {
    locale_opts.push_back(snapshot.locale);
  }
  for (const std::string& l : snapshot.available_locales) {
    if (locale_opts.size() >= 36) {
      break;
    }
    if (std::find(locale_opts.begin(), locale_opts.end(), l) ==
        locale_opts.end()) {
      locale_opts.push_back(l);
    }
  }
  if (locale_opts.empty()) {
    locale_opts.push_back("en_US.UTF-8");
  }
  std::vector<std::u16string> locale_labels;
  size_t locale_idx = 0;
  for (size_t i = 0; i < locale_opts.size(); ++i) {
    locale_labels.push_back(base::UTF8ToUTF16(locale_opts[i]));
    if (locale_opts[i] == snapshot.locale) {
      locale_idx = i;
    }
  }
  AddComboboxRow(
      reg_card, u"System language & locale",
      u"Applies to new sessions and formatted dates/numbers (re-login recommended)",
      std::move(locale_labels), locale_idx,
      base::BindRepeating(
          [](std::vector<std::string> opts,
             base::WeakPtr<SettingsHostDelegate> del, size_t idx) {
            if (idx >= opts.size()) {
              return;
            }
            base::ThreadPool::PostTaskAndReply(
                FROM_HERE, {base::MayBlock()},
                base::BindOnce(
                    [](std::string loc) {
                      AmeliaSettingsClient c;
                      c.SetLocale(loc);
                    },
                    opts[idx]),
                base::BindOnce(
                    [](base::WeakPtr<SettingsHostDelegate> d) {
                      if (d) {
                        d->RefreshSnapshot(false);
                      }
                    },
                    del));
          },
          locale_opts, weak_host),
      false);

  std::vector<std::string> keymap_opts;
  if (!snapshot.keyboard_layout.empty()) {
    keymap_opts.push_back(snapshot.keyboard_layout);
  }
  constexpr std::array<const char*, 16> kCommonKeymaps = {
      "us", "vn", "gb", "de", "fr", "es", "it", "pt",
      "ru", "jp", "kr", "cn", "pl", "nl", "se", "br"};
  for (const char* k : kCommonKeymaps) {
    if (std::find(keymap_opts.begin(), keymap_opts.end(), k) ==
        keymap_opts.end()) {
      keymap_opts.emplace_back(k);
    }
  }
  for (const std::string& k : snapshot.available_keymaps) {
    if (keymap_opts.size() >= 36) {
      break;
    }
    if (std::find(keymap_opts.begin(), keymap_opts.end(), k) ==
        keymap_opts.end()) {
      keymap_opts.push_back(k);
    }
  }
  std::vector<std::u16string> keymap_labels;
  size_t keymap_idx = 0;
  for (size_t i = 0; i < keymap_opts.size(); ++i) {
    keymap_labels.push_back(base::UTF8ToUTF16(keymap_opts[i]));
    if (keymap_opts[i] == snapshot.keyboard_layout) {
      keymap_idx = i;
    }
  }
  AddComboboxRow(
      reg_card, u"Keyboard layout",
      u"System X11/Wayland base keymap (re-login recommended after change)",
      std::move(keymap_labels), keymap_idx,
      base::BindRepeating(
          [](std::vector<std::string> opts,
             base::WeakPtr<SettingsHostDelegate> del, size_t idx) {
            if (idx >= opts.size()) {
              return;
            }
            base::ThreadPool::PostTaskAndReply(
                FROM_HERE, {base::MayBlock()},
                base::BindOnce(
                    [](std::string km) {
                      AmeliaSettingsClient c;
                      c.SetKeyboardLayout(km);
                    },
                    opts[idx]),
                base::BindOnce(
                    [](base::WeakPtr<SettingsHostDelegate> d) {
                      if (d) {
                        d->RefreshSnapshot(false);
                      }
                    },
                    del));
          },
          keymap_opts, weak_host),
      true);

  auto* users_card = AddSettingsCard(content_box, u"Users");
  auto* user_row =
      users_card->AddChildView(std::make_unique<views::BoxLayoutView>());
  user_row->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
  user_row->SetBetweenChildSpacing(14);
  user_row->SetCrossAxisAlignment(
      views::BoxLayout::CrossAxisAlignment::kCenter);
  auto* avatar =
      user_row->AddChildView(std::make_unique<views::BoxLayoutView>());
  avatar->SetPreferredSize(gfx::Size(44, 44));
  avatar->SetMainAxisAlignment(views::BoxLayout::MainAxisAlignment::kCenter);
  avatar->SetCrossAxisAlignment(views::BoxLayout::CrossAxisAlignment::kCenter);
  avatar->SetBackground(views::CreateRoundedRectBackground(
      cros_tokens::kCrosSysPrimaryContainer, 22));
  std::string initial =
      snapshot.user_full_name.empty()
          ? "U"
          : base::ToUpperASCII(snapshot.user_full_name.substr(0, 1));
  auto* avatar_lbl = avatar->AddChildView(
      std::make_unique<views::Label>(base::UTF8ToUTF16(initial)));
  ash::TypographyProvider::Get()->StyleLabel(
      ash::TypographyToken::kCrosTitle1, *avatar_lbl);
  avatar_lbl->SetEnabledColor(cros_tokens::kCrosSysOnPrimaryContainer);

  auto* user_txt =
      user_row->AddChildView(std::make_unique<views::BoxLayoutView>());
  user_txt->SetOrientation(views::BoxLayout::Orientation::kVertical);
  user_txt->SetBetweenChildSpacing(2);
  user_txt->AddChildView(MakeSingleLineText(
      base::UTF8ToUTF16(snapshot.user_full_name.empty()
                            ? snapshot.user_username
                            : snapshot.user_full_name),
      false));
  user_txt->AddChildView(MakeSingleLineText(
      base::UTF8ToUTF16("@" + snapshot.user_username + " • " +
                        snapshot.user_account_type),
      true));
  user_row->SetFlexForView(user_txt, 1);

  AddInfoRow(users_card, u"UID",
             base::UTF8ToUTF16(std::to_string(snapshot.user_uid)), true);
  AddInfoRow(users_card, u"Login shell",
             base::UTF8ToUTF16(snapshot.user_shell), true);
  AddInfoRow(users_card, u"Home directory",
             base::UTF8ToUTF16(snapshot.user_home), true);

  auto* st_card = AddSettingsCard(content_box, u"Storage");
  if (snapshot.storage_volumes.empty()) {
    AddInfoRow(st_card, u"Root filesystem (/)",
               base::UTF8ToUTF16(snapshot.storage_summary), false);
  } else {
    bool first_vol = true;
    for (const StorageVolumeInfo& vol : snapshot.storage_volumes) {
      if (!first_vol) {
        st_card->AddChildView(MakeDivider());
      }
      first_vol = false;
      auto* vrow =
          st_card->AddChildView(std::make_unique<views::BoxLayoutView>());
      vrow->SetOrientation(views::BoxLayout::Orientation::kHorizontal);
      vrow->SetBetweenChildSpacing(10);
      auto* tgt = vrow->AddChildView(MakeSingleLineText(
          base::UTF8ToUTF16(vol.target + " (" + vol.fstype + ")"), false));
      vrow->SetFlexForView(tgt, 0);
      auto* usage = vrow->AddChildView(MakeSingleLineText(
          base::UTF8ToUTF16(FormatBytesHuman(vol.used_bytes) + " used of " +
                            FormatBytesHuman(vol.size_bytes) + " (" +
                            FormatBytesHuman(vol.avail_bytes) + " free)"),
          true));
      usage->SetHorizontalAlignment(gfx::ALIGN_RIGHT);
      vrow->SetFlexForView(usage, 1);

      auto* bar =
          st_card->AddChildView(std::make_unique<views::ProgressBar>());
      double ratio =
          vol.size_bytes > 0
              ? static_cast<double>(vol.used_bytes) /
                    static_cast<double>(vol.size_bytes)
              : 0.0;
      bar->SetValue(std::clamp(ratio, 0.0, 1.0));
    }
  }

  auto* shell_card = AddSettingsCard(content_box, u"Multitasking & Shell");
  const int64_t display_id = GetPrimaryDisplayId();
  ShelfAlignment cur_align =
      prefs ? ash::GetShelfAlignmentPref(prefs, display_id)
            : ShelfAlignment::kBottom;
  size_t align_idx = 0;
  if (cur_align == ShelfAlignment::kLeft) {
    align_idx = 1;
  } else if (cur_align == ShelfAlignment::kRight) {
    align_idx = 2;
  }
  AddComboboxRow(
      shell_card, u"Shelf position",
      u"Choose which edge of the screen holds the app dock",
      {u"Bottom", u"Left", u"Right"}, align_idx,
      base::BindRepeating(
          [](int64_t disp_id, size_t idx) {
            PrefService* p = GetActivePrefs();
            if (!p) {
              return;
            }
            constexpr std::array<ShelfAlignment, 3> kAligns = {
                ShelfAlignment::kBottom, ShelfAlignment::kLeft,
                ShelfAlignment::kRight};
            if (idx < kAligns.size()) {
              ash::SetShelfAlignmentPref(p, disp_id, kAligns[idx]);
            }
          },
          display_id),
      false);

  const bool auto_hide =
      prefs ? (ash::GetShelfAutoHideBehaviorPref(prefs, display_id) ==
               ShelfAutoHideBehavior::kAlways)
            : false;
  AddToggleRow(
      shell_card, u"Auto-hide shelf",
      u"Automatically hide the dock when windows overlap it", auto_hide,
      base::BindRepeating(
          [](int64_t disp_id, bool on) {
            if (PrefService* p = GetActivePrefs()) {
              ash::SetShelfAutoHideBehaviorPref(
                  p, disp_id,
                  on ? ShelfAutoHideBehavior::kAlways
                     : ShelfAutoHideBehavior::kNever);
            }
          },
          display_id),
      true);

  const bool ws_visible = prefs ? ash::GetDeskButtonVisibility(prefs) : true;
  AddToggleRow(
      shell_card, u"Show Workspace button on shelf",
      u"Keep the Workspace switcher anchored beside the App Drawer",
      ws_visible, base::BindRepeating([](bool on) {
        if (PrefService* p = GetActivePrefs()) {
          ash::SetShowDeskButtonInShelfPref(p, on);
        }
      }),
      true);

  const bool reduce_anim =
      prefs
          ? prefs->GetBoolean(ash::prefs::kAccessibilityReducedAnimationsEnabled)
          : false;
  AddToggleRow(
      shell_card, u"Reduce window animations",
      u"Minimize motion transitions when opening or switching windows",
      reduce_anim, base::BindRepeating([](bool on) {
        if (PrefService* p = GetActivePrefs()) {
          p->SetBoolean(ash::prefs::kAccessibilityReducedAnimationsEnabled, on);
        }
      }),
      true);

  auto* startup_card = AddSettingsCard(content_box, u"Startup Applications");
  if (snapshot.startup_apps.empty()) {
    startup_card->AddChildView(MakeBodyText(
        u"No XDG autostart entries found in ~/.config/autostart or /etc/xdg/autostart.",
        true));
  } else {
    bool first_app = true;
    for (const StartupAppInfo& app : snapshot.startup_apps) {
      AddToggleRow(
          startup_card, base::UTF8ToUTF16(app.name),
          base::UTF8ToUTF16(app.comment.empty() ? app.filename : app.comment),
          app.enabled,
          base::BindRepeating(
              [](std::string fname, base::WeakPtr<SettingsHostDelegate> del,
                 bool on) {
                base::ThreadPool::PostTaskAndReply(
                    FROM_HERE, {base::MayBlock()},
                    base::BindOnce(
                        [](std::string f, bool val) {
                          AmeliaSettingsClient c;
                          c.SetStartupAppEnabled(f, val);
                        },
                        std::move(fname), on),
                    base::BindOnce(
                        [](base::WeakPtr<SettingsHostDelegate> d) {
                          if (d) {
                            d->RefreshSnapshot(false);
                          }
                        },
                        del));
              },
              app.filename, weak_host),
          !first_app);
      first_app = false;
    }
  }
}

}
