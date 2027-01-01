#include "foxhollow_settings.h"

#include "foxhollow_config.h"
#include "foxhollow_ui.h"
#include "foxhollow_vk.h"
#include "foxhollow_vk_timing.hpp"

#include <aurora/aurora.h>
#include <aurora/gfx.h>
#include <aurora/imgui.h>
#include <aurora/input.hpp>
#include <dolphin/gx/GXAurora.h>
#include <dolphin/vi.h>
#include <SDL3/SDL_keyboard.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <span>

extern "C" const unsigned char gFoxhollowSplashFont[];
extern "C" const size_t gFoxhollowSplashFontSize;
extern "C" void fhSettingsApplyScreenStyle(void);

namespace {

namespace input = aurora::input;

constexpr SDL_Scancode kToggleKey = SDL_SCANCODE_F1;
constexpr float kBaseFontSize = 18.f;
constexpr float kBaseDisplayHeight = 720.f;
constexpr float kWindowWidth = 25.f;
constexpr float kControlWidth = 10.f;
constexpr float kTimingWidth = 20.f;
constexpr float kTimingColumnWidth = 3.5f;
constexpr double kTimingRefreshSeconds = 0.25;
constexpr float kDisplayShare = 0.95f;
constexpr float kDisplayMargin = 0.025f;
constexpr float kBackgroundAlpha = 0.85f;
constexpr int kFrameLimitMin = 60;
constexpr int kFrameLimitMax = 240;
constexpr int kFrameLimitNone = kFrameLimitMax + 1;
constexpr std::array kFontSizes{18.f, 27.f, 36.f, 54.f};

struct Choice {
  float value;
  const char* label;
};

constexpr std::array kScreenStyles{
    Choice{FH_SCREEN_STYLE_AUTO, "Auto"},
    Choice{FH_SCREEN_STYLE_NARROW, "4:3"},
    Choice{FH_SCREEN_STYLE_WIDE, "16:9"},
};
constexpr std::array kRenderScales{
    Choice{0.f, "Native"}, Choice{1.f, "480p"},  Choice{1.5f, "720p"},
    Choice{2.25f, "1080p"}, Choice{3.f, "1440p"}, Choice{4.5f, "2160p"},
};
constexpr std::array kRenderers{
    Choice{0.f, "Auto"},
#if defined(_WIN32)
    Choice{2.f, "Direct3D 12"},
#endif
#if defined(__APPLE__)
    Choice{3.f, "Metal"},
#else
    Choice{4.f, "Vulkan"},
#endif
};

struct PresetValue {
  FhSettingId id;
  float value;
};

struct Preset {
  const char* label;
  std::span<const PresetValue> values;
};

constexpr std::array kPresetOff{
    PresetValue{FH_SETTING_RT_SHADOWS, 0.f},
    PresetValue{FH_SETTING_RT_AMBIENT, 0.f},
    PresetValue{FH_SETTING_RT_REFLECTIONS, 0.f},
    PresetValue{FH_SETTING_RT_WATER, 0.f},
    PresetValue{FH_SETTING_RT_LIGHTS, 0.f},
};
constexpr std::array kPresetLow{
    PresetValue{FH_SETTING_RT_SHADOWS, 1.f},
    PresetValue{FH_SETTING_RT_AMBIENT, 0.f},
    PresetValue{FH_SETTING_RT_REFLECTIONS, 0.f},
    PresetValue{FH_SETTING_RT_WATER, 0.f},
    PresetValue{FH_SETTING_RT_LIGHTS, 0.f},
};
constexpr std::array kPresetMedium{
    PresetValue{FH_SETTING_RT_SHADOWS, 1.f},
    PresetValue{FH_SETTING_RT_AMBIENT, 1.f},
    PresetValue{FH_SETTING_RT_REFLECTIONS, 0.f},
    PresetValue{FH_SETTING_RT_WATER, 0.f},
    PresetValue{FH_SETTING_RT_LIGHTS, 1.f},
    PresetValue{FH_SETTING_RT_EXTRA_LIGHTS, 0.f},
    PresetValue{FH_SETTING_RT_TORCH_RANGE, 1.5f},
    PresetValue{FH_SETTING_RT_TORCH_SIZE, 3.f},
};
constexpr std::array kPresetHigh{
    PresetValue{FH_SETTING_RT_SHADOWS, 1.f},
    PresetValue{FH_SETTING_RT_AMBIENT, 1.f},
    PresetValue{FH_SETTING_RT_REFLECTIONS, 1.f},
    PresetValue{FH_SETTING_RT_WATER, 0.f},
    PresetValue{FH_SETTING_RT_LIGHTS, 1.f},
    PresetValue{FH_SETTING_RT_EXTRA_LIGHTS, 1.f},
    PresetValue{FH_SETTING_RT_TORCH_RANGE, 3.f},
    PresetValue{FH_SETTING_RT_TORCH_SIZE, 3.f},
};
constexpr std::array kPresetUltra{
    PresetValue{FH_SETTING_RT_SHADOWS, 1.f},
    PresetValue{FH_SETTING_RT_AMBIENT, 1.f},
    PresetValue{FH_SETTING_RT_REFLECTIONS, 1.f},
    PresetValue{FH_SETTING_RT_WATER, 1.f},
    PresetValue{FH_SETTING_RT_LIGHTS, 1.f},
    PresetValue{FH_SETTING_RT_EXTRA_LIGHTS, 1.f},
    PresetValue{FH_SETTING_RT_TORCH_RANGE, 3.f},
    PresetValue{FH_SETTING_RT_TORCH_SIZE, 3.f},
};
constexpr std::array kPresets{
    Preset{"Off", kPresetOff},
    Preset{"Low", kPresetLow},
    Preset{"Medium", kPresetMedium},
    Preset{"High", kPresetHigh},
    Preset{"Ultra", kPresetUltra},
};

constexpr std::array kLive{FH_SETTING_FULLSCREEN, FH_SETTING_SCREEN_STYLE, FH_SETTING_RENDER_SCALE, FH_SETTING_VSYNC};

std::array<ImFont*, kFontSizes.size()> sFonts{};
std::array<float, FH_SETTING_COUNT> sApplied{};
bool sReady = false;
bool sOpen = false;
bool sDirty = false;
bool sPadWasDown = false;
bool sKeyWasDown = false;
bool sItemWasActive = false;
bool sPopupWasOpen = false;
std::array<foxhollow::vk::TimingSummary, foxhollow::vk::TimingCount> sTimings{};
double sTimingsDue = 0.0;

ImFont* pick_font(float size) {
  ImFont* best = nullptr;
  float distance = 0.f;
  for (size_t i = 0; i < sFonts.size(); ++i) {
    const float next = std::abs(kFontSizes[i] - size);
    if (sFonts[i] != nullptr && (best == nullptr || next < distance)) {
      best = sFonts[i];
      distance = next;
    }
  }
  return best != nullptr ? best : ImGui::GetFont();
}

void change(FhSettingId id, float value) {
  if (value != fhSettingValue(id)) {
    fhSettingChange(id, value);
    sDirty = true;
  }
}

void begin_row(int id, const char* label) {
  ImGui::PushID(id);
  ImGui::TableNextRow();
  ImGui::TableNextColumn();
  ImGui::AlignTextToFramePadding();
  ImGui::TextUnformatted(label);
  ImGui::TableNextColumn();
  ImGui::SetNextItemWidth(-FLT_MIN);
}

void end_row(FhSettingId id) {
  ImGui::TableNextColumn();
  if (fhSettingOverridden(id)) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("env");
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
      ImGui::SetTooltip("%s", fhSettingInfo(id)->env);
    }
  }
  ImGui::PopID();
}

