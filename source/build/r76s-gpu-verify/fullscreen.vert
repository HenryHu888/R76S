#ifdef R76S_VULKAN
#define VERTEX_NUMBER gl_VertexIndex
#else
precision highp float;
precision highp int;
#define VERTEX_NUMBER gl_VertexID
#endif
void main() {
    vec2 p = vec2(VERTEX_NUMBER == 1 ? 3.0 : -1.0, VERTEX_NUMBER == 2 ? 3.0 : -1.0);
    gl_Position = vec4(p, 0.0, 1.0);
}
