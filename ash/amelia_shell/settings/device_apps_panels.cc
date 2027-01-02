#include "ash/amelia_shell/settings/device_apps_panels.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include "ash/amelia_shell/amelia_personalization_store.h"
#include "ash/amelia_shell/amelia_platform_status.h"
#include "ash/constants/ash_pref_names.h"
#include "ash/public/cpp/shelf_prefs.h"
#include "ash/public/cpp/shelf_types.h"
#include "ash/session/session_controller_impl.h"
#include "ash/shell.h"
#include "ash/style/pill_button.h"
#include "ash/system/night_light/night_light_controller_impl.h"
#include "base/functional/bind.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/stringprintf.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "components/prefs/pref_service.h"
#include "ui/display/display.h"
#include "ui/display/manager/display_manager.h"
#include "ui/display/manager/managed_display_info.h"
#include "ui/display/manager/util/display_manager_util.h"
#include "ui/display/screen.h"
#include "ui/message_center/message_center.h"
#include "ui/views/controls/progress_bar.h"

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

void AddPlatformServicesCard(views::View* content_box) {
  const PlatformStatus status = GetPlatformStatus();
  auto* services_card = AddSettingsCard(content_box, u"Platform Services");
  AddInfoRow(services_card, u"NetworkManager",
             base::UTF8ToUTF16(
                 ProviderStateLabel(kNetwork, status.Get(kNetwork))),
             false);
  AddInfoRow(services_card, u"Audio server",
             base::UTF8ToUTF16(
                 ProviderStateLabel(kAudio, status.Get(kAudio))),
             true);
  AddInfoRow(services_card, u"Power service",
             base::UTF8ToUTF16(
                 ProviderStateLabel(kPower, status.Get(kPower))),
             true);
}

}

