#include "ash/amelia_shell/amelia_settings_client.h"

#include <arpa/inet.h>
#include <grp.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <pwd.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <map>
#include <set>
#include <utility>

#include "ash/amelia_shell/amelia_desktop_entry.h"
#include "ash/amelia_shell/amelia_network_config.h"
#include "ash/amelia_shell/amelia_platform_status.h"
#include "base/command_line.h"
#include "base/containers/span.h"
#include "base/environment.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/no_destructor.h"
#include "base/path_service.h"
#include "base/posix/eintr_wrapper.h"
#include "base/process/launch.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/strings/stringprintf.h"
#include "ui/gfx/codec/png_codec.h"

namespace ash::amelia {
namespace {

base::FilePath GetSettingsDaemonSocketPath() {
  std::unique_ptr<base::Environment> env = base::Environment::Create();
  if (auto session = env->GetVar("AMELIA_SESSION_DIR");
      session && !session->empty() && base::FilePath(*session).IsAbsolute()) {
    return base::FilePath(*session).Append("settings.sock");
  }
  return base::FilePath();
}

base::FilePath GetHomeDir() {
  base::FilePath home;
  if (base::PathService::Get(base::DIR_HOME, &home)) {
    return home;
  }
  return base::FilePath("/tmp");
}

bool RunCommandTrimmed(const std::vector<std::string>& argv, std::string* out) {
  CommandResult result =
      RunBoundedCommandBlocking(argv, GetBoundedCommandDeadline(), false);
  if (result.timed_out || result.exit_code != 0) {
    return false;
  }
  if (out) {
    *out =
        std::string(base::TrimWhitespaceASCII(result.output, base::TRIM_ALL));
  }
  return true;
}

bool RunInteractiveCommandTrimmed(const std::vector<std::string>& argv,
                                  std::string* out) {
  CommandResult result = RunInteractiveCommandBlocking(
      argv, base::Seconds(kInteractiveCommandDeadlineSeconds), false);
  if (result.timed_out || result.exit_code != 0) {
    return false;
  }
  if (out) {
    *out =
        std::string(base::TrimWhitespaceASCII(result.output, base::TRIM_ALL));
  }
  return true;
}

bool RunGsettingsCommand(const std::vector<std::string>& args,
                         std::string* out = nullptr) {
  std::vector<std::string> argv = {"env", "GSETTINGS_BACKEND=keyfile",
                                   "gsettings"};
  argv.insert(argv.end(), args.begin(), args.end());
  CommandResult result =
      RunBoundedCommandBlocking(argv, GetBoundedCommandDeadline(), false);
  if (result.timed_out || result.exit_code != 0) {
    return false;
  }
  if (out) {
    *out =
        std::string(base::TrimWhitespaceASCII(result.output, base::TRIM_ALL));
  }
  return true;
}

bool ReadGsettingsBool(const std::string& schema,
                       const std::string& key,
                       bool default_value) {
  std::string out;
  if (!RunGsettingsCommand({"get", schema, key}, &out)) {
    return default_value;
  }
  if (out == "true") {
    return true;
  }
  if (out == "false") {
    return false;
  }
  return default_value;
}

int ReadGsettingsUint(const std::string& schema,
                      const std::string& key,
                      int default_value) {
  std::string out;
  if (!RunGsettingsCommand({"get", schema, key}, &out)) {
    return default_value;
  }
  auto parts = base::SplitStringPiece(out, " ", base::TRIM_WHITESPACE,
                                      base::SPLIT_WANT_NONEMPTY);
  if (!parts.empty()) {
    int v = default_value;
    if (base::StringToInt(parts.back(), &v)) {
      return v;
    }
  }
  return default_value;
}

bool IsDeviceStateConnected(const std::string& state) {
  return state == "connected" || state.starts_with("connected ");
}

bool IsValidBluetoothMac(std::string_view mac) {
  if (mac.size() != 17) {
    return false;
  }
  for (size_t i = 0; i < 17; ++i) {
    if (i % 3 == 2) {
      if (mac[i] != ':') {
        return false;
      }
    } else if (!base::IsHexDigit(mac[i])) {
      return false;
    }
  }
  return true;
}

std::string ReadTrimmedFile(const base::FilePath& path) {
  std::string raw;
  if (!base::ReadFileToString(path, &raw)) {
    return "";
  }
  return std::string(base::TrimWhitespaceASCII(raw, base::TRIM_ALL));
}

std::string ResolveDistroLogoPath(const OsReleaseInfo& os) {
  std::vector<std::string> names;
  if (!os.logo.empty() && IsValidSafeToken(os.logo)) {
    names.push_back(os.logo);
  }
  if (!os.id.empty() && IsValidSafeToken(os.id)) {
    names.push_back(os.id + "-logo");
    names.push_back("distributor-logo-" + os.id);
    names.push_back("emblem-" + os.id);
    names.push_back(os.id);
  }
  names.push_back("distributor-logo");

  for (const std::string& name : names) {
    base::FilePath pix = base::FilePath("/usr/share/pixmaps")
                             .Append(name + ".png");
    if (base::PathExists(pix)) {
      return pix.value();
    }
  }

  constexpr std::array<const char*, 5> kSizes = {"256x256", "128x128", "96x96",
                                                 "64x64", "48x48"};
  constexpr std::array<const char*, 2> kCats = {"emblems", "apps"};
  for (const char* sz : kSizes) {
    for (const char* cat : kCats) {
      for (const std::string& name : names) {
        base::FilePath p = base::FilePath("/usr/share/icons/hicolor")
                               .Append(sz)
                               .Append(cat)
                               .Append(name + ".png");
        if (base::PathExists(p)) {
          return p.value();
        }
      }
    }
  }
  return "";
}

SkBitmap LoadPngBitmap(const base::FilePath& path) {
  if (path.empty() || !base::PathExists(path)) {
    return SkBitmap();
  }
  std::string raw;
  if (!base::ReadFileToStringWithMaxSize(path, &raw, 4 * 1024 * 1024) ||
      raw.empty()) {
    return SkBitmap();
  }
  return gfx::PNGCodec::Decode(base::as_byte_span(raw));
}

std::string ReadHardwareModel() {
  std::string vendor =
      ReadTrimmedFile(base::FilePath("/sys/devices/virtual/dmi/id/sys_vendor"));
  std::string product = ReadTrimmedFile(
      base::FilePath("/sys/devices/virtual/dmi/id/product_name"));
  if (vendor.empty() && product.empty()) {
    return "Unknown";
  }
  if (vendor.empty()) {
    return product;
  }
  if (product.empty()) {
    return vendor;
  }
  if (base::StartsWith(product, vendor, base::CompareCase::INSENSITIVE_ASCII)) {
    return product;
  }
  return vendor + " " + product;
}

std::string ReadDiskCapacity() {
  std::string out;
  if (RunCommandTrimmed({"lsblk", "-b", "-d", "-n", "-o", "SIZE,TYPE"}, &out)) {
    uint64_t total = ParseLsblkDiskTotalBytes(out);
    if (total > 0) {
      return FormatBytesHuman(total);
    }
  }
  if (RunCommandTrimmed({"df", "-B1", "--output=size", "/"}, &out)) {
    auto lines = base::SplitStringPiece(out, "\n", base::TRIM_WHITESPACE,
                                        base::SPLIT_WANT_NONEMPTY);
    if (lines.size() >= 2) {
      uint64_t sz = 0;
      if (base::StringToUint64(lines[1], &sz) && sz > 0) {
        return FormatBytesHuman(sz);
      }
    }
  }
  return "Unknown";
}

std::string ReadCpuModel() {
  std::string raw;
  if (!base::ReadFileToString(base::FilePath("/proc/cpuinfo"), &raw)) {
    return "Unknown";
  }
  for (std::string_view line :
       base::SplitStringPiece(raw, "\n", base::TRIM_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    if (line.starts_with("model name")) {
      size_t colon = line.find(':');
      if (colon != std::string_view::npos) {
        std::string_view val =
            base::TrimWhitespaceASCII(line.substr(colon + 1), base::TRIM_ALL);
        if (!val.empty()) {
          return std::string(val);
        }
      }
    }
  }
  return "Unknown";
}

std::string ReadMemoryTotal() {
  std::string raw;
  if (!base::ReadFileToString(base::FilePath("/proc/meminfo"), &raw)) {
    return "Unknown";
  }
  for (std::string_view line :
       base::SplitStringPiece(raw, "\n", base::TRIM_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    if (line.starts_with("MemTotal:")) {
      std::string rest(
          base::TrimWhitespaceASCII(line.substr(9), base::TRIM_ALL));
      size_t sp = rest.find(' ');
      if (sp != std::string::npos) {
        rest = rest.substr(0, sp);
      }
      uint64_t kb = 0;
      if (base::StringToUint64(rest, &kb) && kb > 0) {
        double gib = static_cast<double>(kb) / (1024.0 * 1024.0);
        return base::StringPrintf("%.1f GiB", gib);
      }
    }
  }
  return "Unknown";
}

std::string ReadGpuModel() {
  std::string out;
  if (RunCommandTrimmed({"lspci"}, &out)) {
    for (std::string_view line :
         base::SplitStringPiece(out, "\n", base::TRIM_WHITESPACE,
                                base::SPLIT_WANT_NONEMPTY)) {
      if (line.find("VGA compatible controller:") != std::string_view::npos ||
          line.find("3D controller:") != std::string_view::npos ||
          line.find("Display controller:") != std::string_view::npos) {
        size_t pos = line.find("controller:");
        if (pos != std::string_view::npos) {
          std::string_view gpu = base::TrimWhitespaceASCII(
              line.substr(pos + 11), base::TRIM_ALL);
          if (!gpu.empty()) {
            return std::string(gpu);
          }
        }
      }
    }
  }
  return "Integrated / DRM";
}

struct StaticHostInfo {
  OsReleaseInfo os;
  std::string distro_logo_path;
  SkBitmap distro_logo_bitmap;
  std::string hardware_model;
  std::string disk_capacity;
  std::string cpu_model;
  std::string memory_total;
  std::string gpu_model;
  std::string kernel_version;
  std::string architecture;
  std::string os_type;
  std::string windowing_system;
  std::vector<std::string> timezones;
  std::vector<std::string> locales;
  std::vector<std::string> keymaps;
  std::string user_username;
  std::string user_full_name;
  std::string user_account_type;
  int user_uid = 1000;
  std::string user_shell;
  std::string user_home;
};

const StaticHostInfo& GetStaticHostInfo() {
  static base::NoDestructor<StaticHostInfo> cached([] {
    StaticHostInfo info;
    std::string os_raw;
    base::ReadFileToString(base::FilePath("/etc/os-release"), &os_raw);
    info.os = ParseOsReleaseContent(os_raw);
    info.distro_logo_path = ResolveDistroLogoPath(info.os);
    if (!info.distro_logo_path.empty()) {
      info.distro_logo_bitmap =
          LoadPngBitmap(base::FilePath(info.distro_logo_path));
    }
    info.hardware_model = ReadHardwareModel();
    info.disk_capacity = ReadDiskCapacity();
    info.cpu_model = ReadCpuModel();
    info.memory_total = ReadMemoryTotal();
    info.gpu_model = ReadGpuModel();
    struct utsname uts{};
    if (uname(&uts) == 0) {
      info.kernel_version = std::string(uts.sysname) + " " + uts.release;
      info.architecture = uts.machine;
      info.os_type =
          (info.architecture.find("64") != std::string::npos) ? "64-bit"
                                                              : "32-bit";
    } else {
      info.os_type = "64-bit";
    }
    std::string platform =
        base::CommandLine::ForCurrentProcess()->GetSwitchValueASCII(
            "ozone-platform");
    info.windowing_system =
        (platform == "x11") ? "Wayland (Exo, nested on X11)" : "Wayland (Exo)";

    std::string out;
    if (RunCommandTrimmed({"timedatectl", "list-timezones"}, &out)) {
      info.timezones = base::SplitString(out, "\n", base::TRIM_WHITESPACE,
                                         base::SPLIT_WANT_NONEMPTY);
    }
    if (RunCommandTrimmed({"localectl", "list-locales"}, &out)) {
      info.locales = base::SplitString(out, "\n", base::TRIM_WHITESPACE,
                                       base::SPLIT_WANT_NONEMPTY);
    }
    if (RunCommandTrimmed({"localectl", "list-x11-keymap-layouts"}, &out)) {
      info.keymaps = base::SplitString(out, "\n", base::TRIM_WHITESPACE,
                                       base::SPLIT_WANT_NONEMPTY);
    }

    uid_t uid = getuid();
    info.user_uid = static_cast<int>(uid);
    if (struct passwd* pw = getpwuid(uid)) {
      info.user_username = pw->pw_name ? pw->pw_name : "user";
      std::string gecos = pw->pw_gecos ? pw->pw_gecos : "";
      size_t comma = gecos.find(',');
      if (comma != std::string::npos) {
        gecos = gecos.substr(0, comma);
      }
      info.user_full_name = gecos.empty() ? info.user_username : gecos;
      info.user_shell = pw->pw_shell ? pw->pw_shell : "/bin/bash";
      info.user_home = pw->pw_dir ? pw->pw_dir : GetHomeDir().value();

      int ngroups = 32;
      std::vector<gid_t> groups(ngroups);
      if (getgrouplist(pw->pw_name, pw->pw_gid, groups.data(), &ngroups) ==
          -1) {
        groups.resize(ngroups);
        getgrouplist(pw->pw_name, pw->pw_gid, groups.data(), &ngroups);
      }
      bool is_admin = (uid == 0);
      for (int i = 0; i < ngroups && !is_admin; ++i) {
        if (struct group* gr = getgrgid(groups[i])) {
          std::string gname = gr->gr_name ? gr->gr_name : "";
          if (gname == "sudo" || gname == "wheel" || gname == "admin") {
            is_admin = true;
          }
        }
      }
      info.user_account_type = is_admin ? "Administrator" : "Standard";
    }
    return info;
  }());
  return *cached;
}

std::string DetectFirewallBackend() {
  for (const char* p : {"/usr/sbin/ufw", "/sbin/ufw", "/usr/bin/ufw"}) {
    if (base::PathExists(base::FilePath(p))) {
      return "ufw";
    }
  }
  for (const char* p :
       {"/usr/bin/firewall-cmd", "/usr/sbin/firewalld", "/sbin/firewalld"}) {
    if (base::PathExists(base::FilePath(p))) {
      return "firewalld";
    }
  }
  if (base::PathExists(base::FilePath("/usr/sbin/nft")) ||
      base::PathExists(base::FilePath("/sbin/nft"))) {
    return "nftables";
  }
  return "";
}

bool IsUfwEnabledInConfig() {
  std::string raw;
  if (!base::ReadFileToString(base::FilePath("/etc/ufw/ufw.conf"), &raw)) {
    return false;
  }
  for (std::string_view line :
       base::SplitStringPiece(raw, "\n", base::TRIM_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    if (line.starts_with("ENABLED=")) {
      return line.substr(8) == "yes";
    }
  }
  return false;
}

void CollectStartupApps(std::vector<StartupAppInfo>* out) {
  out->clear();
  std::map<std::string, StartupAppInfo> by_file;
  base::FilePath sys_dir("/etc/xdg/autostart");
  base::FilePath usr_dir = GetHomeDir().Append(".config/autostart");

  auto scan_dir = [&](const base::FilePath& dir, bool is_system) {
    if (!base::DirectoryExists(dir)) {
      return;
    }
    base::FileEnumerator fe(dir, false, base::FileEnumerator::FILES,
                            "*.desktop");
    for (base::FilePath p = fe.Next(); !p.empty(); p = fe.Next()) {
      std::string raw;
      if (!base::ReadFileToString(p, &raw)) {
        continue;
      }
      std::string fname = p.BaseName().value();
      auto parsed = ParseDesktopEntryContent(raw, fname);
      if (!parsed) {
        continue;
      }
      StartupAppInfo item;
      item.filename = fname;
      item.name = parsed->name.empty() ? fname : parsed->name;
      item.comment = parsed->comment;
      item.enabled = !parsed->hidden;
      item.is_system = is_system;
      by_file[fname] = std::move(item);
    }
  };

  scan_dir(sys_dir, true);
  scan_dir(usr_dir, false);
  for (auto& kv : by_file) {
    out->push_back(std::move(kv.second));
  }
  std::sort(out->begin(), out->end(),
            [](const StartupAppInfo& a, const StartupAppInfo& b) {
              return base::CompareCaseInsensitiveASCII(a.name, b.name) < 0;
            });
}

BatterySnapshotInfo ReadBatterySnapshot() {
  BatterySnapshotInfo info;
  base::FilePath root("/sys/class/power_supply");
  if (!base::DirectoryExists(root)) {
    return info;
  }
  base::FileEnumerator fe(root, false, base::FileEnumerator::DIRECTORIES, "BAT*");
  base::FilePath bat = fe.Next();
  if (bat.empty()) {
    return info;
  }
  info.present = true;
  base::StringToInt(ReadTrimmedFile(bat.Append("capacity")),
                    &info.capacity_percent);
  info.capacity_percent = std::clamp(info.capacity_percent, 0, 100);
  info.status = ReadTrimmedFile(bat.Append("status"));
  uint64_t full = 0;
  uint64_t design = 0;
  base::StringToUint64(ReadTrimmedFile(bat.Append("charge_full")), &full);
  base::StringToUint64(ReadTrimmedFile(bat.Append("charge_full_design")),
                       &design);
  if (full == 0 || design == 0) {
    base::StringToUint64(ReadTrimmedFile(bat.Append("energy_full")), &full);
    base::StringToUint64(ReadTrimmedFile(bat.Append("energy_full_design")),
                         &design);
  }
  if (design > 0 && full > 0) {
    info.health_percent =
        std::clamp(static_cast<int>((full * 100ULL) / design), 0, 100);
  }
  return info;
}

void CollectDefaultApps(std::vector<DefaultAppSlotInfo>* out) {
  out->clear();
  struct SlotSpec {
    const char* mime;
    const char* label;
    const char* xdg_mime;
  };
  constexpr std::array<SlotSpec, 5> kSlots = {{
      {"x-scheme-handler/http", "Web Browser", "x-scheme-handler/http"},
      {"inode/directory", "File Manager", "inode/directory"},
      {"text/plain", "Text Editor", "text/plain"},
      {"image/png", "Image Viewer", "image/png"},
      {"video/mp4", "Video Player", "video/mp4"},
  }};

  std::map<std::string, std::vector<DefaultAppCandidate>> candidates_by_mime;
  std::vector<base::FilePath> dirs = GetXdgApplicationDirs();
  std::set<std::string> seen_desktops;
  for (const base::FilePath& dir : dirs) {
    if (!base::DirectoryExists(dir)) {
      continue;
    }
    base::FileEnumerator fe(dir, false, base::FileEnumerator::FILES,
                            "*.desktop");
    for (base::FilePath p = fe.Next(); !p.empty(); p = fe.Next()) {
      std::string id = p.BaseName().value();
      if (id.starts_with("chrome-") || id.starts_with("msedge-") ||
          id.starts_with("brave-") || !seen_desktops.insert(id).second) {
        continue;
      }
      std::string raw;
      if (!base::ReadFileToString(p, &raw)) {
        continue;
      }
      auto entry = ParseDesktopEntryContent(raw, id);
      if (!entry || !entry->is_application || entry->no_display ||
          entry->hidden || entry->name.empty()) {
        continue;
      }
      std::string mime_line;
      for (std::string_view line :
           base::SplitStringPiece(raw, "\n", base::TRIM_WHITESPACE,
                                  base::SPLIT_WANT_NONEMPTY)) {
        if (line.starts_with("MimeType=")) {
          mime_line = std::string(line.substr(9));
          break;
        }
      }
      if (mime_line.empty()) {
        continue;
      }
      auto mimes = base::SplitStringPiece(mime_line, ";", base::TRIM_WHITESPACE,
                                          base::SPLIT_WANT_NONEMPTY);
      for (const auto& spec : kSlots) {
        bool matches = false;
        for (std::string_view m : mimes) {
          if (m == spec.mime ||
              (std::string_view(spec.mime) == "x-scheme-handler/http" &&
               m == "x-scheme-handler/https")) {
            matches = true;
            break;
          }
        }
        if (matches) {
          candidates_by_mime[spec.mime].push_back({id, entry->name});
        }
      }
    }
  }

  for (const auto& spec : kSlots) {
    DefaultAppSlotInfo slot;
    slot.mime_type = spec.mime;
    slot.label = spec.label;
    std::string cur;
    if (std::string_view(spec.mime) == "x-scheme-handler/http") {
      RunCommandTrimmed({"xdg-settings", "get", "default-web-browser"}, &cur);
    } else {
      RunCommandTrimmed({"xdg-mime", "query", "default", spec.xdg_mime}, &cur);
    }
    slot.current_desktop_id = cur;
    slot.candidates = candidates_by_mime[spec.mime];
    std::sort(slot.candidates.begin(), slot.candidates.end(),
              [](const DefaultAppCandidate& a, const DefaultAppCandidate& b) {
                return base::CompareCaseInsensitiveASCII(a.name, b.name) < 0;
              });
    out->push_back(std::move(slot));
  }
}

void PopulateIpDetails(const std::string& device,
                       std::string* ipv4_out,
                       std::string* gateway_out,
                       std::string* dns_out) {
  if (device.empty() || device[0] == '-') {
    return;
  }
  std::string out;
  if (!RunNmcli({"-t", "-f", "IP4.ADDRESS,IP4.GATEWAY,IP4.DNS", "dev", "show",
                 device},
                &out, 5)) {
    return;
  }
  for (const std::string& line :
       base::SplitString(out, "\n", base::TRIM_WHITESPACE,
                         base::SPLIT_WANT_NONEMPTY)) {
    size_t colon = line.find(':');
    if (colon == std::string::npos) {
      continue;
    }
    std::string key = line.substr(0, colon);
    std::string val = line.substr(colon + 1);
    if (key.starts_with("IP4.ADDRESS") && ipv4_out && ipv4_out->empty()) {
      *ipv4_out = val;
    } else if (key == "IP4.GATEWAY" && gateway_out && gateway_out->empty() &&
               val != "--") {
      *gateway_out = val;
    } else if (key.starts_with("IP4.DNS") && dns_out && dns_out->empty()) {
      *dns_out = val;
    }
  }
}

void ParseBluetoothDevices(const std::string& raw,
                           bool mark_connected,
                           bool mark_paired,
                           std::map<std::string, BluetoothDeviceInfo>* out) {
  for (std::string_view line :
       base::SplitStringPiece(raw, "\n", base::TRIM_WHITESPACE,
                              base::SPLIT_WANT_NONEMPTY)) {
    if (!line.starts_with("Device ")) {
      continue;
    }
    std::string_view rest = line.substr(7);
    size_t sp = rest.find(' ');
    if (sp == std::string_view::npos) {
      continue;
    }
    std::string mac(rest.substr(0, sp));
    if (!IsValidBluetoothMac(mac)) {
      continue;
    }
    std::string name(
        base::TrimWhitespaceASCII(rest.substr(sp + 1), base::TRIM_ALL));
    auto& entry = (*out)[mac];
    entry.mac = mac;
    if (!name.empty()) {
      entry.name = name;
    } else if (entry.name.empty()) {
      entry.name = mac;
    }
    if (mark_connected) {
      entry.connected = true;
    }
    if (mark_paired) {
      entry.paired = true;
    }
  }
}

}

DefaultAppSlotInfo::DefaultAppSlotInfo() = default;
DefaultAppSlotInfo::DefaultAppSlotInfo(const DefaultAppSlotInfo&) = default;
DefaultAppSlotInfo& DefaultAppSlotInfo::operator=(const DefaultAppSlotInfo&) =
    default;
DefaultAppSlotInfo::DefaultAppSlotInfo(DefaultAppSlotInfo&&) = default;
DefaultAppSlotInfo& DefaultAppSlotInfo::operator=(DefaultAppSlotInfo&&) =
    default;
DefaultAppSlotInfo::~DefaultAppSlotInfo() = default;

SystemSnapshot::SystemSnapshot() = default;
SystemSnapshot::SystemSnapshot(const SystemSnapshot&) = default;
SystemSnapshot& SystemSnapshot::operator=(const SystemSnapshot&) = default;
SystemSnapshot::SystemSnapshot(SystemSnapshot&&) = default;
SystemSnapshot& SystemSnapshot::operator=(SystemSnapshot&&) = default;
SystemSnapshot::~SystemSnapshot() = default;

AmeliaSettingsClient::AmeliaSettingsClient() = default;
AmeliaSettingsClient::~AmeliaSettingsClient() = default;

bool AmeliaSettingsClient::IsDaemonAvailable() const {
  const auto path = GetSettingsDaemonSocketPath();
  return !path.empty() && base::PathExists(path);
}

std::optional<base::Value> AmeliaSettingsClient::RpcCall(
    const std::string& method,
    base::DictValue params) const {
  base::FilePath sock_path = GetSettingsDaemonSocketPath();
  if (sock_path.empty() || !base::PathExists(sock_path) ||
      sock_path.value().size() >= 107) {
    return std::nullopt;
  }
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    return std::nullopt;
  }
  struct timeval tv{};
  tv.tv_sec = 1;
  tv.tv_usec = 0;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

  struct sockaddr_un addr{};
  addr.sun_family = AF_UNIX;
  std::strncpy(addr.sun_path, sock_path.value().c_str(),
               sizeof(addr.sun_path) - 1);
  if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) !=
      0) {
    close(fd);
    return std::nullopt;
  }

