#ifndef XDG_DESKTOP_PORTAL_ASH_PORTAL_H
#define XDG_DESKTOP_PORTAL_ASH_PORTAL_H

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <dbus/dbus.h>

namespace ash {

struct Variant {
  enum Kind {
    kEmpty,
    kUint32,
    kString,
    kBool,
    kDoubleArray,
    kDoubleTuple3,
    kStringArray,
  };

  Kind kind = kEmpty;
  dbus_uint32_t uint_value = 0;
  std::string string_value;
  std::vector<double> double_array;
  std::vector<std::string> string_array;

  static Variant Uint32(dbus_uint32_t value);
  static Variant String(std::string value);
  static Variant Bool(bool value);
  static Variant DoubleArray(std::vector<double> value);
  static Variant DoubleTuple3(double r, double g, double b);
  static Variant StringArray(std::vector<std::string> value);

  std::string ToDebugString() const;
};

using Dict = std::map<std::string, Variant>;

const char* VariantTypeSignature(const Variant& value);
void AppendVariantValue(DBusMessageIter* parent, const Variant& value);

class PortalDaemon {
 public:
  static const char kBusName[];
  static const char kObjectPath[];
  static const char kInterfaceSettings[];
  static const char kInterfaceScreenshot[];
  static const char kInterfaceScreenCast[];
  static const char kInterfaceInhibit[];
  static const char kInterfaceWallpaper[];
  static const char kAppearanceNamespace[];
  static const char kPortalBridgeService[];
  static const char kPortalBridgePath[];
  static const char kPortalBridgeInterface[];

  PortalDaemon() = default;
  ~PortalDaemon();

  static constexpr dbus_uint32_t kResponseSuccess = 0;
  static constexpr dbus_uint32_t kResponseCancelled = 1;
  static constexpr dbus_uint32_t kResponseFailure = 2;

  void Initialize();
  void SetConnection(DBusConnection* connection);
  void SetSystemConnection(DBusConnection* system_connection);
  void SetSystemConnectionWillCloseCallback(
      std::function<void(DBusConnection*)> callback);
  DBusConnection* system_connection() const { return system_connection_; }
  uint64_t system_connection_generation() const {
    return system_connection_generation_;
  }
  void EnsureSystemConnection();

  bool HandleSettingsMethod(DBusConnection* connection, DBusMessage* message);
  bool HandleScreenshotMethod(DBusConnection* connection, DBusMessage* message);
  bool HandlePickColorMethod(DBusConnection* connection, DBusMessage* message);
  bool HandleWallpaperMethod(DBusConnection* connection, DBusMessage* message);
  bool HandleInhibitMethod(DBusConnection* connection, DBusMessage* message);
  bool HandlePropertiesMessage(DBusConnection* connection, DBusMessage* message);
  DBusHandlerResult HandleRequestMessage(DBusConnection* connection,
                                         DBusMessage* message);
  void OnAppearanceChangedSignal(DBusMessage* message);
  void OnNameOwnerChanged(const std::string& name, const std::string& new_owner);
  void Tick(DBusConnection* connection);
  bool HasActiveCaptureWork() const;
  int NextDeadlineMs() const;
  void Shutdown();

  void EmitSettingChanged(const std::string& namespace_name,
                          const std::string& key,
                          const Variant& value);

  Variant SettingsRead(const std::string& namespace_name,
                       const std::string& key) const;
  std::map<std::string, Dict> SettingsReadAll(
      const std::vector<std::string>& namespaces) const;

  std::string ScreenCastCreateSession();
  std::string GenerateIntrospectionXML() const;

  dbus_uint32_t color_scheme() const { return color_scheme_; }
  Variant accent_color_variant() const;
  dbus_uint32_t contrast() const { return contrast_; }

 private:
  struct ScreenshotRequest {
    DBusMessage* call = nullptr;
    std::string handle;
    std::string sender;
    int capture_fd = -1;
    int image_fd = -1;
    bool path_registered = false;
    bool connecting = false;
    bool request_sent = false;
    size_t request_written = 0;
    std::string header_buffer;
    std::chrono::steady_clock::time_point deadline;
  };

