// Copyright 2026 The Amelia Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "ash/amelia_shell/amelia_context_factory.h"

#include <GLES2/gl2.h>
#include <GLES2/gl2extchromium.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <map>
#include <memory>
#include <utility>
#include <vector>

#include "base/memory/discardable_memory.h"
#include "base/memory/discardable_memory_allocator.h"
#include "base/trace_event/memory_allocator_dump.h"
#include "base/trace_event/process_memory_dump.h"
#include "base/trace_event/trace_event.h"

#include "base/auto_reset.h"
#include "base/command_line.h"
#include "base/compiler_specific.h"
#include "base/containers/span.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/notimplemented.h"
#include "base/observer_list.h"
#include "base/synchronization/lock.h"
#include "base/task/bind_post_task.h"
#include "base/task/single_thread_task_runner.h"
#include "base/threading/simple_thread.h"
#include "base/time/time.h"
#include "base/token.h"
#include "cc/paint/paint_filter.h"
#include "cc/paint/render_surface_filters.h"
#include "cc/trees/layer_tree_frame_sink.h"
#include "cc/trees/layer_tree_frame_sink_client.h"
#include "components/viz/common/frame_sinks/begin_frame_args.h"
#include "components/viz/common/frame_sinks/begin_frame_source.h"
#include "components/viz/common/frame_sinks/copy_output_request.h"
#include "components/viz/common/frame_sinks/copy_output_result.h"
#include "components/viz/common/frame_sinks/delay_based_time_source.h"
#include "components/viz/common/frame_timing_details.h"
#include "components/viz/common/frame_timing_details_map.h"
#include "components/viz/common/gpu/context_cache_controller.h"
#include "components/viz/common/gpu/context_lost_observer.h"
#include "components/viz/common/gpu/raster_context_provider.h"
#include "components/viz/common/quads/compositor_render_pass.h"
#include "components/viz/common/quads/compositor_render_pass_draw_quad.h"
#include "components/viz/common/quads/draw_quad.h"
#include "components/viz/common/quads/solid_color_draw_quad.h"
#include "components/viz/common/quads/surface_draw_quad.h"
#include "components/viz/common/quads/texture_draw_quad.h"
#include "components/viz/common/quads/tile_draw_quad.h"
#include "components/viz/common/resources/shared_image_format_utils.h"
#include "components/viz/common/resources/returned_resource.h"
#include "components/viz/common/resources/transferable_resource.h"
#include "gpu/command_buffer/client/client_shared_image.h"
#include "gpu/command_buffer/client/context_support.h"
#include "gpu/command_buffer/client/gpu_control.h"
#include "gpu/command_buffer/client/raster_cmd_helper.h"
#include "gpu/command_buffer/client/raster_implementation.h"
#include "gpu/command_buffer/client/raster_interface.h"
#include "gpu/command_buffer/client/shared_memory_limits.h"
#include "gpu/command_buffer/client/transfer_buffer.h"
#include "gpu/command_buffer/common/capabilities.h"
#include "gpu/command_buffer/common/context_result.h"
#include "gpu/command_buffer/common/shared_image_usage.h"
#include "gpu/command_buffer/common/sync_token.h"
#include "gpu/command_buffer/service/command_buffer_direct.h"
#include "gpu/command_buffer/service/display_compositor_memory_and_task_controller_on_gpu.h"
#include "gpu/command_buffer/service/raster_decoder.h"
#include "gpu/command_buffer/service/scheduler.h"
#include "gpu/command_buffer/service/sequence_id.h"
#include "gpu/command_buffer/service/shared_context_state.h"
#include "gpu/command_buffer/service/shared_image_interface_in_process.h"
#include "gpu/command_buffer/service/shared_image/shared_image_representation.h"
#include "gpu/command_buffer/service/single_task_sequence.h"
#include "gpu/command_buffer/service/sync_point_manager.h"
#include "gpu/command_buffer/service/task_graph.h"
#include "gpu/config/gpu_driver_bug_workarounds.h"
#include "gpu/config/gpu_feature_info.h"
#include "gpu/config/gpu_preferences.h"
#include "gpu/ipc/service/gpu_init.h"
#include "mojo/public/cpp/bindings/pending_remote.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "services/viz/privileged/mojom/compositing/display_private.mojom.h"
#include "services/viz/public/mojom/compositing/compositor_frame_sink.mojom.h"
#include "third_party/skia/include/core/SkBitmap.h"
#include "third_party/skia/include/core/SkCanvas.h"
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkImage.h"
#include "third_party/skia/include/core/SkImageInfo.h"
#include "third_party/skia/include/core/SkPaint.h"
#include "third_party/skia/include/core/SkPixmap.h"
#include "third_party/skia/include/core/SkRect.h"
#include "third_party/skia/include/core/SkRRect.h"
#include "third_party/skia/include/core/SkSurface.h"
#include "third_party/skia/include/gpu/GpuTypes.h"
#include "third_party/skia/include/gpu/ganesh/GrBackendSemaphore.h"
#include "third_party/skia/include/gpu/ganesh/GrDirectContext.h"
#include "third_party/skia/include/private/chromium/GrPromiseImageTexture.h"
#include "third_party/skia/include/gpu/ganesh/SkImageGanesh.h"
#include "third_party/skia/include/gpu/ganesh/SkSurfaceGanesh.h"
#include "ui/compositor/compositor.h"
#include "ui/gfx/buffer_types.h"
#include "ui/gfx/frame_data.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rect_f.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/geometry/skia_conversions.h"
#include "ui/gfx/gpu_fence.h"
#include "ui/gfx/overlay_plane_data.h"
#include "ui/gfx/overlay_priority_hint.h"
#include "ui/gfx/overlay_transform.h"
#include "ui/gfx/presentation_feedback.h"
#include "ui/gfx/swap_result.h"
#include "ui/gl/gl_context.h"
#include "ui/gl/gl_display.h"
#include "ui/gl/gl_implementation.h"
#include "ui/gl/gl_share_group.h"
#include "ui/gl/gl_surface.h"
#include "ui/gl/gl_surface_egl.h"
#include "ui/gl/gl_utils.h"
#include "ui/gl/init/gl_factory.h"
#include "ui/gl/presenter.h"
#include "ui/ozone/public/ozone_platform.h"
#include "ui/ozone/public/surface_factory_ozone.h"
#include "ui/ozone/public/surface_ozone_canvas.h"

#if defined(AMELIA_OZONE_X11)
#include "ui/base/x/x11_software_bitmap_presenter.h"
#include "ui/gfx/vsync_provider.h"
#include "ui/gfx/x/connection.h"
#endif

namespace ash::amelia {
namespace {

constexpr uint32_t kClientId = 1;
constexpr int kMaxSurfaceRecursionDepth = 8;

SkPixmap ReinterpretBgrxPixmapIfNeeded(const SkPixmap& pm,
                                       viz::SharedImageFormat format) {
  if (format == viz::SinglePlaneFormat::kBGRX_8888 &&
      pm.colorType() == kRGB_888x_SkColorType) {
    return SkPixmap(SkImageInfo::Make(pm.width(), pm.height(),
                                      kBGRA_8888_SkColorType,
                                      kOpaque_SkAlphaType,
                                      pm.refColorSpace()),
                    pm.addr(), pm.rowBytes());
  }
  return pm;
}

}  // namespace

struct AmeliaContextFactory::GpuFrameContext {
  struct Entry {
    std::unique_ptr<gpu::SkiaImageRepresentation> rep;
    std::unique_ptr<gpu::SkiaImageRepresentation::ScopedReadAccess> access;
    sk_sp<SkImage> image;
    sk_sp<SkImage> opaque_image;
  };

  std::map<gpu::Mailbox, Entry> entries;
  std::vector<GrBackendSemaphore> end_semaphores;
};

class AmeliaContextFactory::GpuControlImpl final : public gpu::GpuControl {
 public:
  GpuControlImpl(AmeliaContextFactory* owner,
                 gpu::CommandBufferDirect* cmd_buf,
                 gpu::raster::RasterDecoder* decoder,
                 gpu::CommandBufferId command_buffer_id)
      : owner_(owner),
        cmd_buf_(cmd_buf),
        command_buffer_id_(command_buffer_id),
        capabilities_(decoder ? decoder->GetCapabilities()
                              : gpu::Capabilities()),
        gl_capabilities_(decoder ? decoder->GetGLCapabilities()
                                 : gpu::GLCapabilities()) {}
  ~GpuControlImpl() override = default;

  void SetGpuControlClient(gpu::GpuControlClient* client) override {
    client_ = client;
  }
  const gpu::Capabilities& GetCapabilities() const override {
    return capabilities_;
  }
  const gpu::GLCapabilities& GetGLCapabilities() const override {
    return gl_capabilities_;
  }
  void SignalQuery(uint32_t query, base::OnceClosure callback) override {
    if (owner_) {
      owner_->FlushGpuWork();
    }
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, std::move(callback));
  }
  void CancelAllQueries() override {}
  void CreateGpuFence(uint32_t gpu_fence_id, ClientGpuFence source) override {}
  void GetGpuFence(
      uint32_t gpu_fence_id,
      base::OnceCallback<void(std::unique_ptr<gfx::GpuFence>)> callback)
      override {
    std::move(callback).Run(nullptr);
  }
  void SetLock(base::Lock* lock) override {}
  void EnsureWorkVisible() override {}
  gpu::CommandBufferNamespace GetNamespaceID() const override {
    return gpu::CommandBufferNamespace::IN_PROCESS;
  }
  gpu::CommandBufferId GetCommandBufferID() const override {
    return command_buffer_id_;
  }
  void FlushPendingWork() override {
    if (owner_) {
      owner_->FlushGpuWork();
    }
  }
  uint64_t GenerateFenceSyncRelease() override { return ++next_fence_sync_; }
  bool IsFenceSyncReleased(uint64_t release) override {
    return release <= next_fence_sync_;
  }
  void SignalSyncToken(const gpu::SyncToken& sync_token,
                       base::OnceClosure callback) override {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, std::move(callback));
  }
  void WaitSyncToken(const gpu::SyncToken& sync_token) override {
    if (owner_) {
      owner_->FlushGpuWork();
    }
  }
  bool CanWaitUnverifiedSyncToken(const gpu::SyncToken& sync_token) override {
    return true;
  }

 private:
  raw_ptr<AmeliaContextFactory> owner_;
  raw_ptr<gpu::CommandBufferDirect> cmd_buf_;
  raw_ptr<gpu::GpuControlClient> client_ = nullptr;
  gpu::CommandBufferId command_buffer_id_;
  gpu::Capabilities capabilities_;
  gpu::GLCapabilities gl_capabilities_;
  uint64_t next_fence_sync_ = 0;
};

class AmeliaContextFactory::RasterContextProviderImpl final
    : public base::RefCountedThreadSafe<RasterContextProviderImpl>,
      public viz::RasterContextProvider {
 public:
  RasterContextProviderImpl(
      scoped_refptr<gpu::SharedImageInterfaceInProcess> sii,
      gpu::raster::RasterInterface* raster_interface,
      gpu::ContextSupport* context_support,
      const gpu::GpuFeatureInfo& gpu_feature_info,
      const gpu::Capabilities& capabilities)
      : sii_(std::move(sii)),
        raster_interface_(raster_interface),
        context_support_(context_support),
        gpu_feature_info_(gpu_feature_info),
        capabilities_(capabilities),
        cache_controller_(context_support_,
                          base::SingleThreadTaskRunner::GetCurrentDefault()) {}

  void AddRef() const override {
    base::RefCountedThreadSafe<RasterContextProviderImpl>::AddRef();
  }
  void Release() const override {
    base::RefCountedThreadSafe<RasterContextProviderImpl>::Release();
  }
  gpu::ContextResult BindToCurrentSequence() override {
    return gpu::ContextResult::kSuccess;
  }
  void AddObserver(viz::ContextLostObserver* obs) override {
    observers_.AddObserver(obs);
  }
  void RemoveObserver(viz::ContextLostObserver* obs) override {
    observers_.RemoveObserver(obs);
  }
  bool IsLost() override { return false; }
  base::Lock* GetLock() override { return nullptr; }
  viz::ContextCacheController* CacheController() override {
    return &cache_controller_;
  }
  gpu::ContextSupport* ContextSupport() override { return context_support_; }
  gpu::SharedImageInterface* SharedImageInterface() override {
    return sii_.get();
  }
  const gpu::Capabilities& ContextCapabilities() const override {
    return capabilities_;
  }
  const gpu::GpuFeatureInfo& GetGpuFeatureInfo() const override {
    return gpu_feature_info_;
  }
  gpu::raster::RasterInterface* RasterInterface() override {
    return raster_interface_;
  }

 private:
  friend class base::RefCountedThreadSafe<RasterContextProviderImpl>;
  ~RasterContextProviderImpl() override = default;

  scoped_refptr<gpu::SharedImageInterfaceInProcess> sii_;
  raw_ptr<gpu::raster::RasterInterface> raster_interface_;
  raw_ptr<gpu::ContextSupport> context_support_;
  gpu::GpuFeatureInfo gpu_feature_info_;
  gpu::Capabilities capabilities_;
  viz::ContextCacheController cache_controller_;
  base::ObserverList<viz::ContextLostObserver>::Unchecked observers_;
};