  struct ucred credentials{};
  socklen_t credentials_size = sizeof(credentials);
  if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials,
                 &credentials_size) != 0 || credentials.uid != getuid()) {
    close(fd);
    return std::nullopt;
  }

  base::DictValue req;
  req.Set("jsonrpc", "2.0");
  req.Set("id", 1);
  req.Set("method", method);
  req.Set("params", std::move(params));
  std::optional<std::string> payload = base::WriteJson(req);
  if (!payload) {
    close(fd);
    return std::nullopt;
  }
  payload->push_back('\n');
  size_t total_written = 0;
  while (total_written < payload->size()) {
    ssize_t written = HANDLE_EINTR(send(
        fd, payload->data() + total_written, payload->size() - total_written,
        MSG_NOSIGNAL));
    if (written <= 0) {
      close(fd);
      return std::nullopt;
    }
    total_written += static_cast<size_t>(written);
  }

  constexpr size_t kMaxResponseBytes = 4 * 1024 * 1024;
  std::string response;
  char buf[4096];
  while (true) {
    ssize_t n = HANDLE_EINTR(read(fd, buf, sizeof(buf)));
    if (n <= 0) {
      break;
    }
    if (response.size() + static_cast<size_t>(n) > kMaxResponseBytes) {
      close(fd);
      return std::nullopt;
    }
    response.append(buf, static_cast<size_t>(n));
    if (response.find('\n') != std::string::npos) {
      break;
    }
  }
  close(fd);

  size_t nl = response.find('\n');
  std::string_view json_slice =
      nl == std::string::npos ? std::string_view(response)
                              : std::string_view(response).substr(0, nl);
  std::optional<base::DictValue> parsed =
      base::JSONReader::ReadDict(json_slice, base::JSON_PARSE_RFC);
  if (!parsed) {
    return std::nullopt;
  }
  if (base::Value* res = parsed->Find("result")) {
    return res->Clone();
  }
  return std::nullopt;
}

