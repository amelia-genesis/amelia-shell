// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <cstdlib>
#include <memory>
#include <string>

#include "ash/amelia_shell/amelia_context_factory.h"
#include "ash/amelia_store/store_window.h"
#include "ash/constants/ash_paths.h"
#include "ash/style/ash_color_provider_source.h"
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
#include "ui/aura/env.h"
#include "ui/base/resource/resource_bundle.h"
#include "ui/base/ui_base_paths.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/ozone/public/ozone_platform.h"
#include "ui/views/views_delegate.h"
#include "ui/views/widget/desktop_aura/desktop_screen.h"
#include "ui/views/widget/widget.h"

namespace {

class StoreViewsDelegate final : public views::ViewsDelegate {
 public:
  StoreViewsDelegate() = default;
  ~StoreViewsDelegate() override = default;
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
    const char* wayland_env = std::getenv("WAYLAND_DISPLAY");
    const char* x11_env = std::getenv("DISPLAY");
    if (wayland_env && *wayland_env) {
      cmd->AppendSwitchASCII("ozone-platform", "wayland");
    } else if (x11_env && *x11_env) {
      cmd->AppendSwitchASCII("ozone-platform", "x11");
    }
  }

  ui::OzonePlatform::InitParams ozone_params;
  ozone_params.single_process = true;
  ui::OzonePlatform::InitializeForUI(ozone_params);

  auto env = aura::Env::CreateInstance();
  auto context_factory = std::make_unique<ash::amelia::AmeliaContextFactory>();
  context_factory->Initialize();
  env->set_context_factory(context_factory.get());

  auto screen = views::CreateDesktopScreen();
  auto color_provider_source = std::make_unique<ash::AshColorProviderSource>();
  auto views_delegate = std::make_unique<StoreViewsDelegate>();

  std::string initial_app_id = cmd->GetSwitchValueASCII("app");
  auto* delegate = new ash::amelia_store::AmeliaStoreView(initial_app_id);

  base::RunLoop run_loop;
  views::Widget* widget = new views::Widget();
  views::Widget::InitParams params(
      views::Widget::InitParams::NATIVE_WIDGET_OWNS_WIDGET,
      views::Widget::InitParams::TYPE_WINDOW);
  params.delegate = delegate;
  params.bounds = gfx::Rect(120, 80, 1160, 740);
  widget->Init(std::move(params));

  base::RepeatingClosure quit = run_loop.QuitClosure();
  delegate->RegisterWindowClosingCallback(quit);
  widget->Show();

  run_loop.Run();
  return 0;
}
