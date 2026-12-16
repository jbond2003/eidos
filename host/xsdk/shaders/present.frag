#version 450
// engine/platform/shaders/present.hlsl's fs_main for Xenos: sharp bilinear scaling. u_tex's sampler is linear; a
// whole-number scale reads the texel's centre, which is the texel itself.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 0, binding = 0) uniform sampler2D u_tex;
layout(push_constant) uniform Push { vec4 sizes; } pc;   // texsize, dstsize

void main()
{
	vec2 texsize = pc.sizes.xy;
	vec2 t = v_uv * texsize;
	vec2 sc = pc.sizes.zw / texsize;
	vec2 seam = floor(t + 0.5);
	vec2 p = seam + clamp((t - seam) * sc, -0.5, 0.5);
	p = mix(t, p, step(vec2(1.0), sc));
	vec2 whole = (clamp(floor(t), vec2(0.0), texsize - 1.0) + 0.5);
	float exact = step(1.0, sc.x) * (1.0 - step(0.001, abs(sc.x - floor(sc.x)) + abs(sc.y - floor(sc.y)) + abs(sc.x - sc.y)));
	o_color = vec4(textureLod(u_tex, mix(p, whole, exact) / texsize, 0.0).rgb, 1.0);
}