class AmeliaContextFactory::SoftwareContextSupport final
    : public gpu::ContextSupport {
 public:
  void FlushPendingWork() override {}
  void SignalSyncToken(const gpu::SyncToken& sync_token,
                       base::OnceClosure callback) override {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, std::move(callback));
  }
  bool IsSyncTokenSignaled(const gpu::SyncToken& sync_token) override {
    return true;
  }
  gpu::SyncPointClientId GetSyncPointClientId() const override {
    return gpu::SyncPointClientId();
  }
  void SignalQuery(uint32_t query, base::OnceClosure callback) override {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, std::move(callback));
  }
  void GetGpuFence(
      uint32_t gpu_fence_id,
      base::OnceCallback<void(std::unique_ptr<gfx::GpuFence>)> callback)
      override {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(std::move(callback), nullptr));
  }
  void SetAggressivelyFreeResources(bool aggressively_free_resources) override {}
  void SetErrorMessageCallback(
      base::RepeatingCallback<void(const char*, int32_t)> callback) override {}
  base::span<uint8_t> MapTransferCacheEntry(uint32_t serialized_size) override {
    return {};
  }
  void UnmapAndCreateTransferCacheEntry(uint32_t type, uint32_t id) override {}
  bool ThreadsafeLockTransferCacheEntry(uint32_t type, uint32_t id) override {
    return false;
  }
  void UnlockTransferCacheEntries(
      const std::vector<std::pair<uint32_t, uint32_t>>& entries) override {}
  void DeleteTransferCacheEntry(uint32_t type, uint32_t id) override {}
  unsigned int GetTransferBufferFreeSize() const override { return 0; }
};

class AmeliaContextFactory::SoftwareRasterInterface final
    : public gpu::raster::RasterInterface {
 public:
  SoftwareRasterInterface(gpu::CommandBufferId command_buffer_id,
                          gpu::SharedImageManager* shared_image_manager,
                          gpu::MemoryTypeTracker* memory_tracker)
      : command_buffer_id_(command_buffer_id),
        shared_image_manager_(shared_image_manager),
        memory_tracker_(memory_tracker) {}

  void GenSyncTokenCHROMIUM(GLbyte* sync_token) override {
    if (!sync_token) {
      return;
    }
    gpu::SyncToken token(gpu::CommandBufferNamespace::IN_PROCESS,
                         command_buffer_id_, ++next_fence_sync_);
    token.SetVerifyFlush();
    UNSAFE_TODO(base::span(sync_token, sizeof(token))
                    .copy_from(base::span(token.GetConstData(), sizeof(token))));
  }
  void GenUnverifiedSyncTokenCHROMIUM(GLbyte* sync_token) override {
    GenSyncTokenCHROMIUM(sync_token);
  }
  void VerifySyncTokensCHROMIUM(GLbyte** sync_tokens, GLsizei count) override {
    if (!sync_tokens || count <= 0) {
      return;
    }
    base::span<GLbyte*> tokens =
        UNSAFE_TODO(base::span(sync_tokens, static_cast<size_t>(count)));
    for (GLbyte* ptr : tokens) {
      if (!ptr) {
        continue;
      }
      gpu::SyncToken token;
      UNSAFE_TODO(base::span(token.GetData(), sizeof(token))
                      .copy_from(base::span(ptr, sizeof(token))));
      token.SetVerifyFlush();
      UNSAFE_TODO(base::span(ptr, sizeof(token))
                      .copy_from(base::span(token.GetConstData(),
                                            sizeof(token))));
    }
  }
  void WaitSyncTokenCHROMIUM(const GLbyte* sync_token) override {}
  void ShallowFlushCHROMIUM() override {}

  const gpu::Capabilities& GetCapabilities() const override {
    return capabilities_;
  }
  void CopySharedImage(const gpu::Mailbox& source_mailbox,
                       const gpu::Mailbox& dest_mailbox,
                       GLint xoffset,
                       GLint yoffset,
                       GLint x,
                       GLint y,
                       GLsizei width,
                       GLsizei height) override {
    if (!shared_image_manager_ || !memory_tracker_ || width <= 0 ||
        height <= 0) {
      return;
    }
    auto src_rep =
        shared_image_manager_->ProduceMemory(source_mailbox, memory_tracker_);
    auto dst_rep =
        shared_image_manager_->ProduceMemory(dest_mailbox, memory_tracker_);
    if (!src_rep || !dst_rep) {
      return;
    }
    auto src_access = src_rep->BeginScopedReadAccess();
    auto dst_access = dst_rep->BeginScopedReadAccess();
    if (!src_access || !dst_access) {
      return;
    }
    SkPixmap src_sub;
    SkPixmap dst_sub;
    if (src_access->pixmap().extractSubset(
            &src_sub, SkIRect::MakeXYWH(x, y, width, height)) &&
        dst_access->pixmap().extractSubset(
            &dst_sub, SkIRect::MakeXYWH(xoffset, yoffset, width, height))) {
      SkPixmap dst_writable(dst_sub.info(), const_cast<void*>(dst_sub.addr()),
                            dst_sub.rowBytes());
      ReinterpretBgrxPixmapIfNeeded(src_sub, src_rep->format())
          .readPixels(dst_writable, 0, 0);
    }
  }
  void CopySharedImage(const gpu::Mailbox& source_mailbox,
                       const gpu::Mailbox& dest_mailbox,
                       const gfx::Rect& source_rect,
                       const gfx::Rect& dest_rect) override {
    if (source_rect.size() == dest_rect.size()) {
      CopySharedImage(source_mailbox, dest_mailbox, dest_rect.x(),
                      dest_rect.y(), source_rect.x(), source_rect.y(),
                      source_rect.width(), source_rect.height());
    }
  }
  void WritePixels(const gpu::Mailbox& dest_mailbox,
                   int dst_x_offset,
                   int dst_y_offset,
                   const SkPixmap& src_sk_pixmap) override {}
  void WritePixelsYUV(const gpu::Mailbox& dest_mailbox,
                      const SkYUVAPixmaps& src_yuv_pixmap) override {}
  void BeginRasterCHROMIUM(SkColor4f sk_color_4f,
                           GLboolean needs_clear,
                           GLuint msaa_sample_count,
                           gpu::raster::MsaaMode msaa_mode,
                           GLboolean can_use_lcd_text,
                           const gfx::ColorSpace& color_space,
                           float hdr_headroom,
                           const GLbyte* mailbox) override {}
  void RasterCHROMIUM(
      const cc::DisplayItemList* list,
      cc::ImageProvider* provider,
      const gfx::Size& content_size,
      const gfx::Rect& full_raster_rect,
      const gfx::Rect& playback_rect,
      const gfx::Vector2dF& post_translate,
      const gfx::Vector2dF& post_scale,
      bool requires_clear,
      const cc::RasterInducingValues* raster_inducing_values,
      size_t* max_op_size_hint,
      base::RepeatingCallback<void(SkCanvas*, uint32_t)> custom_raster_callback)
      override {}
  void ReadbackARGBPixelsAsync(
      const gpu::Mailbox& source_mailbox,
      GrSurfaceOrigin source_origin,
      const gfx::Size& source_size,
      const gfx::Point& source_starting_point,
      const SkPixmap& dst_pixmap,
      base::OnceCallback<void(bool)> readback_done) override {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(std::move(readback_done), false));
  }
  void ReadbackYUVPixelsAsync(
      const gpu::Mailbox& source_mailbox,
      const gfx::Rect& source_rect,
      bool vertically_flip_texture,
      const SkYUVAPixmaps& dst_pixmaps,
      sk_sp<SkColorSpace> dst_color_space,
      base::OnceCallback<void()> release_mailbox,
      base::OnceCallback<void(bool)> readback_done) override {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, std::move(release_mailbox));
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(std::move(readback_done), false));
  }
  bool ReadbackImagePixels(const gpu::Mailbox& source_mailbox,
                           const gfx::Size& source_size,
                           int src_x,
                           int src_y,
                           int plane_index,
                           const SkPixmap& dst_pixmap) override {
    return false;
  }

  void Finish() override {}
  void Flush() override {}
  GLenum GetError() override { return GL_NO_ERROR; }
  void OrderingBarrierCHROMIUM() override {}
  void GenQueriesEXT(GLsizei n, GLuint* queries) override {
    if (!queries || n <= 0) {
      return;
    }
    base::span<GLuint> out =
        UNSAFE_TODO(base::span(queries, static_cast<size_t>(n)));
    for (GLuint& q : out) {
      q = ++next_query_id_;
    }
  }
  void DeleteQueriesEXT(GLsizei n, const GLuint* queries) override {}
  void BeginQueryEXT(GLenum target, GLuint id) override {}
  void EndQueryEXT(GLenum target) override {}
  void GetQueryObjectuivEXT(GLuint id, GLenum pname, GLuint* params) override {
    if (params) {
      *params = 1;
    }
  }
  void LoseContextCHROMIUM(GLenum current, GLenum other) override {}
  GLenum GetGraphicsResetStatusKHR() override { return GL_NO_ERROR; }
  void EndRasterCHROMIUM() override {}
  void FlushTileRasterGraphiteCommandsCHROMIUM() override {}
  void TraceBeginCHROMIUM(const char* category_name,
                          const char* trace_name) override {}
  void TraceEndCHROMIUM() override {}
  void SetActiveURLCHROMIUM(const char* url) override {}

 private:
  gpu::CommandBufferId command_buffer_id_;
  raw_ptr<gpu::SharedImageManager> shared_image_manager_;
  raw_ptr<gpu::MemoryTypeTracker> memory_tracker_;
  gpu::Capabilities capabilities_;
  uint64_t next_fence_sync_ = 0;
  GLuint next_query_id_ = 0;
};

