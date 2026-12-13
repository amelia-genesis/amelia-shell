#ifndef ASH_AMELIA_STORE_STORE_APPSTREAM_PARSER_H_
#define ASH_AMELIA_STORE_STORE_APPSTREAM_PARSER_H_

#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ash::amelia_store {

struct RawAppStreamComponent {
  RawAppStreamComponent();
  RawAppStreamComponent(const RawAppStreamComponent&);
  RawAppStreamComponent(RawAppStreamComponent&&);
  RawAppStreamComponent& operator=(const RawAppStreamComponent&);
  RawAppStreamComponent& operator=(RawAppStreamComponent&&);
  ~RawAppStreamComponent();

  std::string source;
  std::string id;
  std::string package_name;
  std::string desktop_id;
  std::string remote;
  std::string bundle_ref;
  std::string origin;
  std::string name;
  std::string summary;
  std::string description;
  std::string developer;
  std::string license;
  std::string homepage_url;
  std::string version;
  std::string stock_icon;
  std::string remote_icon_url;
  std::vector<std::pair<int, std::string>> cached_icons;
  std::vector<std::string> categories;
  std::vector<std::string> keywords;
  std::vector<std::string> screenshots;
};

std::string NormalizeAppStreamId(std::string_view id);
bool IsBrowserPwaIdentifier(std::string_view text);
std::string HtmlDescriptionToPlainText(std::string_view html);
std::unordered_set<std::string> ParseFeaturedComponentsXml(
    std::string_view xml_text);
std::vector<RawAppStreamComponent> ParseAppStreamXml(
    std::string_view xml_text,
    const std::string& remote_name);
std::vector<RawAppStreamComponent> ParseDep11Yaml(std::string_view yaml_text);

}

#endif
