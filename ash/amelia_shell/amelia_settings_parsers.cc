#include "ash/amelia_shell/amelia_settings_parsers.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <unordered_set>

namespace ash::amelia {

namespace {

std::string_view Trim(std::string_view sv) {
  size_t b = 0;
  while (b < sv.size() &&
         (sv[b] == ' ' || sv[b] == '\t' || sv[b] == '\r' || sv[b] == '\n')) {
    ++b;
  }
  size_t e = sv.size();
  while (e > b && (sv[e - 1] == ' ' || sv[e - 1] == '\t' ||
                   sv[e - 1] == '\r' || sv[e - 1] == '\n')) {
    --e;
  }
  return sv.substr(b, e - b);
}

std::string StripQuotes(std::string_view sv) {
  sv = Trim(sv);
  if (sv.size() >= 2 && ((sv.front() == '"' && sv.back() == '"') ||
                         (sv.front() == '\'' && sv.back() == '\''))) {
    sv = sv.substr(1, sv.size() - 2);
  }
  return std::string(sv);
}

std::vector<std::string_view> SplitWhitespace(std::string_view sv) {
  std::vector<std::string_view> out;
  size_t i = 0;
  while (i < sv.size()) {
    while (i < sv.size() &&
           (sv[i] == ' ' || sv[i] == '\t' || sv[i] == '\r')) {
      ++i;
    }
    if (i >= sv.size()) {
      break;
    }
    size_t start = i;
    while (i < sv.size() && sv[i] != ' ' && sv[i] != '\t' && sv[i] != '\r') {
      ++i;
    }
    out.push_back(sv.substr(start, i - start));
  }
  return out;
}

uint64_t ParseUint64(std::string_view sv) {
  std::string tmp(Trim(sv));
  if (tmp.empty()) {
    return 0;
  }
  char* end = nullptr;
  unsigned long long v = std::strtoull(tmp.c_str(), &end, 10);
  if (end == tmp.c_str() || *end != '\0') {
    return 0;
  }
  return static_cast<uint64_t>(v);
}

}

OsReleaseInfo ParseOsReleaseContent(std::string_view content) {
  OsReleaseInfo info;
  size_t pos = 0;
  while (pos < content.size()) {
    size_t nl = content.find('\n', pos);
    std::string_view line = Trim(nl == std::string_view::npos
                                     ? content.substr(pos)
                                     : content.substr(pos, nl - pos));
    pos = (nl == std::string_view::npos) ? content.size() : nl + 1;
    if (line.empty() || line.front() == '#') {
      continue;
    }
    size_t eq = line.find('=');
    if (eq == std::string_view::npos) {
      continue;
    }
    std::string_view key = line.substr(0, eq);
    std::string val = StripQuotes(line.substr(eq + 1));
    if (key == "PRETTY_NAME") {
      info.pretty_name = std::move(val);
    } else if (key == "NAME") {
      info.name = std::move(val);
    } else if (key == "ID") {
      info.id = std::move(val);
    } else if (key == "VERSION_ID") {
      info.version_id = std::move(val);
    } else if (key == "LOGO") {
      info.logo = std::move(val);
    } else if (key == "HOME_URL") {
      info.home_url = std::move(val);
    }
  }
  if (info.pretty_name.empty()) {
    info.pretty_name = info.name.empty() ? "Linux" : info.name;
  }
  return info;
}

uint64_t ParseLsblkDiskTotalBytes(std::string_view output) {
  uint64_t total = 0;
  size_t pos = 0;
  while (pos < output.size()) {
    size_t nl = output.find('\n', pos);
    std::string_view line = Trim(nl == std::string_view::npos
                                     ? output.substr(pos)
                                     : output.substr(pos, nl - pos));
    pos = (nl == std::string_view::npos) ? output.size() : nl + 1;
    auto cols = SplitWhitespace(line);
    if (cols.size() >= 2 && cols[1] == "disk") {
      total += ParseUint64(cols[0]);
    }
  }
  return total;
}

std::vector<StorageVolumeInfo> ParseDfB1Output(std::string_view output) {
  std::vector<StorageVolumeInfo> out;
  std::unordered_set<std::string> seen_targets;
  size_t pos = 0;
  bool header_skipped = false;
  while (pos < output.size()) {
    size_t nl = output.find('\n', pos);
    std::string_view line = Trim(nl == std::string_view::npos
                                     ? output.substr(pos)
                                     : output.substr(pos, nl - pos));
    pos = (nl == std::string_view::npos) ? output.size() : nl + 1;
    if (line.empty()) {
      continue;
    }
    if (!header_skipped && line.starts_with("Filesystem")) {
      header_skipped = true;
      continue;
    }
    auto cols = SplitWhitespace(line);
    if (cols.size() < 6) {
      continue;
    }
    std::string target;
    for (size_t i = 5; i < cols.size(); ++i) {
      if (i > 5) {
        target.push_back(' ');
      }
      target.append(cols[i]);
    }
    if (target.starts_with("/snap/") || target == "/boot/efi") {
      continue;
    }
    if (!seen_targets.insert(target).second) {
      continue;
    }
    StorageVolumeInfo vol;
    vol.source = std::string(cols[0]);
    vol.fstype = std::string(cols[1]);
    vol.size_bytes = ParseUint64(cols[2]);
    vol.used_bytes = ParseUint64(cols[3]);
    vol.avail_bytes = ParseUint64(cols[4]);
    vol.target = std::move(target);
    if (vol.size_bytes > 0) {
      out.push_back(std::move(vol));
    }
  }
  return out;
}

void ParseWpctlStatusOutput(std::string_view output,
                            std::vector<AudioNodeInfo>* sinks_out,
                            std::vector<AudioNodeInfo>* sources_out) {
  sinks_out->clear();
  sources_out->clear();
  enum class Section { kOther, kAudioSinks, kAudioSources };
  Section sec = Section::kOther;
  bool in_audio = false;

  size_t pos = 0;
  while (pos < output.size()) {
    size_t nl = output.find('\n', pos);
    std::string_view line = (nl == std::string_view::npos)
                                ? output.substr(pos)
                                : output.substr(pos, nl - pos);
    pos = (nl == std::string_view::npos) ? output.size() : nl + 1;

    std::string_view trimmed = Trim(line);
    if (trimmed == "Audio") {
      in_audio = true;
      sec = Section::kOther;
      continue;
    }
    if (trimmed == "Video" || trimmed == "Settings") {
      in_audio = false;
      sec = Section::kOther;
      continue;
    }
    if (!in_audio) {
      continue;
    }
    if (trimmed.find("Sinks:") != std::string_view::npos) {
      sec = Section::kAudioSinks;
      continue;
    }
    if (trimmed.find("Sources:") != std::string_view::npos) {
      sec = Section::kAudioSources;
      continue;
    }
    if (trimmed.find("Devices:") != std::string_view::npos ||
        trimmed.find("Filters:") != std::string_view::npos ||
        trimmed.find("Streams:") != std::string_view::npos) {
      sec = Section::kOther;
      continue;
    }
    if (sec == Section::kOther) {
      continue;
    }

    size_t dot = trimmed.find('.');
    if (dot == std::string_view::npos) {
      continue;
    }
    size_t star = trimmed.find('*');
    bool is_default = (star != std::string_view::npos && star < dot);

    size_t id_end = dot;
    size_t id_start = id_end;
    while (id_start > 0 &&
           std::isdigit(static_cast<unsigned char>(trimmed[id_start - 1]))) {
      --id_start;
    }
    if (id_start == id_end) {
      continue;
    }

    AudioNodeInfo node;
    node.id = std::string(trimmed.substr(id_start, id_end - id_start));
    node.is_default = is_default;

    std::string_view rest = Trim(trimmed.substr(dot + 1));
    size_t bracket = rest.find('[');
    if (bracket != std::string_view::npos) {
      rest = Trim(rest.substr(0, bracket));
    }
    node.name = std::string(rest);
    if (!node.id.empty() && !node.name.empty()) {
      if (sec == Section::kAudioSinks) {
        sinks_out->push_back(std::move(node));
      } else {
        sources_out->push_back(std::move(node));
      }
    }
  }
}

int ParseWpctlVolumePercent(std::string_view output) {
  size_t col = output.find("Volume:");
  if (col == std::string_view::npos) {
    return -1;
  }
  std::string rest(Trim(output.substr(col + 7)));
  char* end = nullptr;
  double v = std::strtod(rest.c_str(), &end);
  if (end == rest.c_str()) {
    return -1;
  }
  int pct = static_cast<int>(v * 100.0 + 0.5);
  return std::clamp(pct, 0, 150);
}

bool IsValidHostname(std::string_view hostname) {
  if (hostname.empty() || hostname.size() > 63 || hostname.front() == '-' ||
      hostname.back() == '-') {
    return false;
  }
  for (char c : hostname) {
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-') {
      return false;
    }
  }
  return true;
}

