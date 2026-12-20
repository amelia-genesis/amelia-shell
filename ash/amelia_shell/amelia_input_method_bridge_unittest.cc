#include "ash/amelia_shell/amelia_input_method_bridge.h"

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/memory/raw_ptr.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "ui/aura/window.h"
#include "ui/base/ime/text_input_client.h"

namespace ash::amelia {
namespace {

constexpr uintptr_t kClientTokenOffset = 0x1000;

aura::Window* SurfaceToken(uintptr_t value) {
  return reinterpret_cast<aura::Window*>(value);
}

ui::TextInputClient* ClientTokenFor(aura::Window* surface) {
  if (!surface) {
    return nullptr;
  }
  return reinterpret_cast<ui::TextInputClient*>(
      reinterpret_cast<uintptr_t>(surface) + kClientTokenOffset);
}

class FakeInputMethodAdapter final : public InputMethodAdapter {
 public:
  explicit FakeInputMethodAdapter(InputMethodAdapterKind kind) : kind_(kind) {}

  InputMethodAdapterKind kind() const override { return kind_; }

  void Start() override {
    ++start_count_;
    started_ = true;
  }

  void Stop() override {
    ++stop_count_;
    started_ = false;
    enabled_ = false;
    active_surface_ = nullptr;
  }

  void SetActiveSurface(aura::Window* surface) override {
    active_surface_ = surface;
    ++active_surface_calls_;
  }

  void SetCompositionEnabled(bool enabled) override {
    enabled_ = enabled;
    if (enabled) {
      ++enable_count_;
    } else {
      ++disable_count_;
    }
  }

  void CancelComposition(const CompositionEndpoint& endpoint) override {
    ++cancel_count_;
    last_cancel_ = endpoint;
  }

  bool started() const { return started_; }
  bool enabled() const { return enabled_; }
  int start_count() const { return start_count_; }
  int stop_count() const { return stop_count_; }
  int enable_count() const { return enable_count_; }
  int disable_count() const { return disable_count_; }
  int cancel_count() const { return cancel_count_; }
  int active_surface_calls() const { return active_surface_calls_; }
  aura::Window* active_surface() const { return active_surface_; }
  const CompositionEndpoint& last_cancel() const { return last_cancel_; }

 private:
  const InputMethodAdapterKind kind_;
  CompositionEndpoint last_cancel_;
  raw_ptr<aura::Window> active_surface_ = nullptr;
  bool started_ = false;
  bool enabled_ = false;
  int start_count_ = 0;
  int stop_count_ = 0;
  int enable_count_ = 0;
  int disable_count_ = 0;
  int cancel_count_ = 0;
  int active_surface_calls_ = 0;
};

struct Bench {
  explicit Bench(InputMethodAdapterKind kind)
      : adapter_holder_(std::make_unique<FakeInputMethodAdapter>(kind)),
        adapter_(adapter_holder_.get()),
        bridge_(TakeAdapter()) {}

  std::unique_ptr<AmeliaInputMethodBridge> TakeAdapter() {
    std::vector<std::unique_ptr<InputMethodAdapter>> adapters;
    adapters.push_back(std::move(adapter_holder_));
    return std::make_unique<AmeliaInputMethodBridge>(
        std::move(adapters),
        base::BindRepeating([](aura::Window* surface) {
          return ClientTokenFor(surface);
        }));
  }

