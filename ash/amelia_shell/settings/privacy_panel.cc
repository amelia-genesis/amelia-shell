#include "ash/amelia_shell/settings/privacy_panel.h"

#include <array>
#include <memory>
#include <utility>
#include <vector>

#include "ash/amelia_shell/amelia_personalization_store.h"
#include "ash/amelia_shell/amelia_settings_parsers.h"
#include "ash/constants/ash_pref_names.h"
#include "ash/session/session_controller_impl.h"
#include "ash/shell.h"
#include "ash/style/pill_button.h"
#include "base/functional/bind.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "components/prefs/pref_service.h"
#include "ui/views/view_tracker.h"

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

}

void BuildPrivacySettingsPanel(views::View* content_box,
                               const SystemSnapshot& snapshot,
                               SettingsHostDelegate* host) {
  content_box->AddChildView(MakeSectionTitle(u"Privacy and Security"));
  base::WeakPtr<SettingsHostDelegate> weak_host = host->GetWeakDelegate();

  auto* lock_card = AddSettingsCard(content_box, u"Screen Lock");

  constexpr std::array<int, 6> kBlankMinutes = {1, 2, 5, 10, 15, 0};
  int saved_blank = GetAmeliaIntSetting("ash.privacy.blank_screen_minutes", 5);
  if (PrefService* prefs = GetActivePrefs()) {
    int off_ms = prefs->GetInteger(ash::prefs::kPowerAcScreenOffDelayMs);
    if (off_ms == 0) {
      saved_blank = 0;
    } else if (off_ms > 0) {
      saved_blank = off_ms / 60000;
    }
  }
  size_t blank_idx = 2;
  for (size_t i = 0; i < kBlankMinutes.size(); ++i) {
    if (kBlankMinutes[i] == saved_blank) {
      blank_idx = i;
      break;
    }
  }
  AddComboboxRow(
      lock_card, u"Blank screen delay",
      u"Time of inactivity before turning off the display",
      {u"1 minute", u"2 minutes", u"5 minutes", u"10 minutes", u"15 minutes",
       u"Never"},
      blank_idx,
      base::BindRepeating([](size_t idx) {
        constexpr std::array<int, 6> kMins = {1, 2, 5, 10, 15, 0};
        if (idx >= kMins.size()) {
          return;
        }
        int mins = kMins[idx];
        SetAmeliaIntSetting("ash.privacy.blank_screen_minutes", mins);
        if (PrefService* prefs = GetActivePrefs()) {
          int off_ms = mins * 60000;
          int dim_ms = mins > 0 ? std::max(30000, off_ms - 30000) : 0;
          prefs->SetInteger(ash::prefs::kPowerAcScreenOffDelayMs, off_ms);
          prefs->SetInteger(ash::prefs::kPowerAcScreenDimDelayMs, dim_ms);
          prefs->SetInteger(ash::prefs::kPowerBatteryScreenDimDelayMs, dim_ms);
        }
      }),
      false);

  bool auto_lock = GetAmeliaBoolSetting("ash.privacy.auto_screen_lock", true);
  if (PrefService* prefs = GetActivePrefs()) {
    auto_lock = prefs->GetBoolean(ash::prefs::kEnableAutoScreenLock);
  }
  AddToggleRow(
      lock_card, u"Automatic screen lock",
      u"Lock the screen automatically after display blanks", auto_lock,
      base::BindRepeating([](bool on) {
        SetAmeliaBoolSetting("ash.privacy.auto_screen_lock", on);
        if (PrefService* prefs = GetActivePrefs()) {
          prefs->SetBoolean(ash::prefs::kEnableAutoScreenLock, on);
        }
      }),
      true);

  AddToggleRow(
      lock_card, u"Lock screen on suspend",
      u"Require password authentication after waking from sleep",
      GetAmeliaBoolSetting("ash.privacy.lock_on_sleep", true),
      base::BindRepeating([](bool on) {
        SetAmeliaBoolSetting("ash.privacy.lock_on_sleep", on);
      }),
      true);

  AddToggleRow(
      lock_card, u"Show notifications on lock screen",
      u"Display notification previews while device is locked",
      GetAmeliaBoolSetting("ash.privacy.lock_notifications", true),
      base::BindRepeating([](bool on) {
        SetAmeliaBoolSetting("ash.privacy.lock_notifications", on);
      }),
      true);

  auto* hw_card = AddSettingsCard(content_box, u"Hardware & Permissions");
  AddToggleRow(
      hw_card, u"Microphone privacy mute",
      u"Mute the default system microphone input across all apps",
      snapshot.mic_muted,
      base::BindRepeating(
          [](base::WeakPtr<SettingsHostDelegate> del, bool on) {
            base::ThreadPool::PostTaskAndReply(
                FROM_HERE, {base::MayBlock()},
                base::BindOnce(
                    [](bool val) {
                      AmeliaSettingsClient c;
                      c.SetMicMuted(val);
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

  AddToggleRow(
      hw_card, u"Location services",
      u"Allow applications to determine geographical location",
      snapshot.location_enabled,
      base::BindRepeating(
          [](base::WeakPtr<SettingsHostDelegate> del, bool on) {
            base::ThreadPool::PostTaskAndReply(
                FROM_HERE, {base::MayBlock()},
                base::BindOnce(
                    [](bool val) {
                      AmeliaSettingsClient c;
                      c.SetLocationEnabled(val);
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
      true);

  auto* files_card = AddSettingsCard(content_box, u"File History & Trash");
  AddToggleRow(
      files_card, u"Remember recent files",
      u"Track recently opened files in file dialogs and system menus",
      snapshot.remember_recent_files,
      base::BindRepeating(
          [](base::WeakPtr<SettingsHostDelegate> del, bool on) {
            base::ThreadPool::PostTaskAndReply(
                FROM_HERE, {base::MayBlock()},
                base::BindOnce(
                    [](bool val) {
                      AmeliaSettingsClient c;
                      c.SetRememberRecentFiles(val);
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

  AddToggleRow(
      files_card, u"Automatically delete trash content",
      u"Remove older items from Trash periodically",
      snapshot.auto_delete_trash,
      base::BindRepeating(
          [](base::WeakPtr<SettingsHostDelegate> del, bool on) {
            base::ThreadPool::PostTaskAndReply(
                FROM_HERE, {base::MayBlock()},
                base::BindOnce(
                    [](bool val) {
                      AmeliaSettingsClient c;
                      c.SetRemoveOldTrash(val);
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
      true);

  AddToggleRow(
      files_card, u"Automatically delete temporary files",
      u"Clean temporary items older than the retention period",
      snapshot.auto_delete_temp,
      base::BindRepeating(
          [](base::WeakPtr<SettingsHostDelegate> del, bool on) {
            base::ThreadPool::PostTaskAndReply(
                FROM_HERE, {base::MayBlock()},
                base::BindOnce(
                    [](bool val) {
                      AmeliaSettingsClient c;
                      c.SetRemoveOldTemp(val);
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
      true);

  constexpr std::array<int, 3> kRetentionDays = {7, 14, 30};
  size_t age_idx = 2;
  for (size_t i = 0; i < kRetentionDays.size(); ++i) {
    if (kRetentionDays[i] >= snapshot.old_files_age_days) {
      age_idx = i;
      break;
    }
  }
  AddComboboxRow(
      files_card, u"Delete automatically after",
      u"Maximum age for items kept in Trash and temporary folders",
      {u"7 days", u"14 days", u"30 days"}, age_idx,
      base::BindRepeating(
          [](base::WeakPtr<SettingsHostDelegate> del, size_t idx) {
            constexpr std::array<int, 3> kDays = {7, 14, 30};
            if (idx >= kDays.size()) {
              return;
            }
            base::ThreadPool::PostTaskAndReply(
                FROM_HERE, {base::MayBlock()},
                base::BindOnce(
                    [](int d) {
                      AmeliaSettingsClient c;
                      c.SetOldFilesAgeDays(d);
                    },
                    kDays[idx]),
                base::BindOnce(
                    [](base::WeakPtr<SettingsHostDelegate> d) {
                      if (d) {
                        d->RefreshSnapshot(false);
                      }
                    },
                    del));
          },
          weak_host),
      true);

  AddInfoRow(files_card, u"Trash storage used",
             base::UTF8ToUTF16(FormatBytesHuman(snapshot.trash_bytes)), true);
  AddInfoRow(
      files_card, u"Thumbnail cache used",
      base::UTF8ToUTF16(FormatBytesHuman(snapshot.cache_thumbnails_bytes)),
      true);

  auto* cleanup_row = AddActionRow(files_card);
  auto* trash_armed = new bool(false);
  auto* empty_trash_btn =
      cleanup_row->AddChildView(std::make_unique<ash::PillButton>(
          views::Button::PressedCallback(), u"Empty Trash…",
          ash::PillButton::Type::kSecondaryWithoutIcon));
  empty_trash_btn->SetEnabled(snapshot.trash_bytes > 0);
  empty_trash_btn->SetCallback(base::BindRepeating(
      [](ash::PillButton* btn, bool* armed,
         base::WeakPtr<SettingsHostDelegate> del) {
        if (!*armed) {
          *armed = true;
          btn->SetText(u"Confirm Empty Trash");
          return;
        }
        btn->SetEnabled(false);
        btn->SetText(u"Emptying…");
        base::ThreadPool::PostTaskAndReply(
            FROM_HERE, {base::MayBlock()}, base::BindOnce([]() {
              AmeliaSettingsClient c;
              c.EmptyTrash();
            }),
            base::BindOnce(
                [](base::WeakPtr<SettingsHostDelegate> d) {
                  if (d) {
                    d->RefreshSnapshot(false);
                  }
                },
                del));
      },
      empty_trash_btn, base::Owned(trash_armed), weak_host));

  auto* cache_armed = new bool(false);
  auto* clear_cache_btn =
      cleanup_row->AddChildView(std::make_unique<ash::PillButton>(
          views::Button::PressedCallback(), u"Clear Thumbnails…",
          ash::PillButton::Type::kSecondaryWithoutIcon));
  clear_cache_btn->SetEnabled(snapshot.cache_thumbnails_bytes > 0);
  clear_cache_btn->SetCallback(base::BindRepeating(
      [](ash::PillButton* btn, bool* armed,
         base::WeakPtr<SettingsHostDelegate> del) {
        if (!*armed) {
          *armed = true;
          btn->SetText(u"Confirm Clear Thumbnails");
          return;
        }
        btn->SetEnabled(false);
        btn->SetText(u"Clearing…");
        base::ThreadPool::PostTaskAndReply(
            FROM_HERE, {base::MayBlock()}, base::BindOnce([]() {
              AmeliaSettingsClient c;
              c.ClearThumbnailCache();
            }),
            base::BindOnce(
                [](base::WeakPtr<SettingsHostDelegate> d) {
                  if (d) {
                    d->RefreshSnapshot(false);
                  }
                },
                del));
      },
      clear_cache_btn, base::Owned(cache_armed), weak_host));

  auto* fw_card = AddSettingsCard(content_box, u"System Security & Firewall");
  AddInfoRow(fw_card, u"Firewall status",
             base::UTF8ToUTF16(snapshot.firewall_status), false);
  if (!snapshot.firewall_engine.empty()) {
    AddToggleRow(
        fw_card, u"Enable firewall",
        u"Filter unsolicited incoming network connections",
        snapshot.firewall_active,
        base::BindRepeating(
            [](std::string engine, base::WeakPtr<SettingsHostDelegate> del,
               bool on) {
              base::ThreadPool::PostTaskAndReply(
                  FROM_HERE, {base::MayBlock()},
                  base::BindOnce(
                      [](bool val, std::string eng) {
                        AmeliaSettingsClient c;
                        c.SetFirewallEnabled(val, eng);
                      },
                      on, std::move(engine)),
                  base::BindOnce(
                      [](base::WeakPtr<SettingsHostDelegate> d) {
                        if (d) {
                          d->RefreshSnapshot(false);
                        }
                      },
                      del));
            },
            snapshot.firewall_engine, weak_host),
        true);
  } else {
    auto* fw_actions = AddActionRow(fw_card);
    fw_actions->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(&SettingsHostDelegate::OpenStore, weak_host,
                            std::string("apt:gufw")),
        u"Install Firewall in Store",
        ash::PillButton::Type::kSecondaryWithoutIcon));
  }
}

}
