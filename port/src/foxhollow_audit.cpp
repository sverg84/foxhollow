#include "foxhollow_audit.hpp"

#include "foxhollow_audit.h"
#include "foxhollow_vk_scene.hpp"

#include <SDL3/SDL.h>
#include <aurora/gfx.h>
#include <aurora/gfx.hpp>
#include <aurora/gx_capture.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <string>

namespace foxhollow::audit {
namespace {
using vk::AuditKind;
using Pixel = std::array<float, 4>;

constexpr std::array<const char*, FH_AUDIT_KIND_COUNT> KindNames{"shadow", "ambient", "lights", "open",
                                                                 "closed", "primary", "mirror", "water"};
constexpr uint32_t OracleSteps = 8;
constexpr uint32_t WarmFrames = 60;
constexpr uint32_t HoldFrames = 5;
constexpr uint32_t FrameTimeout = 3000;
constexpr float StateValid = 1.f;
constexpr float StateLeftOut = 2.f;
constexpr double LeftOutLimit = 5.0;
constexpr double BiasLimit = 0.015;
constexpr double ShadowErrorLimit = 0.08;
constexpr double AmbientErrorLimit = 0.06;
constexpr double LightErrorLimit = 0.06;
constexpr double OpenLimit = 0.98;
constexpr double ClosedLimit = 0.02;
constexpr size_t MinimumPixels = 200;
constexpr uint32_t VariantAllObjects = 7;
constexpr uint32_t PrimaryViews = 6;
constexpr size_t ClassCount = 4;
constexpr float StateMissed = 3.f;
constexpr float StateMoved = 4.f;
constexpr double UvLimit = 1.0 / 512.0;

enum class Phase { Idle, Warm, Run, Done };

struct Moment {
  uint32_t view = 0;
  bool compare = true;
  bool allObjects = false;
};

struct Audit {
  Phase phase = Phase::Idle;
  AuditKind kind = AuditKind::Shadow;
  std::string spot;
  std::string mode;
  std::string output;
  std::array<float, 4> area{0.f, 0.f, 1.f, 1.f};
  std::vector<Moment> moments;
  size_t next = 0;
  uint32_t frames = 0;
  uint32_t held = 0;
  std::vector<vk::SceneHash> hashes;
  int failures = 0;
  FILE* table = nullptr;
};

Audit& sAudit = *new Audit;

bool running() { return sAudit.phase == Phase::Warm || sAudit.phase == Phase::Run; }

const Moment* moment() {
  return running() && sAudit.next < sAudit.moments.size() ? &sAudit.moments[sAudit.next] : nullptr;
}

class Report {
public:
  void value(const char* check, double value, const char* limit, bool passed, size_t pixels) {
    write(check, value, limit, m_void ? "VOID" : passed ? "PASS" : "FAIL", pixels);
    sAudit.failures += m_void || passed ? 0 : 1;
  }
  void at_most(const char* check, double measured, double limit, size_t pixels) {
    value(check, measured, limit_text("<= %g", limit).c_str(), measured <= limit, pixels);
  }
  void at_least(const char* check, double measured, double limit, size_t pixels) {
    value(check, measured, limit_text(">= %g", limit).c_str(), measured >= limit, pixels);
  }
  void within(const char* check, double measured, double limit, size_t pixels) {
    value(check, measured, limit_text("+-%g", limit).c_str(), std::abs(measured) <= limit, pixels);
  }
  void note(const char* check, double measured, size_t pixels) { write(check, measured, "-", "INFO", pixels); }
  void cancel() { m_void = true; }

private:
  static std::string limit_text(const char* format, double limit) {
    std::array<char, 48> text{};
    std::snprintf(text.data(), text.size(), format, limit);
    return text.data();
  }

  static void write(const char* check, double measured, const char* limit, const char* result, size_t pixels) {
    if (sAudit.table != nullptr) {
      std::fprintf(sAudit.table, "%s,%s,%s,%s,%.5f,%s,%zu,%s\n", sAudit.spot.c_str(), sAudit.mode.c_str(),
                   KindNames[static_cast<size_t>(sAudit.kind)], check, measured, limit, pixels, result);
      std::fflush(sAudit.table);
    }
    std::printf("[audit] %s %s %s %.5f %s %s\n", sAudit.spot.c_str(), sAudit.mode.c_str(), check, measured, limit,
                result);
  }

