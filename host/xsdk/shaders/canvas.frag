#version 450
// engine/platform/shaders/canvas.hlsl's fs_main for Xenos: the interface canvas, straight RGBA.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 0, binding = 0) uniform sampler2D u_tex;

void main()
{
	o_color = textureLod(u_tex, v_uv, 0.0);
}