void flag_row(FhSettingId id, const char* label, bool available = true) {
  begin_row(id, label);
  bool checked = available && fhSettingValue(id) != 0.f;
  if (ImGui::Checkbox("##value", &checked)) {
    change(id, checked ? 1.f : 0.f);
  }
  end_row(id);
}

void slider_row(FhSettingId id, const char* label, const char* format) {
  begin_row(id, label);
  const FhSettingInfo* info = fhSettingInfo(id);
  float value = fhSettingValue(id);
  if (ImGui::SliderFloat("##value", &value, info->minimum, info->maximum, format, ImGuiSliderFlags_AlwaysClamp)) {
    change(id, value);
  }
  end_row(id);
}

void frame_limit_row() {
  begin_row(FH_SETTING_FRAME_LIMIT, "Frame limit");
  const ImGuiIO& io = ImGui::GetIO();
  const int limit = static_cast<int>(fhSettingValue(FH_SETTING_FRAME_LIMIT));
  const int current = limit == 0 ? kFrameLimitNone : std::clamp(limit, kFrameLimitMin, kFrameLimitMax);
  char format[16] = "%d";
  if (limit == 0 && !io.WantTextInput) {
    std::snprintf(format, sizeof(format), "Unlimited");
  } else if (limit != current && !io.WantTextInput) {
    std::snprintf(format, sizeof(format), "%d", limit);
  }
  int next = current;
  if (ImGui::SliderInt("##value", &next, kFrameLimitMin, kFrameLimitNone, format, ImGuiSliderFlags_AlwaysClamp)) {
    const bool fast = io.KeyShift || ImGui::IsKeyDown(ImGuiKey_GamepadR1);
    if (!io.MouseDown[ImGuiMouseButton_Left] && !io.WantTextInput && !fast) {
      next = std::clamp(next, current - 1, current + 1);
    }
    change(FH_SETTING_FRAME_LIMIT, next > kFrameLimitMax ? 0.f : static_cast<float>(next));
  }
  end_row(FH_SETTING_FRAME_LIMIT);
}

