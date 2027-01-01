#pragma once

#include "gx.hpp"

namespace aurora::gx {
ShaderInfo build_shader_info(const ShaderConfig& config) noexcept;
gfx::Range build_uniform(const ShaderInfo& info) noexcept;
u8 color_channel(GXChannelID id) noexcept;
Vec4<float> resolve_konst(GXTevKColorSel kcSel, GXTevKAlphaSel kaSel);
}; // namespace aurora::gx