// Executes SharedImageInterfaceInProcess tasks immediately when submitted from
// the GPU/UI thread so CommandBufferDirect consumers (Exo CopySharedImage and
// RootFrameSink readback) never observe uncreated mailboxes.
class AmeliaContextFactory::SyncTaskSequence final
    : public gpu::SingleTaskSequence {
 public:
  SyncTaskSequence(gpu::Scheduler* scheduler,
                   gpu::SyncPointManager* sync_point_manager,
                   scoped_refptr<base::SingleThreadTaskRunner> task_runner)
      : scheduler_(scheduler),
        sync_point_manager_(sync_point_manager),
        task_runner_(std::move(task_runner)),
        sequence_id_(scheduler_->CreateSequence(gpu::SchedulingPriority::kHigh,
                                                task_runner_)) {}

  ~SyncTaskSequence() override {
    DrainPending();
    scheduler_->DestroySequence(sequence_id_);
  }

  gpu::SequenceId GetSequenceId() override { return sequence_id_; }
  bool ShouldYield() override { return false; }

  void ScheduleTask(gpu::TaskCallback task,
                    std::vector<gpu::SyncToken> sync_token_fences,
                    const gpu::SyncToken& release,
                    gpu::ReportingCallback report_callback = {}) override {
    ScheduleImpl(std::move(task), base::OnceClosure(), release,
                 std::move(report_callback));
  }

  void ScheduleTask(base::OnceClosure task,
                    std::vector<gpu::SyncToken> sync_token_fences,
                    const gpu::SyncToken& release,
                    gpu::ReportingCallback report_callback = {}) override {
    ScheduleImpl(gpu::TaskCallback(), std::move(task), release,
                 std::move(report_callback));
  }

  void ScheduleOrRetainTask(
      base::OnceClosure task,
      std::vector<gpu::SyncToken> sync_token_fences,
      const gpu::SyncToken& release,
      gpu::ReportingCallback report_callback = {}) override {
    ScheduleTask(std::move(task), std::move(sync_token_fences), release,
                 std::move(report_callback));
  }

  void ContinueTask(gpu::TaskCallback task) override {
    ScheduleTask(std::move(task), {}, gpu::SyncToken());
  }

  void ContinueTask(base::OnceClosure task) override {
    ScheduleTask(std::move(task), {}, gpu::SyncToken());
  }

  gpu::ScopedSyncPointClientState CreateSyncPointClientState(
      gpu::CommandBufferNamespace namespace_id,
      gpu::CommandBufferId command_buffer_id) override {
    return scheduler_->CreateSyncPointClientState(sequence_id_, namespace_id,
                                                  command_buffer_id);
  }

  void DrainPending() {
    if (!task_runner_->BelongsToCurrentThread()) {
      return;
    }
    std::vector<PendingTask> local;
    {
      base::AutoLock lock(lock_);
      if (pending_tasks_.empty()) {
        return;
      }
      pending_tasks_.swap(local);
    }
    for (auto& entry : local) {
      RunInline(std::move(entry));
    }
  }

 private:
  struct PendingTask {
    gpu::TaskCallback task_cb;
    base::OnceClosure closure;
    gpu::SyncToken release;
    gpu::ReportingCallback report_cb;
  };

  void ScheduleImpl(gpu::TaskCallback task_cb,
                    base::OnceClosure closure,
                    const gpu::SyncToken& release,
                    gpu::ReportingCallback report_cb) {
    PendingTask entry{std::move(task_cb), std::move(closure), release,
                      std::move(report_cb)};
    if (task_runner_->BelongsToCurrentThread()) {
      DrainPending();
      RunInline(std::move(entry));
      return;
    }
    {
      base::AutoLock lock(lock_);
      pending_tasks_.push_back(std::move(entry));
    }
    task_runner_->PostTask(
        FROM_HERE,
        base::BindOnce(&SyncTaskSequence::DrainPending,
                       weak_factory_.GetWeakPtr()));
  }

  void RunInline(PendingTask entry) {
    if (entry.report_cb) {
      std::move(entry.report_cb).Run(base::TimeTicks::Now());
    }
    if (entry.task_cb) {
      gpu::FenceSyncReleaseDelegate delegate(sync_point_manager_);
      delegate.Reset(entry.release);
      std::move(entry.task_cb).Run(&delegate);
    } else if (entry.closure) {
      std::move(entry.closure).Run();
    }
    if (entry.release.HasData()) {
      sync_point_manager_->EnsureFenceSyncReleased(
          entry.release, gpu::ReleaseCause::kTaskCompletionRelease);
    }
  }

  raw_ptr<gpu::Scheduler> scheduler_;
  raw_ptr<gpu::SyncPointManager> sync_point_manager_;
  scoped_refptr<base::SingleThreadTaskRunner> task_runner_;
  gpu::SequenceId sequence_id_;
  base::Lock lock_;
  std::vector<PendingTask> pending_tasks_ GUARDED_BY(lock_);
  base::WeakPtrFactory<SyncTaskSequence> weak_factory_{this};
};

class AmeliaContextFactory::ChildFrameSink final
    : public viz::mojom::CompositorFrameSink,
      public viz::BeginFrameObserverBase {
 public:
  ChildFrameSink(
      AmeliaContextFactory* owner,
      const viz::FrameSinkId& frame_sink_id,
      mojo::PendingReceiver<viz::mojom::CompositorFrameSink> receiver,
      mojo::PendingRemote<viz::mojom::CompositorFrameSinkClient> client)
      : owner_(owner),
        frame_sink_id_(frame_sink_id),
        receiver_(this, std::move(receiver)),
        client_(std::move(client)) {
    receiver_.set_disconnect_handler(
        base::BindOnce(&AmeliaContextFactory::RemoveChildSink,
                       base::Unretained(owner_), frame_sink_id_));
  }

  ~ChildFrameSink() override { SetNeedsBeginFrame(false); }

  void SetParams(viz::mojom::CompositorFrameSinkParamsPtr params) override {
    if (params) {
      wants_animate_only_ = params->wants_animate_only_begin_frames;
      auto_needs_begin_frame_ = params->auto_needs_begin_frame;
      no_compositor_frame_acks_ = params->no_compositor_frame_acks;
    }
  }

  void SetNeedsBeginFrame(bool needs_begin_frame) override {
    if (observing_begin_frame_ == needs_begin_frame) {
      return;
    }
    observing_begin_frame_ = needs_begin_frame;
    if (!owner_->begin_frame_source()) {
      return;
    }
    if (needs_begin_frame) {
      owner_->begin_frame_source()->AddObserver(this);
    } else {
      owner_->begin_frame_source()->RemoveObserver(this);
    }
  }

  void SubmitCompositorFrame(
      const viz::LocalSurfaceId& local_surface_id,
      viz::CompositorFrame frame,
      std::optional<viz::HitTestRegionList> hit_test_region_list,
      uint64_t submit_time) override {
    if (auto_needs_begin_frame_ && !observing_begin_frame_) {
      SetNeedsBeginFrame(true);
    }
    owner_->FlushGpuWork();

    auto next_resources =
        viz::TransferableResource::ReturnResources(frame.resource_list);
    std::vector<viz::ReturnedResource> superseded;
    for (auto& old_res : in_flight_resources_) {
      const bool reused = std::any_of(
          frame.resource_list.begin(), frame.resource_list.end(),
          [id = old_res.id](const viz::TransferableResource& cur) {
            return cur.id == id;
          });
      if (!reused) {
        superseded.push_back(std::move(old_res));
      }
    }
    in_flight_resources_ = std::move(next_resources);

    uint32_t token = frame.metadata.frame_token;
    owner_->StoreChildSurfaceFrame(
        viz::SurfaceId(frame_sink_id_, local_surface_id), std::move(frame));
    if (token) {
      viz::FrameTimingDetails details;
      details.received_compositor_frame_timestamp = base::TimeTicks::Now();
      details.presentation_feedback = gfx::PresentationFeedback(
          details.received_compositor_frame_timestamp,
          viz::BeginFrameArgs::DefaultInterval(), 0);
      pending_timing_details_[token] = details;
    }
    if (client_.is_bound()) {
      if (!superseded.empty()) {
        client_->ReclaimResources(std::move(superseded));
      }
      if (!no_compositor_frame_acks_) {
        client_->DidReceiveCompositorFrameAck({});
      }
    }
  }

  void DidNotProduceFrame(const viz::BeginFrameAck& ack) override {}
  void NotifyNewLocalSurfaceIdExpectedWhilePaused() override {}
  void BindLayerContext(viz::mojom::PendingLayerContextPtr context,
                        viz::mojom::LayerContextSettingsPtr settings) override {
  }

  // viz::BeginFrameObserverBase:
  bool OnBeginFrameDerivedImpl(const viz::BeginFrameArgs& args) override {
    if (client_.is_bound()) {
      viz::FrameTimingDetailsMap timing;
      timing.swap(pending_timing_details_);
      client_->OnBeginFrame(args, std::move(timing), {});
    }
    return true;
  }
  void OnBeginFrameSourcePausedChanged(bool paused) override {}
  bool WantsAnimateOnlyBeginFrames() const override {
    return wants_animate_only_;
  }

 private:
  raw_ptr<AmeliaContextFactory> owner_;
  viz::FrameSinkId frame_sink_id_;
  mojo::Receiver<viz::mojom::CompositorFrameSink> receiver_;
  mojo::Remote<viz::mojom::CompositorFrameSinkClient> client_;
  bool observing_begin_frame_ = false;
  bool wants_animate_only_ = false;
  bool auto_needs_begin_frame_ = false;
  bool no_compositor_frame_acks_ = false;
  std::vector<viz::ReturnedResource> in_flight_resources_;
  viz::FrameTimingDetailsMap pending_timing_details_;
};

class AmeliaContextFactory::PresentationRecorder {
 public:
  PresentationRecorder() = default;
  PresentationRecorder(const PresentationRecorder&) = delete;
  PresentationRecorder& operator=(const PresentationRecorder&) = delete;

  void RecordPresentedFrame(uint32_t frame_token) {
    base::TimeTicks now = base::TimeTicks::Now();
    if (has_last_frame_) {
      base::TimeDelta delta = now - last_frame_;
      if (delta > budget_) {
        ++missed_deadlines_;
      }
      TRACE_EVENT_INSTANT2("viz", "AmeliaPresentedFrame",
                           TRACE_EVENT_SCOPE_THREAD, "frame_time_ms",
                           delta.InMillisecondsF(), "frame_token", frame_token);
    }
    last_frame_ = now;
    has_last_frame_ = true;
    ++presented_frames_;
    TRACE_COUNTER1("viz", "AmeliaPresentedFrames",
                   presented_frames_);
    TRACE_COUNTER1("viz", "AmeliaMissedDeadlines",
                   missed_deadlines_);
  }

  uint64_t presented_frames() const { return presented_frames_; }
  uint64_t missed_deadlines() const { return missed_deadlines_; }

 private:
  const base::TimeDelta budget_ = base::Microseconds(16700);
  base::TimeTicks last_frame_;
  bool has_last_frame_ = false;
  uint64_t presented_frames_ = 0;
  uint64_t missed_deadlines_ = 0;
};

#if defined(AMELIA_OZONE_X11)
class AmeliaX11CanvasSurface final : public ui::SurfaceOzoneCanvas {
 public:
  explicit AmeliaX11CanvasSurface(gfx::AcceleratedWidget widget)
      : presenter_(*x11::Connection::Get(), widget, true) {}

  SkCanvas* GetCanvas() override { return presenter_.GetSkCanvas(); }
  void ResizeCanvas(const gfx::Size& viewport_size, float scale) override {
    presenter_.Resize(viewport_size);
  }
  void PresentCanvas(const gfx::Rect& damage) override {
    presenter_.EndPaint(damage);
  }
  std::unique_ptr<gfx::VSyncProvider> CreateVSyncProvider() override {
    return nullptr;
  }

 private:
  ui::X11SoftwareBitmapPresenter presenter_;
};
#endif

