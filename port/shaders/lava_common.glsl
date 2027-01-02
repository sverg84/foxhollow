layout(set = 0, binding = 14, rg16f) uniform image2D lava_traced;

const uint FLAG_LAVA = 1 << 20;
const float BRIGHTEST_SAMPLE = 8.0;
