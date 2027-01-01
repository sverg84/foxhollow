#include "foxhollow_config.h"
#include "foxhollow_settings.h"

#include <SDL3/SDL.h>

#include <array>
#include <cstdio>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace {

constexpr std::string_view kByteOrderMark = "\xEF\xBB\xBF";
constexpr std::string_view kBlank = " \t\r";

struct Line {
  std::string text;
  std::string section;
  std::string key;
  std::string value;
};

std::string settings_path() {
  if (const char* user = fhConfigUserPath()) {
    return std::string(user) + "/settings.ini";
  }
  char* folder = SDL_GetPrefPath(nullptr, "Foxhollow");
  if (folder == nullptr) {
    return {};
  }
  std::string path = std::string(folder) + "settings.ini";
  SDL_free(folder);
  return path;
}

std::string_view trim(std::string_view text) {
  const size_t first = text.find_first_not_of(kBlank);
  if (first == std::string_view::npos) {
    return {};
  }
  return text.substr(first, text.find_last_not_of(kBlank) - first + 1);
}

std::vector<Line> split(std::string_view text) {
  std::vector<Line> lines;
  std::string section;
  if (text.starts_with(kByteOrderMark)) {
    text.remove_prefix(kByteOrderMark.size());
  }
  while (!text.empty()) {
    const size_t end = text.find('\n');
    std::string_view raw = text.substr(0, end);
    text.remove_prefix(end == std::string_view::npos ? text.size() : end + 1);
    if (raw.ends_with('\r')) {
      raw.remove_suffix(1);
    }
    Line line{.text = std::string(raw)};
    const std::string_view content = trim(raw.substr(0, raw.find_first_of(";#")));
    const size_t equals = content.find('=');
    if (content.starts_with('[') && content.ends_with(']')) {
      section = trim(content.substr(1, content.size() - 2));
    } else if (equals != std::string_view::npos) {
      line.key = trim(content.substr(0, equals));
      line.value = trim(content.substr(equals + 1));
    }
    line.section = section;
    lines.push_back(std::move(line));
  }
  return lines;
}

std::optional<FhSettingId> find_setting(const Line& line) {
  for (int i = 0; i < FH_SETTING_COUNT; ++i) {
    const auto id = static_cast<FhSettingId>(i);
    const FhSettingInfo* info = fhSettingInfo(id);
    if (line.key == info->key && line.section == info->section) {
      return id;
    }
  }
  return std::nullopt;
}

bool load_text(const std::string& path, std::string& out) {
  size_t size = 0;
  void* data = SDL_LoadFile(path.c_str(), &size);
  if (data == nullptr) {
    return false;
  }
  out.assign(static_cast<const char*>(data), size);
  SDL_free(data);
  return true;
}

std::string format_line(FhSettingId id) {
  char value[64];
  fhSettingFormat(id, fhSettingStored(id), value, sizeof(value));
  return std::string(fhSettingInfo(id)->key) + " = " + value;
}

std::string merge(const std::string& old) {
  const std::string newline = old.find("\r\n") != std::string::npos ? "\r\n" : "\n";
  std::array<bool, FH_SETTING_COUNT> written{};
  std::vector<Line> lines = split(old);

  for (Line& line : lines) {
    const auto id = find_setting(line);
    if (!id) {
      continue;
    }
    written[*id] = true;
    float value = 0.f;
    if (!fhSettingParse(*id, line.value.c_str(), &value) || value != fhSettingStored(*id)) {
      line.text = format_line(*id);
    }
  }
  for (int i = 0; i < FH_SETTING_COUNT; ++i) {
    if (written[i]) {
      continue;
    }
    const auto id = static_cast<FhSettingId>(i);
    const std::string section = fhSettingInfo(id)->section;
    size_t position = 0;
    for (size_t at = 0; at < lines.size(); ++at) {
      if (lines[at].section == section && !trim(lines[at].text).empty()) {
        position = at + 1;
      }
    }
    if (position == 0) {
      if (!lines.empty() && !trim(lines.back().text).empty()) {
        lines.push_back({.section = lines.back().section});
      }
      lines.push_back({.text = "[" + section + "]", .section = section});
      position = lines.size();
    }
    lines.insert(lines.begin() + static_cast<std::ptrdiff_t>(position), {.text = format_line(id), .section = section});
  }

  std::string text;
  for (const Line& line : lines) {
    text += line.text + newline;
  }
  return text;
}

} // namespace

extern "C" void fhSettingsRead(f32* stored) {
  const std::string path = settings_path();
  std::string text;
  if (path.empty() || !load_text(path, text)) {
    return;
  }
  for (const Line& line : split(text)) {
    const auto id = find_setting(line);
    if (id && !fhSettingParse(*id, line.value.c_str(), &stored[*id])) {
      std::fprintf(stderr, "foxhollow: settings.ini: invalid %s\n", line.key.c_str());
    }
  }
}

extern "C" int fhSettingsWrite(void) {
  const std::string path = settings_path();
  std::string old;
  if (path.empty() || (!load_text(path, old) && SDL_GetPathInfo(path.c_str(), nullptr))) {
    return 0;
  }
  const std::string text = merge(old);
  if (text == old) {
    return 1;
  }
  const std::string temporary = path + ".tmp";
  if (!SDL_SaveFile(temporary.c_str(), text.data(), text.size()) ||
      !SDL_RenamePath(temporary.c_str(), path.c_str())) {
    std::fprintf(stderr, "foxhollow: settings.ini: %s\n", SDL_GetError());
    SDL_RemovePath(temporary.c_str());
    return 0;
  }
  return 1;
}