class AmeliaContextFactory::RootFrameSink final
    : public cc::LayerTreeFrameSink {
 public:
  RootFrameSink(AmeliaContextFactory* owner,
                ui::Compositor* compositor,
                scoped_refptr<base::SingleThreadTaskRunner> task_runner,
                scoped_refptr<gpu::SharedImageInterface> sii)
      : cc::LayerTreeFrameSink(nullptr,
                               nullptr,
                               std::move(task_runner),
                               nullptr),
        owner_(owner),
        compositor_(compositor),
        widget_(compositor->widget()),
        pending_sii_(std::move(sii)) {
#if defined(AMELIA_OZONE_X11)
    if (base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
            "ozone-platform") == "x11") {
      // Reuse the UI thread's x11::Connection; X11SurfaceFactory assumes
      // CreateCanvasForWidget runs on a dedicated Viz/GPU thread.
      surface_canvas_ = std::make_unique<AmeliaX11CanvasSurface>(widget_);
      return;
    }
#endif
    auto* factory = ui::OzonePlatform::GetInstance()->GetSurfaceFactoryOzone();
    if (factory) {
      const bool is_drm =
          base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
              "ozone-platform") == "drm";
      if (!is_drm) {
        surface_canvas_ = factory->CreateCanvasForWidget(widget_);
      }
      if (!surface_canvas_) {
        presenter_ = gl::init::CreateSurfacelessViewGLSurface(
            gl::GLSurfaceEGL::GetGLDisplayEGL(), widget_);
      }
    }
  }

  ~RootFrameSink() override {
    presented_overlay_access_.reset();
    presented_overlay_rep_.reset();
    presented_scanout_si_.reset();
  }

  bool BindToClient(cc::LayerTreeFrameSinkClient* client) override {
    if (!cc::LayerTreeFrameSink::BindToClient(client)) {
      return false;
    }
    // SharedImageInterfaceInProcess::AddGpuChannelLostObserver is test-only;
    // attach shared_image_interface_ after BindToClient skips that observer.
    shared_image_interface_ = std::move(pending_sii_);
    if (owner_->begin_frame_source()) {
      client_->SetBeginFrameSource(owner_->begin_frame_source());
    }
    return true;
  }

  void DetachFromClient() override {
    if (client_) {
      client_->SetBeginFrameSource(nullptr);
    }
    cc::LayerTreeFrameSink::DetachFromClient();
  }

  void SubmitCompositorFrame(viz::CompositorFrame frame,
                             bool hit_test_data_changed) override {
    owner_->FlushGpuWork();
    gfx::Size pixel_size = frame.size_in_pixels();
    float scale = frame.device_scale_factor();

    auto returned =
        viz::TransferableResource::ReturnResources(frame.resource_list);
    uint32_t token = frame.metadata.frame_token;

    if (surface_canvas_ && !pixel_size.IsEmpty()) {
      if (pixel_size != last_size_ || scale != last_scale_) {
        surface_canvas_->ResizeCanvas(pixel_size, scale);
        last_size_ = pixel_size;
        last_scale_ = scale;
      }
      if (SkCanvas* canvas = surface_canvas_->GetCanvas()) {
        owner_->RenderFrameToCanvas(frame, canvas,
                                    compositor_->frame_sink_id());
        surface_canvas_->PresentCanvas(gfx::Rect(pixel_size));
      } else {
        owner_->FailPendingCopyRequests(compositor_->frame_sink_id());
      }
    } else if (presenter_ && !pixel_size.IsEmpty() &&
               owner_->shared_image_interface()) {
      if (PresentViaNativePixmap(frame, pixel_size, scale, &returned, token)) {
        return;
      }
    }

    owner_->FailPendingCopyRequests(compositor_->frame_sink_id());
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&RootFrameSink::CompleteFrame,
                       weak_factory_.GetWeakPtr(), std::move(returned), token));
  }

  void DidNotProduceFrame(const viz::BeginFrameAck& ack,
                          cc::FrameSkippedReason reason) override {}
  void NotifyNewLocalSurfaceIdExpectedWhilePaused() override {}

  void ScheduleRedraw() {
    if (compositor_) {
      compositor_->ScheduleRedrawRect(gfx::Rect(compositor_->size()));
    }
  }

 private:
  struct PendingPresentAck {
    scoped_refptr<gpu::ClientSharedImage> scanout_si;
    std::unique_ptr<gpu::OverlayImageRepresentation> overlay_rep;
    std::unique_ptr<gpu::OverlayImageRepresentation::ScopedReadAccess>
        overlay_access;
    std::vector<viz::ReturnedResource> returned;
    uint32_t frame_token = 0;
    bool completed = false;
  };

  void ResetScanoutBuffers() {
    presented_overlay_access_.reset();
    presented_overlay_rep_.reset();
    presented_scanout_si_.reset();
    for (auto& buffer : scanout_buffers_) {
      buffer.reset();
    }
    scanout_index_ = 0;
  }

  void DisableGpuScanout() {
    LOG(WARNING) << "GPU scanout unavailable; falling back to CPU scanout";
    use_gpu_scanout_ = false;
    ResetScanoutBuffers();
  }

  bool PresentViaGpuNativePixmap(viz::CompositorFrame& frame,
                                 const gfx::Size& pixel_size,
                                 std::vector<viz::ReturnedResource>* returned,
                                 uint32_t frame_token) {
    if (!owner_->shared_context_state()->MakeCurrent(nullptr, false)) {
      DisableGpuScanout();
      return false;
    }
    owner_->shared_context_state()->PessimisticallyResetGrContext();
    if (scanout_buffers_[scanout_index_] &&
        scanout_buffers_[scanout_index_] == presented_scanout_si_) {
      scanout_index_ = (scanout_index_ + 1) % scanout_buffers_.size();
    }
    scoped_refptr<gpu::ClientSharedImage>& target_si =
        scanout_buffers_[scanout_index_];
    if (!target_si) {
      gpu::SharedImageUsageSet usage = gpu::SHARED_IMAGE_USAGE_SCANOUT |
                                       gpu::SHARED_IMAGE_USAGE_DISPLAY_READ |
                                       gpu::SHARED_IMAGE_USAGE_DISPLAY_WRITE;
      gpu::SharedImageInterface* sii = owner_->shared_image_interface();
      target_si = sii->CreateSharedImage(
          {viz::SinglePlaneFormat::kBGRA_8888, pixel_size,
           gfx::ColorSpace::CreateSRGB(), usage, "AmeliaDrmGpuScanout"},
          widget_);
      owner_->FlushGpuWork();
    }
    if (!target_si) {
      DisableGpuScanout();
      return false;
    }
    auto skia_rep = owner_->shared_image_manager()->ProduceSkia(
        target_si->mailbox(), owner_->memory_tracker(),
        owner_->shared_context_state(), gpu::SharedImageUsageSet());
    std::vector<GrBackendSemaphore> write_begin_semaphores;
    std::vector<GrBackendSemaphore> write_end_semaphores;
    auto write_access =
        skia_rep ? skia_rep->BeginScopedWriteAccess(
                       &write_begin_semaphores, &write_end_semaphores,
                       gpu::SharedImageRepresentation::AllowUnclearedAccess::
                           kYes)
                 : nullptr;
    if (!skia_rep || !write_access || !write_access->has_surfaces()) {
      write_access.reset();
      skia_rep.reset();
      DisableGpuScanout();
      return false;
    }
    GrDirectContext* gr_context = owner_->shared_context_state()->gr_context();
    if (!write_begin_semaphores.empty()) {
      gr_context->wait(write_begin_semaphores.size(),
                       write_begin_semaphores.data(), false);
    }
    AmeliaContextFactory::GpuFrameContext gpu_ctx;
    SkSurface* write_surface = write_access->surface();
    owner_->RenderFrameToCanvas(frame, write_surface->getCanvas(),
                                compositor_->frame_sink_id(), &gpu_ctx);
    if (frame.render_pass_list.empty()) {
      owner_->FailPendingCopyRequests(compositor_->frame_sink_id());
    }
    skia_rep->SetCleared();
    if (write_access->HasBackendSurfaceEndState()) {
      write_access->ApplyBackendSurfaceEndState();
    }
    for (auto& [mailbox, entry] : gpu_ctx.entries) {
      if (entry.access->HasBackendSurfaceEndState()) {
        entry.access->ApplyBackendSurfaceEndState();
      }
    }
    gpu_ctx.end_semaphores.insert(gpu_ctx.end_semaphores.end(),
                                  write_end_semaphores.begin(),
                                  write_end_semaphores.end());
    GrFlushInfo flush_info;
    if (!gpu_ctx.end_semaphores.empty()) {
      flush_info.fNumSemaphores = gpu_ctx.end_semaphores.size();
      flush_info.fSignalSemaphores = gpu_ctx.end_semaphores.data();
    }
    gr_context->flush(write_surface, flush_info);
    gr_context->submit(GrSyncCpu::kNo);
    owner_->shared_context_state()->set_need_context_state_reset(true);
    write_access.reset();
    skia_rep.reset();
    gpu_ctx.entries.clear();
    auto overlay_rep = owner_->shared_image_manager()->ProduceOverlay(
        target_si->mailbox(), owner_->memory_tracker());
    auto overlay_access =
        overlay_rep ? overlay_rep->BeginScopedReadAccess() : nullptr;
    scoped_refptr<gfx::NativePixmap> pixmap =
        overlay_access ? overlay_access->GetNativePixmap()
                       : owner_->shared_image_manager()->GetNativePixmap(
                             target_si->mailbox());
    if (!pixmap) {
      overlay_access.reset();
      overlay_rep.reset();
      DisableGpuScanout();
      return false;
    }
    gfx::GpuFenceHandle acquire_fence =
        overlay_access ? overlay_access->TakeAcquireFence()
                       : gfx::GpuFenceHandle();
    scoped_refptr<gpu::ClientSharedImage> presented_si = target_si;
    scanout_index_ = (scanout_index_ + 1) % scanout_buffers_.size();
    gfx::OverlayPlaneData plane(
        0, gfx::OVERLAY_TRANSFORM_NONE, gfx::RectF(gfx::SizeF(pixel_size)),
        gfx::RectF(1.f, 1.f), false, gfx::Rect(pixel_size), 1.0f,
        gfx::OverlayPriorityHint::kNone, gfx::RRectF(),
        gfx::ColorSpace::CreateSRGB(), std::nullopt);
    presenter_->ScheduleOverlayPlane(std::move(pixmap),
                                     std::move(acquire_fence), plane);
    auto ack = std::make_shared<PendingPresentAck>();
    ack->scanout_si = std::move(presented_si);
    ack->overlay_rep = std::move(overlay_rep);
    ack->overlay_access = std::move(overlay_access);
    ack->returned = std::move(*returned);
    ack->frame_token = frame_token;
    auto finish_once = base::BindRepeating(
        [](base::WeakPtr<RootFrameSink> self,
           std::shared_ptr<PendingPresentAck> state) {
          if (!self || state->completed) {
            return;
          }
          state->completed = true;
          if (state->scanout_si) {
            self->presented_overlay_access_.reset();
            self->presented_overlay_rep_.reset();
            self->presented_scanout_si_.reset();
            self->presented_overlay_access_ = std::move(state->overlay_access);
            self->presented_overlay_rep_ = std::move(state->overlay_rep);
            self->presented_scanout_si_ = std::move(state->scanout_si);
          }
          self->CompleteFrame(std::move(state->returned), state->frame_token);
        },
        weak_factory_.GetWeakPtr(), ack);
    scoped_refptr<gpu::ClientSharedImage> target_ref = ack->scanout_si;
    presenter_->Present(
        base::BindPostTaskToCurrentDefault(base::BindOnce(
            [](base::WeakPtr<RootFrameSink> self,
               std::shared_ptr<PendingPresentAck> state,
               scoped_refptr<gpu::ClientSharedImage> ref,
               gfx::SwapCompletionResult result) {
              if (!result.release_fence.is_null()) {
                if (state->overlay_access) {
                  state->overlay_access->SetReleaseFence(
                      std::move(result.release_fence));
                } else if (self && self->presented_scanout_si_ == ref &&
                           self->presented_overlay_access_) {
                  self->presented_overlay_access_->SetReleaseFence(
                      std::move(result.release_fence));
                }
              }
            },
            weak_factory_.GetWeakPtr(), ack, target_ref)),
        base::BindPostTaskToCurrentDefault(base::BindOnce(
            [](base::RepeatingClosure done, const gfx::PresentationFeedback&) {
              done.Run();
            },
            finish_once)),
        gfx::FrameData());
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, finish_once, base::Milliseconds(100));
    return true;
  }

  bool PresentViaNativePixmap(viz::CompositorFrame& frame,
                              const gfx::Size& pixel_size,
                              float scale,
                              std::vector<viz::ReturnedResource>* returned,
                              uint32_t frame_token) {
    if (pixel_size != last_size_ || scale != last_scale_) {
      presenter_->Resize(pixel_size, scale, gfx::ColorSpace::CreateSRGB(),
                         true);
      ResetScanoutBuffers();
      last_size_ = pixel_size;
      last_scale_ = scale;
    }
    if (use_gpu_scanout_ && owner_->CanCompositeOnGpu()) {
      if (PresentViaGpuNativePixmap(frame, pixel_size, returned, frame_token)) {
        return true;
      }
    }
    scoped_refptr<gpu::ClientSharedImage>& target_si =
        scanout_buffers_[scanout_index_];
    if (!target_si) {
      gpu::SharedImageUsageSet usage = gpu::SHARED_IMAGE_USAGE_SCANOUT |
                                       gpu::SHARED_IMAGE_USAGE_CPU_WRITE_ONLY |
                                       gpu::SHARED_IMAGE_USAGE_DISPLAY_READ;
      target_si = owner_->shared_image_interface()->CreateSharedImage(
          {viz::SinglePlaneFormat::kBGRA_8888, pixel_size,
           gfx::ColorSpace::CreateSRGB(), usage, "AmeliaDrmScanout"},
          widget_, gfx::BufferUsage::SCANOUT_CPU_READ_WRITE, std::nullopt);
      owner_->FlushGpuWork();
    }
    if (!target_si) {
      return false;
    }
    bool rendered = false;
    if (auto mapping = target_si->Map()) {
      SkPixmap pm = mapping->GetSkPixmapForPlane(0);
      if (sk_sp<SkSurface> surface = SkSurfaces::WrapPixels(pm)) {
        owner_->RenderFrameToCanvas(frame, surface->getCanvas(),
                                    compositor_->frame_sink_id());
        rendered = !frame.render_pass_list.empty();
      }
    }
    if (!rendered) {
      owner_->FailPendingCopyRequests(compositor_->frame_sink_id());
    }
    scoped_refptr<gfx::NativePixmap> pixmap =
        owner_->shared_image_manager()->GetNativePixmap(target_si->mailbox());
    if (!pixmap) {
      return false;
    }
    scanout_index_ = (scanout_index_ + 1) % scanout_buffers_.size();
    gfx::OverlayPlaneData plane(
        0, gfx::OVERLAY_TRANSFORM_NONE, gfx::RectF(gfx::SizeF(pixel_size)),
        gfx::RectF(1.f, 1.f), false, gfx::Rect(pixel_size), 1.0f,
        gfx::OverlayPriorityHint::kNone, gfx::RRectF(),
        gfx::ColorSpace::CreateSRGB(), std::nullopt);
    presenter_->ScheduleOverlayPlane(std::move(pixmap), gfx::GpuFenceHandle(),
                                     plane);
    auto ack = std::make_shared<PendingPresentAck>();
    ack->returned = std::move(*returned);
    ack->frame_token = frame_token;
    auto finish_once = base::BindRepeating(
        [](base::WeakPtr<RootFrameSink> self,
           std::shared_ptr<PendingPresentAck> state) {
          if (!self || state->completed) {
            return;
          }
          state->completed = true;
          self->CompleteFrame(std::move(state->returned), state->frame_token);
        },
        weak_factory_.GetWeakPtr(), ack);
    presenter_->Present(
        base::DoNothing(),
        base::BindPostTaskToCurrentDefault(base::BindOnce(
            [](base::RepeatingClosure done, const gfx::PresentationFeedback&) {
              done.Run();
            },
            finish_once)),
        gfx::FrameData());
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE, finish_once, base::Milliseconds(100));
    return true;
  }

  void CompleteFrame(std::vector<viz::ReturnedResource> returned,
                     uint32_t frame_token) {
    if (!client_) {
      return;
    }
    if (!returned.empty()) {
      client_->ReclaimResources(std::move(returned));
    }
    viz::FrameTimingDetails details;
    details.presentation_feedback = gfx::PresentationFeedback(
        base::TimeTicks::Now(), viz::BeginFrameArgs::DefaultInterval(), 0);
    owner_->presentation_recorder_->RecordPresentedFrame(frame_token);
    client_->DidPresentCompositorFrame(frame_token, details);
    client_->DidReceiveCompositorFrameAck();
  }

  raw_ptr<AmeliaContextFactory> owner_;
  raw_ptr<ui::Compositor> compositor_;
  gfx::AcceleratedWidget widget_;
  scoped_refptr<gpu::SharedImageInterface> pending_sii_;
  std::unique_ptr<ui::SurfaceOzoneCanvas> surface_canvas_;
  scoped_refptr<gl::Presenter> presenter_;
  std::array<scoped_refptr<gpu::ClientSharedImage>, 3> scanout_buffers_;
  scoped_refptr<gpu::ClientSharedImage> presented_scanout_si_;
  std::unique_ptr<gpu::OverlayImageRepresentation> presented_overlay_rep_;
  std::unique_ptr<gpu::OverlayImageRepresentation::ScopedReadAccess>
      presented_overlay_access_;
  bool use_gpu_scanout_ = true;
  size_t scanout_index_ = 0;
  gfx::Size last_size_;
  float last_scale_ = 1.0f;
  base::WeakPtrFactory<RootFrameSink> weak_factory_{this};
};

