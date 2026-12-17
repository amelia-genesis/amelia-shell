// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef ASH_AMELIA_SHELL_AMELIA_INPUT_METHOD_BRIDGE_H_
#define ASH_AMELIA_SHELL_AMELIA_INPUT_METHOD_BRIDGE_H_

#include <memory>
#include <vector>

#include "base/memory/raw_ptr.h"

namespace aura {
class Window;
}

namespace exo {
class Seat;
}

namespace ash::amelia {

enum class InputMethodAdapterKind {
  kNativeAsh,
  kExoWayland,
};

class AmeliaInputMethodBridge;

class InputMethodAdapter {
 public:
  virtual ~InputMethodAdapter() = default;

  virtual InputMethodAdapterKind kind() const = 0;
  virtual void SetBridge(AmeliaInputMethodBridge* bridge) {}
  virtual void Start() = 0;
  virtual void Stop() = 0;
  virtual void SetActiveSurface(aura::Window* surface) = 0;
  virtual void SetCompositionEnabled(bool enabled) = 0;
  virtual void CancelComposition() = 0;
  virtual void CommitComposition() = 0;
};

class AmeliaInputMethodBridge {
 public:
  explicit AmeliaInputMethodBridge(
      std::vector<std::unique_ptr<InputMethodAdapter>> adapters);
  AmeliaInputMethodBridge(const AmeliaInputMethodBridge&) = delete;
  AmeliaInputMethodBridge& operator=(const AmeliaInputMethodBridge&) = delete;
  ~AmeliaInputMethodBridge();

  static std::unique_ptr<AmeliaInputMethodBridge> CreateDefault(exo::Seat* seat);

  void Start();
  void Stop();
  void SetActiveSurface(aura::Window* surface);
  void SetLocked(bool locked);
  void SetEngineConnected(bool connected);

  void OnFocusChanged(aura::Window* gained_focus, aura::Window* lost_focus);
  void OnPreeditChanged(bool has_preedit);

  bool HandlePreedit(aura::Window* surface);
  bool HandleCommit(aura::Window* surface);
  bool CanDeliverTo(const aura::Window* surface) const;

  bool started() const { return started_; }
  bool locked() const { return locked_; }
  bool engine_connected() const { return engine_connected_; }
  bool composition_enabled() const;
  bool preedit_active() const { return preedit_active_; }
  aura::Window* active_surface() const { return active_surface_; }

  std::vector<InputMethodAdapter*> adapters(InputMethodAdapterKind kind) const;

  static void SetActiveInstance(AmeliaInputMethodBridge* instance);
  static AmeliaInputMethodBridge* GetActiveInstance();

 private:
  void ApplyCompositionState();
  void InvalidateComposition();

  std::vector<std::unique_ptr<InputMethodAdapter>> adapters_;
  raw_ptr<aura::Window> active_surface_ = nullptr;
  bool started_ = false;
  bool locked_ = false;
  bool engine_connected_ = true;
  bool preedit_active_ = false;
};

}

#endif