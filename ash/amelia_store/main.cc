// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <cstdlib>
#include <memory>
#include <string>

#include "ash/amelia_shell/amelia_context_factory.h"
#include "ash/amelia_store/store_window.h"
#include "ash/constants/ash_paths.h"
#include "ash/style/ash_color_mixer.h"
#include "ash/style/typography.h"
#include "base/at_exit.h"
#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/i18n/icu_util.h"
#include "base/path_service.h"
#include "base/run_loop.h"
#include "base/task/single_thread_task_executor.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "base/threading/thread.h"
#include "mojo/core/embedder/embedder.h"
#include "mojo/core/embedder/scoped_ipc_support.h"
#include "ui/accessibility/platform/ax_platform.h"
#include "ui/aura/client/focus_client.h"
#include "ui/aura/env.h"
#include "ui/aura/window.h"
#include "ui/aura/window_tree_host.h"
#include "ui/aura/window_tree_host_observer.h"
#include "ui/base/resource/resource_bundle.h"
#include "ui/base/ui_base_paths.h"
#include "ui/color/color_provider_manager.h"
#include "ui/display/display.h"
#include "ui/display/screen.h"
#include "ui/display/screen_base.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/ozone/public/ozone_platform.h"
#include "ui/platform_window/platform_window_init_properties.h"
#include "ui/views/layout/layout_provider.h"
#include "ui/views/views_delegate.h"
#include "ui/views/widget/widget.h"
#include "ui/wm/core/base_focus_rules.h"
#include "ui/wm/core/focus_controller.h"
#include "ui/wm/core/wm_state.h"
#include "ui/wm/public/activation_client.h"

namespace {

class StoreViewsDelegate final : public views::ViewsDelegate {
 public:
  StoreViewsDelegate() = default;
  ~StoreViewsDelegate() override = default;
};

class StoreAXPlatformDelegate final : public ui::AXPlatform::Delegate {
 public:
  ui::AXMode GetAccessibilityMode() override { return ui::AXMode(); }
};

class StoreFocusRules final : public wm::BaseFocusRules {
 public:
  StoreFocusRules() = default;
  ~StoreFocusRules() override = default;
  bool SupportsChildActivation(const aura::Window* window) const override {
    return true;
  }
};

class HostCloseObserver final : public aura::WindowTreeHostObserver {
 public:
  explicit HostCloseObserver(base::RepeatingClosure quit)
      : quit_(std::move(quit)) {}
  void OnHostCloseRequested(aura::WindowTreeHost* host) override {
    quit_.Run();
  }

 private:
  base::RepeatingClosure quit_;
};

base::FilePath ResolvePakPath() {
  base::FilePath exe_dir;
  if (base::PathService::Get(base::DIR_EXE, &exe_dir)) {
    base::FilePath candidate = exe_dir.Append("amelia_shell_100_percent.pak");
    if (base::PathExists(candidate)) {
      return candidate;
    }
  }
  return base::FilePath("/usr/lib/amelia-shell/amelia_shell_100_percent.pak");
}

}  // namespace