AmeliaContextFactory::AmeliaContextFactory()
    : presentation_recorder_(std::make_unique<PresentationRecorder>()) {}

uint64_t AmeliaContextFactory::presented_frame_count() const {
  return presentation_recorder_ ? presentation_recorder_->presented_frames()
                                : 0;
}

uint64_t AmeliaContextFactory::missed_presentation_deadline_count() const {
  return presentation_recorder_ ? presentation_recorder_->missed_deadlines()
                                : 0;
}

AmeliaContextFactory::~AmeliaContextFactory() {
  for (auto& entry : pending_copy_requests_) {
    for (auto& request : entry.second) {
      request->SendError(viz::CopyOutputResult::Error::kUnknown);
    }
  }
  pending_copy_requests_.clear();
  if (scheduler_) {
    task_graph_runner_.Shutdown();
  }
  host_frame_sink_manager_.SetConnectionLostCallback(base::DoNothing());
  manager_receiver_.reset();
  child_sinks_.clear();
  sync_task_sequence_ = nullptr;
  shared_image_interface_.reset();
  raster_context_provider_.reset();
  software_raster_interface_.reset();
  software_context_support_.reset();
  raster_implementation_.reset();
  gpu_control_.reset();
  transfer_buffer_.reset();
  raster_helper_.reset();
  if (raster_decoder_) {
    raster_decoder_->Destroy(true);
    raster_decoder_.reset();
  }
  command_buffer_.reset();
}

void AmeliaContextFactory::FlushGpuWork() {
  if (flushing_gpu_work_) {
    return;
  }
  base::AutoReset<bool> guard(&flushing_gpu_work_, true);
  if (sync_task_sequence_) {
    sync_task_sequence_->DrainPending();
  }
  if (raster_implementation_) {
    raster_implementation_->Flush();
  }
}

void AmeliaContextFactory::Initialize() {
  task_graph_runner_.Start("AmeliaTileWorker", base::SimpleThread::Options());
  scheduler_ = std::make_unique<gpu::Scheduler>(&sync_point_manager_);
  auto task_runner = base::SingleThreadTaskRunner::GetCurrentDefault();
  begin_frame_source_ = std::make_unique<viz::DelayBasedBeginFrameSource>(
      std::make_unique<viz::DelayBasedTimeSource>(task_runner.get()),
      viz::BeginFrameSource::kNotRestartableId);

  InitSharedMainThreadRasterContext();

  mojo::PendingRemote<viz::mojom::FrameSinkManagerClient> client_remote;
  auto client_receiver = client_remote.InitWithNewPipeAndPassReceiver();
  host_frame_sink_manager_.BindAndSetManager(
      std::move(client_receiver), task_runner,
      manager_receiver_.BindNewPipeAndPassRemote());
  host_frame_sink_manager_.SetLocalManager(this);
}

bool AmeliaContextFactory::CanCompositeOnGpu() const {
  return shared_context_state_ && shared_context_state_->GrContextIsGL() &&
         shared_context_state_->gr_context() != nullptr;
}

void AmeliaContextFactory::InitSharedMainThreadRasterContext() {
  gpu::GpuPreferences gpu_prefs;
  base::CommandLine* cmd = base::CommandLine::ForCurrentProcess();
  gpu_prefs.use_passthrough_cmd_decoder = gl::UsePassthroughCommandDecoder(cmd);

  gpu_init_ = gpu::GpuInit::Create();
  gpu_init_->InitializeInProcess(cmd, gpu_prefs);

  auto task_runner = base::SingleThreadTaskRunner::GetCurrentDefault();
  auto gl_surface = gpu_init_->TakeDefaultOffscreenSurface();
  scoped_refptr<gl::GLContext> gl_context;
  if (gl_surface) {
    gl::GLContextAttribs attribs;
    gl_context = gl::init::CreateGLContext(nullptr, gl_surface.get(), attribs);
    if (gl_context && gl_context->MakeCurrent(gl_surface.get())) {
      shared_context_state_ = base::MakeRefCounted<gpu::SharedContextState>(
          base::MakeRefCounted<gl::GLShareGroup>(), gl_surface, gl_context,
          /*use_virtualized_gl_contexts=*/false, base::DoNothing(),
          gpu_init_->gpu_preferences().gr_context_type);
      if (!shared_context_state_->InitializeGL(
              gpu_init_->gpu_preferences(),
              gpu::GpuDriverBugWorkarounds(
                  gpu_init_->gpu_feature_info().enabled_gpu_driver_bug_workarounds),
              gpu_init_->gpu_feature_info()) ||
          !shared_context_state_->InitializeSkia(
              gpu_init_->gpu_preferences(),
              gpu::GpuDriverBugWorkarounds(
                  gpu_init_->gpu_feature_info().enabled_gpu_driver_bug_workarounds))) {
        shared_context_state_.reset();
      }
    }
  }

  if (!shared_context_state_) {
    // Allow SharedImageFactory to construct SharedMemory backings when GL
    // initialization failed (e.g. headless or non-EGL sessions).
    gl::SetGLImplementation(gl::kGLImplementationDisabled);
  }

  auto sequence = std::make_unique<SyncTaskSequence>(
      scheduler_.get(), &sync_point_manager_, task_runner);
  sync_task_sequence_ = sequence.get();
  shared_image_interface_ = gpu::SharedImageInterfaceInProcess::Create(
      std::move(sequence), gpu_init_->gpu_preferences(),
      gpu::GpuDriverBugWorkarounds(
          gpu_init_->gpu_feature_info().enabled_gpu_driver_bug_workarounds),
      gpu_init_->gpu_feature_info(), shared_context_state_.get(),
      &shared_image_manager_, /*is_for_display_compositor=*/true, task_runner);

  if (shared_context_state_ && shared_context_state_->MakeCurrent(nullptr, false)) {
    command_buffer_ = std::make_unique<gpu::CommandBufferDirect>();
    auto mem_tracker = base::MakeRefCounted<gpu::MemoryTracker>();
    raster_decoder_ = gpu::raster::RasterDecoder::Create(
        command_buffer_.get(), command_buffer_->service(), /*outputter=*/nullptr,
        gpu_init_->gpu_feature_info(), gpu_init_->gpu_preferences(), mem_tracker,
        &shared_image_manager_, shared_context_state_, /*is_privileged=*/true);
    if (raster_decoder_->Initialize() == gpu::ContextResult::kSuccess) {
      command_buffer_->set_handler(raster_decoder_.get());
      command_buffer_->service()->SetScheduled(true);
      auto cmd_id = gpu::DisplayCompositorMemoryAndTaskControllerOnGpu::
          NextCommandBufferId();
      gpu_control_ = std::make_unique<GpuControlImpl>(
          this, command_buffer_.get(), raster_decoder_.get(), cmd_id);
      raster_helper_ =
          std::make_unique<gpu::raster::RasterCmdHelper>(command_buffer_.get());
      gpu::SharedMemoryLimits limits;
      if (raster_helper_->Initialize(limits.command_buffer_size) ==
          gpu::ContextResult::kSuccess) {
        transfer_buffer_ =
            std::make_unique<gpu::TransferBuffer>(raster_helper_.get());
        raster_implementation_ =
            std::make_unique<gpu::raster::RasterImplementation>(
                raster_helper_.get(), transfer_buffer_.get(),
                /*lose_context_when_out_of_memory=*/false, gpu_control_.get());
        if (raster_implementation_->Initialize(limits) ==
            gpu::ContextResult::kSuccess) {
          raster_context_provider_ = base::MakeRefCounted<
              RasterContextProviderImpl>(
              shared_image_interface_, raster_implementation_.get(),
              raster_implementation_.get(), gpu_init_->gpu_feature_info(),
              raster_decoder_->GetCapabilities());
          return;
        }
      }
    }
    LOG(WARNING) << "Full GL RasterDecoder unavailable; using software fallback";
    raster_implementation_.reset();
    transfer_buffer_.reset();
    raster_helper_.reset();
    raster_decoder_.reset();
    command_buffer_.reset();
  }

  // Software-only fallback when headless/X11 lacks EGL. Keep RasterInterface
  // and ContextSupport non-null so Exo SurfaceTreeHost and Buffer never dereference null.
  software_context_support_ = std::make_unique<SoftwareContextSupport>();
  software_raster_interface_ = std::make_unique<SoftwareRasterInterface>(
      gpu::DisplayCompositorMemoryAndTaskControllerOnGpu::NextCommandBufferId(),
      &shared_image_manager_, &memory_tracker_);
  raster_context_provider_ = base::MakeRefCounted<RasterContextProviderImpl>(
      shared_image_interface_, software_raster_interface_.get(),
      software_context_support_.get(), gpu_init_->gpu_feature_info(),
      software_raster_interface_->GetCapabilities());
}