void choice_row(FhSettingId id, const char* label, std::span<const Choice> choices) {
  begin_row(id, label);
  const float value = fhSettingValue(id);
  char custom[64];
  fhSettingFormat(id, value, custom, sizeof(custom));
  const char* current = custom;
  for (const Choice& choice : choices) {
    if (choice.value == value) {
      current = choice.label;
    }
  }
  if (ImGui::BeginCombo("##value", current)) {
    for (const Choice& choice : choices) {
      const bool selected = choice.value == value;
      if (ImGui::Selectable(choice.label, selected)) {
        change(id, choice.value);
      }
      if (selected) {
        ImGui::SetItemDefaultFocus();
      }
    }
    ImGui::EndCombo();
  }
  end_row(id);
}

bool preset_active(const Preset& preset) {
  return std::ranges::all_of(preset.values, [](const PresetValue& entry) { return fhSettingValue(entry.id) == entry.value; });
}

void preset_row() {
  begin_row(FH_SETTING_COUNT, "Preset");
  const auto active = std::ranges::find_if(kPresets, preset_active);
  if (ImGui::BeginCombo("##value", active != kPresets.end() ? active->label : "Custom")) {
    for (const Preset& preset : kPresets) {
      const bool selected = active != kPresets.end() && &preset == &*active;
      if (ImGui::Selectable(preset.label, selected)) {
        for (const PresetValue& entry : preset.values) {
          change(entry.id, entry.value);
        }
      }
      if (selected) {
        ImGui::SetItemDefaultFocus();
      }
    }
    ImGui::EndCombo();
  }
  ImGui::PopID();
}

bool begin_group(const char* label) {
  ImGui::SeparatorText(label);
  if (!ImGui::BeginTable(label, 3, ImGuiTableFlags_SizingFixedFit)) {
    return false;
  }
  const float unit = ImGui::GetFontSize();
  ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthStretch);
  ImGui::TableSetupColumn("control", ImGuiTableColumnFlags_WidthFixed, unit * kControlWidth);
  ImGui::TableSetupColumn("source", ImGuiTableColumnFlags_WidthFixed, ImGui::CalcTextSize("env").x);
  return true;
}

