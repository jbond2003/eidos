#version 450
// engine/platform/shaders/depthclear.hlsl's fs_main for Xenos: the depth set to the clear plane's over a rectangle;
// the pipeline writes the depth and the depth target only.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(location = 1) out vec4 o_id;
layout(location = 2) out vec4 o_depth;
layout(push_constant) uniform Push { vec4 p; } pc;   // the clear depth

void main()
{
	o_color = vec4(0.0);
	o_id = vec4(0.0);
	o_depth = vec4(pc.p.x);
	gl_FragDepth = pc.p.x;
}