int main(int argc, char* argv[]) {
  base::AtExitManager at_exit;
  base::CommandLine::Init(argc, argv);
  base::CommandLine* cmd = base::CommandLine::ForCurrentProcess();

  ash::amelia::ScopedAmeliaDiscardableMemoryAllocator discardable_allocator;

  mojo::core::InitFeatures();
  mojo::core::Init();

  base::SingleThreadTaskExecutor main_task_executor(base::MessagePumpType::UI);
  base::Thread io_thread("AmeliaStoreIO");
  CHECK(io_thread.StartWithOptions(
      base::Thread::Options(base::MessagePumpType::IO, 0)));
  mojo::core::ScopedIPCSupport ipc_support(
      main_task_executor.task_runner(),
      mojo::core::ScopedIPCSupport::ShutdownPolicy::CLEAN);
  base::ThreadPoolInstance::CreateAndStartWithDefaultParams("amelia-store-ui");

  CHECK(base::i18n::InitializeICU());
  ash::RegisterPathProvider();
  ui::RegisterPathProvider();
  ui::ResourceBundle::InitSharedInstanceWithPakPath(ResolvePakPath());

  if (!cmd->HasSwitch("ozone-platform")) {
    const char* x11_env = std::getenv("DISPLAY");
    if (x11_env && *x11_env) {
      cmd->AppendSwitchASCII("ozone-platform", "x11");
    } else {
      cmd->AppendSwitchASCII("ozone-platform", "drm");
    }
  }

  ui::OzonePlatform::InitParams ozone_params;
  ozone_params.single_process = true;
  ui::OzonePlatform::InitializeForUI(ozone_params);

  base::RunLoop run_loop;
  ui::OzonePlatform::GetInstance()->PostCreateMainMessageLoop(
      run_loop.QuitWhenIdleClosure(), main_task_executor.task_runner());

  auto wm_state = std::make_unique<wm::WMState>();
  auto screen = std::make_unique<display::ScreenBase>();
  screen->display_list().AddDisplay(
      display::Display(1, gfx::Rect(0, 0, 1920, 1080)),
      display::DisplayList::Type::PRIMARY);
  display::Screen::SetScreenInstance(screen.get());

  auto env = aura::Env::CreateInstance();
  auto context_factory = std::make_unique<ash::amelia::AmeliaContextFactory>();
  context_factory->Initialize();
  env->set_context_factory(context_factory.get());

  ui::ColorProviderManager::Get().AppendColorProviderInitializer(
      base::BindRepeating(ash::AddCrosStylesColorMixer));
  ui::ColorProviderManager::Get().AppendColorProviderInitializer(
      base::BindRepeating(ash::AddAshColorMixer));

  auto views_delegate = std::make_unique<StoreViewsDelegate>();
  auto layout_provider = std::make_unique<views::LayoutProvider>();
  StoreAXPlatformDelegate ax_platform_delegate;
  auto ax_platform = std::make_unique<ui::AXPlatform>(ax_platform_delegate);

  ui::PlatformWindowInitProperties win_props(gfx::Rect(120, 80, 1160, 740));
  auto host = aura::WindowTreeHost::Create(std::move(win_props));
  host->InitHost();

  auto focus_controller =
      std::make_unique<wm::FocusController>(new StoreFocusRules());
  aura::client::SetFocusClient(host->window(), focus_controller.get());
  wm::SetActivationClient(host->window(), focus_controller.get());
  host->window()->AddPreTargetHandler(focus_controller.get());
  host->Show();

  std::string initial_app_id = cmd->GetSwitchValueASCII("app");
  auto* delegate = new ash::amelia_store::AmeliaStoreView(initial_app_id);

  HostCloseObserver close_observer(run_loop.QuitClosure());
  host->AddObserver(&close_observer);

  views::Widget* widget = new views::Widget();
  views::Widget::InitParams params(
      views::Widget::InitParams::NATIVE_WIDGET_OWNS_WIDGET,
      views::Widget::InitParams::TYPE_WINDOW_FRAMELESS);
  params.delegate = delegate;
  params.parent = host->window();
  params.bounds = gfx::Rect(0, 0, 1160, 740);
  widget->Init(std::move(params));
  widget->Show();

  run_loop.Run();
  host->RemoveObserver(&close_observer);
  host->window()->RemovePreTargetHandler(focus_controller.get());
  wm::SetActivationClient(host->window(), nullptr);
  aura::client::SetFocusClient(host->window(), nullptr);
  host.reset();
  base::RunLoop().RunUntilIdle();
  focus_controller.reset();
  layout_provider.reset();
  views_delegate.reset();
  ax_platform.reset();
  env->set_context_factory(nullptr);
  context_factory.reset();
  env.reset();
  display::Screen::SetScreenInstance(nullptr);
  screen.reset();
  wm_state.reset();
  ui::OzonePlatform::GetInstance()->PostMainMessageLoopRun();
  return 0;
}