void draw_display() {
  if (!begin_group("Display")) {
    return;
  }
  flag_row(FH_SETTING_FULLSCREEN, "Fullscreen");
  choice_row(FH_SETTING_SCREEN_STYLE, "Aspect ratio", kScreenStyles);
  choice_row(FH_SETTING_RENDER_SCALE, "Resolution", kRenderScales);
  flag_row(FH_SETTING_VSYNC, "VSync");
  frame_limit_row();
  choice_row(FH_SETTING_RENDERER, "Renderer (restart)", kRenderers);
  flag_row(FH_SETTING_WAIT_FOR_SHADERS, "Wait for shaders (restart)");
  ImGui::EndTable();
}

void draw_ray_tracing() {
  if (!begin_group("Ray tracing")) {
    return;
  }
  const bool available = fhVkReady() != 0;
  ImGui::BeginDisabled(!available);
  flag_row(FH_SETTING_RT_HARDWARE, "Hardware rays", available);
  ImGui::BeginDisabled(fhSettingValue(FH_SETTING_RT_HARDWARE) == 0.f);
  preset_row();
  flag_row(FH_SETTING_RT_SHADOWS, "Sun shadows");
  ImGui::BeginDisabled(fhSettingValue(FH_SETTING_RT_SHADOWS) == 0.f);
  slider_row(FH_SETTING_RT_SHADOW_STRENGTH, "Shadow strength", "%.2f");
  slider_row(FH_SETTING_RT_SUN_SIZE, "Shadow softness", "%.1f");
  ImGui::EndDisabled();
  flag_row(FH_SETTING_RT_AMBIENT, "Ambient occlusion");
  ImGui::BeginDisabled(fhSettingValue(FH_SETTING_RT_AMBIENT) == 0.f);
  slider_row(FH_SETTING_RT_AMBIENT_RADIUS, "Occlusion radius", "%.0f");
  slider_row(FH_SETTING_RT_AMBIENT_INTENSITY, "Occlusion intensity", "%.2f");
  ImGui::EndDisabled();
  flag_row(FH_SETTING_RT_REFLECTIONS, "Reflections");
  ImGui::BeginDisabled(fhSettingValue(FH_SETTING_RT_REFLECTIONS) == 0.f);
  slider_row(FH_SETTING_RT_REFLECTION_INTENSITY, "Reflection intensity", "%.2f");
  slider_row(FH_SETTING_RT_REFLECTION_FRESNEL, "Reflection Fresnel", "%.2f");
  ImGui::EndDisabled();
  flag_row(FH_SETTING_RT_WATER, "Water reflections");
  ImGui::BeginDisabled(fhSettingValue(FH_SETTING_RT_WATER) == 0.f);
  slider_row(FH_SETTING_RT_WATER_INTENSITY, "Water intensity", "%.2f");
  slider_row(FH_SETTING_RT_WATER_FRESNEL, "Water Fresnel", "%.2f");
  slider_row(FH_SETTING_RT_WATER_RIPPLES, "Water ripples", "%.2f");
  ImGui::EndDisabled();
  flag_row(FH_SETTING_RT_LIGHTS, "Local lights");
  ImGui::BeginDisabled(fhSettingValue(FH_SETTING_RT_LIGHTS) == 0.f);
  flag_row(FH_SETTING_RT_EXTRA_LIGHTS, "Extra lights");
  slider_row(FH_SETTING_RT_LIGHT_BRIGHTNESS, "Light brightness", "%.1f");
  slider_row(FH_SETTING_RT_TORCH_RANGE, "Torch range", "%.1f");
  slider_row(FH_SETTING_RT_TORCH_SIZE, "Torch softness", "%.1f");
  ImGui::EndDisabled();
  ImGui::EndDisabled();
  ImGui::EndDisabled();
  ImGui::EndTable();
}

