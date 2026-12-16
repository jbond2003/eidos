#version 450
// engine/platform/shaders/comp3d.hlsl's fs_main for Xenos: a screen whose 3D layer the GPU drew. Load becomes a point
// sample at the texel's centre (the samplers here are linear: the centre returns the texel itself). The int4 m
// arrives as floats (the host converts it).
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 0, binding = 0) uniform sampler2D u_tex;
layout(set = 0, binding = 1) uniform sampler2D u_behind;
layout(set = 0, binding = 2) uniform sampler2D u_g3d;
layout(set = 0, binding = 3) uniform sampler2D u_zero;
layout(push_constant) uniform Push {
	vec4 sizes;     // texsize, dstsize
	vec4 m;         // bmode, dilate, has zero
	vec4 f;         // bfac, sentinel r, g, b
} pc;

vec3 at(sampler2D t, vec2 texel, vec2 texsize)
{
	return textureLod(t, (texel + 0.5) / texsize, 0.0).rgb;
}

vec3 sharp(sampler2D t, vec2 uv, vec2 texsize, vec2 dstsize)
{
	vec2 tt = uv * texsize;
	vec2 sc = dstsize / texsize;
	vec2 seam = floor(tt + 0.5);
	vec2 p = seam + clamp((tt - seam) * sc, -0.5, 0.5);
	p = mix(tt, p, step(vec2(1.0), sc));
	vec2 whole = clamp(floor(tt), vec2(0.0), texsize - 1.0) + 0.5;
	float exact = step(1.0, sc.x) * (1.0 - step(0.001, abs(sc.x - floor(sc.x)) + abs(sc.y - floor(sc.y)) + abs(sc.x - sc.y)));
	return textureLod(t, mix(p, whole, exact) / texsize, 0.0).rgb;
}

float differs(vec2 q, vec2 texsize)
{
	vec3 d = abs(at(u_tex, q, texsize) - at(u_behind, q, texsize));
	return step(0.001, d.r + d.g + d.b);
}

void main()
{
	vec2 texsize = pc.sizes.xy, dstsize = pc.sizes.zw;
	vec2 ip = floor(v_uv * texsize);
	vec2 hi = texsize - 1.0;
	float mk = differs(clamp(ip, vec2(0.0), hi), texsize);
	if (pc.m.y > 0.5) {
		for (int dy = -1; dy <= 1; dy++) {
			for (int dx = -1; dx <= 1; dx++) {
				mk = max(mk, differs(clamp(ip + vec2(float(dx), float(dy)), vec2(0.0), hi), texsize));
			}
		}
	}
	vec4 g = textureLod(u_g3d, v_uv, 0.0);
	vec3 P = g.rgb;
	float A = g.a;
	P = pc.m.x > 1.5 ? (1.0 - pc.f.x) * P : (pc.m.x > 0.5 ? (1.0 - pc.f.x) * P + pc.f.x * A : P);
	vec3 d = P + (1.0 - A) * sharp(u_behind, v_uv, texsize, dstsize);
	vec2 c = clamp(ip, vec2(0.0), hi);
	vec3 T = at(u_tex, c, texsize);
	vec3 X = at(u_zero, c, texsize);
	vec3 tx = abs(T - X);
	float w = clamp((T.g - X.g) / pc.f.z, 0.0, 1.0);
	vec3 dz = min(vec3(1.0), sharp(u_zero, v_uv, texsize, dstsize) + w * d);
	d = (pc.m.z > 0.5 && tx.r + tx.g + tx.b > 0.001) ? dz : d;
	o_color = vec4(mk > 0.5 ? d : sharp(u_tex, v_uv, texsize, dstsize), 1.0);
}
