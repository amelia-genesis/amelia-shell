// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef ASH_AMELIA_SHELL_AMELIA_CONTEXT_FACTORY_H_
#define ASH_AMELIA_SHELL_AMELIA_CONTEXT_FACTORY_H_

#include <stdint.h>

#include <memory>
#include <unordered_map>

#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "cc/raster/single_thread_task_graph_runner.h"
#include "components/viz/common/frame_sinks/copy_output_request.h"
#include "components/viz/common/quads/compositor_frame.h"
#include "components/viz/common/resources/resource_id.h"
#include "components/viz/common/surfaces/frame_sink_id.h"
#include "components/viz/common/surfaces/local_surface_id.h"
#include "components/viz/common/surfaces/subtree_capture_id.h"
#include "components/viz/common/surfaces/surface_id.h"
#include "components/viz/host/host_frame_sink_manager.h"
#include "gpu/command_buffer/service/memory_tracking.h"
#include "gpu/command_buffer/service/scheduler.h"
#include "gpu/command_buffer/service/shared_image/shared_image_manager.h"
#include "gpu/command_buffer/service/sync_point_manager.h"
#include "mojo/public/cpp/bindings/receiver.h"
#include "services/viz/privileged/mojom/compositing/frame_sink_manager.mojom.h"
#include "ui/compositor/compositor.h"
#include "ui/gfx/native_ui_types.h"

class SkCanvas;
class SkImage;

namespace gpu {
class CommandBufferDirect;
class GpuInit;
class SharedContextState;
class SharedImageInterfaceInProcess;
class TransferBuffer;
namespace raster {
class RasterCmdHelper;
class RasterDecoder;
class RasterImplementation;
}  // namespace raster
}  // namespace gpu

namespace gfx {
class Vector2d;
}

namespace ui {
class SurfaceOzoneCanvas;
}

namespace viz {
class DelayBasedBeginFrameSource;
class CompositorRenderPass;
}  // namespace viz

namespace ash::amelia {

class ScopedAmeliaDiscardableMemoryAllocator {
 public:
  ScopedAmeliaDiscardableMemoryAllocator();
  ScopedAmeliaDiscardableMemoryAllocator(
      const ScopedAmeliaDiscardableMemoryAllocator&) = delete;
  ScopedAmeliaDiscardableMemoryAllocator& operator=(
      const ScopedAmeliaDiscardableMemoryAllocator&) = delete;
  ~ScopedAmeliaDiscardableMemoryAllocator();

