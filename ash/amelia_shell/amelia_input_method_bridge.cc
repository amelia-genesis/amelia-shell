// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ash/amelia_shell/amelia_input_method_bridge.h"

#include <utility>

#include "ash/shell.h"
#include "components/exo/seat.h"
#include "components/exo/seat_observer.h"
#include "components/exo/surface.h"
#include "ui/aura/window.h"
#include "ui/aura/window_tree_host.h"
#include "ui/base/ime/input_method.h"
#include "ui/base/ime/text_input_client.h"

namespace ash::amelia {
namespace {

constexpr int kExoAdapterSeatObserverPriority = 1;
static_assert(exo::Seat::IsValidObserverPriority(kExoAdapterSeatObserverPriority),
              "kExoAdapterSeatObserverPriority is out of range");

AmeliaInputMethodBridge* g_active_bridge = nullptr;

ui::TextInputClient* FocusedRootTextInputClient() {
  if (!ash::Shell::HasInstance()) {
    return nullptr;
  }
  aura::Window* root = ash::Shell::GetPrimaryRootWindow();
  if (!root || !root->GetHost() || !root->GetHost()->GetInputMethod()) {
    return nullptr;
  }
  return root->GetHost()->GetInputMethod()->GetTextInputClient();
}

void ClearCompositionOn(ui::TextInputClient* client) {
  if (client) {
    client->ClearCompositionText();
  }
}

class NativeAshInputMethodAdapter final : public InputMethodAdapter {
 public:
  InputMethodAdapterKind kind() const override {
    return InputMethodAdapterKind::kNativeAsh;
  }

  void Start() override { started_ = true; }

  void Stop() override {
    started_ = false;
    composition_enabled_ = false;
    active_surface_ = nullptr;
  }

  void SetActiveSurface(aura::Window* surface) override {
    active_surface_ = surface;
  }

  void SetCompositionEnabled(bool enabled) override {
    composition_enabled_ = enabled;
  }

  void CancelComposition(const CompositionEndpoint& endpoint) override {
    ClearCompositionOn(endpoint.client);
  }

  bool started() const { return started_; }
  bool composition_enabled() const { return composition_enabled_; }
  aura::Window* active_surface() const { return active_surface_; }

