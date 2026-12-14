#ifndef ASH_AMELIA_SHELL_AMELIA_SETTINGS_PARSERS_H_
#define ASH_AMELIA_SHELL_AMELIA_SETTINGS_PARSERS_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ash::amelia {

struct OsReleaseInfo {
  std::string pretty_name;
  std::string name;
  std::string id;
  std::string version_id;
  std::string logo;
  std::string home_url;
};

struct StorageVolumeInfo {
  std::string source;
  std::string fstype;
  std::string target;
  uint64_t size_bytes = 0;
  uint64_t used_bytes = 0;
  uint64_t avail_bytes = 0;
};

struct AudioNodeInfo {
  std::string id;
  std::string name;
  bool is_default = false;
};

OsReleaseInfo ParseOsReleaseContent(std::string_view content);
uint64_t ParseLsblkDiskTotalBytes(std::string_view output);
std::vector<StorageVolumeInfo> ParseDfB1Output(std::string_view output);
void ParseWpctlStatusOutput(std::string_view output,
                            std::vector<AudioNodeInfo>* sinks_out,
                            std::vector<AudioNodeInfo>* sources_out);
int ParseWpctlVolumePercent(std::string_view output);
bool IsValidHostname(std::string_view hostname);
bool IsValidSafeToken(std::string_view token);
std::string FormatBytesHuman(uint64_t bytes);
std::string ExtractUrlHost(std::string_view url);

}

#endif