 private:
  class Impl;
  std::unique_ptr<Impl> impl_;
};

// In-process ui::ContextFactory and lightweight software/Skia compositor
// backing both Ash ui::Compositor (root) and Exo SurfaceTreeHost (child) sinks.
// shortcut: software-rasterizes viz::CompositorFrames instead of full
// //components/viz/service; upgrade if hardware GPU overlay / Graphite is needed.
class AmeliaContextFactory final : public ui::ContextFactory,
                                   public viz::mojom::FrameSinkManager {
 public:
  AmeliaContextFactory();
  AmeliaContextFactory(const AmeliaContextFactory&) = delete;
  AmeliaContextFactory& operator=(const AmeliaContextFactory&) = delete;
  ~AmeliaContextFactory() override;

  // Initializes GPU service primitives, SharedImageManager, and
  // HostFrameSinkManager. Safe to call once on the UI thread.
  void Initialize();

  // Draws a submitted frame from a child sink or triggers root repaint.
  void StoreChildSurfaceFrame(const viz::SurfaceId& surface_id,
                              viz::CompositorFrame frame);
  void RemoveChildSink(const viz::FrameSinkId& frame_sink_id);

  // Renders |frame| onto |canvas| resolving child SurfaceDrawQuads and
  // SharedImages from |shared_image_manager_| and fulfills any CopyOutputRequests.
  struct GpuFrameContext;

  void RenderFrameToCanvas(viz::CompositorFrame& frame,
                           SkCanvas* canvas,
                           const viz::FrameSinkId& frame_sink_id,
                           GpuFrameContext* gpu_ctx = nullptr);

  gpu::SharedImageInterfaceInProcess* shared_image_interface() const {
    return shared_image_interface_.get();
  }
  gpu::SharedImageManager* shared_image_manager() {
    return &shared_image_manager_;
  }
  gpu::MemoryTypeTracker* memory_tracker() { return &memory_tracker_; }
  gpu::SharedContextState* shared_context_state() const {
    return shared_context_state_.get();
  }
  bool CanCompositeOnGpu() const;
  viz::DelayBasedBeginFrameSource* begin_frame_source() const {
    return begin_frame_source_.get();
  }
  void FlushGpuWork();

  uint64_t presented_frame_count() const;
  uint64_t missed_presentation_deadline_count() const;

  // ui::ContextFactory:
  void CreateLayerTreeFrameSink(
      base::WeakPtr<ui::Compositor> compositor) override;
  scoped_refptr<viz::RasterContextProvider>
  SharedMainThreadRasterContextProvider() override;
  void RemoveCompositor(ui::Compositor* compositor) override;
  cc::TaskGraphRunner* GetTaskGraphRunner() override;
  viz::FrameSinkId AllocateFrameSinkId() override;
  viz::SubtreeCaptureId AllocateSubtreeCaptureId() override;
  viz::HostFrameSinkManager* GetHostFrameSinkManager() override;

 private:
  class GpuControlImpl;
  class ChildFrameSink;
  class RootFrameSink;
  class RasterContextProviderImpl;
  class SoftwareContextSupport;
  class SoftwareRasterInterface;
  class SyncTaskSequence;
  class PresentationRecorder;

  void InitSharedMainThreadRasterContext();
  sk_sp<SkImage> ResolveResourceImage(const viz::TransferableResource& resource,
                                      bool force_opaque = false,
                                      GpuFrameContext* gpu_ctx = nullptr);
  void RenderPassToCanvas(
      const viz::CompositorFrame& frame,
      viz::CompositorRenderPass& pass,
      const std::unordered_map<uint64_t, viz::CompositorRenderPass*>&
          passes_by_id,
      const std::unordered_map<viz::ResourceId,
                               const viz::TransferableResource*>& resources,
      SkCanvas* canvas,
      int depth,
      GpuFrameContext* gpu_ctx);
  void FulfillPassCopyRequests(viz::CompositorRenderPass& pass,
                               SkCanvas* canvas,
                               const gfx::Vector2d& surface_origin);
  void ScheduleRootRedraws();
  void AttachPendingCopyRequests(const viz::FrameSinkId& frame_sink_id,
                                viz::CompositorRenderPass& pass);
  void FailPendingCopyRequests(const viz::FrameSinkId& frame_sink_id);

  struct ChildSurfaceState {
    viz::LocalSurfaceId latest_local_id;
    viz::CompositorFrame frame;
  };

  struct FrameSinkIdHash {
    size_t operator()(const viz::FrameSinkId& id) const {
      return id.hash();
    }
  };

  // viz::mojom::FrameSinkManager:
  void RegisterFrameSinkId(const viz::FrameSinkId& frame_sink_id,
                           bool report_activation) override;
  void InvalidateFrameSinkId(const viz::FrameSinkId& frame_sink_id,
                             InvalidateFrameSinkIdCallback callback) override;
  void RequestNonEmptyFrameNotification(
      const viz::FrameSinkId& frame_sink_id) override;
  void CancelNonEmptyFrameNotification(
      const viz::FrameSinkId& frame_sink_id) override;
  void SetFrameSinkDebugLabel(const viz::FrameSinkId& frame_sink_id,
                              const std::string& debug_label) override;
  void CreateRootCompositorFrameSink(
      viz::mojom::RootCompositorFrameSinkParamsPtr params) override;
  void CreateFrameSinkBundle(
      const viz::FrameSinkBundleId& bundle_id,
      mojo::PendingReceiver<viz::mojom::FrameSinkBundle> receiver,
      mojo::PendingRemote<viz::mojom::FrameSinkBundleClient> client) override;
  void CreateCompositorFrameSink(
      const viz::FrameSinkId& frame_sink_id,
      const std::optional<viz::FrameSinkBundleId>& bundle_id,
      mojo::PendingReceiver<viz::mojom::CompositorFrameSink>
          compositor_frame_sink,
      mojo::PendingRemote<viz::mojom::CompositorFrameSinkClient>
          compositor_frame_sink_client,
      input::mojom::RenderInputRouterConfigPtr config) override;
  void DestroyCompositorFrameSink(
      const viz::FrameSinkId& frame_sink_id,
      DestroyCompositorFrameSinkCallback callback) override;
  void RegisterFrameSinkHierarchy(
      const viz::FrameSinkId& parent_frame_sink_id,
      const viz::FrameSinkId& child_frame_sink_id) override;
  void UnregisterFrameSinkHierarchy(
      const viz::FrameSinkId& parent_frame_sink_id,
      const viz::FrameSinkId& child_frame_sink_id) override;
  void AddVideoDetectorObserver(
      mojo::PendingRemote<viz::mojom::VideoDetectorObserver> observer)
      override;
  void CreateVideoCapturer(
      mojo::PendingReceiver<viz::mojom::FrameSinkVideoCapturer> receiver,
      uint32_t capture_version_source) override;
  void EvictSurfaces(const std::vector<viz::SurfaceId>& surface_ids) override;
  void Throttle(const std::vector<viz::FrameSinkId>& frame_sink_ids,
                base::TimeDelta interval) override;
  void StartThrottlingAllFrameSinks(base::TimeDelta interval) override;
  void StopThrottlingAllFrameSinks() override;
  void RequestCopyOfOutput(const viz::SurfaceId& surface_id,
                           std::unique_ptr<viz::CopyOutputRequest> request,
                           bool capture_exact_surface_id,
                           base::TimeDelta timeout) override;
  void UpdateDebugRendererSettings(
      const viz::DebugRendererSettings& debug_settings) override;
  void ClearUnclaimedViewTransitionResources(
      const blink::ViewTransitionToken& transition_token) override;
  void CreateMetricsRecorderForTest(
      mojo::PendingReceiver<viz::mojom::FrameSinksMetricsRecorder> receiver)
      override;
  void EnableFrameSinkManagerTestApi(
      mojo::PendingReceiver<viz::mojom::FrameSinkManagerTestApi> receiver)
      override;
  void SetupRendererInputRouterDelegateRegistry(
      mojo::PendingReceiver<viz::mojom::RendererInputRouterDelegateRegistry>
          receiver) override;
  void NotifyRendererBlockStateChanged(
      bool blocked,
      const std::vector<viz::FrameSinkId>& render_input_routers) override;
  void RequestInputBack() override;

  cc::SingleThreadTaskGraphRunner task_graph_runner_;
  gpu::SyncPointManager sync_point_manager_;
  std::unique_ptr<gpu::Scheduler> scheduler_;
  gpu::SharedImageManager shared_image_manager_;
  gpu::MemoryTypeTracker memory_tracker_{nullptr};
  scoped_refptr<gpu::SharedImageInterfaceInProcess> shared_image_interface_;
  raw_ptr<SyncTaskSequence> sync_task_sequence_ = nullptr;

  std::unique_ptr<gpu::GpuInit> gpu_init_;
  scoped_refptr<gpu::SharedContextState> shared_context_state_;
  std::unique_ptr<gpu::CommandBufferDirect> command_buffer_;
  std::unique_ptr<gpu::raster::RasterDecoder> raster_decoder_;
  std::unique_ptr<gpu::raster::RasterCmdHelper> raster_helper_;
  std::unique_ptr<gpu::TransferBuffer> transfer_buffer_;
  std::unique_ptr<GpuControlImpl> gpu_control_;
  std::unique_ptr<gpu::raster::RasterImplementation> raster_implementation_;
  std::unique_ptr<SoftwareContextSupport> software_context_support_;
  std::unique_ptr<SoftwareRasterInterface> software_raster_interface_;
  scoped_refptr<RasterContextProviderImpl> raster_context_provider_;
  std::unique_ptr<PresentationRecorder> presentation_recorder_;

  viz::HostFrameSinkManager host_frame_sink_manager_;
  mojo::Receiver<viz::mojom::FrameSinkManager> manager_receiver_{this};
  std::unique_ptr<viz::DelayBasedBeginFrameSource> begin_frame_source_;

  uint32_t next_sink_id_ = 1;
  bool flushing_gpu_work_ = false;

  std::unordered_map<viz::FrameSinkId, ChildSurfaceState, FrameSinkIdHash>
      child_surfaces_;
  std::unordered_map<viz::FrameSinkId,
                     std::unique_ptr<ChildFrameSink>,
                     FrameSinkIdHash>
      child_sinks_;
  std::unordered_map<ui::Compositor*, raw_ptr<RootFrameSink>> root_sinks_;
  std::unordered_map<viz::FrameSinkId,
                     std::vector<std::unique_ptr<viz::CopyOutputRequest>>,
                     FrameSinkIdHash>
      pending_copy_requests_;

  base::WeakPtrFactory<AmeliaContextFactory> weak_factory_{this};
};

}  // namespace ash::amelia

#endif  // ASH_AMELIA_SHELL_AMELIA_CONTEXT_FACTORY_H_