bool IsValidSafeToken(std::string_view token) {
  if (token.empty() || token.size() > 160 || token.front() == '-') {
    return false;
  }
  for (char c : token) {
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '.' &&
        c != '-' && c != '_' && c != '/' && c != '+' && c != '@' &&
        c != ':') {
      return false;
    }
  }
  return true;
}

std::string FormatBytesHuman(uint64_t bytes) {
  const double b = static_cast<double>(bytes);
  char buf[48];
  if (bytes >= 1000000000000ULL) {
    std::snprintf(buf, sizeof(buf), "%.1f TB", b / 1e12);
  } else if (bytes >= 1000000000ULL) {
    std::snprintf(buf, sizeof(buf), "%.1f GB", b / 1e9);
  } else if (bytes >= 1000000ULL) {
    std::snprintf(buf, sizeof(buf), "%.1f MB", b / 1e6);
  } else if (bytes >= 1000ULL) {
    std::snprintf(buf, sizeof(buf), "%.1f KB", b / 1e3);
  } else {
    std::snprintf(buf, sizeof(buf), "%llu B",
                  static_cast<unsigned long long>(bytes));
  }
  return std::string(buf);
}

std::string ExtractUrlHost(std::string_view url) {
  std::string_view s = Trim(url);
  if (size_t scheme = s.find("://"); scheme != std::string_view::npos) {
    s = s.substr(scheme + 3);
  }
  size_t slash = s.find_first_of("/?#");
  if (slash != std::string_view::npos) {
    s = s.substr(0, slash);
  }
  if (s.starts_with("www.") && s.size() > 4) {
    s = s.substr(4);
  }
  return std::string(s);
}

}
