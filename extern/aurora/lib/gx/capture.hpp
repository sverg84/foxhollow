#pragma once

#include "../internal.hpp"

#include <dolphin/gx.h>

namespace aurora::gx::capture {

bool active() noexcept;
u8 audit_view() noexcept;
bool keep_draws() noexcept;
void submit(GXPrimitive prim, GXVtxFmt fmt, u16 vtxCount, u32 stride, const u8* vertices, const u8* indices,
            u32 indexCount) noexcept;
void flush() noexcept;

} // namespace aurora::gx::capture
