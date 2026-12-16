#version 450
// engine/platform/shaders/capture.hlsl's fs_main for Xenos. The int4 m arrives as floats (the host converts it).
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 0, binding = 0) uniform sampler2D u_a;
layout(set = 0, binding = 1) uniform sampler2D u_b;
layout(push_constant) uniform Push {
	vec4 ev;        // eva, evb, bfac
	vec4 m;         // mode, bmode
} pc;

void main()
{
	vec3 a = textureLod(u_a, v_uv, 0.0).rgb;
	vec3 b = textureLod(u_b, v_uv, 0.0).rgb;
	vec3 blend = min(vec3(1.0), a * pc.ev.x + b * pc.ev.y);
	vec3 shown = pc.m.y > 1.5 ? a * (1.0 - pc.ev.z) : (pc.m.y > 0.5 ? a + (1.0 - a) * pc.ev.z : a);
	o_color = vec4(pc.m.x < 0.5 ? blend : shown, 1.0);
}
