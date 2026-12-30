#version 450
/* Full-window title in-game menu overlay: straight-alpha ARGB8888 texture
 * (uploaded as B8G8R8A8_UNORM) blended over the presented frame. The vertex
 * stage is runtime/shaders/present.vert (fullscreen triangle, v_uv 0..1). */
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_col;
layout(set = 0, binding = 0) uniform sampler2D u_src;
void main() {
    o_col = texture(u_src, v_uv);
}