SystemSnapshot AmeliaSettingsClient::CollectSystemSnapshot(
    bool rescan_wifi) const {
  SystemSnapshot snap;
  snap.daemon_connected = IsDaemonAvailable();
  const StaticHostInfo& host = GetStaticHostInfo();
  snap.os_pretty_name = host.os.pretty_name;
  snap.os_name = host.os.name;
  snap.os_id = host.os.id;
  snap.os_version_id = host.os.version_id;
  snap.os_home_url = host.os.home_url;
  snap.os_home_domain = ExtractUrlHost(host.os.home_url);
  snap.os_type = host.os_type;
  snap.distro_logo_path = host.distro_logo_path;
  snap.distro_logo_bitmap = host.distro_logo_bitmap;
  snap.hardware_model = host.hardware_model;
  snap.disk_capacity = host.disk_capacity;
  snap.cpu_model = host.cpu_model;
  snap.memory_total = host.memory_total;
  snap.gpu_model = host.gpu_model;
  snap.kernel_version = host.kernel_version;
  snap.architecture = host.architecture;
  snap.windowing_system = host.windowing_system;
  snap.available_timezones = host.timezones;
  snap.available_locales = host.locales;
  snap.available_keymaps = host.keymaps;
  snap.user_username = host.user_username;
  snap.user_full_name = host.user_full_name;
  snap.user_account_type = host.user_account_type;
  snap.user_uid = host.user_uid;
  snap.user_shell = host.user_shell;
  snap.user_home = host.user_home;

  struct utsname uts{};
  if (uname(&uts) == 0) {
    snap.hostname = uts.nodename;
  }

  std::string out;
  if (RunNmcli({"radio", "wifi"}, &out, 5)) {
    std::string radio(base::TrimWhitespaceASCII(out, base::TRIM_ALL));
    snap.wifi_enabled = (base::ToLowerASCII(radio) == "enabled");
  }

  std::map<std::string, std::string> unmanaged_ipv4;
  {
    struct ifaddrs* addrs = nullptr;
    if (getifaddrs(&addrs) == 0 && addrs) {
      for (struct ifaddrs* ifa = addrs; ifa != nullptr; ifa = ifa->ifa_next) {
        if (!ifa->ifa_name || !ifa->ifa_addr ||
            ifa->ifa_addr->sa_family != AF_INET) {
          continue;
        }
        if ((ifa->ifa_flags & IFF_LOOPBACK) != 0 ||
            (ifa->ifa_flags & (IFF_UP | IFF_RUNNING)) !=
                (IFF_UP | IFF_RUNNING)) {
          continue;
        }
        const auto* sin =
            reinterpret_cast<const struct sockaddr_in*>(ifa->ifa_addr);
        char buf[INET_ADDRSTRLEN] = {};
        if (inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf)) != nullptr) {
          unmanaged_ipv4.try_emplace(ifa->ifa_name, buf);
        }
      }
      freeifaddrs(addrs);
    }
  }

  if (RunNmcli({"-t", "-f", "DEVICE,TYPE,STATE,CONNECTION", "dev", "status"},
               &out, 5)) {
    for (const std::string& line :
         base::SplitString(out, "\n", base::TRIM_WHITESPACE,
                           base::SPLIT_WANT_NONEMPTY)) {
      auto fields = SplitNmcliTerseLine(line);
      if (fields.size() < 4) {
        continue;
      }
      const std::string& dev = fields[0];
      const std::string& type = fields[1];
      const std::string& state = fields[2];
      const std::string& conn = fields[3];

      if (type == "wifi") {
        snap.has_wifi_device = true;
        if (snap.wifi_device.empty() || IsDeviceStateConnected(state)) {
          snap.wifi_device = dev;
        }
      } else if (type == "ethernet") {
        EthernetDeviceInfo eth;
        eth.device = dev;
        eth.state = state;
        eth.connection = conn;
        if (state == "unmanaged") {
          auto it = unmanaged_ipv4.find(dev);
          if (it == unmanaged_ipv4.end()) {
            continue;
          }
          eth.state = "connected (unmanaged)";
          eth.ipv4 = it->second;
        } else if (IsDeviceStateConnected(state)) {
          PopulateIpDetails(dev, &eth.ipv4, nullptr, nullptr);
        }
        snap.ethernet_devices.push_back(std::move(eth));
      }
    }
  }

  std::set<std::string> saved_set;
  if (RunNmcli({"-t", "-f", "UUID,NAME,TYPE", "con", "show"}, &out, 5)) {
    for (const std::string& line :
         base::SplitString(out, "\n", base::TRIM_WHITESPACE,
                           base::SPLIT_WANT_NONEMPTY)) {
      auto fields = SplitNmcliTerseLine(line);
      if (fields.size() < 3 || fields[2] != "802-11-wireless" ||
          fields[0].empty()) {
        continue;
      }
      std::string ssid;
      std::string ssid_out;
      if (RunNmcli({"-t", "-g", "802-11-wireless.ssid", "con", "show", "uuid",
                    fields[0]},
                   &ssid_out, 5)) {
        ssid =
            std::string(base::TrimWhitespaceASCII(ssid_out, base::TRIM_ALL));
      }
      if (ssid.empty()) {
        ssid = fields[1];
      }
      if (!ssid.empty() && saved_set.insert(ssid).second) {
        snap.saved_wifi_ssids.push_back(ssid);
      }
    }
  }

  if (snap.has_wifi_device && snap.wifi_enabled) {
    if (RunNmcli({"-t", "-f", "ACTIVE,SSID,SIGNAL,SECURITY,DEVICE", "dev",
                  "wifi", "list", "--rescan", rescan_wifi ? "yes" : "no"},
                 &out, rescan_wifi ? 15 : 5)) {
      std::map<std::string, WifiNetworkInfo> by_ssid;
      for (const NmcliWifiNetwork& net : ParseNmcliWifiList(out)) {
        WifiNetworkInfo info;
        info.active = net.active;
        info.ssid = net.ssid;
        info.signal = std::clamp(net.signal, 0, 100);
        info.security = (net.security.empty() || net.security == "--")
                            ? "Open"
                            : net.security;
        info.device = net.device;
        info.saved = info.active || saved_set.count(net.ssid) > 0;

        auto it = by_ssid.find(net.ssid);
        if (it == by_ssid.end() || (info.active && !it->second.active) ||
            (info.active == it->second.active &&
             info.signal > it->second.signal)) {
          by_ssid[net.ssid] = std::move(info);
        }
      }

      for (auto& kv : by_ssid) {
        if (kv.second.active && snap.active_wifi.ssid.empty()) {
          snap.active_wifi.ssid = kv.second.ssid;
          snap.active_wifi.device = kv.second.device;
          snap.active_wifi.signal = kv.second.signal;
          snap.active_wifi.security = kv.second.security;
          PopulateIpDetails(kv.second.device, &snap.active_wifi.ipv4,
                            &snap.active_wifi.gateway, &snap.active_wifi.dns);
        }
        snap.wifi_networks.push_back(std::move(kv.second));
      }

      std::sort(snap.wifi_networks.begin(), snap.wifi_networks.end(),
                [](const WifiNetworkInfo& a, const WifiNetworkInfo& b) {
                  if (a.active != b.active) {
                    return a.active;
                  }
                  if (a.signal != b.signal) {
                    return a.signal > b.signal;
                  }
                  return a.ssid < b.ssid;
                });
    }
  }

  if (RunCommandTrimmed({"bluetoothctl", "show"}, &out) &&
      out.find("Controller ") != std::string::npos) {
    snap.has_bluetooth_adapter = true;
    snap.bluetooth_enabled = (out.find("Powered: yes") != std::string::npos);

    std::map<std::string, BluetoothDeviceInfo> bt_map;
    if (RunCommandTrimmed({"bluetoothctl", "devices"}, &out)) {
      ParseBluetoothDevices(out, false, false, &bt_map);
    }
    if (RunCommandTrimmed({"bluetoothctl", "devices", "Paired"}, &out)) {
      ParseBluetoothDevices(out, false, true, &bt_map);
    }
    if (RunCommandTrimmed({"bluetoothctl", "devices", "Connected"}, &out)) {
      ParseBluetoothDevices(out, true, true, &bt_map);
    }
    for (auto& kv : bt_map) {
      snap.bluetooth_devices.push_back(std::move(kv.second));
    }
    std::sort(snap.bluetooth_devices.begin(), snap.bluetooth_devices.end(),
              [](const BluetoothDeviceInfo& a, const BluetoothDeviceInfo& b) {
                if (a.connected != b.connected) {
                  return a.connected;
                }
                if (a.paired != b.paired) {
                  return a.paired;
                }
                return a.name < b.name;
              });
  }

  const bool has_wpctl =
      base::PathExists(base::FilePath("/usr/bin/wpctl"));
  const std::vector<std::string> audio_probe_argv =
      has_wpctl ? std::vector<std::string>{"wpctl", "status"}
                : std::vector<std::string>{"pactl", "info"};
  CommandResult audio_probe = RunBoundedCommandBlocking(
      audio_probe_argv, GetBoundedCommandDeadline(), true);
  const bool audio_probe_ok =
      !audio_probe.timed_out && audio_probe.exit_code == 0;
  if (audio_probe_ok) {
    if (has_wpctl) {
      out = std::string(
          base::TrimWhitespaceASCII(audio_probe.output, base::TRIM_ALL));
      ParseWpctlStatusOutput(out, &snap.audio_sinks, &snap.audio_sources);
      if (RunCommandTrimmed({"wpctl", "get-volume", "@DEFAULT_AUDIO_SINK@"},
                            &out)) {
        int pct = ParseWpctlVolumePercent(out);
        if (pct >= 0) {
          snap.audio_volume_percent = pct;
          snap.audio_volume = std::to_string(pct) + "%";
        }
        snap.audio_muted = (out.find("[MUTED]") != std::string::npos);
      }
      if (RunCommandTrimmed({"wpctl", "get-volume", "@DEFAULT_AUDIO_SOURCE@"},
                            &out)) {
        snap.mic_muted = (out.find("[MUTED]") != std::string::npos);
      }
    } else {
      if (RunCommandTrimmed({"pactl", "get-sink-volume", "@DEFAULT_SINK@"},
                            &out)) {
        size_t pct = out.find('%');
        if (pct != std::string::npos) {
          size_t start = pct;
          while (start > 0 && base::IsAsciiDigit(out[start - 1])) {
            --start;
          }
          snap.audio_volume = out.substr(start, pct - start + 1);
          base::StringToInt(out.substr(start, pct - start),
                            &snap.audio_volume_percent);
        }
      }
      if (RunCommandTrimmed({"pactl", "get-sink-mute", "@DEFAULT_SINK@"},
                            &out)) {
        snap.audio_muted = (out.find("yes") != std::string::npos);
      }
      if (RunCommandTrimmed({"pactl", "get-source-mute", "@DEFAULT_SOURCE@"},
                            &out)) {
        snap.mic_muted = (out.find("yes") != std::string::npos);
      }
    }
  } else {
    snap.audio_volume = AudioProbeFailureLabel(audio_probe);
    snap.audio_volume_percent = -1;
    snap.audio_muted = false;
    snap.mic_muted = false;
    snap.audio_sinks.clear();
    snap.audio_sources.clear();
  }

  snap.firewall_engine = DetectFirewallBackend();
  if (snap.firewall_engine == "ufw") {
    bool svc = RunCommandTrimmed({"systemctl", "is-active", "ufw"}, &out) &&
               out == "active";
    snap.firewall_active = svc && IsUfwEnabledInConfig();
    snap.firewall_status =
        snap.firewall_active ? "Active (UFW)" : "Inactive (UFW)";
  } else if (snap.firewall_engine == "firewalld") {
    snap.firewall_active =
        RunCommandTrimmed({"systemctl", "is-active", "firewalld"}, &out) &&
        out == "active";
    snap.firewall_status =
        snap.firewall_active ? "Active (firewalld)" : "Inactive (firewalld)";
  } else if (snap.firewall_engine == "nftables") {
    snap.firewall_active =
        RunCommandTrimmed({"systemctl", "is-active", "nftables"}, &out) &&
        out == "active";
    snap.firewall_status =
        snap.firewall_active ? "Active (nftables)" : "Inactive (nftables)";
  } else {
    snap.firewall_active = false;
    snap.firewall_status = "No firewall installed";
  }

  snap.location_enabled =
      ReadGsettingsBool("org.gnome.system.location", "enabled", false);
  snap.remember_recent_files = ReadGsettingsBool(
      "org.gnome.desktop.privacy", "remember-recent-files", true);
  snap.auto_delete_trash = ReadGsettingsBool(
      "org.gnome.desktop.privacy", "remove-old-trash-files", false);
  snap.auto_delete_temp = ReadGsettingsBool(
      "org.gnome.desktop.privacy", "remove-old-temp-files", false);
  snap.old_files_age_days =
      ReadGsettingsUint("org.gnome.desktop.privacy", "old-files-age", 30);

  base::FilePath home = GetHomeDir();
  base::FilePath trash_files = home.Append(".local/share/Trash/files");
  if (base::DirectoryExists(trash_files)) {
    snap.trash_bytes =
        static_cast<uint64_t>(base::ComputeDirectorySize(trash_files));
  }
  base::FilePath thumb_cache = home.Append(".cache/thumbnails");
  if (base::DirectoryExists(thumb_cache)) {
    snap.cache_thumbnails_bytes =
        static_cast<uint64_t>(base::ComputeDirectorySize(thumb_cache));
  }

  if (RunCommandTrimmed({"powerprofilesctl", "get"}, &out) && !out.empty()) {
    snap.power_profile = out;
  }
  snap.battery = ReadBatterySnapshot();

  if (RunCommandTrimmed({"timedatectl", "show", "-p", "Timezone", "-p", "NTP"},
                        &out)) {
    for (std::string_view line :
         base::SplitStringPiece(out, "\n", base::TRIM_WHITESPACE,
                                base::SPLIT_WANT_NONEMPTY)) {
      if (line.starts_with("Timezone=")) {
        snap.timezone = std::string(line.substr(9));
      } else if (line.starts_with("NTP=")) {
        snap.ntp_enabled = (line.substr(4) == "yes");
      }
    }
  }

  if (RunCommandTrimmed({"localectl", "status"}, &out)) {
    for (std::string_view line :
         base::SplitStringPiece(out, "\n", base::TRIM_WHITESPACE,
                                base::SPLIT_WANT_NONEMPTY)) {
      if (line.starts_with("System Locale:")) {
        size_t lang_pos = line.find("LANG=");
        if (lang_pos != std::string_view::npos) {
          snap.locale = std::string(line.substr(lang_pos + 5));
        }
      } else if (line.starts_with("X11 Layout:")) {
        snap.keyboard_layout = std::string(base::TrimWhitespaceASCII(
            line.substr(11), base::TRIM_ALL));
      }
    }
  }
  if (snap.locale.empty()) {
    std::unique_ptr<base::Environment> env = base::Environment::Create();
    if (auto lang = env->GetVar("LANG"); lang && !lang->empty()) {
      snap.locale = *lang;
    }
  }

  if (RunCommandTrimmed(
          {"df", "-B1", "--output=source,fstype,size,used,avail,target", "-x",
           "tmpfs", "-x", "devtmpfs", "-x", "squashfs", "-x", "overlay", "-x",
           "efivarfs"},
          &out)) {
    snap.storage_volumes = ParseDfB1Output(out);
    if (!snap.storage_volumes.empty()) {
      const auto& root_vol = snap.storage_volumes.front();
      snap.storage_summary = FormatBytesHuman(root_vol.used_bytes) + " / " +
                             FormatBytesHuman(root_vol.size_bytes);
    }
  }

  CollectStartupApps(&snap.startup_apps);
  CollectDefaultApps(&snap.default_apps);

  return snap;
}

