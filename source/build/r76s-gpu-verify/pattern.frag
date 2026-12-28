#ifdef R76S_VULKAN
layout(push_constant) uniform Pattern { uint seed; };
#else
precision highp float;
precision highp int;
uniform uint seed;
#endif
layout(location = 0) out uvec4 rgba;

void main() {
    uvec2 p = uvec2(gl_FragCoord.xy);
    uvec3 v = uvec3(p, seed);
    for (uint k = 0u; k < 24u; ++k) {
        v = (v * uvec3(3, 5, 7) + v.yzx * uvec3(2, 4, 8) + uvec3(k, seed, k + seed)) & uvec3(255u);
    }
    rgba = uvec4(v, ((p.x >> 1u) ^ (3u * p.y) ^ seed) & 255u);
}