void draw_timing_group(const char* label, size_t first, size_t last) {
  ImGui::SeparatorText(label);
  if (!ImGui::BeginTable(label, 4, ImGuiTableFlags_SizingFixedFit)) {
    return;
  }
  const float width = ImGui::GetFontSize() * kTimingColumnWidth;
  ImGui::TableSetupColumn("ms", ImGuiTableColumnFlags_WidthStretch);
  ImGui::TableSetupColumn("Median", ImGuiTableColumnFlags_WidthFixed, width);
  ImGui::TableSetupColumn("Min", ImGuiTableColumnFlags_WidthFixed, width);
  ImGui::TableSetupColumn("Max", ImGuiTableColumnFlags_WidthFixed, width);
  ImGui::TableHeadersRow();
  for (size_t i = first; i < last; ++i) {
    const auto& timing = sTimings[i];
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(foxhollow::vk::timing_name(static_cast<foxhollow::vk::Timing>(i)));
    for (const float value : {timing.median, timing.minimum, timing.maximum}) {
      ImGui::TableNextColumn();
      if (timing.samples != 0) {
        ImGui::Text("%.2f", value);
      } else {
        ImGui::TextDisabled("-");
      }
    }
  }
  ImGui::EndTable();
}

void draw_timings(float fontSize) {
  if (fhVkReady() == 0) {
    return;
  }
  const double now = ImGui::GetTime();
  if (now >= sTimingsDue) {
    sTimingsDue = now + kTimingRefreshSeconds;
    for (size_t i = 0; i < sTimings.size(); ++i) {
      sTimings[i] = foxhollow::vk::summarize_timing(static_cast<foxhollow::vk::Timing>(i));
    }
  }
  const ImVec2 display = ImGui::GetIO().DisplaySize;
  ImGui::SetNextWindowPos({display.x - display.y * kDisplayMargin, display.y * 0.5f}, ImGuiCond_Always, {1.f, 0.5f});
  ImGui::SetNextWindowSize({fontSize * kTimingWidth, 0.f});
  ImGui::SetNextWindowBgAlpha(kBackgroundAlpha);
  constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoMove |
                                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings |
                                     ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav;
  if (ImGui::Begin("Ray tracing time###foxhollow.timings", nullptr, flags)) {
    draw_timing_group("CPU", 0, foxhollow::vk::TimingCpuCount);
    draw_timing_group("GPU", foxhollow::vk::TimingCpuCount, foxhollow::vk::TimingCount);
  }
  ImGui::End();
}

void draw_footer() {
  ImGui::Separator();
  if (ImGui::Button("Defaults")) {
    for (int i = 0; i < FH_SETTING_COUNT; ++i) {
      const auto id = static_cast<FhSettingId>(i);
      change(id, fhSettingInfo(id)->fallback);
    }
  }
  ImGui::SameLine();
  if (ImGui::Button("Close")) {
    sOpen = false;
  }
  u32 width = 0;
  u32 height = 0;
  AuroraGetRenderSize(&width, &height);
  char status[64];
  std::snprintf(status, sizeof(status), "%.0f fps  %ux%u", ImGui::GetIO().Framerate, width, height);
  ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::CalcTextSize(status).x);
  ImGui::AlignTextToFramePadding();
  ImGui::TextDisabled("%s", status);
}

bool pad_pressed() {
  bool down = false;
  for (const input::InputSource& source : input::sources()) {
    down = down || (source.kind == input::InputSource::Kind::Controller &&
                    input::raw_button_pressed(source.id, SDL_GAMEPAD_BUTTON_LEFT_STICK) &&
                    input::raw_button_pressed(source.id, SDL_GAMEPAD_BUTTON_RIGHT_STICK));
  }
  const bool pressed = down && !sPadWasDown;
  sPadWasDown = down;
  return pressed;
}

bool key_pressed() {
  int count = 0;
  const bool* keys = SDL_GetKeyboardState(&count);
  const bool down = keys != nullptr && count > kToggleKey && keys[kToggleKey];
  const bool pressed = down && !sKeyWasDown && !ImGui::GetIO().WantTextInput;
  sKeyWasDown = down;
  return pressed;
}

void save() {
  if (sDirty) {
    sDirty = false;
    fhSettingsWrite();
  }
}

void set_navigation(bool enabled) {
  constexpr ImGuiConfigFlags flags = ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
  ImGuiIO& io = ImGui::GetIO();
  io.ConfigFlags = enabled ? io.ConfigFlags | flags : io.ConfigFlags & ~flags;
}