bool AmeliaSettingsClient::SetWifiEnabled(bool enabled) const {
  SetDaemonSetting("network.wifi.enabled", base::Value(enabled));
  return RunNmcli({"radio", "wifi", enabled ? "on" : "off"}, nullptr, 10);
}

bool AmeliaSettingsClient::ConnectSavedOrOpenWifi(const std::string& ssid,
                                                  bool is_saved) const {
  return ConnectWifiBlocking(ssid, std::string(), is_saved, nullptr);
}

bool AmeliaSettingsClient::DisconnectWifi(const std::string& device,
                                          const std::string& ssid) const {
  return DisconnectWifiBlocking(device, ssid);
}

bool AmeliaSettingsClient::ForgetWifi(const std::string& ssid) const {
  return ForgetWifiBlocking(ssid);
}

bool AmeliaSettingsClient::SetBluetoothEnabled(bool enabled) const {
  SetDaemonSetting("bluetooth.enabled", base::Value(enabled));
  std::string out;
  return RunCommandTrimmed(
      {"bluetoothctl", "--timeout", "5", "power", enabled ? "on" : "off"},
      &out);
}

bool AmeliaSettingsClient::ScanBluetooth() const {
  std::string out;
  return RunCommandTrimmed(
      {"bluetoothctl", "--timeout", "4", "scan", "on"}, &out);
}

