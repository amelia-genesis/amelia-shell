#include "ash/amelia_store/store_appstream_parser.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <sstream>

namespace ash::amelia_store {

namespace {

std::string_view TrimView(std::string_view sv) {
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

std::string Trim(std::string_view sv) {
  return std::string(TrimView(sv));
}

std::string ToLower(std::string_view sv) {
  std::string out(sv);
  for (char& c : out) {
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  }
  return out;
}

std::string UnescapeYamlScalar(std::string_view sv) {
  std::string s = Trim(sv);
  if (s.size() >= 2 && s.front() == '"' && s.back() == '"') {
    std::string out;
    out.reserve(s.size() - 2);
    for (size_t i = 1; i + 1 < s.size(); ++i) {
      if (s[i] == '\\' && i + 2 < s.size()) {
        char n = s[++i];
        if (n == 'n') {
          out.push_back('\n');
        } else if (n == 't') {
          out.push_back('\t');
        } else {
          out.push_back(n);
        }
      } else {
        out.push_back(s[i]);
      }
    }
    return out;
  }
  if (s.size() >= 2 && s.front() == '\'' && s.back() == '\'') {
    std::string out;
    out.reserve(s.size() - 2);
    for (size_t i = 1; i + 1 < s.size(); ++i) {
      if (s[i] == '\'' && i + 2 < s.size() && s[i + 1] == '\'') {
        out.push_back('\'');
        ++i;
      } else {
        out.push_back(s[i]);
      }
    }
    return out;
  }
  return s;
}

std::string DecodeXmlEntities(std::string_view sv) {
  std::string out;
  out.reserve(sv.size());
  for (size_t i = 0; i < sv.size(); ++i) {
    if (sv[i] != '&') {
      out.push_back(sv[i]);
      continue;
    }
    size_t semi = sv.find(';', i + 1);
    if (semi == std::string_view::npos || semi - i > 10) {
      out.push_back(sv[i]);
      continue;
    }
    std::string_view ent = sv.substr(i + 1, semi - i - 1);
    if (ent == "amp") {
      out.push_back('&');
    } else if (ent == "lt") {
      out.push_back('<');
    } else if (ent == "gt") {
      out.push_back('>');
    } else if (ent == "quot") {
      out.push_back('"');
    } else if (ent == "apos" || ent == "#39") {
      out.push_back('\'');
    } else if (ent == "nbsp") {
      out.push_back(' ');
    } else if (ent.size() >= 2 && ent[0] == '#') {
      int code = 0;
      if (ent[1] == 'x' || ent[1] == 'X') {
        code = static_cast<int>(
            std::strtol(std::string(ent.substr(2)).c_str(), nullptr, 16));
      } else {
        code = static_cast<int>(
            std::strtol(std::string(ent.substr(1)).c_str(), nullptr, 10));
      }
      if (code >= 32 && code < 127) {
        out.push_back(static_cast<char>(code));
      } else {
        out.push_back(' ');
      }
    } else {
      out.append(sv.substr(i, semi - i + 1));
    }
    i = semi;
  }
  return out;
}

std::string ExtractAttr(std::string_view attrs, std::string_view name) {
  size_t pos = 0;
  while (pos < attrs.size()) {
    size_t found = attrs.find(name, pos);
    if (found == std::string_view::npos) {
      return "";
    }
    if (found > 0 &&
        std::isalnum(static_cast<unsigned char>(attrs[found - 1]))) {
      pos = found + name.size();
      continue;
    }
    size_t eq = attrs.find('=', found + name.size());
    if (eq == std::string_view::npos) {
      return "";
    }
    bool only_space = true;
    for (size_t i = found + name.size(); i < eq; ++i) {
      if (attrs[i] != ' ' && attrs[i] != '\t') {
        only_space = false;
        break;
      }
    }
    if (!only_space) {
      pos = found + name.size();
      continue;
    }
    size_t q = eq + 1;
    while (q < attrs.size() && (attrs[q] == ' ' || attrs[q] == '\t')) {
      ++q;
    }
    if (q >= attrs.size() || (attrs[q] != '"' && attrs[q] != '\'')) {
      return "";
    }
    char quote = attrs[q];
    size_t end = attrs.find(quote, q + 1);
    if (end == std::string_view::npos) {
      return "";
    }
    return DecodeXmlEntities(attrs.substr(q + 1, end - q - 1));
  }
  return "";
}

bool HasXmlLangAttr(std::string_view attrs) {
  return attrs.find("xml:lang=") != std::string_view::npos ||
         attrs.find("xml:lang ") != std::string_view::npos;
}

std::string ResolveUrl(const std::string& base, const std::string& url) {
  if (url.empty()) {
    return "";
  }
  if (url.starts_with("http://") || url.starts_with("https://") ||
      url.starts_with("file://")) {
    return url;
  }
  if (base.empty()) {
    return "";
  }
  if (base.back() == '/' && url.front() == '/') {
    return base + url.substr(1);
  }
  if (base.back() != '/' && url.front() != '/') {
    return base + "/" + url;
  }
  return base + url;
}

bool EndsWithIgnoreCase(std::string_view s, std::string_view suffix) {
  if (s.size() < suffix.size()) {
    return false;
  }
  return ToLower(s.substr(s.size() - suffix.size())) == ToLower(suffix);
}

bool IsSupportedRemoteMediaUrl(std::string_view url) {
  return (url.starts_with("https://") || url.starts_with("http://")) &&
         !EndsWithIgnoreCase(url, ".jxl");
}

void PushUnique(std::vector<std::string>& vec, const std::string& val) {
  if (val.empty()) {
    return;
  }
  if (std::find(vec.begin(), vec.end(), val) == vec.end()) {
    vec.push_back(val);
  }
}

void ParseXmlComponentBody(std::string_view body,
                           RawAppStreamComponent& comp) {
  size_t pos = 0;
  bool in_developer = false;
  bool in_categories = false;
  bool in_keywords = false;
  bool keywords_localized = false;
  bool in_screenshots = false;
  bool in_screenshot = false;
  bool in_releases = false;
  std::string current_screenshot_source;
  std::string current_screenshot_fallback;

  auto find_close_tag = [](std::string_view text,
                           size_t from,
                           std::string_view tag,
                           size_t* out_end_pos) -> std::string_view {
    std::string close_pat = "</" + std::string(tag) + ">";
    size_t close = text.find(close_pat, from);
    if (close == std::string_view::npos) {
      *out_end_pos = text.size();
      return text.substr(from);
    }
    *out_end_pos = close + close_pat.size();
    return text.substr(from, close - from);
  };

  while (pos < body.size()) {
    size_t lt = body.find('<', pos);
    if (lt == std::string_view::npos) {
      break;
    }
    if (lt + 3 < body.size() && body.substr(lt, 4) == "<!--") {
      size_t end_cmt = body.find("-->", lt + 4);
      pos = (end_cmt == std::string_view::npos) ? body.size() : end_cmt + 3;
      continue;
    }
    size_t gt = body.find('>', lt + 1);
    if (gt == std::string_view::npos) {
      break;
    }
    std::string_view tag_raw = body.substr(lt + 1, gt - lt - 1);
    bool self_closing = false;
    if (!tag_raw.empty() && tag_raw.back() == '/') {
      self_closing = true;
      tag_raw.remove_suffix(1);
    }
    std::string_view tag_trim = TrimView(tag_raw);
    if (tag_trim.empty()) {
      pos = gt + 1;
      continue;
    }
    if (tag_trim.front() == '/') {
      std::string_view close_name = TrimView(tag_trim.substr(1));
      if (close_name == "developer") {
        in_developer = false;
      } else if (close_name == "categories") {
        in_categories = false;
      } else if (close_name == "keywords") {
        in_keywords = false;
        keywords_localized = false;
      } else if (close_name == "screenshots") {
        in_screenshots = false;
      } else if (close_name == "screenshot") {
        if (in_screenshot) {
          std::string chosen = !current_screenshot_source.empty()
                                   ? current_screenshot_source
                                   : current_screenshot_fallback;
          if (IsSupportedRemoteMediaUrl(chosen) && comp.screenshots.size() < 4) {
            PushUnique(comp.screenshots, chosen);
          }
        }
        in_screenshot = false;
        current_screenshot_source.clear();
        current_screenshot_fallback.clear();
      } else if (close_name == "releases") {
        in_releases = false;
      }
      pos = gt + 1;
      continue;
    }

    size_t sp = tag_trim.find_first_of(" \t\r\n");
    std::string_view tag_name =
        (sp == std::string_view::npos) ? tag_trim : tag_trim.substr(0, sp);
    std::string_view attrs = (sp == std::string_view::npos)
                                 ? std::string_view()
                                 : tag_trim.substr(sp + 1);

    if (tag_name == "developer") {
      if (!self_closing) {
        in_developer = true;
      }
      pos = gt + 1;
      continue;
    }
    if (tag_name == "categories") {
      if (!self_closing) {
        in_categories = true;
      }
      pos = gt + 1;
      continue;
    }
    if (tag_name == "keywords") {
      if (!self_closing) {
        in_keywords = true;
        keywords_localized = HasXmlLangAttr(attrs);
      }
      pos = gt + 1;
      continue;
    }
    if (tag_name == "screenshots") {
      if (!self_closing) {
        in_screenshots = true;
      }
      pos = gt + 1;
      continue;
    }
    if (tag_name == "screenshot" && in_screenshots) {
      if (!self_closing) {
        in_screenshot = true;
        current_screenshot_source.clear();
        current_screenshot_fallback.clear();
      }
      pos = gt + 1;
      continue;
    }
    if (tag_name == "releases") {
      if (!self_closing) {
        in_releases = true;
      }
      pos = gt + 1;
      continue;
    }
    if (tag_name == "release" && in_releases) {
      if (comp.version.empty()) {
        comp.version = ExtractAttr(attrs, "version");
      }
      if (self_closing) {
        pos = gt + 1;
      } else {
        size_t next_pos = gt + 1;
        find_close_tag(body, gt + 1, "release", &next_pos);
        pos = next_pos;
      }
      continue;
    }

    if (self_closing) {
      pos = gt + 1;
      continue;
    }

    if (tag_name == "description" && !in_releases && !in_screenshot) {
      size_t next_pos = gt + 1;
      std::string_view inner =
          find_close_tag(body, gt + 1, "description", &next_pos);
      if (!HasXmlLangAttr(attrs) && comp.description.empty()) {
        comp.description = HtmlDescriptionToPlainText(inner);
      }
      pos = next_pos;
      continue;
    }

    if (tag_name == "id" || tag_name == "name" || tag_name == "summary" ||
        tag_name == "project_license" || tag_name == "developer_name" ||
        tag_name == "launchable" || tag_name == "url" || tag_name == "bundle" ||
        tag_name == "category" || tag_name == "keyword" || tag_name == "icon" ||
        tag_name == "image" || tag_name == "custom") {
      size_t next_pos = gt + 1;
      std::string_view inner =
          find_close_tag(body, gt + 1, tag_name, &next_pos);
      if (tag_name == "id" && !in_developer && comp.id.empty()) {
        comp.id = Trim(DecodeXmlEntities(inner));
      } else if (tag_name == "name" && !HasXmlLangAttr(attrs)) {
        if (in_developer) {
          if (comp.developer.empty()) {
            comp.developer = Trim(DecodeXmlEntities(inner));
          }
        } else if (comp.name.empty()) {
          comp.name = Trim(DecodeXmlEntities(inner));
        }
      } else if (tag_name == "summary" && !HasXmlLangAttr(attrs) &&
                 comp.summary.empty()) {
        comp.summary = Trim(DecodeXmlEntities(inner));
      } else if (tag_name == "project_license" && comp.license.empty()) {
        comp.license = Trim(DecodeXmlEntities(inner));
      } else if (tag_name == "developer_name" && !HasXmlLangAttr(attrs) &&
                 comp.developer.empty()) {
        comp.developer = Trim(DecodeXmlEntities(inner));
      } else if (tag_name == "launchable" &&
                 ExtractAttr(attrs, "type") == "desktop-id" &&
                 comp.desktop_id.empty()) {
        comp.desktop_id = Trim(DecodeXmlEntities(inner));
      } else if (tag_name == "url" &&
                 ExtractAttr(attrs, "type") == "homepage" &&
                 comp.homepage_url.empty()) {
        comp.homepage_url = Trim(DecodeXmlEntities(inner));
      } else if (tag_name == "bundle" &&
                 ExtractAttr(attrs, "type") == "flatpak" &&
                 comp.bundle_ref.empty()) {
        comp.bundle_ref = Trim(DecodeXmlEntities(inner));
      } else if (tag_name == "category" && in_categories) {
        PushUnique(comp.categories, Trim(DecodeXmlEntities(inner)));
      } else if (tag_name == "keyword" && in_keywords && !keywords_localized) {
        PushUnique(comp.keywords, Trim(DecodeXmlEntities(inner)));
      } else if (tag_name == "icon") {
        std::string icon_type = ExtractAttr(attrs, "type");
        std::string val = Trim(DecodeXmlEntities(inner));
        if (icon_type == "cached") {
          int w = std::atoi(ExtractAttr(attrs, "width").c_str());
          if (!val.empty()) {
            comp.cached_icons.emplace_back(w > 0 ? w : 64, val);
          }
        } else if (icon_type == "remote") {
          if (comp.remote_icon_url.empty() && IsSupportedRemoteMediaUrl(val)) {
            comp.remote_icon_url = val;
          }
        } else if (icon_type == "stock") {
          if (comp.stock_icon.empty()) {
            comp.stock_icon = val;
          }
        }
      } else if (tag_name == "image" && in_screenshot) {
        std::string img_type = ExtractAttr(attrs, "type");
        std::string url = Trim(DecodeXmlEntities(inner));
        if (IsSupportedRemoteMediaUrl(url)) {
          if (img_type == "source") {
            if (current_screenshot_source.empty()) {
              current_screenshot_source = url;
            }
          } else if (current_screenshot_fallback.empty()) {
            current_screenshot_fallback = url;
          }
        }
      }
      pos = next_pos;
      continue;
    }

    pos = gt + 1;
  }
}

size_t LeadingSpaces(std::string_view line) {
  size_t i = 0;
  while (i < line.size() && line[i] == ' ') {
    ++i;
  }
  return i;
}

std::string ConsumeYamlBlockScalar(const std::vector<std::string_view>& lines,
                                   size_t* index,
                                   size_t min_indent) {
  std::string out;
  while (*index + 1 < lines.size()) {
    std::string_view next = lines[*index + 1];
    if (Trim(next).empty()) {
      out.push_back('\n');
      ++(*index);
      continue;
    }
    if (LeadingSpaces(next) <= min_indent) {
      break;
    }
    if (!out.empty() && out.back() != '\n') {
      out.push_back(' ');
    }
    out.append(Trim(next));
    ++(*index);
  }
  return out;
}

void ParseDep11Document(const std::vector<std::string_view>& lines,
                        std::string* header_origin,
                        std::string* header_media_base,
                        std::vector<RawAppStreamComponent>* out_apps) {
  bool is_header = false;
  std::string origin;
  std::string media_base;
  for (std::string_view l : lines) {
    if (l.starts_with("File: DEP-11")) {
      is_header = true;
    } else if (l.starts_with("Origin:")) {
      origin = UnescapeYamlScalar(l.substr(7));
    } else if (l.starts_with("MediaBaseUrl:")) {
      media_base = UnescapeYamlScalar(l.substr(13));
    }
  }
  if (is_header) {
    if (!origin.empty()) {
      *header_origin = origin;
    }
    if (!media_base.empty()) {
      *header_media_base = media_base;
    }
    return;
  }

  std::string type;
  for (std::string_view l : lines) {
    if (l.starts_with("Type:")) {
      type = UnescapeYamlScalar(l.substr(5));
      break;
    }
  }
  if (type != "desktop-application" && type != "desktop") {
    return;
  }

  RawAppStreamComponent comp;
  comp.source = "apt";
  comp.origin = *header_origin;

  enum class TopSection {
    kNone,
    kName,
    kSummary,
    kDescription,
    kDeveloper,
    kDeveloperName,
    kCategories,
    kKeywords,
    kUrl,
    kIcon,
    kLaunchable,
    kScreenshots,
  };
  TopSection top = TopSection::kNone;
  enum class SubSection {
    kNone,
    kKeywordsC,
    kIconCached,
    kIconRemote,
    kLaunchableDesktopId,
    kDeveloperNameMap,
    kScreenshotThumbnails,
    kScreenshotSourceImage,
  };
  SubSection sub = SubSection::kNone;
  std::string cur_cached_name;
  int cur_cached_width = 64;
  std::string cur_screenshot_source;
  std::string cur_screenshot_thumb;

  auto flush_cached_icon = [&]() {
    if (!cur_cached_name.empty()) {
      comp.cached_icons.emplace_back(
          cur_cached_width > 0 ? cur_cached_width : 64, cur_cached_name);
      cur_cached_name.clear();
      cur_cached_width = 64;
    }
  };
  auto flush_screenshot = [&]() {
    std::string chosen = !cur_screenshot_source.empty() ? cur_screenshot_source
                                                        : cur_screenshot_thumb;
    std::string resolved = ResolveUrl(*header_media_base, chosen);
    if (IsSupportedRemoteMediaUrl(resolved) && comp.screenshots.size() < 4) {
      PushUnique(comp.screenshots, resolved);
    }
    cur_screenshot_source.clear();
    cur_screenshot_thumb.clear();
  };

  for (size_t i = 0; i < lines.size(); ++i) {
    std::string_view raw = lines[i];
    if (Trim(raw).empty()) {
      continue;
    }
    size_t indent = LeadingSpaces(raw);
    std::string_view stripped = raw.substr(indent);

    if (indent == 0 && !stripped.starts_with("-")) {
      flush_cached_icon();
      flush_screenshot();
      sub = SubSection::kNone;
      size_t colon = stripped.find(':');
      if (colon == std::string_view::npos) {
        top = TopSection::kNone;
        continue;
      }
      std::string_view key = stripped.substr(0, colon);
      std::string val = UnescapeYamlScalar(stripped.substr(colon + 1));
      if (key == "ID") {
        comp.id = val;
        top = TopSection::kNone;
      } else if (key == "Package") {
        comp.package_name = val;
        top = TopSection::kNone;
      } else if (key == "ProjectLicense") {
        comp.license = val;
        top = TopSection::kNone;
      } else if (key == "Name") {
        top = TopSection::kName;
      } else if (key == "Summary") {
        top = TopSection::kSummary;
      } else if (key == "Description") {
        top = TopSection::kDescription;
      } else if (key == "Developer") {
        top = TopSection::kDeveloper;
      } else if (key == "DeveloperName") {
        top = TopSection::kDeveloperName;
      } else if (key == "Categories") {
        top = TopSection::kCategories;
      } else if (key == "Keywords") {
        top = TopSection::kKeywords;
      } else if (key == "Url") {
        top = TopSection::kUrl;
      } else if (key == "Icon") {
        top = TopSection::kIcon;
      } else if (key == "Launchable") {
        top = TopSection::kLaunchable;
      } else if (key == "Screenshots") {
        top = TopSection::kScreenshots;
      } else {
        top = TopSection::kNone;
      }
      continue;
    }

    if (top == TopSection::kCategories && stripped.starts_with("- ")) {
      PushUnique(comp.categories, UnescapeYamlScalar(stripped.substr(2)));
      continue;
    }

    if (top == TopSection::kName && stripped.starts_with("C:")) {
      if (comp.name.empty()) {
        comp.name = UnescapeYamlScalar(stripped.substr(2));
      }
      continue;
    }
    if (top == TopSection::kSummary && stripped.starts_with("C:")) {
      if (comp.summary.empty()) {
        comp.summary = UnescapeYamlScalar(stripped.substr(2));
      }
      continue;
    }
    if (top == TopSection::kDeveloperName && stripped.starts_with("C:")) {
      if (comp.developer.empty()) {
        comp.developer = UnescapeYamlScalar(stripped.substr(2));
      }
      continue;
    }
    if (top == TopSection::kDescription) {
      if (stripped.starts_with("C:")) {
        std::string_view inline_val = TrimView(stripped.substr(2));
        if (inline_val == "|-" || inline_val == "|" || inline_val == ">-" ||
            inline_val == ">") {
          std::string html = ConsumeYamlBlockScalar(lines, &i, indent);
          comp.description = HtmlDescriptionToPlainText(html);
        } else if (!inline_val.empty()) {
          comp.description =
              HtmlDescriptionToPlainText(UnescapeYamlScalar(inline_val));
        }
      } else if (indent >= 2 && !stripped.starts_with("-") &&
                 stripped.find(':') != std::string_view::npos) {
        size_t colon = stripped.find(':');
        std::string_view tail = TrimView(stripped.substr(colon + 1));
        if (tail == "|-" || tail == "|" || tail == ">-" || tail == ">") {
          ConsumeYamlBlockScalar(lines, &i, indent);
        }
      }
      continue;
    }

    if (top == TopSection::kDeveloper) {
      if (indent == 2 && stripped.starts_with("name:")) {
        sub = SubSection::kDeveloperNameMap;
      } else if (sub == SubSection::kDeveloperNameMap &&
                 stripped.starts_with("C:") && comp.developer.empty()) {
        comp.developer = UnescapeYamlScalar(stripped.substr(2));
      }
      continue;
    }

    if (top == TopSection::kKeywords) {
      if (indent == 2 && stripped.starts_with("C:")) {
        sub = SubSection::kKeywordsC;
      } else if (indent == 2 && !stripped.starts_with("-")) {
        sub = SubSection::kNone;
      } else if (sub == SubSection::kKeywordsC && stripped.starts_with("- ")) {
        PushUnique(comp.keywords, UnescapeYamlScalar(stripped.substr(2)));
      }
      continue;
    }

    if (top == TopSection::kUrl) {
      if (stripped.starts_with("homepage:") && comp.homepage_url.empty()) {
        comp.homepage_url = UnescapeYamlScalar(stripped.substr(9));
      }
      continue;
    }

    if (top == TopSection::kLaunchable) {
      if (indent == 2 && stripped.starts_with("desktop-id:")) {
        sub = SubSection::kLaunchableDesktopId;
      } else if (sub == SubSection::kLaunchableDesktopId &&
                 stripped.starts_with("- ") && comp.desktop_id.empty()) {
        comp.desktop_id = UnescapeYamlScalar(stripped.substr(2));
      }
      continue;
    }

    if (top == TopSection::kIcon) {
      if (indent == 2 && !stripped.starts_with("-")) {
        flush_cached_icon();
        if (stripped.starts_with("cached:")) {
          sub = SubSection::kIconCached;
        } else if (stripped.starts_with("remote:")) {
          sub = SubSection::kIconRemote;
        } else if (stripped.starts_with("stock:")) {
          sub = SubSection::kNone;
          comp.stock_icon = UnescapeYamlScalar(stripped.substr(6));
        } else {
          sub = SubSection::kNone;
        }
        continue;
      }
      if (sub == SubSection::kIconCached) {
        if (stripped.starts_with("- ")) {
          flush_cached_icon();
          std::string_view item = TrimView(stripped.substr(2));
          if (item.starts_with("name:")) {
            cur_cached_name = UnescapeYamlScalar(item.substr(5));
          } else if (item.starts_with("width:")) {
            cur_cached_width = std::atoi(Trim(item.substr(6)).c_str());
          }
        } else if (stripped.starts_with("name:")) {
          cur_cached_name = UnescapeYamlScalar(stripped.substr(5));
        } else if (stripped.starts_with("width:")) {
          cur_cached_width = std::atoi(Trim(stripped.substr(6)).c_str());
        }
      } else if (sub == SubSection::kIconRemote) {
        std::string_view item =
            stripped.starts_with("- ") ? TrimView(stripped.substr(2)) : stripped;
        if (item.starts_with("url:") && comp.remote_icon_url.empty()) {
          std::string u =
              ResolveUrl(*header_media_base, UnescapeYamlScalar(item.substr(4)));
          if (IsSupportedRemoteMediaUrl(u)) {
            comp.remote_icon_url = u;
          }
        }
      }
      continue;
    }

    if (top == TopSection::kScreenshots) {
      if (indent == 0 && stripped.starts_with("- ")) {
        flush_screenshot();
        sub = SubSection::kNone;
        std::string_view item = TrimView(stripped.substr(2));
        if (item.starts_with("thumbnails:")) {
          sub = SubSection::kScreenshotThumbnails;
        } else if (item.starts_with("source-image:")) {
          sub = SubSection::kScreenshotSourceImage;
        }
        continue;
      }
      if (indent == 2 && !stripped.starts_with("-")) {
        if (stripped.starts_with("source-image:")) {
          sub = SubSection::kScreenshotSourceImage;
        } else if (stripped.starts_with("thumbnails:")) {
          sub = SubSection::kScreenshotThumbnails;
        } else if (stripped.find(':') != std::string_view::npos) {
          sub = SubSection::kNone;
        }
        continue;
      }
      if (sub == SubSection::kScreenshotSourceImage &&
          stripped.starts_with("url:")) {
        cur_screenshot_source = UnescapeYamlScalar(stripped.substr(4));
      } else if (sub == SubSection::kScreenshotThumbnails) {
        std::string_view item =
            stripped.starts_with("- ") ? TrimView(stripped.substr(2)) : stripped;
        if (item.starts_with("url:") && cur_screenshot_thumb.empty()) {
          cur_screenshot_thumb = UnescapeYamlScalar(item.substr(4));
        }
      }
      continue;
    }
  }
  flush_cached_icon();
  flush_screenshot();

  if (comp.id.empty() || comp.package_name.empty() || comp.name.empty()) {
    return;
  }
  if (IsBrowserPwaIdentifier(comp.id) ||
      IsBrowserPwaIdentifier(comp.desktop_id) ||
      IsBrowserPwaIdentifier(comp.package_name)) {
    return;
  }
  if (comp.desktop_id.empty()) {
    if (EndsWithIgnoreCase(comp.id, ".desktop")) {
      comp.desktop_id = comp.id;
    } else {
      comp.desktop_id = comp.package_name + ".desktop";
    }
  }
  out_apps->push_back(std::move(comp));
}

}

RawAppStreamComponent::RawAppStreamComponent() = default;
RawAppStreamComponent::RawAppStreamComponent(const RawAppStreamComponent&) =
    default;
RawAppStreamComponent::RawAppStreamComponent(RawAppStreamComponent&&) = default;
RawAppStreamComponent& RawAppStreamComponent::operator=(
    const RawAppStreamComponent&) = default;
RawAppStreamComponent& RawAppStreamComponent::operator=(
    RawAppStreamComponent&&) = default;
RawAppStreamComponent::~RawAppStreamComponent() = default;

std::string NormalizeAppStreamId(std::string_view id) {
  std::string out = ToLower(Trim(id));
  constexpr std::string_view kSuffix = ".desktop";
  if (out.size() > kSuffix.size() &&
      out.substr(out.size() - kSuffix.size()) == kSuffix) {
    out.resize(out.size() - kSuffix.size());
  }
  return out;
}

bool IsBrowserPwaIdentifier(std::string_view text) {
  std::string lower = ToLower(text);
  return lower.find("chrome-") != std::string::npos ||
         lower.find("msedge-") != std::string::npos ||
         lower.find("brave-") != std::string::npos ||
         lower.find("chromium-") != std::string::npos ||
         lower.find("crx_") != std::string::npos ||
         lower.find("--app-id=") != std::string::npos;
}

std::string HtmlDescriptionToPlainText(std::string_view html) {
  std::string decoded = DecodeXmlEntities(html);
  std::string out;
  out.reserve(decoded.size());
  bool in_tag = false;
  std::string tag;
  for (size_t i = 0; i < decoded.size(); ++i) {
    char c = decoded[i];
    if (c == '<') {
      in_tag = true;
      tag.clear();
      continue;
    }
    if (in_tag) {
      if (c == '>') {
        in_tag = false;
        std::string t = ToLower(Trim(tag));
        if (t == "/p" || t == "/ul" || t == "/ol" || t == "br" || t == "br/") {
          if (!out.empty() && out.back() != '\n') {
            out.append("\n\n");
          }
        } else if (t == "li") {
          if (!out.empty() && out.back() != '\n') {
            out.push_back('\n');
          }
          out.append("• ");
        } else if (t == "/li") {
          if (!out.empty() && out.back() != '\n') {
            out.push_back('\n');
          }
        }
      } else {
        tag.push_back(c);
      }
      continue;
    }
    if (c == '\r') {
      continue;
    }
    if (c == '\n' || c == '\t') {
      if (!out.empty() && out.back() != ' ' && out.back() != '\n') {
        out.push_back(' ');
      }
      continue;
    }
    if (c == ' ' && (out.empty() || out.back() == ' ' || out.back() == '\n')) {
      continue;
    }
    out.push_back(c);
  }
  while (!out.empty() && (out.back() == '\n' || out.back() == ' ')) {
    out.pop_back();
  }
  return out;
}

std::unordered_set<std::string> ParseFeaturedComponentsXml(
    std::string_view xml_text) {
  std::unordered_set<std::string> out;
  size_t pos = 0;
  while (pos < xml_text.size()) {
    size_t open = xml_text.find("<id>", pos);
    if (open == std::string_view::npos) {
      break;
    }
    size_t close = xml_text.find("</id>", open + 4);
    if (close == std::string_view::npos) {
      break;
    }
    std::string norm =
        NormalizeAppStreamId(xml_text.substr(open + 4, close - open - 4));
    if (!norm.empty()) {
      out.insert(std::move(norm));
    }
    pos = close + 5;
  }
  return out;
}

std::vector<RawAppStreamComponent> ParseAppStreamXml(
    std::string_view xml_text,
    const std::string& remote_name) {
  std::vector<RawAppStreamComponent> out;
  size_t pos = 0;
  while (pos < xml_text.size()) {
    size_t start = xml_text.find("<component", pos);
    if (start == std::string_view::npos) {
      break;
    }
    if (start + 10 < xml_text.size() &&
        !std::isspace(static_cast<unsigned char>(xml_text[start + 10])) &&
        xml_text[start + 10] != '>') {
      pos = start + 10;
      continue;
    }
    size_t gt = xml_text.find('>', start + 10);
    if (gt == std::string_view::npos) {
      break;
    }
    size_t end = xml_text.find("</component>", gt + 1);
    if (end == std::string_view::npos) {
      break;
    }
    pos = end + 12;

    std::string_view attrs = xml_text.substr(start + 10, gt - start - 10);
    std::string type = ExtractAttr(attrs, "type");
    if (type != "desktop-application" && type != "desktop") {
      continue;
    }

    RawAppStreamComponent comp;
    comp.source = "flatpak";
    comp.remote = remote_name;
    ParseXmlComponentBody(xml_text.substr(gt + 1, end - gt - 1), comp);
    if (comp.id.empty() || comp.name.empty()) {
      continue;
    }
    if (IsBrowserPwaIdentifier(comp.id) ||
        IsBrowserPwaIdentifier(comp.desktop_id)) {
      continue;
    }
    comp.package_name = comp.id;
    if (comp.desktop_id.empty()) {
      comp.desktop_id = comp.id + ".desktop";
    }
    out.push_back(std::move(comp));
  }
  return out;
}

std::vector<RawAppStreamComponent> ParseDep11Yaml(std::string_view yaml_text) {
  std::vector<RawAppStreamComponent> out;
  std::string header_origin;
  std::string header_media_base;
  std::vector<std::string_view> doc_lines;
  doc_lines.reserve(64);

  size_t pos = 0;
  while (pos < yaml_text.size()) {
    size_t nl = yaml_text.find('\n', pos);
    std::string_view line = (nl == std::string_view::npos)
                                ? yaml_text.substr(pos)
                                : yaml_text.substr(pos, nl - pos);
    if (!line.empty() && line.back() == '\r') {
      line.remove_suffix(1);
    }
    pos = (nl == std::string_view::npos) ? yaml_text.size() : nl + 1;

    if (line == "---" || line.starts_with("--- ")) {
      if (!doc_lines.empty()) {
        ParseDep11Document(doc_lines, &header_origin, &header_media_base, &out);
        doc_lines.clear();
      }
      continue;
    }
    if (line == "..." || line.starts_with("#")) {
      continue;
    }
    doc_lines.push_back(line);
  }
  if (!doc_lines.empty()) {
    ParseDep11Document(doc_lines, &header_origin, &header_media_base, &out);
  }
  return out;
}

}
