#pragma once

#include <webgpu/webgpu_cpp.h>

namespace foxhollow::rt {

wgpu::TextureView sky_depth();
wgpu::Texture sky_texture();

} // namespace foxhollow::rt