bool AmeliaSettingsClient::ConnectBluetooth(const std::string& mac) const {
  if (!IsValidBluetoothMac(mac)) {
    return false;
  }
  std::string out;
  return RunCommandTrimmed(
      {"bluetoothctl", "--timeout", "15", "connect", mac}, &out);
}

bool AmeliaSettingsClient::DisconnectBluetooth(const std::string& mac) const {
  if (!IsValidBluetoothMac(mac)) {
    return false;
  }
  std::string out;
  return RunCommandTrimmed(
      {"bluetoothctl", "--timeout", "15", "disconnect", mac}, &out);
}

bool AmeliaSettingsClient::PairAndConnectBluetooth(
    const std::string& mac) const {
  if (!IsValidBluetoothMac(mac)) {
    return false;
  }
  std::string out;
  if (!RunCommandTrimmed(
          {"bluetoothctl", "--timeout", "15", "pair", mac}, &out)) {
    return false;
  }
  RunCommandTrimmed({"bluetoothctl", "--timeout", "10", "trust", mac}, &out);
  return RunCommandTrimmed(
      {"bluetoothctl", "--timeout", "15", "connect", mac}, &out);
}

bool AmeliaSettingsClient::RemoveBluetooth(const std::string& mac) const {
  if (!IsValidBluetoothMac(mac)) {
    return false;
  }
  std::string out;
  return RunCommandTrimmed(
      {"bluetoothctl", "--timeout", "15", "remove", mac}, &out);
}

