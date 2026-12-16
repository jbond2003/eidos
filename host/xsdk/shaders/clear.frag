#version 450
// A render pass's clear colours, one for each of up to three targets (host/xsdk/xsdk_sdlgpu.c).
layout(location = 0) out vec4 o_c0;
layout(location = 1) out vec4 o_c1;
layout(location = 2) out vec4 o_c2;
layout(push_constant) uniform Push { vec4 c0; vec4 c1; vec4 c2; } pc;

void main()
{
	o_c0 = pc.c0;
	o_c1 = pc.c1;
	o_c2 = pc.c2;
}
