#version 450
// engine/platform/shaders/world.hlsl's fs_main for Xenos: the one-screen world. The int4s m and m2 arrive as floats
// and the host adds the sizes of `behind` and `side` (HLSL's GetDimensions), as host/xsdk/xsdk_sdlgpu.c packs them.
// Load becomes a point sample at the texel's centre; `& 511` is mod 512.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 0, binding = 0) uniform sampler2D u_tex;
layout(set = 0, binding = 1) uniform sampler2D u_behind;
layout(set = 0, binding = 2) uniform sampler2D u_g3d;
layout(set = 0, binding = 3) uniform sampler2D u_zero;
layout(set = 0, binding = 4) uniform sampler2D u_held;
layout(set = 0, binding = 5) uniform sampler2D u_side;
layout(push_constant) uniform Push {
	vec4 dsr;       // the DS screen's rectangle: x, y, w, h
	vec4 sz2;       // texsize, win
	vec4 m;         // bmode, dilate, has zero, hide 2D
	vec4 m2;        // crop, under, wide
	vec4 bd;        // the backdrop colour, bfac in .a
	vec4 sent;      // the sentinel colour
	vec4 dims;      // behind's size, side's size (host)
} pc;

vec3 at(sampler2D t, vec2 texel, vec2 size)
{
	return textureLod(t, (texel + 0.5) / size, 0.0).rgb;
}

float same(vec3 a, vec3 b)
{
	vec3 d = abs(a - b);
	return 1.0 - step(0.001, d.r + d.g + d.b);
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

void main()
{
	vec2 texsize = pc.sz2.xy, win = pc.sz2.zw;
	float bfac = pc.bd.a;
	vec2 fc = gl_FragCoord.xy;
	vec2 duv = (fc - pc.dsr.xy) / pc.dsr.zw;
	bool crop = pc.m2.x > 0.5;
	vec4 g = textureLod(u_g3d, crop ? duv : fc / win, 0.0);
	vec3 P = g.rgb;
	float A = g.a;
	P = pc.m.x > 1.5 ? (1.0 - bfac) * P : (pc.m.x > 0.5 ? (1.0 - bfac) * P + bfac * A : P);
	bool hide = pc.m.w > 0.5;
	bool rowin = duv.y >= 0.0 && duv.y < 1.0;
	bool inrect = duv.x >= 0.0 && rowin && duv.x < 1.0;
	bool inside = !hide && inrect;
	if (crop && !inrect) {
		o_color = vec4(0.0, 0.0, 0.0, 1.0);
		return;
	}
	if (!inside && pc.m2.z > 0.5 && !hide && rowin) {
		float cx = mod(floor(duv.x * 256.0), 512.0);
		float cy = clamp(floor(duv.y * 192.0), 0.0, 191.0);
		vec3 B = cx < 256.0 ? at(u_behind, vec2(floor(cx * pc.dims.x / 256.0), floor(cy * pc.dims.y / 192.0 + 0.002)), pc.dims.xy)
		                    : at(u_side, vec2(cx - 256.0, cy), pc.dims.zw);
		o_color = vec4(P + (1.0 - A) * B, 1.0);
		return;
	}
	if (!inside && !hide && pc.m2.y < 0.5 && rowin) {
		vec2 e = vec2(duv.x < 0.0 ? 0.0 : texsize.x - 1.0, clamp(floor(duv.y * texsize.y), 0.0, texsize.y - 1.0));
		vec3 T = at(u_tex, e, texsize);
		vec2 eo = vec2(texsize.x - 1.0 - e.x, e.y), ec = vec2(floor(texsize.x / 2.0), e.y);
		float rowflat = same(T, at(u_tex, eo, texsize)) * same(T, at(u_tex, ec, texsize));
		if (same(T, at(u_behind, e, texsize)) > 0.5 && (max(T.r, max(T.g, T.b)) < 0.03 || rowflat > 0.5)) {
			o_color = vec4(T, 1.0);
			return;
		}
		if (pc.m.z > 0.5) {
			vec3 X = at(u_zero, e, texsize);
			float xflat = same(X, at(u_zero, eo, texsize)) * same(X, at(u_zero, ec, texsize));
			if (same(T, X) < 0.5 && (max(X.r, max(X.g, X.b)) < 0.03 || xflat > 0.5)) {
				float w = clamp((T.g - X.g) / pc.sent.g, 0.0, 1.0);
				o_color = vec4(X + w * P, 1.0);
				return;
			}
		}
	}
	vec3 B_held = vec3(0.0);
	if (pc.m2.y > 0.5) {
		B_held = textureLod(u_held, fc / win, 0.0).rgb * (pc.m2.y > 1.5 && pc.m2.y < 2.5 ? 1.0 : 0.5);
		B_held = pc.m.x > 1.5 ? (1.0 - bfac) * B_held : (pc.m.x > 0.5 ? (1.0 - bfac) * B_held + bfac : B_held);
	}
	if (!inside) {
		vec3 B = pc.m2.y > 0.5 ? B_held : pc.bd.rgb;
		o_color = vec4(P + (1.0 - A) * B, 1.0);
		return;
	}
	vec2 ip = floor(duv * texsize);
	vec2 hi = texsize - 1.0;
	vec2 dstsize = pc.dsr.zw;
	vec2 c0 = clamp(ip, vec2(0.0), hi);
	float mk = 1.0 - same(at(u_tex, c0, texsize), at(u_behind, c0, texsize));
	if (pc.m.y > 0.5) {
		for (int dy = -1; dy <= 1; dy++) {
			for (int dx = -1; dx <= 1; dx++) {
				vec2 q = clamp(ip + vec2(float(dx), float(dy)), vec2(0.0), hi);
				mk = max(mk, 1.0 - same(at(u_tex, q, texsize), at(u_behind, q, texsize)));
			}
		}
	}
	if (mk < 0.5) {
		o_color = vec4(pc.m2.y > 0.5 ? B_held : sharp(u_tex, duv, texsize, dstsize), 1.0);
		return;
	}
	vec3 b = pc.m2.y > 0.5 ? B_held : sharp(u_behind, duv, texsize, dstsize);
	vec3 d = P + (1.0 - A) * b;
	if (pc.m.z > 0.5) {
		vec3 T = at(u_tex, c0, texsize);
		vec3 X = at(u_zero, c0, texsize);
		if (same(T, X) < 0.5) {
			float w = clamp((T.g - X.g) / pc.sent.g, 0.0, 1.0);
			d = min(vec3(1.0), sharp(u_zero, duv, texsize, dstsize) + w * d);
		}
	}
	o_color = vec4(d, 1.0);
}