void BuildDisplaySettingsPanel(views::View* content_box,
                               const SystemSnapshot& snapshot,
                               SettingsHostDelegate* host) {
  content_box->AddChildView(MakeSectionTitle(u"Display"));

  auto* disp_card = AddSettingsCard(content_box, u"Monitors & Night Light");
  if (auto* screen = display::Screen::Get()) {
    const auto& displays = screen->GetAllDisplays();
    bool first_d = true;
    for (const display::Display& d : displays) {
      std::string title =
          d.label().empty() ? ("Display " + std::to_string(d.id())) : d.label();
      gfx::Size px = d.GetSizeInPixel();
      std::string val = base::StringPrintf(
          "%dx%d \xe2\x80\xa2 %.0f%%", px.width(), px.height(),
          d.device_scale_factor() * 100.0f);
      AddInfoRow(disp_card, base::UTF8ToUTF16(title), base::UTF8ToUTF16(val),
                 !first_d);
      if (display::DisplayManager* dm =
              ash::Shell::HasInstance() ? ash::Shell::Get()->display_manager()
                                        : nullptr) {
        display::ManagedDisplayMode active_mode;
        const bool has_mode =
            dm->GetActiveModeForDisplayId(d.id(), &active_mode);
        std::vector<float> zooms =
            has_mode ? display::GetDisplayZoomFactors(active_mode)
                     : std::vector<float>{0.8f,  0.9f, 1.0f,  1.1f,
                                          1.25f, 1.5f, 1.75f, 2.0f};
        if (zooms.empty()) {
          zooms = {0.8f, 0.9f, 1.0f, 1.1f, 1.25f, 1.5f, 1.75f, 2.0f};
        }
        const display::ManagedDisplayInfo& info = dm->GetDisplayInfo(d.id());
        const float cur_zoom = info.zoom_factor();
        const float base_dsf =
            has_mode ? active_mode.device_scale_factor() : 1.0f;
        std::vector<std::u16string> labels;
        labels.reserve(zooms.size());
        size_t selected_idx = 0;
        float best_diff = std::fabs(zooms[0] - cur_zoom);
        for (size_t i = 0; i < zooms.size(); ++i) {
          labels.push_back(base::UTF8ToUTF16(
              base::StringPrintf("%.0f%%", base_dsf * zooms[i] * 100.0f)));
          const float diff = std::fabs(zooms[i] - cur_zoom);
          if (diff < best_diff) {
            best_diff = diff;
            selected_idx = i;
          }
        }
        AddComboboxRow(
            disp_card,
            displays.size() > 1 ? base::UTF8ToUTF16(title + " scale")
                                : u"Display scale",
            u"Adjust desktop UI and window scaling", labels, selected_idx,
            base::BindRepeating(
                [](int64_t disp_id, std::vector<float> factors, size_t idx) {
                  if (ash::Shell::HasInstance() &&
                      ash::Shell::Get()->display_manager() &&
                      idx < factors.size()) {
                    ash::Shell::Get()->display_manager()->UpdateZoomFactor(
                        disp_id, factors[idx]);
                  }
                },
                d.id(), zooms),
            true);
      }
      first_d = false;
    }
  }

  auto* nl_ctrl = ash::Shell::HasInstance()
                      ? ash::Shell::Get()->night_light_controller()
                      : nullptr;
  const bool nl_on = nl_ctrl && nl_ctrl->IsNightLightEnabled();
  AddToggleRow(
      disp_card, u"Night Light",
      u"Shift display colors warmer to reduce eye strain", nl_on,
      base::BindRepeating([](bool on) {
        if (ash::Shell::HasInstance() &&
            ash::Shell::Get()->night_light_controller()) {
          ash::Shell::Get()->night_light_controller()->SetEnabled(on);
        }
        SetAmeliaBoolSetting("ash.display.night_light", on);
      }),
      true);

  const float temp = nl_ctrl ? nl_ctrl->GetColorTemperature() : 0.4f;
  AddSliderRow(
      disp_card, u"Color temperature",
      u"Adjust Night Light warmth intensity", temp,
      base::BindRepeating([](float val) {
        if (ash::Shell::HasInstance() &&
            ash::Shell::Get()->night_light_controller()) {
          ash::Shell::Get()->night_light_controller()->SetColorTemperature(val);
        }
      }),
      true);

  auto* shell_card = AddSettingsCard(content_box, u"Taskbar & Workspaces");
  PrefService* prefs = GetActivePrefs();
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
      shell_card, u"Taskbar position",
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
      shell_card, u"Auto-hide taskbar",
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
      shell_card, u"Show Workspace button on taskbar",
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
}