  bool m_void = false;
};

class Values {
public:
  explicit Values(vk::AuditResult result) : m_result(std::move(result)) {
    const auto edge = [](float share, uint32_t size) {
      return static_cast<uint32_t>(std::clamp(share, 0.f, 1.f) * static_cast<float>(size) + 0.5f);
    };
    m_low = {edge(sAudit.area[0], width()), edge(sAudit.area[1], height())};
    m_high = {edge(sAudit.area[2], width()), edge(sAudit.area[3], height())};
  }

  uint32_t width() const { return m_result.width; }
  uint32_t height() const { return m_result.height; }
  std::span<const Pixel> at(uint32_t x, uint32_t y) const {
    return {&m_result.values[(static_cast<size_t>(y) * width() + x) * vk::AuditStride], vk::AuditStride};
  }
  template <class Visitor>
  void each(Visitor&& visit) const {
    for (uint32_t y = m_low[1]; y < m_high[1]; ++y) {
      for (uint32_t x = m_low[0]; x < m_high[0]; ++x) {
        visit(at(x, y));
      }
    }
  }

private:
  vk::AuditResult m_result;
  std::array<uint32_t, 2> m_low{};
  std::array<uint32_t, 2> m_high{};
};

using Color = std::array<float, 3>;
using Panel = std::function<Color(std::span<const Pixel>)>;

void save_picture(const Values& values, const char* suffix, std::span<const Panel> panels) {
  const uint32_t width = values.width();
  const uint32_t height = values.height();
  const size_t row = static_cast<size_t>(width) * panels.size() * 4;
  std::vector<uint8_t> pixels(row * height, 255);
  for (uint32_t y = 0; y < height; ++y) {
    for (uint32_t x = 0; x < width; ++x) {
      const auto pixel = values.at(x, y);
      for (size_t panel = 0; panel < panels.size(); ++panel) {
        const Color color = panels[panel](pixel);
        uint8_t* out = &pixels[row * y + (panel * width + x) * 4];
        for (size_t i = 0; i < color.size(); ++i) {
          out[i] = static_cast<uint8_t>(std::clamp(color[i], 0.f, 1.f) * 255.f + 0.5f);
        }
      }
    }
  }
  SDL_Surface* surface = SDL_CreateSurfaceFrom(static_cast<int>(width * panels.size()), static_cast<int>(height),
                                               SDL_PIXELFORMAT_RGBA32, pixels.data(), static_cast<int>(row));
  if (surface != nullptr) {
    const std::string path = sAudit.output + "/" + sAudit.spot + "_" + sAudit.mode + "_" + suffix + ".png";
    SDL_SavePNG(surface, path.c_str());
    SDL_DestroySurface(surface);
  }
}

void report_frozen(const Values& values, Report& report) {
  size_t pixels = 0;
  size_t color = 0;
  size_t depth = 0;
  values.each([&](std::span<const Pixel> pixel) {
    ++pixels;
    color += pixel[0][2] != 0.f ? 1 : 0;
    depth += pixel[0][3] != 0.f ? 1 : 0;
  });
  if (color != 0 || depth != 0) {
    save_picture(values, "frozen", std::array<Panel, 1>{[](std::span<const Pixel> pixel) {
                   return Color{pixel[0][2] != 0.f ? 1.f : 0.f, pixel[0][3] != 0.f ? 1.f : 0.f, 0.f};
                 }});
  }
  const vk::SceneHash* first = nullptr;
  std::array<int, 6> changed{};
  for (size_t i = 0; i < sAudit.hashes.size(); ++i) {
    if (sAudit.moments[i].allObjects) {
      continue;
    }
    const auto& hash = sAudit.hashes[i];
    first = first == nullptr ? &hash : first;
    changed[0] |= hash.shapes != first->shapes;
    changed[1] |= hash.places != first->places;
    changed[2] |= hash.surfaces != first->surfaces;
    changed[3] |= hash.lights != first->lights;
    changed[4] |= hash.sky != first->sky;
    changed[5] |= hash.camera != first->camera;
  }
  constexpr std::array Names{"frozen shapes", "frozen places", "frozen surfaces", "frozen lights", "frozen sky",
                             "frozen camera"};
  int moved = 0;
  for (size_t i = 0; i < changed.size(); ++i) {
    if (changed[i] != 0) {
      report.note(Names[i], 1.0, 0);
    }
    moved += changed[i];
  }
  const bool frozen = moved == 0 && color == 0 && depth == 0 && sAudit.hashes.size() == sAudit.moments.size();
  report.at_most("frozen scene", moved, 0.0, sAudit.hashes.size());
  report.at_most("frozen color", static_cast<double>(color), 0.0, pixels);
  report.at_most("frozen depth", static_cast<double>(depth), 0.0, pixels);
  if (!frozen) {
    report.cancel();
  }
}

void report_oracle(const Values& values, Report& report) {
  size_t valid = 0;
  size_t skipped = 0;
  std::array<double, 5> sums{};
  double escaped = 0.0;
  double openings = 0.0;
  double ours = 0.0;
  double reference = 0.0;
  values.each([&](std::span<const Pixel> pixel) {
    const auto& value = pixel[2];
    skipped += value[3] == StateLeftOut ? 1 : 0;
    if (value[3] != StateValid) {
      return;
    }
    ++valid;
    const double error = value[0] - value[1];
    const double raw = value[2] - value[1];
    sums[0] += error;
    sums[1] += error * error;
    sums[2] += raw;
    sums[3] += raw * raw;
    ours += value[0];
    reference += value[1];
    escaped += pixel[3][0];
    openings += sAudit.kind == AuditKind::Closed ? pixel[4][0] : 0.0;
  });
  const double count = static_cast<double>(std::max<size_t>(valid, 1));
  const size_t seen = valid + skipped;
  report.at_least("pixels", static_cast<double>(valid), 1000.0, seen);
  report.at_most("left out %", seen != 0 ? 100.0 * static_cast<double>(skipped) / static_cast<double>(seen) : 100.0,
                 LeftOutLimit, seen);
  if (sAudit.kind == AuditKind::Open) {
    report.at_least("open mean", ours / count, OpenLimit, valid);
    report.at_least("open reference", reference / count, OpenLimit, valid);
  } else if (sAudit.kind == AuditKind::Closed) {
    report.at_most("closed mean", ours / count, ClosedLimit, valid);
    report.at_most("closed reference", reference / count, ClosedLimit, valid);
    report.at_most("escaped rays %", 100.0 * escaped / count, 0.0, valid);
    report.note("open view %", 100.0 * openings / count, valid);
  } else {
    report.within("bias", sums[0] / count, BiasLimit, valid);
    report.at_most("rmse", std::sqrt(sums[1] / count),
                   sAudit.kind == AuditKind::Shadow    ? ShadowErrorLimit
                   : sAudit.kind == AuditKind::Ambient ? AmbientErrorLimit
                                                       : LightErrorLimit,
                   valid);
    report.note("raw bias", sums[2] / count, valid);
    report.note("raw rmse", std::sqrt(sums[3] / count), valid);
  }
  const float scale = sAudit.kind == AuditKind::Lights ? 0.5f : 1.f;
  const auto gray = [scale](size_t channel) {
    return [scale, channel](std::span<const Pixel> pixel) {
      const auto& value = pixel[2];
      if (value[3] == StateLeftOut) {
        return Color{0.6f, 0.f, 0.6f};
      }
      const float shade = value[channel] * scale;
      return value[3] == StateValid ? Color{shade, shade, shade} : Color{0.1f, 0.1f, 0.4f};
    };
  };
  const std::array<Panel, 3> panels{gray(0), gray(1), [](std::span<const Pixel> pixel) {
                                      const auto& value = pixel[2];
                                      if (value[3] != StateValid) {
                                        return Color{};
                                      }
                                      const float error = (value[0] - value[1]) * 4.f;
                                      return Color{std::max(error, 0.f), 0.f, std::max(-error, 0.f)};
                                    }};
  save_picture(values, "check", panels);
}

Color unpack(float packed) {
  const auto bits = static_cast<uint32_t>(std::max(packed, 0.f));
  return {static_cast<float>(bits & 255) / 255.f, static_cast<float>(bits >> 8 & 255) / 255.f,
          static_cast<float>(bits >> 16 & 255) / 255.f};
}

struct Share {
  size_t passed = 0;
  size_t total = 0;