bool AmeliaSettingsClient::SetMicMuted(bool muted) const {
  std::string out;
  if (base::PathExists(base::FilePath("/usr/bin/wpctl"))) {
    return RunCommandTrimmed(
        {"wpctl", "set-mute", "@DEFAULT_AUDIO_SOURCE@", muted ? "1" : "0"},
        &out);
  }
  return RunCommandTrimmed(
      {"pactl", "set-source-mute", "@DEFAULT_SOURCE@", muted ? "1" : "0"},
      &out);
}

bool AmeliaSettingsClient::SetPowerProfile(const std::string& profile) const {
  if (!IsValidSafeToken(profile)) {
    return false;
  }
  SetDaemonSetting("power.profile", base::Value(profile));
  std::string out;
  return RunCommandTrimmed({"powerprofilesctl", "set", profile}, &out);
}

bool AmeliaSettingsClient::AdjustAudioVolume(const std::string& delta) const {
  std::string out;
  if (base::PathExists(base::FilePath("/usr/bin/wpctl"))) {
    std::string val = delta;
    if (val == "+5%") {
      val = "5%+";
    } else if (val == "-5%") {
      val = "5%-";
    }
    return RunCommandTrimmed(
        {"wpctl", "set-volume", "-l", "1.0", "@DEFAULT_AUDIO_SINK@", val},
        &out);
  }
  return RunCommandTrimmed(
      {"pactl", "set-sink-volume", "@DEFAULT_SINK@", delta}, &out);
}