void BuildSoundPeripheralsPanel(views::View* content_box,
                                const SystemSnapshot& snapshot,
                                SettingsHostDelegate* host) {
  content_box->AddChildView(MakeSectionTitle(u"Sound & Peripherals"));
  base::WeakPtr<SettingsHostDelegate> weak_host = host->GetWeakDelegate();

  auto* audio_card = AddSettingsCard(content_box, u"Sound");
  const ProviderState audio_provider = GetProviderState(kAudio);
  if (audio_provider != kReady) {
    AddInfoRow(audio_card, u"Audio service",
               base::UTF8ToUTF16(
                   ProviderStateLabel(kAudio, audio_provider)),
               false);
  }
  if (!snapshot.audio_sinks.empty()) {
    std::vector<std::u16string> sink_names;
    std::vector<std::string> sink_ids;
    size_t sink_idx = 0;
    for (size_t i = 0; i < snapshot.audio_sinks.size(); ++i) {
      sink_names.push_back(base::UTF8ToUTF16(snapshot.audio_sinks[i].name));
      sink_ids.push_back(snapshot.audio_sinks[i].id);
      if (snapshot.audio_sinks[i].is_default) {
        sink_idx = i;
      }
    }
    AddComboboxRow(
        audio_card, u"Output device", u"Speakers or headphones",
        std::move(sink_names), sink_idx,
        base::BindRepeating(
            [](std::vector<std::string> ids,
               base::WeakPtr<SettingsHostDelegate> del, size_t idx) {
              if (idx >= ids.size()) {
                return;
              }
              base::ThreadPool::PostTaskAndReply(
                  FROM_HERE, {base::MayBlock()},
                  base::BindOnce(
                      [](std::string id) {
                        AmeliaSettingsClient c;
                        c.SetDefaultAudioSink(id);
                      },
                      ids[idx]),
                  base::BindOnce(
                      [](base::WeakPtr<SettingsHostDelegate> d) {
                        if (d) {
                          d->RefreshSnapshot(false);
                        }
                      },
                      del));
            },
            std::move(sink_ids), weak_host),
        false);
  } else {
    AddInfoRow(audio_card, u"Output volume",
               base::UTF8ToUTF16(snapshot.audio_volume), false);
  }

  AddSliderRow(
      audio_card, u"Output volume",
      base::UTF8ToUTF16(snapshot.audio_muted
                            ? "Muted (" + snapshot.audio_volume + ")"
                            : "Current: " + snapshot.audio_volume),
      static_cast<float>(std::clamp(snapshot.audio_volume_percent, 0, 100)) /
          100.0f,
      base::BindRepeating([](float v) {
        int pct = std::clamp(static_cast<int>(v * 100.0f + 0.5f), 0, 100);
        base::ThreadPool::PostTask(
            FROM_HERE, {base::MayBlock()},
            base::BindOnce(
                [](int p) {
                  AmeliaSettingsClient c;
                  c.SetAudioVolumePercent(p);
                },
                pct));
      }),
      true);

  if (!snapshot.audio_sources.empty()) {
    std::vector<std::u16string> src_names;
    std::vector<std::string> src_ids;
    size_t src_idx = 0;
    for (size_t i = 0; i < snapshot.audio_sources.size(); ++i) {
      src_names.push_back(base::UTF8ToUTF16(snapshot.audio_sources[i].name));
      src_ids.push_back(snapshot.audio_sources[i].id);
      if (snapshot.audio_sources[i].is_default) {
        src_idx = i;
      }
    }
    AddComboboxRow(
        audio_card, u"Input device", u"Microphone input source",
        std::move(src_names), src_idx,
        base::BindRepeating(
            [](std::vector<std::string> ids,
               base::WeakPtr<SettingsHostDelegate> del, size_t idx) {
              if (idx >= ids.size()) {
                return;
              }
              base::ThreadPool::PostTaskAndReply(
                  FROM_HERE, {base::MayBlock()},
                  base::BindOnce(
                      [](std::string id) {
                        AmeliaSettingsClient c;
                        c.SetDefaultAudioSource(id);
                      },
                      ids[idx]),
                  base::BindOnce(
                      [](base::WeakPtr<SettingsHostDelegate> d) {
                        if (d) {
                          d->RefreshSnapshot(false);
                        }
                      },
                      del));
            },
            std::move(src_ids), weak_host),
        true);
  }

  auto* audio_btns = AddActionRow(audio_card);
  audio_btns->AddChildView(std::make_unique<ash::PillButton>(
      base::BindRepeating(
          [](base::WeakPtr<SettingsHostDelegate> del) {
            base::ThreadPool::PostTaskAndReply(
                FROM_HERE, {base::MayBlock()}, base::BindOnce([]() {
                  AmeliaSettingsClient c;
                  c.ToggleAudioMute();
                }),
                base::BindOnce(
                    [](base::WeakPtr<SettingsHostDelegate> d) {
                      if (d) {
                        d->RefreshSnapshot(false);
                      }
                    },
                    del));
          },
          weak_host),
      snapshot.audio_muted ? u"Unmute Output" : u"Mute Output",
      ash::PillButton::Type::kSecondaryWithoutIcon));
  audio_btns->AddChildView(std::make_unique<ash::PillButton>(
      base::BindRepeating(
          [](bool muted, base::WeakPtr<SettingsHostDelegate> del) {
            base::ThreadPool::PostTaskAndReply(
                FROM_HERE, {base::MayBlock()},
                base::BindOnce(
                    [](bool m) {
                      AmeliaSettingsClient c;
                      c.SetMicMuted(m);
                    },
                    !muted),
                base::BindOnce(
                    [](base::WeakPtr<SettingsHostDelegate> d) {
                      if (d) {
                        d->RefreshSnapshot(false);
                      }
                    },
                    del));
          },
          snapshot.mic_muted, weak_host),
      snapshot.mic_muted ? u"Unmute Mic" : u"Mute Mic",
      ash::PillButton::Type::kSecondaryWithoutIcon));

  auto* ptr_card = AddSettingsCard(content_box, u"Mouse and Touchpad");
  AddToggleRow(
      ptr_card, u"Enable tap-to-click", u"Tap touchpad lightly to click",
      GetAmeliaBoolSetting("ash.touchpad.tap_to_click", true),
      base::BindRepeating([](bool on) {
        SetAmeliaBoolSetting("ash.touchpad.tap_to_click", on);
      }),
      false);
  AddToggleRow(
      ptr_card, u"Reverse scrolling",
      u"Move content in the same direction as your fingers",
      GetAmeliaBoolSetting("ash.touchpad.natural_scroll", false),
      base::BindRepeating([](bool on) {
        SetAmeliaBoolSetting("ash.touchpad.natural_scroll", on);
      }),
      true);

  auto* kbd_card = AddSettingsCard(content_box, u"Keyboard Hardware");
  AddToggleRow(
      kbd_card, u"Enable auto-repeat",
      u"Repeat characters when holding down a key",
      GetAmeliaBoolSetting("ash.keyboard.auto_repeat", true),
      base::BindRepeating([](bool on) {
        SetAmeliaBoolSetting("ash.keyboard.auto_repeat", on);
      }),
      false);
  AddPlatformServicesCard(content_box);
}

