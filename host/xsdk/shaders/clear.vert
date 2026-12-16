#version 450
// A whole target covered by one triangle at a depth (host/xsdk/xsdk_sdlgpu.c: a render pass's clear).
layout(push_constant) uniform Push { vec4 depth; } pc;

void main()
{
	float id = float(gl_VertexIndex);
	vec2 c = vec2(id > 0.5 && id < 1.5 ? 2.0 : 0.0, id > 1.5 ? 2.0 : 0.0);
	gl_Position = vec4(c.x * 2.0 - 1.0, 1.0 - c.y * 2.0, pc.depth.x, 1.0);
}
