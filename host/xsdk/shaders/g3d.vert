#version 450
// engine/platform/shaders/g3d.hlsl's vs_main for Xenos. The module's attributes (pos, st, rgb at its locations 0, 1,
// 2) come in as POSITION, TEXCOORD and COLOR (host/xsdk/xsdk_sdlgpu.c maps them).
layout(location = 0) in vec4 a_pos;     // clip space, z from -w to w
layout(location = 1) in vec3 a_rgb;     // 0..255
layout(location = 2) in vec2 a_st;      // texel coordinates times 16
layout(location = 0) out vec2 v_st;
layout(location = 1) out vec3 v_rgb;
layout(location = 2) out vec2 v_zw;     // the depth's numerator (0.5 (z + w)) and w, both perspective-correct

void main()
{
	v_st = a_st;
	v_rgb = a_rgb;
	float z = 0.5 * (a_pos.z + a_pos.w);
	v_zw = vec2(z, a_pos.w);
	gl_Position = vec4(a_pos.x, a_pos.y, z, a_pos.w);
}