void BuildPowerSettingsPanel(views::View* content_box,
                             const SystemSnapshot& snapshot,
                             SettingsHostDelegate* host) {
  content_box->AddChildView(MakeSectionTitle(u"Power and Battery Status"));
  base::WeakPtr<SettingsHostDelegate> weak_host = host->GetWeakDelegate();

  auto* power_card = AddSettingsCard(content_box, u"Battery & Power");
  const ProviderState power_provider = GetProviderState(kPower);
  AddInfoRow(power_card, u"Power service",
             base::UTF8ToUTF16(
                 ProviderStateLabel(kPower, power_provider)),
             false);
  if (snapshot.battery.present) {
    std::string bat_str =
        std::to_string(snapshot.battery.capacity_percent) + "%";
    if (!snapshot.battery.status.empty()) {
      bat_str += " (" + snapshot.battery.status + ")";
    }
    AddInfoRow(power_card, u"Battery level", base::UTF8ToUTF16(bat_str), false);
    auto* bat_bar =
        power_card->AddChildView(std::make_unique<views::ProgressBar>());
    bat_bar->SetValue(
        std::clamp(snapshot.battery.capacity_percent / 100.0, 0.0, 1.0));
    if (snapshot.battery.health_percent > 0) {
      AddInfoRow(
          power_card, u"Battery health",
          base::UTF8ToUTF16(std::to_string(snapshot.battery.health_percent) +
                            "%"),
          true);
    }
    AddInfoRow(power_card, u"Active power profile",
               base::UTF8ToUTF16(snapshot.power_profile), true);
  } else {
    AddInfoRow(power_card, u"Power source", u"AC adapter / Desktop", false);
    AddInfoRow(power_card, u"Active power profile",
               base::UTF8ToUTF16(snapshot.power_profile), true);
  }

  auto* pwr_btns = AddActionRow(power_card);
  constexpr std::array<std::pair<const char*, const char16_t*>, 3> kProfiles =
      {{
          {"power-saver", u"Power Saver"},
          {"balanced", u"Balanced"},
          {"performance", u"Performance"},
      }};
  for (const auto& [key, label] : kProfiles) {
    pwr_btns->AddChildView(std::make_unique<ash::PillButton>(
        base::BindRepeating(
            [](std::string profile, base::WeakPtr<SettingsHostDelegate> del) {
              base::ThreadPool::PostTaskAndReply(
                  FROM_HERE, {base::MayBlock()},
                  base::BindOnce(
                      [](std::string p) {
                        AmeliaSettingsClient c;
                        c.SetPowerProfile(p);
                      },
                      std::move(profile)),
                  base::BindOnce(
                      [](base::WeakPtr<SettingsHostDelegate> d) {
                        if (d) {
                          d->RefreshSnapshot(false);
                        }
                      },
                      del));
            },
            std::string(key), weak_host),
        label,
        snapshot.power_profile == key
            ? ash::PillButton::Type::kPrimaryWithoutIcon
            : ash::PillButton::Type::kSecondaryWithoutIcon));
  }
  AddPlatformServicesCard(content_box);
}