void AmeliaContextFactory::CreateLayerTreeFrameSink(
    base::WeakPtr<ui::Compositor> compositor) {
  if (!compositor) {
    return;
  }
  auto sink = std::make_unique<RootFrameSink>(this, compositor.get(),
                                              compositor->task_runner(),
                                              shared_image_interface_);
  root_sinks_[compositor.get()] = sink.get();
  compositor->SetLayerTreeFrameSink(std::move(sink), {});
}

scoped_refptr<viz::RasterContextProvider>
AmeliaContextFactory::SharedMainThreadRasterContextProvider() {
  return raster_context_provider_;
}

void AmeliaContextFactory::RemoveCompositor(ui::Compositor* compositor) {
  if (compositor) {
    FailPendingCopyRequests(compositor->frame_sink_id());
  }
  root_sinks_.erase(compositor);
}

cc::TaskGraphRunner* AmeliaContextFactory::GetTaskGraphRunner() {
  return &task_graph_runner_;
}

viz::FrameSinkId AmeliaContextFactory::AllocateFrameSinkId() {
  return viz::FrameSinkId(kClientId, next_sink_id_++);
}

viz::SubtreeCaptureId AmeliaContextFactory::AllocateSubtreeCaptureId() {
  return viz::SubtreeCaptureId(base::Token::CreateRandom());
}

viz::HostFrameSinkManager* AmeliaContextFactory::GetHostFrameSinkManager() {
  return &host_frame_sink_manager_;
}

void AmeliaContextFactory::StoreChildSurfaceFrame(
    const viz::SurfaceId& surface_id, viz::CompositorFrame frame) {
  ChildSurfaceState& state = child_surfaces_[surface_id.frame_sink_id()];
  state.latest_local_id = surface_id.local_surface_id();
  state.frame = std::move(frame);
  ScheduleRootRedraws();
}

void AmeliaContextFactory::RemoveChildSink(
    const viz::FrameSinkId& frame_sink_id) {
  child_sinks_.erase(frame_sink_id);
  child_surfaces_.erase(frame_sink_id);
  FailPendingCopyRequests(frame_sink_id);
  ScheduleRootRedraws();
}

void AmeliaContextFactory::ScheduleRootRedraws() {
  for (auto& [compositor, sink] : root_sinks_) {
    if (sink) {
      sink->ScheduleRedraw();
    }
  }
}

void AmeliaContextFactory::AttachPendingCopyRequests(
    const viz::FrameSinkId& frame_sink_id, viz::CompositorRenderPass& pass) {
  auto it = pending_copy_requests_.find(frame_sink_id);
  if (it == pending_copy_requests_.end()) {
    return;
  }
  for (auto& request : it->second) {
    pass.copy_requests.push_back(std::move(request));
  }
  pending_copy_requests_.erase(it);
}

void AmeliaContextFactory::FailPendingCopyRequests(
    const viz::FrameSinkId& frame_sink_id) {
  auto it = pending_copy_requests_.find(frame_sink_id);
  if (it == pending_copy_requests_.end()) {
    return;
  }
  for (auto& request : it->second) {
    request->SendError(viz::CopyOutputResult::Error::kUnknown);
  }
  pending_copy_requests_.erase(it);
}

sk_sp<SkImage> AmeliaContextFactory::ResolveResourceImage(
    const viz::TransferableResource& resource,
    bool force_opaque,
    GpuFrameContext* gpu_ctx) {
  if (resource.is_empty()) {
    return nullptr;
  }
  auto maybe_opaque = [force_opaque](const SkPixmap& pm) -> sk_sp<SkImage> {
    if (force_opaque && pm.alphaType() != kOpaque_SkAlphaType) {
      SkPixmap opaque_pm(pm.info().makeAlphaType(kOpaque_SkAlphaType),
                         pm.addr(), pm.rowBytes());
      return SkImages::RasterFromPixmapCopy(opaque_pm);
    }
    return SkImages::RasterFromPixmapCopy(pm);
  };
  const gpu::Mailbox& mailbox = resource.mailbox();
  auto try_memory = [&]() -> sk_sp<SkImage> {
    if (auto rep =
            shared_image_manager_.ProduceMemory(mailbox, &memory_tracker_)) {
      if (auto access = rep->BeginScopedReadAccess()) {
        return maybe_opaque(
            ReinterpretBgrxPixmapIfNeeded(access->pixmap(), rep->format()));
      }
    }
    return nullptr;
  };
  auto try_readback = [&]() -> sk_sp<SkImage> {
    if (!raster_implementation_) {
      return nullptr;
    }
    gfx::Size sz = resource.GetSize();
    if (sz.IsEmpty()) {
      return nullptr;
    }
    SkBitmap bmp;
    bmp.allocN32Pixels(sz.width(), sz.height());
    if (raster_implementation_->ReadbackImagePixels(mailbox, sz, 0, 0, 0,
                                                    bmp.pixmap())) {
      if (force_opaque) {
        return maybe_opaque(bmp.pixmap());
      }
      return bmp.asImage();
    }
    return nullptr;
  };
  if (gpu_ctx && CanCompositeOnGpu()) {
    auto cached = gpu_ctx->entries.find(mailbox);
    if (cached != gpu_ctx->entries.end()) {
      if (force_opaque && cached->second.opaque_image) {
        return cached->second.opaque_image;
      }
      return cached->second.image;
    }
    if (!resource.GetIsSoftware()) {
      auto skia_rep = shared_image_manager_.ProduceSkia(
          mailbox, &memory_tracker_, shared_context_state_,
          gpu::SharedImageUsageSet());
      if (skia_rep) {
        std::vector<GrBackendSemaphore> begin_semaphores;
        std::vector<GrBackendSemaphore> read_end_semaphores;
        auto read_access = skia_rep->BeginScopedReadAccess(
            &begin_semaphores, &read_end_semaphores);
        if (read_access) {
          if (!begin_semaphores.empty()) {
            shared_context_state_->gr_context()->wait(
                begin_semaphores.size(), begin_semaphores.data(), false);
          }
          sk_sp<SkImage> img =
              read_access->CreateSkImage(shared_context_state_.get());
          if (img) {
            sk_sp<SkImage> opaque_img = img;
            if (!img->isOpaque() && read_access->promise_image_texture() &&
                skia_rep->format().is_single_plane() &&
                skia_rep->NumPlanesExpected() == 1u &&
                !skia_rep->format().PrefersExternalSampler()) {
              SkColorType opaque_ct =
                  skia_rep->format() == viz::SinglePlaneFormat::kRGBA_8888
                      ? kRGB_888x_SkColorType
                      : viz::ToClosestSkColorType(skia_rep->format());
              if (sk_sp<SkImage> borrowed = SkImages::BorrowTextureFrom(
                      shared_context_state_->gr_context(),
                      read_access->promise_image_texture()->backendTexture(),
                      skia_rep->surface_origin(), opaque_ct,
                      kOpaque_SkAlphaType,
                      skia_rep->color_space()
                          .GetAsFullRangeRGB()
                          .ToSkColorSpace())) {
                opaque_img = std::move(borrowed);
              }
            }
            GpuFrameContext::Entry entry;
            entry.rep = std::move(skia_rep);
            entry.access = std::move(read_access);
            entry.image = img;
            entry.opaque_image = opaque_img;
            gpu_ctx->end_semaphores.insert(gpu_ctx->end_semaphores.end(),
                                           read_end_semaphores.begin(),
                                           read_end_semaphores.end());
            gpu_ctx->entries.emplace(mailbox, std::move(entry));
            return force_opaque ? opaque_img : img;
          }
        }
      }
    }
    if (sk_sp<SkImage> img = try_memory()) {
      return img;
    }
    if (!resource.GetIsSoftware()) {
      sk_sp<SkImage> img = try_readback();
      shared_context_state_->PessimisticallyResetGrContext();
      if (img) {
        return img;
      }
    }
  } else if (raster_implementation_ && !resource.GetIsSoftware()) {
    if (sk_sp<SkImage> img = try_readback()) {
      return img;
    }
    if (sk_sp<SkImage> img = try_memory()) {
      return img;
    }
  } else {
    if (sk_sp<SkImage> img = try_memory()) {
      return img;
    }
    if (sk_sp<SkImage> img = try_readback()) {
      return img;
    }
  }
  static int fail_logs = 0;
  if (fail_logs++ < 10) {
    LOG(WARNING) << "ResolveResourceImage failed size="
                 << resource.GetSize().ToString()
                 << " format=" << resource.GetFormat().ToString();
  }
  return nullptr;
}

void AmeliaContextFactory::FulfillPassCopyRequests(
    viz::CompositorRenderPass& pass,
    SkCanvas* canvas,
    const gfx::Vector2d& surface_origin) {
  if (pass.copy_requests.empty()) {
    return;
  }
  auto requests = std::move(pass.copy_requests);
  if (!canvas) {
    for (auto& request : requests) {
      request->SendError(viz::CopyOutputResult::Error::kUnknown);
    }
    return;
  }
  for (auto& request : requests) {
    if (request->result_format() !=
        viz::CopyOutputRequest::ResultFormat::RGBA) {
      request->SendError(viz::CopyOutputResult::Error::kUnknown);
      continue;
    }
    gfx::Rect area = request->has_area() ? request->area() : pass.output_rect;
    area.Intersect(pass.output_rect);
    if (area.IsEmpty()) {
      request->SendError(viz::CopyOutputResult::Error::kUnknown);
      continue;
    }
    SkBitmap bitmap;
    bitmap.allocN32Pixels(area.width(), area.height());
    if (!canvas->readPixels(bitmap, area.x() - surface_origin.x(),
                            area.y() - surface_origin.y())) {
      request->SendError(viz::CopyOutputResult::Error::kUnknown);
      continue;
    }
    gfx::Rect result_rect(area.size());
    if (request->is_scaled()) {
      int sw = std::max(
          1, static_cast<int>(std::lround(static_cast<double>(area.width()) *
                                          request->scale_to().x() /
                                          request->scale_from().x())));
      int sh = std::max(
          1, static_cast<int>(std::lround(static_cast<double>(area.height()) *
                                          request->scale_to().y() /
                                          request->scale_from().y())));
      SkBitmap scaled;
      scaled.allocN32Pixels(sw, sh);
      SkCanvas scale_canvas(scaled);
      scale_canvas.clear(SK_ColorTRANSPARENT);
      scale_canvas.drawImageRect(
          bitmap.asImage(), SkRect::MakeIWH(area.width(), area.height()),
          SkRect::MakeIWH(sw, sh), SkSamplingOptions(), nullptr,
          SkCanvas::kFast_SrcRectConstraint);
      bitmap = std::move(scaled);
      result_rect = gfx::Rect(sw, sh);
    }
    if (request->has_result_selection()) {
      gfx::Rect sel = request->result_selection();
      sel.Intersect(result_rect);
      if (sel.IsEmpty()) {
        request->SendError(viz::CopyOutputResult::Error::kUnknown);
        continue;
      }
      if (sel != result_rect) {
        SkBitmap cropped;
        if (!bitmap.extractSubset(&cropped, gfx::RectToSkIRect(sel))) {
          request->SendError(viz::CopyOutputResult::Error::kUnknown);
          continue;
        }
        bitmap = cropped;
      }
      result_rect = sel;
    }
    if (request->result_destination() ==
        viz::CopyOutputRequest::ResultDestination::kSharedImage) {
      if (!shared_image_interface_) {
        request->SendError(viz::CopyOutputResult::Error::kUnknown);
        continue;
      }
      scoped_refptr<gpu::ClientSharedImage> shared_image =
          shared_image_interface_->CreateSharedImageForSoftwareCompositor(
              {viz::SinglePlaneFormat::kBGRA_8888, result_rect.size(),
               gfx::ColorSpace::CreateSRGB(),
               gpu::SHARED_IMAGE_USAGE_CPU_WRITE_ONLY |
                   gpu::SHARED_IMAGE_USAGE_DISPLAY_READ,
               "AmeliaCopyOutput"});
      bool copied = false;
      if (shared_image) {
        if (auto mapping = shared_image->Map()) {
          SkPixmap dst = mapping->GetSkPixmapForPlane(0);
          copied = bitmap.pixmap().readPixels(dst, 0, 0);
        }
      }
      if (!shared_image || !copied) {
        request->SendError(viz::CopyOutputResult::Error::kUnknown);
        continue;
      }
      viz::ReleaseCallback release_callback = base::BindOnce(
          [](scoped_refptr<gpu::ClientSharedImage> image,
             const gpu::SyncToken& sync_token, bool) {
            if (image) {
              image->UpdateDestructionSyncToken(sync_token);
            }
          },
          shared_image);
      request->SendResult(std::make_unique<viz::CopyOutputSharedImageResult>(
          viz::CopyOutputResult::Format::RGBA, result_rect,
          std::move(shared_image), std::move(release_callback)));
      continue;
    }
    request->SendResult(std::make_unique<viz::CopyOutputSkBitmapResult>(
        viz::CopyOutputResult::Format::RGBA, result_rect, std::move(bitmap)));
  }
}

