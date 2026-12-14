// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef ASH_SYSTEM_IME_KIMPANEL_HOST_H_
#define ASH_SYSTEM_IME_KIMPANEL_HOST_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "ash/ash_export.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/task/sequenced_task_runner.h"
#include "chromeos/ash/components/dbus/services/cros_dbus_service.h"
#include "dbus/bus.h"
#include "dbus/exported_object.h"
#include "dbus/message.h"
#include "dbus/object_path.h"
#include "ui/base/ime/candidate_window.h"
#include "ui/gfx/geometry/rect.h"

namespace ash {

// KimpanelHost implements the FreeDesktop / KDE Kimpanel host protocol
// (org.kde.impanel and org.kde.impanel2 on /org/freedesktop/impanel).
// It bridges external input method engines (IBus, Fcitx5, cros-imed) to
// Ash's IME candidate window and status tray indicator.
class ASH_EXPORT KimpanelHost {
 public:
  static std::unique_ptr<KimpanelHost> Create();

  KimpanelHost(const KimpanelHost&) = delete;
  KimpanelHost& operator=(const KimpanelHost&) = delete;
  ~KimpanelHost();

  // Exported org.kde.impanel2 methods
  void SetSpotRect(int32_t x, int32_t y, int32_t w, int32_t h);
  void SetSpotRect2(int32_t x, int32_t y, int32_t w, int32_t h, double scale);
  void SetLookupTable(const std::vector<std::string>& labels,
                      const std::vector<std::string>& texts,
                      const std::vector<std::string>& attrs,
                      bool has_prev,
                      bool has_next,
                      int32_t cursor,
                      int32_t layout);
  void SetLookupTableEnabled(bool enabled);

  // Handlers for IME signals on /org/freedesktop/impanel (org.kde.kimpanel.inputmethod)
  void OnUpdatePreeditText(const std::string& text, const std::string& attr);
  void OnUpdateAux(const std::string& text, const std::string& attr);
  void OnShowPreedit(bool visible);
  void OnShowAux(bool visible);
  void OnShowLookupTable(bool visible);
  void OnUpdateLookupTable(const std::vector<std::string>& labels,
                           const std::vector<std::string>& texts,
                           const std::vector<std::string>& attrs,
                           bool has_prev,
                           bool has_next);
  void OnUpdateSpotLocation(int32_t x, int32_t y);
  void OnUpdateSpotLocation2(int32_t x, int32_t y, int32_t w, int32_t h);
  void OnRegisterProperties(const std::vector<std::string>& props);
  void OnUpdateProperty(const std::string& prop);
  void OnExecDialog(const std::string& prop);
  void OnExecMenu(const std::vector<std::string>& props);

  // Emits org.kde.impanel signals (host -> IME)
  void EmitPanelCreated();
  void EmitPanelCreated2();
  void EmitSelectCandidate(int32_t index);
  void EmitLookupTablePageUp();
  void EmitLookupTablePageDown();
  void EmitTriggerProperty(const std::string& key);
  void EmitMovePreeditCaret(int32_t pos);
  void EmitConfigure();
  void EmitReloadConfig();
  void EmitExit();

  // Internal signal dispatcher called when a signal arrives via D-Bus filter
  void OnSignalReceived(std::unique_ptr<dbus::Signal> signal);

 private:
  class KimpanelMenuDelegate;
  class KimpanelServiceProvider;
  class DBusFilterHelper;

  struct KimpanelProperty {
    std::string key;
    std::string label;
    std::string icon;
    std::string tip;
    std::string hint;
  };

  explicit KimpanelHost(scoped_refptr<dbus::Bus> bus);

  void Init();
  void OnOwnership(const std::string& service_name, bool success);
  void ParseAndAddProperty(const std::string& prop_str);
  void UpdateStatusIndicator();
  void OnTrayIconClicked();

  scoped_refptr<dbus::Bus> bus_;
  scoped_refptr<base::SequencedTaskRunner> origin_task_runner_;
  std::unique_ptr<CrosDBusService> service_;
  scoped_refptr<dbus::ExportedObject> exported_object_;
  scoped_refptr<DBusFilterHelper> filter_helper_;

  ui::CandidateWindow cached_candidate_window_;
  bool lookup_table_enabled_ = false;
  gfx::Rect cursor_bounds_;
  std::string preedit_text_;
  std::string aux_text_;
  int32_t preedit_caret_pos_ = 0;

  std::vector<KimpanelProperty> properties_;
  bool tray_icon_registered_ = false;
  std::unique_ptr<KimpanelMenuDelegate> menu_delegate_;

  base::WeakPtrFactory<KimpanelHost> weak_ptr_factory_{this};
};

}  // namespace ash

#endif  // ASH_SYSTEM_IME_KIMPANEL_HOST_H_