  void add(float error, double limit) {
    if (error >= 0.f) {
      ++total;
      passed += error <= limit ? 1 : 0;
    }
  }
  double percent() const { return total != 0 ? 100.0 * static_cast<double>(passed) / static_cast<double>(total) : 0.0; }
};

void report_share(Report& report, const std::string& name, const Share& share, double limit) {
  if (share.total >= MinimumPixels) {
    report.at_least(name.c_str(), share.percent(), limit, share.total);
  } else {
    report.note(name.c_str(), share.percent(), share.total);
  }
}

Panel colors(size_t value, size_t channel) {
  return [value, channel](std::span<const Pixel> pixel) { return unpack(pixel[value][channel]); };
}

Panel color_difference(size_t value, size_t first) {
  return [value, first](std::span<const Pixel> pixel) {
    const Color a = unpack(pixel[value][first]);
    const Color b = unpack(pixel[value][first + 1]);
    return Color{std::abs(a[0] - b[0]) * 4.f, std::abs(a[1] - b[1]) * 4.f, std::abs(a[2] - b[2]) * 4.f};
  };
}

void report_primary(const Values& values, Report& report) {
  constexpr std::array<const char*, ClassCount> Classes{"terrain", "rigid", "skinned", "foliage"};
  constexpr std::array<const char*, 5> Checks{"uv", "vertex color", "texture", "layer", "color"};
  constexpr std::array<double, 5> Tolerances{UvLimit, 2.0, 4.0, 4.0, 8.0};
  constexpr std::array<double, 5> Limits{99.0, 99.0, 98.0, 98.0, 95.0};
  std::array<std::array<Share, Checks.size()>, ClassCount> shares{};
  std::array<Share, ClassCount> positions{};
  Share sky;
  size_t outlines = 0;
  size_t missed = 0;
  size_t drawn = 0;
  values.each([&](std::span<const Pixel> pixel) {
    const float state = pixel[1][0];
    if (state == 0.f) {
      sky.add(pixel[3][2], 8.0);
      return;
    }
    if (state == StateLeftOut) {
      ++outlines;
      return;
    }
    ++drawn;
    missed += state == StateMissed ? 1 : 0;
    if (pixel[1][1] < 0.f || state == StateMissed) {
      return;
    }
    const auto type = static_cast<size_t>(pixel[1][1]);
    positions[type].add(pixel[1][2], 1.0);
    if (state == StateValid) {
      const std::array<float, Checks.size()> errors{pixel[1][3], pixel[2][0], pixel[2][1], pixel[2][2], pixel[2][3]};
      for (size_t i = 0; i < errors.size(); ++i) {
        shares[type][i].add(errors[i], Tolerances[i]);
      }
    }
  });
  report.at_least("pixels", static_cast<double>(drawn), 1000.0, drawn);
  report.note("outline %", 100.0 * static_cast<double>(outlines) / static_cast<double>(std::max<size_t>(drawn + outlines, 1)),
              outlines);
  report.at_most("missed %", 100.0 * static_cast<double>(missed) / static_cast<double>(std::max<size_t>(drawn, 1)), 1.0,
                 drawn);
  for (size_t type = 0; type < ClassCount; ++type) {
    report_share(report, std::string(Classes[type]) + " position", positions[type], 99.0);
    for (size_t i = 0; i < Checks.size(); ++i) {
      if (shares[type][i].total != 0) {
        report_share(report, std::string(Classes[type]) + " " + Checks[i], shares[type][i], Limits[i]);
      }
    }
  }
  report_share(report, "sky color", sky, 95.0);
  save_picture(values, "color", std::array<Panel, 3>{colors(3, 0), colors(3, 1), color_difference(3, 0)});
  save_picture(values, "texture", std::array<Panel, 3>{colors(4, 2), colors(4, 3), color_difference(4, 2)});
  save_picture(values, "vertex", std::array<Panel, 3>{colors(5, 0), colors(5, 1), color_difference(5, 0)});
  save_picture(values, "layer", std::array<Panel, 3>{colors(5, 2), colors(5, 3), color_difference(5, 2)});
  save_picture(values, "state", std::array<Panel, 2>{[](std::span<const Pixel> pixel) {
                                                       const float state = pixel[1][0];
                                                       return state == StateValid     ? Color{0.f, 0.5f, 0.f}
                                                              : state == StateLeftOut ? Color{0.3f, 0.3f, 0.3f}
                                                              : state == StateMissed  ? Color{1.f, 0.f, 0.f}
                                                              : state == StateMoved   ? Color{1.f, 1.f, 0.f}
                                                                                      : Color{0.1f, 0.1f, 0.4f};
                                                     },
                                                     [](std::span<const Pixel> pixel) {
                                                       constexpr std::array<Color, ClassCount> Tints{
                                                           {{0.5f, 0.4f, 0.2f}, {0.6f, 0.6f, 0.6f}, {0.9f, 0.5f, 0.1f}, {0.2f, 0.8f, 0.2f}}};
                                                       return pixel[1][1] >= 0.f ? Tints[static_cast<size_t>(pixel[1][1])]
                                                                                 : Color{};
                                                     }});
}

void report_mirror(const Values& values, Report& report) {
  Share position;
  Share hit;
  Share sky;
  Share stored;
  Share fog;
  Share objects;
  size_t valid = 0;
  size_t skipped = 0;
  values.each([&](std::span<const Pixel> pixel) {
    skipped += pixel[1][0] == StateLeftOut ? 1 : 0;
    if (pixel[1][0] != StateValid) {
      return;
    }
    ++valid;
    const bool landed = pixel[1][1] > 0.f;
    if (landed || pixel[1][2] >= 0.f) {
      position.add(pixel[1][2], 1.0);
    }
    (landed ? hit : sky).add(pixel[1][3], 2.0);
    stored.add(pixel[2][0], 2.0);
    fog.add(pixel[2][1], 2.0);
    objects.add(pixel[3][0], 1.0);
  });
  report.at_least("pixels", static_cast<double>(valid), 1000.0, valid + skipped);
  report_share(report, "mirror position", position, 99.0);
  report_share(report, "mirror color", hit, 99.0);
  report_share(report, "mirror sky", sky, 99.0);
  report_share(report, "stored image", stored, 99.0);
  report_share(report, "fog", fog, 99.0);
  report_share(report, "all objects", objects, 99.99);
  save_picture(values, "check", std::array<Panel, 3>{colors(3, 1), colors(3, 2), color_difference(3, 1)});
  if (objects.passed != objects.total) {
    save_picture(values, "objects", std::array<Panel, 1>{[](std::span<const Pixel> pixel) {
                   const float shade = pixel[3][0] > 1.f ? 1.f : 0.f;
                   return Color{shade, shade, shade};
                 }});
  }
}

void finish(bool complete) {
  Report report;
  Values values{{}};
  vk::AuditResult result;
  aurora::gfx::synchronize();
  if (complete && vk::read_audit(result)) {
    values = Values{std::move(result)};
    report_frozen(values, report);
    if (sAudit.kind == AuditKind::Primary) {
      report_primary(values, report);
    } else if (sAudit.kind > AuditKind::Primary) {
      report_mirror(values, report);
    } else {
      report_oracle(values, report);
    }
  } else {
    report.value("finished", 0.0, "= 1", false, 0);
  }
  std::fflush(stdout);
  vk::release_audit();
  aurora::gx::set_audit_view(0);
  sAudit.phase = Phase::Done;
}
} // namespace

bool wanted() { return running(); }

vk::AuditKind kind() { return sAudit.kind; }

bool take_step(vk::AuditStep& step) {
  const Moment* now = moment();
  if (sAudit.phase != Phase::Run || now == nullptr || sAudit.held < HoldFrames) {
    return false;
  }
  step.header.step = static_cast<uint32_t>(sAudit.next);
  step.header.steps = static_cast<uint32_t>(sAudit.moments.size());
  step.header.kind = static_cast<uint32_t>(sAudit.kind);
  step.header.compare = now->compare ? 1 : 0;
  step.header.view = now->view;
  return true;
}

void add_hash(const vk::SceneHash& hash) {
  sAudit.hashes.push_back(hash);
  const Moment before = sAudit.moments[sAudit.next++];
  if (const Moment* now = moment();
      now != nullptr && (now->view != before.view || now->allObjects != before.allObjects)) {
    sAudit.held = 0;
  }
}
} // namespace foxhollow::audit