void AmeliaContextFactory::RenderFrameToCanvas(
    viz::CompositorFrame& frame,
    SkCanvas* canvas,
    const viz::FrameSinkId& frame_sink_id,
    GpuFrameContext* gpu_ctx) {
  if (!canvas || frame.render_pass_list.empty()) {
    for (auto& pass : frame.render_pass_list) {
      FulfillPassCopyRequests(*pass, nullptr, gfx::Vector2d());
    }
    FailPendingCopyRequests(frame_sink_id);
    return;
  }
  std::unordered_map<uint64_t, viz::CompositorRenderPass*> passes_by_id;
  for (const auto& pass : frame.render_pass_list) {
    passes_by_id[pass->id.value()] = pass.get();
  }
  std::unordered_map<viz::ResourceId, const viz::TransferableResource*>
      resources;
  for (const auto& res : frame.resource_list) {
    resources[res.id] = &res;
  }
  canvas->clear(SK_ColorBLACK);
  auto& root_pass = *frame.render_pass_list.back();
  AttachPendingCopyRequests(frame_sink_id, root_pass);
  RenderPassToCanvas(frame, root_pass, passes_by_id, resources, canvas, 0,
                     gpu_ctx);
  FulfillPassCopyRequests(root_pass, canvas,
                          root_pass.output_rect.origin().OffsetFromOrigin());
}

void AmeliaContextFactory::RenderPassToCanvas(
    const viz::CompositorFrame& frame,
    viz::CompositorRenderPass& pass,
    const std::unordered_map<uint64_t, viz::CompositorRenderPass*>&
        passes_by_id,
    const std::unordered_map<viz::ResourceId,
                             const viz::TransferableResource*>& resources,
    SkCanvas* canvas,
    int depth,
    GpuFrameContext* gpu_ctx) {
  if (depth > kMaxSurfaceRecursionDepth) {
    return;
  }
  // Viz quad_list is ordered front-to-back; painter's algorithm iterates reverse.
  std::vector<const viz::DrawQuad*> quads;
  quads.reserve(pass.quad_list.size());
  for (const viz::DrawQuad* quad : pass.quad_list) {
    quads.push_back(quad);
  }
  for (auto it = quads.rbegin(); it != quads.rend(); ++it) {
    const viz::DrawQuad* quad = *it;
    const viz::SharedQuadState* sqs = quad->shared_quad_state;
    canvas->save();
    if (sqs) {
      if (sqs->clip_rect) {
        canvas->clipRect(gfx::RectToSkRect(*sqs->clip_rect));
      }
      if (sqs->mask_filter_info.HasRoundedCorners()) {
        canvas->clipRRect(
            static_cast<SkRRect>(sqs->mask_filter_info.rounded_corner_bounds()),
            /*doAntiAlias=*/true);
      }
      canvas->concat(
          gfx::TransformToFlattenedSkMatrix(sqs->quad_to_target_transform));
    }
    SkPaint paint;
    if (sqs) {
      paint.setAlpha(
          static_cast<U8CPU>(std::clamp(sqs->opacity, 0.f, 1.f) * 255.f));
      paint.setBlendMode(sqs->blend_mode);
    }
    SkRect dst = gfx::RectToSkRect(quad->rect);

    switch (quad->material) {
      case viz::DrawQuad::Material::kSolidColor: {
        const auto* solid = viz::SolidColorDrawQuad::MaterialCast(quad);
        SkColor4f color = solid->color;
        if (sqs) {
          color.fA *= std::clamp(sqs->opacity, 0.f, 1.f);
        }
        paint.setColor4f(color);
        canvas->drawRect(dst, paint);
        break;
      }
      case viz::DrawQuad::Material::kTiledContent: {
        const auto* tile = viz::TileDrawQuad::MaterialCast(quad);
        auto res_it = resources.find(tile->resource_id);
        if (res_it != resources.end()) {
          if (sk_sp<SkImage> img =
                  ResolveResourceImage(*res_it->second, false, gpu_ctx)) {
            canvas->drawImageRect(
                img, gfx::RectFToSkRect(tile->tex_coord_rect), dst,
                SkSamplingOptions(), &paint,
                SkCanvas::kFast_SrcRectConstraint);
          }
        }
        break;
      }
      case viz::DrawQuad::Material::kTextureContent: {
        const auto* tex = viz::TextureDrawQuad::MaterialCast(quad);
        auto res_it = resources.find(tex->resource_id);
        if (res_it != resources.end()) {
          const bool force_opaque = tex->force_rgbx || !tex->needs_blending;
          if (sk_sp<SkImage> img = ResolveResourceImage(*res_it->second,
                                                        force_opaque,
                                                        gpu_ctx)) {
            gfx::RectF src =
                tex->GetUnnormalizedTexCoords(res_it->second->GetSize());
            canvas->drawImageRect(img, gfx::RectFToSkRect(src), dst,
                                  SkSamplingOptions(), &paint,
                                  SkCanvas::kFast_SrcRectConstraint);
          }
        }
        break;
      }
      case viz::DrawQuad::Material::kCompositorRenderPass: {
        const auto* rp_quad =
            viz::CompositorRenderPassDrawQuad::MaterialCast(quad);
        auto rp_it = passes_by_id.find(rp_quad->render_pass_id.value());
        if (rp_it != passes_by_id.end()) {
          viz::CompositorRenderPass* sub_pass = rp_it->second;
          if (!sub_pass->output_rect.IsEmpty()) {
            SkImageInfo info = SkImageInfo::MakeN32Premul(
                sub_pass->output_rect.width(), sub_pass->output_rect.height());
            sk_sp<SkSurface> offscreen;
            bool offscreen_is_gpu = false;
            if (gpu_ctx && CanCompositeOnGpu()) {
              offscreen = SkSurfaces::RenderTarget(
                  shared_context_state_->gr_context(), skgpu::Budgeted::kYes,
                  info, 0, kTopLeft_GrSurfaceOrigin, nullptr);
              offscreen_is_gpu = (offscreen != nullptr);
            }
            if (!offscreen) {
              offscreen = SkSurfaces::Raster(info);
            }
            if (offscreen) {
              SkCanvas* sub_canvas = offscreen->getCanvas();
              sub_canvas->clear(SK_ColorTRANSPARENT);
              sub_canvas->translate(-sub_pass->output_rect.x(),
                                    -sub_pass->output_rect.y());
              RenderPassToCanvas(frame, *sub_pass, passes_by_id, resources,
                                 sub_canvas, depth + 1,
                                 offscreen_is_gpu ? gpu_ctx : nullptr);
              FulfillPassCopyRequests(
                  *sub_pass, sub_canvas,
                  sub_pass->output_rect.origin().OffsetFromOrigin());
              SkRect src = dst.makeOffset(-sub_pass->output_rect.x(),
                                          -sub_pass->output_rect.y());
              SkPaint quad_paint = paint;
              if (!rp_quad->filters.IsEmpty()) {
                if (sk_sp<cc::PaintFilter> image_filter =
                        cc::RenderSurfaceFilters::BuildImageFilter(
                            rp_quad->filters, sub_pass->output_rect)) {
                  quad_paint.setImageFilter(
                      cc::PaintFilter::GetSkFilter(image_filter.get()));
                }
              }
              canvas->clipRect(dst);
              canvas->drawImageRect(offscreen->makeImageSnapshot(), src, dst,
                                    SkSamplingOptions(), &quad_paint,
                                    SkCanvas::kFast_SrcRectConstraint);
            }
          }
        }
        break;
      }
      case viz::DrawQuad::Material::kSurfaceContent: {
        const auto* surf_quad = viz::SurfaceDrawQuad::MaterialCast(quad);
        auto child_it = child_surfaces_.find(
            surf_quad->surface_range.end().frame_sink_id());
        if (child_it != child_surfaces_.end() &&
            !child_it->second.frame.render_pass_list.empty()) {
          const viz::CompositorFrame& child_frame = child_it->second.frame;
          auto& child_root_pass = *child_frame.render_pass_list.back();
          AttachPendingCopyRequests(
              surf_quad->surface_range.end().frame_sink_id(), child_root_pass);
          std::unordered_map<uint64_t, viz::CompositorRenderPass*> child_passes;
          for (const auto& cp : child_frame.render_pass_list) {
            child_passes[cp->id.value()] = cp.get();
          }
          std::unordered_map<viz::ResourceId, const viz::TransferableResource*>
              child_res;
          for (const auto& cr : child_frame.resource_list) {
            child_res[cr.id] = &cr;
          }
          const gfx::Rect child_rect = child_root_pass.output_rect;
          const bool use_alpha_layer = sqs && sqs->opacity < 1.0f;
          if (child_root_pass.copy_requests.empty()) {
            if (use_alpha_layer) {
              canvas->saveLayerAlphaf(&dst, std::clamp(sqs->opacity, 0.f, 1.f));
            }
            canvas->clipRect(dst);
            canvas->translate(quad->rect.x(), quad->rect.y());
            if (surf_quad->stretch_content_to_fill_bounds &&
                !quad->rect.IsEmpty() && !child_rect.IsEmpty()) {
              canvas->scale(static_cast<SkScalar>(quad->rect.width()) /
                                child_rect.width(),
                            static_cast<SkScalar>(quad->rect.height()) /
                                child_rect.height());
            } else {
              const float parent_dsf = frame.device_scale_factor();
              const float child_dsf = child_frame.device_scale_factor();
              if (parent_dsf > 0.f && child_dsf > 0.f &&
                  parent_dsf != child_dsf) {
                const SkScalar ratio =
                    static_cast<SkScalar>(parent_dsf / child_dsf);
                canvas->scale(ratio, ratio);
              }
            }
            canvas->translate(-child_rect.x(), -child_rect.y());
            RenderPassToCanvas(child_frame, child_root_pass, child_passes,
                               child_res, canvas, depth + 1, gpu_ctx);
            if (use_alpha_layer) {
              canvas->restore();
            }
          } else {
            sk_sp<SkSurface> child_surface;
            bool child_is_gpu = false;
            if (!child_rect.IsEmpty()) {
              SkImageInfo child_info = SkImageInfo::MakeN32Premul(
                  child_rect.width(), child_rect.height());
              if (gpu_ctx && CanCompositeOnGpu()) {
                child_surface = SkSurfaces::RenderTarget(
                    shared_context_state_->gr_context(), skgpu::Budgeted::kYes,
                    child_info, 0, kTopLeft_GrSurfaceOrigin, nullptr);
                child_is_gpu = (child_surface != nullptr);
              }
              if (!child_surface) {
                child_surface = SkSurfaces::Raster(child_info);
              }
            }
            if (child_surface) {
              SkCanvas* child_canvas = child_surface->getCanvas();
              child_canvas->clear(SK_ColorTRANSPARENT);
              child_canvas->translate(-child_rect.x(), -child_rect.y());
              RenderPassToCanvas(child_frame, child_root_pass, child_passes,
                                 child_res, child_canvas, depth + 1,
                                 child_is_gpu ? gpu_ctx : nullptr);
              FulfillPassCopyRequests(child_root_pass, child_canvas,
                                      child_rect.origin().OffsetFromOrigin());
              canvas->clipRect(dst);
              canvas->translate(quad->rect.x(), quad->rect.y());
              if (surf_quad->stretch_content_to_fill_bounds &&
                  !quad->rect.IsEmpty() && !child_rect.IsEmpty()) {
                canvas->scale(static_cast<SkScalar>(quad->rect.width()) /
                                  child_rect.width(),
                              static_cast<SkScalar>(quad->rect.height()) /
                                  child_rect.height());
              } else {
                const float parent_dsf = frame.device_scale_factor();
                const float child_dsf = child_frame.device_scale_factor();
                if (parent_dsf > 0.f && child_dsf > 0.f &&
                    parent_dsf != child_dsf) {
                  const SkScalar ratio =
                      static_cast<SkScalar>(parent_dsf / child_dsf);
                  canvas->scale(ratio, ratio);
                }
              }
              canvas->translate(-child_rect.x(), -child_rect.y());
              canvas->drawImageRect(
                  child_surface->makeImageSnapshot(),
                  SkRect::MakeWH(child_rect.width(), child_rect.height()),
                  gfx::RectToSkRect(child_rect), SkSamplingOptions(), &paint,
                  SkCanvas::kFast_SrcRectConstraint);
            } else {
              FulfillPassCopyRequests(child_root_pass, nullptr, gfx::Vector2d());
            }
          }
        } else {
          SkColor4f bg = surf_quad->default_background_color;
          if (sqs) {
            bg.fA *= std::clamp(sqs->opacity, 0.f, 1.f);
          }
          paint.setColor4f(bg);
          canvas->drawRect(dst, paint);
        }
        break;
      }
      default:
        break;
    }
    canvas->restore();
  }
}

