#pragma once

#include "foxhollow_vk_accel.hpp"
#include "foxhollow_vk_audit.hpp"
#include "foxhollow_vk_masks.hpp"

#include <functional>

namespace foxhollow::vk {

std::function<void(const FrameContext&)> take_scene();
std::function<void(const FrameContext&)> take_masks(MaskViews masks, MaskImages images,
                                                     std::optional<AuditStep> audit = {});
bool read_audit(AuditResult& result);
void release_audit();
const SceneBuilder* scene_builder();

} // namespace foxhollow::vk