using namespace foxhollow::audit;

extern "C" int fhAuditFindKind(const char* name) {
  const auto it = std::ranges::find_if(KindNames, [name](const char* kind) { return SDL_strcmp(kind, name) == 0; });
  return it != KindNames.end() ? static_cast<int>(it - KindNames.begin()) : FH_AUDIT_NONE;
}

extern "C" int fhAuditStart(FhAuditKind kind, const char* spot, const char* mode, const float* area,
                            const char* output) {
  if (sAudit.table == nullptr) {
    sAudit.table = std::fopen((std::string(output) + "/accuracy.csv").c_str(), "w");
    if (sAudit.table == nullptr) {
      return 0;
    }
    std::fprintf(sAudit.table, "spot,mode,effect,check,value,limit,pixels,result\n");
  }
  sAudit.kind = static_cast<AuditKind>(kind);
  sAudit.spot = spot;
  sAudit.mode = mode;
  sAudit.output = output;
  std::copy_n(area, 4, sAudit.area.begin());
  sAudit.moments.assign(OracleSteps, Moment{});
  if (sAudit.kind == AuditKind::Primary) {
    sAudit.moments.assign(1, Moment{});
    for (uint32_t view = 1; view <= PrimaryViews; ++view) {
      sAudit.moments.push_back({.view = view, .compare = false});
    }
    sAudit.moments.push_back({});
  } else if (sAudit.kind > AuditKind::Primary) {
    sAudit.moments = {{}, {}, {.view = VariantAllObjects, .compare = false, .allObjects = true}, {}};
  }
  sAudit.hashes.clear();
  sAudit.next = 0;
  sAudit.frames = 0;
  sAudit.held = 0;
  sAudit.phase = Phase::Warm;
  return 1;
}