void draw_window() {
  const ImVec2 display = ImGui::GetIO().DisplaySize;
  ImFont* font = pick_font(kBaseFontSize * display.y / kBaseDisplayHeight);
  const ImGuiStyle style = ImGui::GetStyle();
  ImGui::GetStyle().ScaleAllSizes(font->FontSize / kBaseFontSize);
  ImGui::GetStyle().Colors[ImGuiCol_PopupBg].w = 1.f;
  ImGui::PushFont(font);

  const float width = std::min(font->FontSize * kWindowWidth, display.x * kDisplayShare);
  ImGui::SetNextWindowPos({display.y * kDisplayMargin, display.y * 0.5f}, ImGuiCond_Always, {0.f, 0.5f});
  ImGui::SetNextWindowBgAlpha(kBackgroundAlpha);
  ImGui::SetNextWindowSizeConstraints({width, 0.f}, {width, display.y * kDisplayShare});
  constexpr ImGuiWindowFlags flags = ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_AlwaysAutoResize;
  if (ImGui::Begin("Settings###foxhollow.settings", &sOpen, flags)) {
    if (ImGui::IsWindowAppearing()) {
      ImGui::SetWindowFocus();
    }
    draw_display();
    draw_ray_tracing();
    draw_footer();
  }
  const bool busy = sItemWasActive || sPopupWasOpen;
  sItemWasActive = ImGui::IsAnyItemActive();
  sPopupWasOpen = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
  if (!busy && (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false))) {
    sOpen = false;
  }
  ImGui::End();
  draw_timings(font->FontSize);

  ImGui::PopFont();
  ImGui::GetStyle() = style;
}

} // namespace

extern "C" void fhSettingsInit(void) {
  fhUiInit();
  if (ImGui::GetCurrentContext() == nullptr) {
    return;
  }
  const AuroraWindowSize size = aurora_get_window_size();
  ImFontConfig config;
  config.FontDataOwnedByAtlas = false;
  if (size.width > 0) {
    config.RasterizerDensity = std::max(1.f, static_cast<float>(size.native_fb_width) / static_cast<float>(size.width));
  }
  for (size_t i = 0; i < sFonts.size(); ++i) {
    sFonts[i] = ImGui::GetIO().Fonts->AddFontFromMemoryTTF(const_cast<unsigned char*>(gFoxhollowSplashFont),
                                                           static_cast<int>(gFoxhollowSplashFontSize), kFontSizes[i],
                                                           &config);
  }
  for (const FhSettingId id : kLive) {
    sApplied[id] = fhSettingValue(id);
  }
  fhSettingsWrite();
  sReady = true;
}

extern "C" void fhSettingsShutdown(void) {
  if (!sReady) {
    return;
  }
  save();
  fhUiShutdown();
  sFonts.fill(nullptr);
  sOpen = false;
  sReady = false;
}

extern "C" void fhSettingsOpen(int open) { sOpen = sReady && open != 0; }

extern "C" void fhSettingsDraw(void) {
  if (!sReady) {
    return;
  }
  const bool wasOpen = sOpen;
  const bool pad = pad_pressed();
  if (key_pressed() || pad) {
    sOpen = !sOpen;
  }
  if (sOpen) {
    set_navigation(true);
    draw_window();
  }
  if (sOpen) {
    fhUiRequestModal();
  } else if (wasOpen) {
    set_navigation(false);
    sItemWasActive = false;
    sPopupWasOpen = false;
  }
  if (!sItemWasActive) {
    save();
  }
}

extern "C" void fhSettingsUpdate(void) {
  if (!sReady) {
    return;
  }
  for (const FhSettingId id : kLive) {
    const float value = fhSettingValue(id);
    if (value == sApplied[id]) {
      continue;
    }
    sApplied[id] = value;
    switch (id) {
    case FH_SETTING_FULLSCREEN:
      VISetWindowFullscreen(value != 0.f);
      break;
    case FH_SETTING_SCREEN_STYLE:
      fhSettingsApplyScreenStyle();
      break;
    case FH_SETTING_RENDER_SCALE:
      VISetFrameBufferScale(value);
      break;
    case FH_SETTING_VSYNC:
      aurora_enable_vsync(value != 0.f);
      break;
    default:
      break;
    }
  }
}
