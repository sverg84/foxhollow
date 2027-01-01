#pragma once

#include "foxhollow_vk_audit.hpp"

namespace foxhollow::audit {

bool wanted();
bool take_step(vk::AuditStep& step);
void add_hash(const vk::SceneHash& hash);
vk::AuditKind kind();

} // namespace foxhollow::audit