void BuildAppsSettingsPanel(views::View* content_box,
                            const SystemSnapshot& snapshot,
                            SettingsHostDelegate* host) {
  content_box->AddChildView(MakeSectionTitle(u"Apps and Permissions"));
  base::WeakPtr<SettingsHostDelegate> weak_host = host->GetWeakDelegate();

  auto* notif_card = AddSettingsCard(content_box, u"Notifications");
  const bool dnd =
      message_center::MessageCenter::Get() &&
      message_center::MessageCenter::Get()->IsQuietMode();
  AddToggleRow(
      notif_card, u"Do Not Disturb", u"Silence desktop notification popups", dnd,
      base::BindRepeating([](bool on) {
        if (auto* mc = message_center::MessageCenter::Get()) {
          mc->SetQuietMode(on);
        }
        SetAmeliaBoolSetting("ash.notifications.dnd", on);
      }),
      false);

  auto* store_card = AddSettingsCard(content_box, u"Software & Store");
  store_card->AddChildView(MakeBodyText(
      u"Install, update, and manage APT, Flatpak, and Linux applications in Amelia Store.",
      true));
  auto* store_actions = AddActionRow(store_card);
  store_actions->AddChildView(std::make_unique<ash::PillButton>(
      base::BindRepeating(&SettingsHostDelegate::OpenStore, weak_host,
                          std::string("")),
      u"Open Amelia Store", ash::PillButton::Type::kPrimaryWithoutIcon));

  auto* def_card = AddSettingsCard(content_box, u"Default Applications");
  if (snapshot.default_apps.empty()) {
    def_card->AddChildView(
        MakeBodyText(u"Loading registered default applications\xe2\x80\xa6", true));
  } else {
    bool first = true;
    for (const DefaultAppSlotInfo& slot : snapshot.default_apps) {
      std::vector<std::u16string> labels;
      std::vector<std::string> ids;
      size_t selected = 0;
      for (const DefaultAppCandidate& cand : slot.candidates) {
        if (cand.desktop_id == slot.current_desktop_id) {
          selected = labels.size();
        }
        labels.push_back(base::UTF8ToUTF16(cand.name));
        ids.push_back(cand.desktop_id);
      }
      if (!slot.current_desktop_id.empty() &&
          std::find(ids.begin(), ids.end(), slot.current_desktop_id) ==
              ids.end()) {
        selected = labels.size();
        labels.push_back(base::UTF8ToUTF16(slot.current_desktop_id));
        ids.push_back(slot.current_desktop_id);
      }
      AddComboboxRow(
          def_card, base::UTF8ToUTF16(slot.label),
          base::UTF8ToUTF16(slot.mime_type), std::move(labels), selected,
          base::BindRepeating(
              [](std::string mime, std::vector<std::string> desk_ids,
                 base::WeakPtr<SettingsHostDelegate> del, size_t idx) {
                if (idx >= desk_ids.size()) {
                  return;
                }
                base::ThreadPool::PostTaskAndReply(
                    FROM_HERE, {base::MayBlock()},
                    base::BindOnce(
                        [](std::string m, std::string d_id) {
                          AmeliaSettingsClient c;
                          c.SetDefaultAppForMime(m, d_id);
                        },
                        std::move(mime), desk_ids[idx]),
                    base::BindOnce(
                        [](base::WeakPtr<SettingsHostDelegate> d) {
                          if (d) {
                            d->RefreshSnapshot(false);
                          }
                        },
                        del));
              },
              slot.mime_type, std::move(ids), weak_host),
          !first);
      first = false;
    }
  }
}

}