void AmeliaContextFactory::RegisterFrameSinkId(
    const viz::FrameSinkId& frame_sink_id,
    bool report_activation) {}

void AmeliaContextFactory::InvalidateFrameSinkId(
    const viz::FrameSinkId& frame_sink_id,
    InvalidateFrameSinkIdCallback callback) {
  RemoveChildSink(frame_sink_id);
  if (callback) {
    std::move(callback).Run();
  }
}

void AmeliaContextFactory::RequestNonEmptyFrameNotification(
    const viz::FrameSinkId& frame_sink_id) {}

void AmeliaContextFactory::CancelNonEmptyFrameNotification(
    const viz::FrameSinkId& frame_sink_id) {}

void AmeliaContextFactory::SetFrameSinkDebugLabel(
    const viz::FrameSinkId& frame_sink_id,
    const std::string& debug_label) {}

void AmeliaContextFactory::CreateRootCompositorFrameSink(
    viz::mojom::RootCompositorFrameSinkParamsPtr params) {}

void AmeliaContextFactory::CreateFrameSinkBundle(
    const viz::FrameSinkBundleId& bundle_id,
    mojo::PendingReceiver<viz::mojom::FrameSinkBundle> receiver,
    mojo::PendingRemote<viz::mojom::FrameSinkBundleClient> client) {}

void AmeliaContextFactory::CreateCompositorFrameSink(
    const viz::FrameSinkId& frame_sink_id,
    const std::optional<viz::FrameSinkBundleId>& bundle_id,
    mojo::PendingReceiver<viz::mojom::CompositorFrameSink>
        compositor_frame_sink,
    mojo::PendingRemote<viz::mojom::CompositorFrameSinkClient>
        compositor_frame_sink_client,
    input::mojom::RenderInputRouterConfigPtr config) {
  child_sinks_[frame_sink_id] = std::make_unique<ChildFrameSink>(
      this, frame_sink_id, std::move(compositor_frame_sink),
      std::move(compositor_frame_sink_client));
}

void AmeliaContextFactory::DestroyCompositorFrameSink(
    const viz::FrameSinkId& frame_sink_id,
    DestroyCompositorFrameSinkCallback callback) {
  child_sinks_.erase(frame_sink_id);
  FailPendingCopyRequests(frame_sink_id);
  if (callback) {
    std::move(callback).Run();
  }
}

void AmeliaContextFactory::RegisterFrameSinkHierarchy(
    const viz::FrameSinkId& parent_frame_sink_id,
    const viz::FrameSinkId& child_frame_sink_id) {}

void AmeliaContextFactory::UnregisterFrameSinkHierarchy(
    const viz::FrameSinkId& parent_frame_sink_id,
    const viz::FrameSinkId& child_frame_sink_id) {}

void AmeliaContextFactory::AddVideoDetectorObserver(
    mojo::PendingRemote<viz::mojom::VideoDetectorObserver> observer) {}

void AmeliaContextFactory::CreateVideoCapturer(
    mojo::PendingReceiver<viz::mojom::FrameSinkVideoCapturer> receiver,
    uint32_t capture_version_source) {}

void AmeliaContextFactory::EvictSurfaces(
    const std::vector<viz::SurfaceId>& surface_ids) {
  for (const viz::SurfaceId& surface_id : surface_ids) {
    auto it = child_surfaces_.find(surface_id.frame_sink_id());
    if (it != child_surfaces_.end() &&
        it->second.latest_local_id == surface_id.local_surface_id()) {
      child_surfaces_.erase(it);
    }
    FailPendingCopyRequests(surface_id.frame_sink_id());
  }
}

void AmeliaContextFactory::Throttle(
    const std::vector<viz::FrameSinkId>& frame_sink_ids,
    base::TimeDelta interval) {}

void AmeliaContextFactory::StartThrottlingAllFrameSinks(
    base::TimeDelta interval) {}

void AmeliaContextFactory::StopThrottlingAllFrameSinks() {}

void AmeliaContextFactory::RequestCopyOfOutput(
    const viz::SurfaceId& surface_id,
    std::unique_ptr<viz::CopyOutputRequest> request,
    bool capture_exact_surface_id, base::TimeDelta timeout) {
  if (!request ||
      request->result_format() != viz::CopyOutputRequest::ResultFormat::RGBA) {
    if (request) {
      request->SendError(viz::CopyOutputResult::Error::kUnknown);
    }
    return;
  }
  const viz::FrameSinkId& frame_sink_id = surface_id.frame_sink_id();
  for (const auto& [compositor, sink] : root_sinks_) {
    if (compositor && compositor->frame_sink_id() == frame_sink_id) {
      if (sink) {
        pending_copy_requests_[frame_sink_id].push_back(std::move(request));
        sink->ScheduleRedraw();
      } else {
        request->SendError(viz::CopyOutputResult::Error::kUnknown);
      }
      return;
    }
  }
  auto child = child_surfaces_.find(frame_sink_id);
  if (child == child_surfaces_.end() ||
      child->second.frame.render_pass_list.empty() ||
      (capture_exact_surface_id &&
       child->second.latest_local_id != surface_id.local_surface_id())) {
    request->SendError(viz::CopyOutputResult::Error::kUnknown);
    return;
  }
  const gfx::Size child_size =
      child->second.frame.render_pass_list.back()->output_rect.size();
  sk_sp<SkSurface> surface =
      !child_size.IsEmpty()
          ? SkSurfaces::Raster(SkImageInfo::MakeN32Premul(
                child_size.width(), child_size.height()))
          : nullptr;
  if (!surface) {
    request->SendError(viz::CopyOutputResult::Error::kUnknown);
    return;
  }
  pending_copy_requests_[frame_sink_id].push_back(std::move(request));
  RenderFrameToCanvas(child->second.frame, surface->getCanvas(), frame_sink_id);
}

void AmeliaContextFactory::UpdateDebugRendererSettings(
    const viz::DebugRendererSettings& debug_settings) {}

void AmeliaContextFactory::ClearUnclaimedViewTransitionResources(
    const blink::ViewTransitionToken& transition_token) {}

void AmeliaContextFactory::CreateMetricsRecorderForTest(
    mojo::PendingReceiver<viz::mojom::FrameSinksMetricsRecorder> receiver) {}

void AmeliaContextFactory::EnableFrameSinkManagerTestApi(
    mojo::PendingReceiver<viz::mojom::FrameSinkManagerTestApi> receiver) {}

void AmeliaContextFactory::SetupRendererInputRouterDelegateRegistry(
    mojo::PendingReceiver<viz::mojom::RendererInputRouterDelegateRegistry>
        receiver) {}

void AmeliaContextFactory::NotifyRendererBlockStateChanged(
    bool blocked,
    const std::vector<viz::FrameSinkId>& render_input_routers) {}

void AmeliaContextFactory::RequestInputBack() {}

class ScopedAmeliaDiscardableMemoryAllocator::Impl final
    : public base::DiscardableMemoryAllocator {
 public:
  std::unique_ptr<base::DiscardableMemory> AllocateLockedDiscardableMemory(
      base::ByteSize size) override;
  base::ByteSize GetAllocatedSize() const override {
    return base::ByteSize(
        static_cast<uint64_t>(total_bytes_.load(std::memory_order_relaxed)));
  }
  void ReleaseFreeMemory() override {}

 private:
  std::atomic<size_t> total_bytes_{0};
};

namespace {

class AmeliaDiscardableMemory final : public base::DiscardableMemory {
 public:
  AmeliaDiscardableMemory(size_t size, std::atomic<size_t>* total_bytes)
      : size_(size),
        data_(std::make_unique<uint8_t[]>(size)),
        total_bytes_(total_bytes) {
    if (size_ > 0) {
      std::memset(data_.get(), 0, size_);
    }
    total_bytes_->fetch_add(size_, std::memory_order_relaxed);
  }
  ~AmeliaDiscardableMemory() override {
    if (data_) {
      total_bytes_->fetch_sub(size_, std::memory_order_relaxed);
    }
  }

  bool Lock() override {
    if (!data_ || discarded_) {
      return false;
    }
    is_locked_ = true;
    return true;
  }
  void Unlock() override { is_locked_ = false; }
  void* data() const override { return is_locked_ ? data_.get() : nullptr; }
  void DiscardForTesting() override {
    if (!is_locked_ && data_) {
      discarded_ = true;
      data_.reset();
      total_bytes_->fetch_sub(size_, std::memory_order_relaxed);
    }
  }
  base::trace_event::MemoryAllocatorDump* CreateMemoryAllocatorDump(
      const char* name,
      base::trace_event::ProcessMemoryDump* pmd) const override {
    auto* dump = pmd->CreateAllocatorDump(name);
    dump->AddScalar(base::trace_event::MemoryAllocatorDump::kNameSize,
                    base::trace_event::MemoryAllocatorDump::kUnitsBytes,
                    data_ ? size_ : 0);
    return dump;
  }

 private:
  size_t size_;
  std::unique_ptr<uint8_t[]> data_;
  raw_ptr<std::atomic<size_t>> total_bytes_;
  bool is_locked_ = true;
  bool discarded_ = false;
};

}  // namespace

std::unique_ptr<base::DiscardableMemory>
ScopedAmeliaDiscardableMemoryAllocator::Impl::AllocateLockedDiscardableMemory(
    base::ByteSize size) {
  return std::make_unique<AmeliaDiscardableMemory>(
      static_cast<size_t>(size.InBytes()), &total_bytes_);
}

ScopedAmeliaDiscardableMemoryAllocator::ScopedAmeliaDiscardableMemoryAllocator()
    : impl_(std::make_unique<Impl>()) {
  base::DiscardableMemoryAllocator::SetInstance(impl_.get());
}

ScopedAmeliaDiscardableMemoryAllocator::~ScopedAmeliaDiscardableMemoryAllocator() {
  base::DiscardableMemoryAllocator::SetInstance(nullptr);
}

}  // namespace ash::amelia