bool AmeliaSettingsClient::SetAudioVolumePercent(int percent) const {
  percent = std::clamp(percent, 0, 100);
  std::string out;
  if (base::PathExists(base::FilePath("/usr/bin/wpctl"))) {
    return RunCommandTrimmed({"wpctl", "set-volume", "@DEFAULT_AUDIO_SINK@",
                              std::to_string(percent) + "%"},
                             &out);
  }
  return RunCommandTrimmed({"pactl", "set-sink-volume", "@DEFAULT_SINK@",
                            std::to_string(percent) + "%"},
                           &out);
}

bool AmeliaSettingsClient::ToggleAudioMute() const {
  std::string out;
  if (base::PathExists(base::FilePath("/usr/bin/wpctl"))) {
    return RunCommandTrimmed(
        {"wpctl", "set-mute", "@DEFAULT_AUDIO_SINK@", "toggle"}, &out);
  }
  return RunCommandTrimmed(
      {"pactl", "set-sink-mute", "@DEFAULT_SINK@", "toggle"}, &out);
}

bool AmeliaSettingsClient::SetDefaultAudioSink(const std::string& id) const {
  if (!IsValidSafeToken(id)) {
    return false;
  }
  std::string out;
  if (base::PathExists(base::FilePath("/usr/bin/wpctl"))) {
    return RunCommandTrimmed({"wpctl", "set-default", id}, &out);
  }
  return RunCommandTrimmed({"pactl", "set-default-sink", id}, &out);
}

bool AmeliaSettingsClient::SetDefaultAudioSource(const std::string& id) const {
  if (!IsValidSafeToken(id)) {
    return false;
  }
  std::string out;
  if (base::PathExists(base::FilePath("/usr/bin/wpctl"))) {
    return RunCommandTrimmed({"wpctl", "set-default", id}, &out);
  }
  return RunCommandTrimmed({"pactl", "set-default-source", id}, &out);
}