extern "C" int fhAuditActive(void) { return running(); }

extern "C" int fhAuditUpdate(void) {
  if (!running()) {
    return 1;
  }
  ++sAudit.frames;
  if (sAudit.phase == Phase::Warm && sAudit.frames >= WarmFrames) {
    sAudit.phase = Phase::Run;
  }
  if (sAudit.next == sAudit.moments.size()) {
    finish(true);
  } else if (sAudit.frames >= FrameTimeout) {
    finish(false);
  }
  return !running();
}

extern "C" int fhAuditFailures(void) { return sAudit.failures; }

extern "C" int fhAuditShading(void) { return running() && sAudit.kind >= AuditKind::Primary; }

extern "C" int fhAuditAllObjects(void) {
  const auto* now = moment();
  return now != nullptr && now->allObjects;
}

extern "C" void fhAuditBeginScene(void) {
  if (running()) {
    sAudit.held = aurora_get_stats()->queuedPipelines == 0 ? sAudit.held + 1 : 0;
    const auto* now = moment();
    const uint32_t view = now != nullptr && sAudit.phase == Phase::Run ? now->view : 0;
    aurora::gx::set_audit_view(static_cast<uint8_t>(view < VariantAllObjects ? view : 0));
  }
}

extern "C" void fhAuditEndScene(void) { aurora::gx::set_audit_view(0); }