 private:
  raw_ptr<aura::Window> active_surface_ = nullptr;
  bool started_ = false;
  bool composition_enabled_ = false;
};

class ExoWaylandInputMethodAdapter final : public InputMethodAdapter,
                                           public exo::SeatObserver {
 public:
  explicit ExoWaylandInputMethodAdapter(exo::Seat* seat) : seat_(seat) {}

  ~ExoWaylandInputMethodAdapter() override { Stop(); }

  InputMethodAdapterKind kind() const override {
    return InputMethodAdapterKind::kExoWayland;
  }

  void SetBridge(AmeliaInputMethodBridge* bridge) override { bridge_ = bridge; }

  void Start() override {
    started_ = true;
    if (seat_) {
      seat_->AddObserver(this, kExoAdapterSeatObserverPriority);
    }
  }

  void Stop() override {
    if (seat_) {
      seat_->RemoveObserver(this);
    }
    started_ = false;
    composition_enabled_ = false;
    active_surface_ = nullptr;
  }

  void SetActiveSurface(aura::Window* surface) override {
    active_surface_ = surface;
  }

  void SetCompositionEnabled(bool enabled) override {
    composition_enabled_ = enabled;
  }

  void CancelComposition(const CompositionEndpoint& endpoint) override {
    ClearCompositionOn(endpoint.client);
  }

  void OnSurfaceFocused(exo::Surface* gained_focus,
                        exo::Surface* lost_focus,
                        bool has_focused_client) override {
    if (!started_ || !bridge_) {
      return;
    }
    bridge_->OnFocusChanged(gained_focus ? gained_focus->window() : nullptr,
                            lost_focus ? lost_focus->window() : nullptr);
  }

  bool started() const { return started_; }
  bool composition_enabled() const { return composition_enabled_; }
  aura::Window* active_surface() const { return active_surface_; }

 private:
  raw_ptr<exo::Seat> seat_;
  raw_ptr<AmeliaInputMethodBridge> bridge_ = nullptr;
  raw_ptr<aura::Window> active_surface_ = nullptr;
  bool started_ = false;
  bool composition_enabled_ = false;
};

}

AmeliaInputMethodBridge::AmeliaInputMethodBridge(
    std::vector<std::unique_ptr<InputMethodAdapter>> adapters,
    FocusedClientProvider focused_client_provider)
    : adapters_(std::move(adapters)),
      focused_client_provider_(std::move(focused_client_provider)) {
  for (auto& adapter : adapters_) {
    adapter->SetBridge(this);
  }
}

AmeliaInputMethodBridge::~AmeliaInputMethodBridge() {
  Stop();
  if (GetActiveInstance() == this) {
    SetActiveInstance(nullptr);
  }
}

std::unique_ptr<AmeliaInputMethodBridge> AmeliaInputMethodBridge::CreateDefault(
    exo::Seat* seat) {
  std::vector<std::unique_ptr<InputMethodAdapter>> adapters;
  adapters.push_back(std::make_unique<NativeAshInputMethodAdapter>());
  adapters.push_back(std::make_unique<ExoWaylandInputMethodAdapter>(seat));
  return std::make_unique<AmeliaInputMethodBridge>(
      std::move(adapters),
      base::BindRepeating([](aura::Window*) {
        return FocusedRootTextInputClient();
      }));
}

void AmeliaInputMethodBridge::Start() {
  if (started_) {
    return;
  }
  started_ = true;
  for (auto& adapter : adapters_) {
    adapter->Start();
  }
  ApplyCompositionState();
}

void AmeliaInputMethodBridge::Stop() {
  if (!started_) {
    return;
  }
  InvalidateComposition(CurrentEndpoint());
  for (auto& adapter : adapters_) {
    adapter->SetCompositionEnabled(false);
    adapter->Stop();
  }
  started_ = false;
  active_surface_ = nullptr;
  active_client_ = nullptr;
}

void AmeliaInputMethodBridge::SetActiveSurface(aura::Window* surface) {
  if (surface == active_surface_) {
    return;
  }
  CompositionEndpoint losing;
  losing.window = active_surface_;
  losing.client = active_client_;
  active_surface_ = surface;
  active_client_ = focused_client_provider_ ? focused_client_provider_.Run(surface)
                                             : nullptr;
  for (auto& adapter : adapters_) {
    adapter->SetActiveSurface(surface);
  }
  if (preedit_active_) {
    InvalidateComposition(losing);
  }
}

void AmeliaInputMethodBridge::SetLocked(bool locked) {
  if (locked_ == locked) {
    return;
  }
  locked_ = locked;
  if (locked_) {
    InvalidateComposition(CurrentEndpoint());
  }
  ApplyCompositionState();
}

void AmeliaInputMethodBridge::SetEngineConnected(bool connected) {
  if (engine_connected_ == connected) {
    return;
  }
  engine_connected_ = connected;
  if (!connected) {
    InvalidateComposition(CurrentEndpoint());
  }
  ApplyCompositionState();
}

void AmeliaInputMethodBridge::OnFocusChanged(aura::Window* gained_focus,
                                             aura::Window* lost_focus) {
  if (!started_) {
    return;
  }
  SetActiveSurface(gained_focus);
}

void AmeliaInputMethodBridge::OnPreeditChanged(bool has_preedit) {
  if (has_preedit) {
    HandlePreedit(active_surface_);
  } else {
    HandleCommit(active_surface_);
  }
}

bool AmeliaInputMethodBridge::HandlePreedit(aura::Window* surface) {
  if (!CanDeliverTo(surface)) {
    InvalidateComposition(CurrentEndpoint());
    return false;
  }
  preedit_active_ = true;
  return true;
}

bool AmeliaInputMethodBridge::HandleCommit(aura::Window* surface) {
  if (!CanDeliverTo(surface)) {
    InvalidateComposition(CurrentEndpoint());
    return false;
  }
  preedit_active_ = false;
  return true;
}

bool AmeliaInputMethodBridge::CanDeliverTo(const aura::Window* surface) const {
  return composition_enabled() && surface != nullptr &&
         surface == active_surface_;
}

bool AmeliaInputMethodBridge::composition_enabled() const {
  return started_ && engine_connected_ && !locked_;
}

std::vector<InputMethodAdapter*> AmeliaInputMethodBridge::adapters(
    InputMethodAdapterKind kind) const {
  std::vector<InputMethodAdapter*> result;
  for (const auto& adapter : adapters_) {
    if (adapter->kind() == kind) {
      result.push_back(adapter.get());
    }
  }
  return result;
}

CompositionEndpoint AmeliaInputMethodBridge::CurrentEndpoint() const {
  CompositionEndpoint endpoint;
  endpoint.window = active_surface_;
  endpoint.client = active_client_;
  return endpoint;
}

void AmeliaInputMethodBridge::ApplyCompositionState() {
  const bool enabled = composition_enabled();
  for (auto& adapter : adapters_) {
    adapter->SetCompositionEnabled(enabled);
  }
}

void AmeliaInputMethodBridge::InvalidateComposition(
    const CompositionEndpoint& endpoint) {
  preedit_active_ = false;
  for (auto& adapter : adapters_) {
    adapter->CancelComposition(endpoint);
  }
}

void AmeliaInputMethodBridge::SetActiveInstance(
    AmeliaInputMethodBridge* instance) {
  g_active_bridge = instance;
}

AmeliaInputMethodBridge* AmeliaInputMethodBridge::GetActiveInstance() {
  return g_active_bridge;
}

}