bool AmeliaSettingsClient::SetHostname(const std::string& hostname) const {
  if (!IsValidHostname(hostname)) {
    return false;
  }
  std::string out;
  return RunInteractiveCommandTrimmed({"hostnamectl", "set-hostname", hostname},
                                      &out);
}

bool AmeliaSettingsClient::SetFirewallEnabled(
    bool enabled,
    const std::string& engine) const {
  std::string out;
  if (engine == "ufw") {
    if (enabled) {
      return RunInteractiveCommandTrimmed({"pkexec", "ufw", "--force", "enable"},
                                          &out);
    }
    return RunInteractiveCommandTrimmed({"pkexec", "ufw", "disable"}, &out);
  }
  if (engine == "firewalld") {
    return RunInteractiveCommandTrimmed({"pkexec", "systemctl",
                                         enabled ? "enable" : "disable", "--now",
                                         "firewalld"},
                                        &out);
  }
  if (engine == "nftables") {
    return RunInteractiveCommandTrimmed({"pkexec", "systemctl",
                                         enabled ? "enable" : "disable", "--now",
                                         "nftables"},
                                        &out);
  }
  return false;
}

bool AmeliaSettingsClient::SetLocationEnabled(bool enabled) const {
  return RunGsettingsCommand(
      {"set", "org.gnome.system.location", "enabled",
       enabled ? "true" : "false"});
}

bool AmeliaSettingsClient::SetRememberRecentFiles(bool enabled) const {
  return RunGsettingsCommand(
      {"set", "org.gnome.desktop.privacy", "remember-recent-files",
       enabled ? "true" : "false"});
}

bool AmeliaSettingsClient::SetRemoveOldTrash(bool enabled) const {
  return RunGsettingsCommand(
      {"set", "org.gnome.desktop.privacy", "remove-old-trash-files",
       enabled ? "true" : "false"});
}

bool AmeliaSettingsClient::SetRemoveOldTemp(bool enabled) const {
  return RunGsettingsCommand(
      {"set", "org.gnome.desktop.privacy", "remove-old-temp-files",
       enabled ? "true" : "false"});
}

bool AmeliaSettingsClient::SetOldFilesAgeDays(int days) const {
  days = std::clamp(days, 1, 365);
  return RunGsettingsCommand({"set", "org.gnome.desktop.privacy",
                              "old-files-age", std::to_string(days)});
}

bool AmeliaSettingsClient::EmptyTrash() const {
  base::FilePath trash = GetHomeDir().Append(".local/share/Trash");
  bool ok = true;
  for (const char* sub : {"files", "info"}) {
    base::FilePath dir = trash.Append(sub);
    if (!base::DirectoryExists(dir)) {
      continue;
    }
    base::FileEnumerator fe(
        dir, false,
        base::FileEnumerator::FILES | base::FileEnumerator::DIRECTORIES);
    for (base::FilePath p = fe.Next(); !p.empty(); p = fe.Next()) {
      if (!base::DeletePathRecursively(p)) {
        ok = false;
      }
    }
  }
  return ok;
}

bool AmeliaSettingsClient::ClearThumbnailCache() const {
  base::FilePath cache = GetHomeDir().Append(".cache/thumbnails");
  if (!base::DirectoryExists(cache)) {
    return true;
  }
  bool ok = true;
  base::FileEnumerator fe(
      cache, false,
      base::FileEnumerator::FILES | base::FileEnumerator::DIRECTORIES);
  for (base::FilePath p = fe.Next(); !p.empty(); p = fe.Next()) {
    if (!base::DeletePathRecursively(p)) {
      ok = false;
    }
  }
  return ok;
}

bool AmeliaSettingsClient::SetNtpEnabled(bool enabled) const {
  std::string out;
  return RunInteractiveCommandTrimmed(
      {"timedatectl", "set-ntp", enabled ? "true" : "false"}, &out);
}

bool AmeliaSettingsClient::SetTimezone(const std::string& timezone) const {
  if (!IsValidSafeToken(timezone)) {
    return false;
  }
  std::string out;
  return RunInteractiveCommandTrimmed({"timedatectl", "set-timezone", timezone},
                                      &out);
}

bool AmeliaSettingsClient::SetLocale(const std::string& locale) const {
  if (!IsValidSafeToken(locale)) {
    return false;
  }
  std::string out;
  return RunInteractiveCommandTrimmed({"localectl", "set-locale", "LANG=" + locale},
                                      &out);
}

bool AmeliaSettingsClient::SetKeyboardLayout(const std::string& layout) const {
  if (!IsValidSafeToken(layout)) {
    return false;
  }
  std::string out;
  return RunInteractiveCommandTrimmed({"localectl", "set-x11-keymap", layout},
                                      &out);
}

bool AmeliaSettingsClient::SetStartupAppEnabled(const std::string& filename,
                                                bool enabled) const {
  if (filename.empty() || filename.find('/') != std::string::npos ||
      filename.find("..") != std::string::npos ||
      !filename.ends_with(".desktop")) {
    return false;
  }
  base::FilePath user_dir = GetHomeDir().Append(".config/autostart");
  if (!base::CreateDirectory(user_dir)) {
    return false;
  }
  base::FilePath user_file = user_dir.Append(filename);
  std::string content;
  if (!base::ReadFileToString(user_file, &content)) {
    base::FilePath sys_file = base::FilePath("/etc/xdg/autostart").Append(filename);
    if (!base::ReadFileToString(sys_file, &content)) {
      return false;
    }
  }

  std::vector<std::string> lines = base::SplitString(
      content, "\n", base::KEEP_WHITESPACE, base::SPLIT_WANT_ALL);
  bool updated = false;
  for (std::string& line : lines) {
    if (line.starts_with("Hidden=")) {
      line = enabled ? "Hidden=false" : "Hidden=true";
      updated = true;
    }
  }
  if (!updated) {
    lines.push_back(enabled ? "Hidden=false" : "Hidden=true");
  }
  std::string out = base::JoinString(lines, "\n");
  if (!out.empty() && out.back() != '\n') {
    out.push_back('\n');
  }
  return base::WriteFile(user_file, out);
}

bool AmeliaSettingsClient::SetDefaultAppForMime(
    const std::string& mime_type,
    const std::string& desktop_id) const {
  if (!IsValidSafeToken(mime_type) || !IsValidSafeToken(desktop_id)) {
    return false;
  }
  std::string out;
  if (mime_type == "x-scheme-handler/http") {
    return RunCommandTrimmed(
        {"xdg-settings", "set", "default-web-browser", desktop_id}, &out);
  }
  return RunCommandTrimmed({"xdg-mime", "default", desktop_id, mime_type},
                           &out);
}

bool AmeliaSettingsClient::SetDaemonSetting(const std::string& key,
                                            base::Value value) const {
  if (!IsDaemonAvailable()) {
    return false;
  }
  base::DictValue params;
  params.Set("key", key);
  params.Set("value", std::move(value));
  return RpcCall("setting.set", std::move(params)).has_value();
}

}
