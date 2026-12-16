#version 450
// engine/platform/shaders/edge.hlsl's fs_main for Xenos: edge marking over the frame just drawn. The int4 p0 arrives
// as floats and the host adds the targets' size (HLSL's GetDimensions) as `dims`. IDs are floats: & 0x3F is mod 64,
// & 0x80 is >= 128. Variants 1, 3 and 7 (the ones the backend picks) as the HLSL, 2 and 6 by their rules, others
// as 3. The ring's radius is held to 1 (the 360 draws the 3D at 2x, where step - 1 is 1); at that radius HLSL's
// near_other test only skips work and is left out. The 13 pixels the tests reach are read once each (Xenos has 64
// registers a shader): C the pixel, R L D U its neighbours, RR LL DD UU two away, RD RU LD LU its diagonals.
layout(location = 0) out vec4 o_color;
layout(set = 0, binding = 0) uniform sampler2D u_col;
layout(set = 0, binding = 1) uniform sampler2D u_id;
layout(set = 0, binding = 2) uniform sampler2D u_dep;
layout(push_constant) uniform Push {
	vec4 p0;        // step, variant, clear ID
	vec4 p1;        // clear depth
	vec4 edge[8];   // EDGE_COLOR per 8 IDs
	vec4 dims;      // the targets' size (host)
} pc;

// a pixel: x its raw ID (-1 off the frame), y its ID (the clear ID off it), z its depth (the clear depth off it)
vec3 px(vec2 q)
{
	bool in_ = q.x >= 0.0 && q.y >= 0.0 && q.x < pc.dims.x && q.y < pc.dims.y;
	vec2 uv = (clamp(q, vec2(0.0), pc.dims.xy - 1.0) + 0.5) / pc.dims.xy;
	float raw = floor(textureLod(u_id, uv, 0.0).r * 255.0 + 0.5);
	float dep = textureLod(u_dep, uv, 0.0).r;
	return in_ ? vec3(raw, mod(raw, 64.0), dep) : vec3(-1.0, pc.p0.z, pc.p1.x);
}

// HLSL's front: q touches a farther pixel of another ID
bool front(vec3 q, vec3 a, vec3 b, vec3 c, vec3 d)
{
	return (a.y != q.y && q.z < a.z) || (b.y != q.y && q.z < b.z) || (c.y != q.y && q.z < c.z) ||
	       (d.y != q.y && q.z < d.z);
}

// HLSL's behind for one neighbour n of q: n's ID when it is opaque, of another ID and nearer, else 64
float behind1(vec3 q, vec3 n)
{
	return (n.x >= 128.0 && n.y != q.y && n.z < q.z) ? n.y : 64.0;
}

float behind(vec3 q, vec3 a, vec3 b, vec3 c, vec3 d)
{
	float f = behind1(q, a), g = behind1(q, b), h = behind1(q, c), k = behind1(q, d);
	return f < 64.0 ? f : (g < 64.0 ? g : (h < 64.0 ? h : k));
}

vec4 mark(vec4 o, float id, float a)
{
	return vec4(mix(o.rgb, pc.edge[int(floor(id / 8.0))].rgb, a), max(o.a, a));
}

void main()
{
	vec2 p = floor(gl_FragCoord.xy);
	vec4 o = textureLod(u_col, (p + 0.5) / pc.dims.xy, 0.0);
	vec3 C = px(p);
	vec3 R = px(p + vec2(1.0, 0.0)), L = px(p + vec2(-1.0, 0.0));
	vec3 D = px(p + vec2(0.0, 1.0)), U = px(p + vec2(0.0, -1.0));
	float variant = pc.p0.y;
	bool ring = pc.p0.x > 1.5;
	bool v26 = abs(variant - 2.0) < 0.5 || abs(variant - 6.0) < 0.5;
	bool far_ring = ring && (abs(variant - 6.0) < 0.5 || (!v26 && abs(variant - 1.0) >= 0.5 && abs(variant - 7.0) >= 0.5));
	// the near test: the ID to mark with (64: none) and how strongly
	float mid = 64.0, ma = 1.0;
	if (v26) {
		mid = behind(C, R, L, D, U);
	} else if (C.x >= 128.0 && front(C, R, L, D, U)) {
		mid = C.y;
		ma = abs(variant - 7.0) < 0.5 ? 0.5 : 1.0;
	}
	if (mid >= 64.0 && far_ring && (v26 || C.x >= 128.0)) {
		// the ring: a neighbour of the same ID that the near test marks
		vec3 RD = px(p + vec2(1.0, 1.0)), RU = px(p + vec2(1.0, -1.0));
		vec3 LD = px(p + vec2(-1.0, 1.0)), LU = px(p + vec2(-1.0, -1.0));
		vec3 RR = px(p + vec2(2.0, 0.0));
		float a = R.y != C.y ? 64.0 : (v26 ? behind(R, RR, C, RD, RU) : (front(R, RR, C, RD, RU) ? C.y : 64.0));
		vec3 LL = px(p + vec2(-2.0, 0.0));
		float b = L.y != C.y ? 64.0 : (v26 ? behind(L, C, LL, LD, LU) : (front(L, C, LL, LD, LU) ? C.y : 64.0));
		vec3 DD = px(p + vec2(0.0, 2.0));
		float c = D.y != C.y ? 64.0 : (v26 ? behind(D, RD, LD, DD, C) : (front(D, RD, LD, DD, C) ? C.y : 64.0));
		vec3 UU = px(p + vec2(0.0, -2.0));
		float d = U.y != C.y ? 64.0 : (v26 ? behind(U, RU, LU, C, UU) : (front(U, RU, LU, C, UU) ? C.y : 64.0));
		mid = a < 64.0 ? a : (b < 64.0 ? b : (c < 64.0 ? c : d));
		ma = 1.0;
	}
	o_color = mid < 64.0 ? mark(o, mid, ma) : o;
}