  struct PendingCallTag {
    PortalDaemon* self = nullptr;
    bool cancelled = false;
    std::string key;
    bool is_appearance = false;
    bool is_logind = false;
  };

  struct BridgeRequest {
    enum class Kind {
      kPickColor,
      kWallpaper,
    };
    Kind kind = Kind::kPickColor;
    DBusMessage* call = nullptr;
    DBusPendingCall* pending = nullptr;
    PendingCallTag* pending_tag = nullptr;
    std::string handle;
    std::string sender;
    bool path_registered = false;
    std::chrono::steady_clock::time_point deadline;
  };

  struct InhibitRequest {
    std::string handle;
    std::string sender;
    std::string app_id;
    std::string reason;
    dbus_uint32_t flags = 0;
    bool path_registered = false;
  };

  struct LogindLock {
    std::string what;
    int refcount = 0;
    int fd = -1;
    DBusPendingCall* pending = nullptr;
    PendingCallTag* pending_tag = nullptr;
  };

  void ApplyAppearance(dbus_uint32_t color_scheme,
                       double r,
                       double g,
                       double b,
                       dbus_uint32_t contrast,
                       bool emit_signals);
  void QueryBridgeAppearance();
  void QueryBridgeOwner();
  void SendBridgeCancel(const std::string& handle);

  void FinishScreenshotRequest(DBusConnection* connection,
                               const std::string& handle,
                               dbus_uint32_t response,
                               const std::string& uri);
  void ReplyScreenshotImmediately(DBusConnection* connection,
                                  DBusMessage* message,
                                  const std::string& handle,
                                  dbus_uint32_t response);
  bool ProcessScreenshotRequest(ScreenshotRequest* request,
                                dbus_uint32_t* response,
                                std::string* uri);
  bool PersistScreenshotImage(const std::vector<uint8_t>& image,
                              std::string* uri);
  void PruneOldScreenshots(const std::string& directory,
                           const std::string& keep_path);

  void FinishBridgeRequest(const std::string& handle,
                           dbus_uint32_t response,
                           double r,
                           double g,
                           double b);
  void FinishInhibitRequest(const std::string& handle);
  void AcquireLogindLocks(dbus_uint32_t flags,
                          const std::string& app_id,
                          const std::string& reason);
  void ReleaseLogindLocks(dbus_uint32_t flags);
  void RequestLogindLock(const std::string& what,
                         const std::string& app_id,
                         const std::string& reason);
  void CancelPendingTag(PendingCallTag* tag);

  static void OnGetAppearanceReply(DBusPendingCall* pending, void* user_data);
  static void OnGetBridgeOwnerReply(DBusPendingCall* pending, void* user_data);
  static void OnBridgeRequestReply(DBusPendingCall* pending, void* user_data);
  static void OnLogindInhibitReply(DBusPendingCall* pending, void* user_data);
  static std::string CaptureSocketPath();
  static int RequestTimeoutMs();

  DBusConnection* connection_ = nullptr;
  DBusConnection* system_connection_ = nullptr;
  bool system_connection_owned_ = false;
  bool system_connect_attempted_ = false;
  uint64_t system_connection_generation_ = 0;
  std::function<void(DBusConnection*)> system_conn_will_close_;
  std::string portal_bridge_owner_;

  std::map<std::string, std::unique_ptr<ScreenshotRequest>> screenshot_requests_;
  std::map<std::string, std::unique_ptr<BridgeRequest>> bridge_requests_;
  std::map<std::string, std::unique_ptr<InhibitRequest>> inhibit_requests_;
  std::map<std::string, LogindLock> logind_locks_;
  DBusPendingCall* appearance_pending_ = nullptr;
  PendingCallTag* appearance_tag_ = nullptr;
  DBusPendingCall* bridge_owner_pending_ = nullptr;
  PendingCallTag* bridge_owner_tag_ = nullptr;

  dbus_uint32_t color_scheme_ = 2;
  double accent_r_ = 0.10;
  double accent_g_ = 0.45;
  double accent_b_ = 0.91;
  dbus_uint32_t contrast_ = 0;
};

}

#endif