  std::unique_ptr<FakeInputMethodAdapter> adapter_holder_;
  FakeInputMethodAdapter* adapter_;
  std::unique_ptr<AmeliaInputMethodBridge> bridge_;
};

TEST(AmeliaInputMethodBridgeTest, FocusChangeCancelsPreedit) {
  Bench bench(InputMethodAdapterKind::kNativeAsh);
  AmeliaInputMethodBridge* bridge = bench.bridge_.get();
  FakeInputMethodAdapter* adapter = bench.adapter_;
  aura::Window* first = SurfaceToken(1);
  aura::Window* second = SurfaceToken(2);

  bridge->Start();
  ASSERT_TRUE(bridge->composition_enabled());
  bridge->OnFocusChanged(first, nullptr);
  ASSERT_TRUE(bridge->HandlePreedit(first));
  ASSERT_TRUE(bridge->preedit_active());
  ASSERT_EQ(ClientTokenFor(first), bridge->active_client());
  const int cancels_before_focus_move = adapter->cancel_count();

  bridge->OnFocusChanged(second, first);

  EXPECT_EQ(second, bridge->active_surface());
  EXPECT_EQ(ClientTokenFor(second), bridge->active_client());
  EXPECT_FALSE(bridge->preedit_active());
  EXPECT_EQ(cancels_before_focus_move + 1, adapter->cancel_count());
  EXPECT_EQ(first, adapter->last_cancel().window);
  EXPECT_EQ(ClientTokenFor(first), adapter->last_cancel().client);
  EXPECT_FALSE(bridge->CanDeliverTo(first));
  EXPECT_TRUE(bridge->CanDeliverTo(second));
  EXPECT_EQ(second, adapter->active_surface());
}

TEST(AmeliaInputMethodBridgeTest, LockedSessionRejectsOldCommit) {
  Bench bench(InputMethodAdapterKind::kNativeAsh);
  AmeliaInputMethodBridge* bridge = bench.bridge_.get();
  FakeInputMethodAdapter* adapter = bench.adapter_;
  aura::Window* surface = SurfaceToken(1);

  bridge->Start();
  bridge->OnFocusChanged(surface, nullptr);
  ASSERT_TRUE(bridge->HandlePreedit(surface));

  bridge->SetLocked(true);

  EXPECT_TRUE(bridge->locked());
  EXPECT_FALSE(bridge->composition_enabled());
  EXPECT_FALSE(bridge->preedit_active());
  EXPECT_FALSE(bridge->CanDeliverTo(surface));
  EXPECT_FALSE(adapter->enabled());
  const int cancels_while_locked = adapter->cancel_count();
  EXPECT_GT(cancels_while_locked, 0);
  EXPECT_EQ(surface, adapter->last_cancel().window);
  EXPECT_EQ(ClientTokenFor(surface), adapter->last_cancel().client);

  EXPECT_FALSE(bridge->HandleCommit(surface));
  EXPECT_FALSE(bridge->HandlePreedit(surface));
  EXPECT_GT(adapter->cancel_count(), cancels_while_locked);

  bridge->SetLocked(false);

  EXPECT_TRUE(bridge->composition_enabled());
  EXPECT_TRUE(adapter->enabled());
  EXPECT_TRUE(bridge->HandleCommit(surface));
  EXPECT_FALSE(bridge->preedit_active());
}

TEST(AmeliaInputMethodBridgeTest, EngineDisconnectDisablesComposition) {
  Bench bench(InputMethodAdapterKind::kNativeAsh);
  AmeliaInputMethodBridge* bridge = bench.bridge_.get();
  FakeInputMethodAdapter* adapter = bench.adapter_;
  aura::Window* surface = SurfaceToken(1);

  bridge->Start();
  bridge->OnFocusChanged(surface, nullptr);
  ASSERT_TRUE(bridge->HandlePreedit(surface));

  bridge->SetEngineConnected(false);

  EXPECT_FALSE(bridge->engine_connected());
  EXPECT_FALSE(bridge->composition_enabled());
  EXPECT_FALSE(bridge->preedit_active());
  EXPECT_FALSE(adapter->enabled());
  EXPECT_GT(adapter->cancel_count(), 0);
  EXPECT_EQ(surface, adapter->last_cancel().window);
  EXPECT_EQ(ClientTokenFor(surface), adapter->last_cancel().client);
  EXPECT_FALSE(bridge->HandleCommit(surface));
  EXPECT_FALSE(bridge->preedit_active());
  EXPECT_FALSE(bridge->HandlePreedit(surface));

  bridge->SetEngineConnected(true);

  EXPECT_TRUE(bridge->engine_connected());
  EXPECT_TRUE(bridge->composition_enabled());
  EXPECT_TRUE(adapter->enabled());
  EXPECT_TRUE(bridge->HandleCommit(surface));
  EXPECT_TRUE(bridge->HandlePreedit(surface));
}

TEST(AmeliaInputMethodBridgeTest, FocusChangeCancelsLosingClientNotGainedClient) {
  Bench bench(InputMethodAdapterKind::kNativeAsh);
  AmeliaInputMethodBridge* bridge = bench.bridge_.get();
  FakeInputMethodAdapter* adapter = bench.adapter_;
  aura::Window* first = SurfaceToken(1);
  aura::Window* second = SurfaceToken(2);

  bridge->Start();
  bridge->OnFocusChanged(first, nullptr);
  ASSERT_TRUE(bridge->HandlePreedit(first));

  bridge->OnFocusChanged(second, first);

  EXPECT_EQ(first, adapter->last_cancel().window);
  EXPECT_EQ(ClientTokenFor(first), adapter->last_cancel().client);
  EXPECT_NE(ClientTokenFor(second), adapter->last_cancel().client);
}

TEST(AmeliaInputMethodBridgeTest, PreeditChangeFromWireTracksActiveSurface) {
  Bench bench(InputMethodAdapterKind::kExoWayland);
  AmeliaInputMethodBridge* bridge = bench.bridge_.get();
  FakeInputMethodAdapter* adapter = bench.adapter_;
  aura::Window* surface = SurfaceToken(1);

  bridge->Start();
  bridge->OnFocusChanged(surface, nullptr);
  const int cancels_before = adapter->cancel_count();

  bridge->OnPreeditChanged(true);

  EXPECT_TRUE(bridge->preedit_active());
  EXPECT_EQ(cancels_before, adapter->cancel_count());

  bridge->OnPreeditChanged(false);

  EXPECT_FALSE(bridge->preedit_active());
  EXPECT_EQ(cancels_before, adapter->cancel_count());
}

TEST(AmeliaInputMethodBridgeTest, PreeditChangeFromWireWithoutFocusIsRejected) {
  Bench bench(InputMethodAdapterKind::kExoWayland);
  AmeliaInputMethodBridge* bridge = bench.bridge_.get();
  FakeInputMethodAdapter* adapter = bench.adapter_;

  bridge->Start();

  bridge->OnPreeditChanged(true);

  EXPECT_FALSE(bridge->preedit_active());
  EXPECT_GT(adapter->cancel_count(), 0);
}

TEST(AmeliaInputMethodBridgeTest, StaleSurfaceCommitIsRejectedAfterFocusMove) {
  Bench bench(InputMethodAdapterKind::kNativeAsh);
  AmeliaInputMethodBridge* bridge = bench.bridge_.get();
  FakeInputMethodAdapter* adapter = bench.adapter_;
  aura::Window* first = SurfaceToken(1);
  aura::Window* second = SurfaceToken(2);

  bridge->Start();
  bridge->OnFocusChanged(first, nullptr);
  bridge->OnFocusChanged(second, first);

  EXPECT_FALSE(bridge->HandleCommit(first));
  EXPECT_FALSE(bridge->HandlePreedit(first));
  EXPECT_TRUE(bridge->HandleCommit(second));
  EXPECT_TRUE(bridge->HandlePreedit(second));
}

TEST(AmeliaInputMethodBridgeTest, CommitWithoutActiveSurfaceIsRejected) {
  Bench bench(InputMethodAdapterKind::kNativeAsh);
  AmeliaInputMethodBridge* bridge = bench.bridge_.get();
  FakeInputMethodAdapter* adapter = bench.adapter_;
  aura::Window* surface = SurfaceToken(1);

  bridge->Start();
  ASSERT_EQ(nullptr, bridge->active_surface());

  EXPECT_FALSE(bridge->CanDeliverTo(surface));
  EXPECT_FALSE(bridge->HandleCommit(surface));
  EXPECT_FALSE(bridge->HandleCommit(nullptr));

  bridge->SetActiveSurface(surface);

  EXPECT_TRUE(bridge->HandleCommit(surface));
}

TEST(AmeliaInputMethodBridgeTest, SameSurfaceFocusEventKeepsPreedit) {
  Bench bench(InputMethodAdapterKind::kNativeAsh);
  AmeliaInputMethodBridge* bridge = bench.bridge_.get();
  FakeInputMethodAdapter* adapter = bench.adapter_;
  aura::Window* surface = SurfaceToken(1);

  bridge->Start();
  bridge->OnFocusChanged(surface, nullptr);
  ASSERT_TRUE(bridge->HandlePreedit(surface));
  const int cancels_before = adapter->cancel_count();

  bridge->OnFocusChanged(surface, nullptr);

  EXPECT_TRUE(bridge->preedit_active());
  EXPECT_EQ(cancels_before, adapter->cancel_count());
  EXPECT_TRUE(bridge->CanDeliverTo(surface));
}

TEST(AmeliaInputMethodBridgeTest, FocusLossWithoutGainCancelsPreedit) {
  Bench bench(InputMethodAdapterKind::kNativeAsh);
  AmeliaInputMethodBridge* bridge = bench.bridge_.get();
  FakeInputMethodAdapter* adapter = bench.adapter_;
  aura::Window* surface = SurfaceToken(1);

  bridge->Start();
  bridge->OnFocusChanged(surface, nullptr);
  ASSERT_TRUE(bridge->HandlePreedit(surface));

  bridge->OnFocusChanged(nullptr, surface);

  EXPECT_EQ(nullptr, bridge->active_surface());
  EXPECT_EQ(nullptr, bridge->active_client());
  EXPECT_FALSE(bridge->preedit_active());
  EXPECT_GT(adapter->cancel_count(), 0);
  EXPECT_EQ(surface, adapter->last_cancel().window);
  EXPECT_EQ(ClientTokenFor(surface), adapter->last_cancel().client);
  EXPECT_FALSE(bridge->CanDeliverTo(surface));
}

TEST(AmeliaInputMethodBridgeTest, StartEnablesCompositionForEveryAdapter) {
  Bench bench(InputMethodAdapterKind::kExoWayland);
  AmeliaInputMethodBridge* bridge = bench.bridge_.get();
  FakeInputMethodAdapter* adapter = bench.adapter_;

  EXPECT_FALSE(bridge->started());
  bridge->Start();

  EXPECT_TRUE(bridge->started());
  EXPECT_EQ(1, adapter->start_count());
  EXPECT_TRUE(adapter->started());
  EXPECT_TRUE(adapter->enabled());
  EXPECT_EQ(1, adapter->enable_count());

  bridge->Start();

  EXPECT_EQ(1, adapter->start_count());
  EXPECT_EQ(1, adapter->enable_count());
}

TEST(AmeliaInputMethodBridgeTest, StopCancelsPreeditAndDisablesAdapter) {
  Bench bench(InputMethodAdapterKind::kExoWayland);
  AmeliaInputMethodBridge* bridge = bench.bridge_.get();
  FakeInputMethodAdapter* adapter = bench.adapter_;
  aura::Window* surface = SurfaceToken(1);

  bridge->Start();
  bridge->OnFocusChanged(surface, nullptr);
  ASSERT_TRUE(bridge->HandlePreedit(surface));

  bridge->Stop();

  EXPECT_FALSE(bridge->started());
  EXPECT_EQ(1, adapter->stop_count());
  EXPECT_FALSE(adapter->started());
  EXPECT_FALSE(adapter->enabled());
  EXPECT_FALSE(bridge->preedit_active());
  EXPECT_EQ(nullptr, bridge->active_surface());
  EXPECT_EQ(nullptr, bridge->active_client());
  EXPECT_GT(adapter->cancel_count(), 0);
  EXPECT_FALSE(bridge->CanDeliverTo(surface));

  bridge->Stop();

  EXPECT_EQ(1, adapter->stop_count());
}

TEST(AmeliaInputMethodBridgeTest, LockedBeforeStartKeepsCompositionDisabled) {
  Bench bench(InputMethodAdapterKind::kNativeAsh);
  AmeliaInputMethodBridge* bridge = bench.bridge_.get();
  FakeInputMethodAdapter* adapter = bench.adapter_;
  aura::Window* surface = SurfaceToken(1);

  bridge->SetLocked(true);
  bridge->Start();

  EXPECT_TRUE(bridge->started());
  EXPECT_FALSE(bridge->composition_enabled());
  EXPECT_FALSE(adapter->enabled());
  EXPECT_FALSE(bridge->CanDeliverTo(surface));

  bridge->SetLocked(false);

  EXPECT_TRUE(bridge->composition_enabled());
  EXPECT_TRUE(adapter->enabled());
}

TEST(AmeliaInputMethodBridgeTest, DefaultBridgeSeparatesNativeAndExoAdapters) {
  std::unique_ptr<AmeliaInputMethodBridge> bridge =
      AmeliaInputMethodBridge::CreateDefault(nullptr);

  std::vector<InputMethodAdapter*> native =
      bridge->adapters(InputMethodAdapterKind::kNativeAsh);
  std::vector<InputMethodAdapter*> exo =
      bridge->adapters(InputMethodAdapterKind::kExoWayland);

  ASSERT_EQ(1u, native.size());
  ASSERT_EQ(1u, exo.size());
  EXPECT_NE(native[0], exo[0]);
  EXPECT_EQ(InputMethodAdapterKind::kNativeAsh, native[0]->kind());
  EXPECT_EQ(InputMethodAdapterKind::kExoWayland, exo[0]->kind());
  EXPECT_EQ(2u, native.size() + exo.size());
}

}

}
