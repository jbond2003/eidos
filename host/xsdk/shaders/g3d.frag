#version 450
// engine/platform/shaders/g3d.hlsl's fs_main for Xenos, whose shaders have no integer arithmetic: the same rules in
// whole-number floats. Integer division of the non-negative values is floor; `v & (n - 1)` for a power-of-two n is
// mod(v, n), negative v included; a shift by k is a division by 2^k, floored. The HLSL's int4 uniforms arrive as
// floats (the host converts them). Load becomes a point sample at the texel's centre, in a texture of size tsz.xy.
layout(location = 0) in vec2 v_st;
layout(location = 1) in vec3 v_rgb;
layout(location = 2) in vec2 v_zw;
layout(location = 0) out vec4 o_color;
layout(location = 1) out vec4 o_id;
layout(location = 2) out vec4 o_depth;
layout(set = 0, binding = 0) uniform sampler2D u_tex;      // point
layout(set = 0, binding = 1) uniform sampler2D u_captex;   // as the module's capsmp
layout(push_constant) uniform Push {
	vec4 a;         // mode (0 modulate, 1 decal, 2 toon), alpha5, textured, pass
	vec4 b;         // texsize x, y, alpharef, id
	vec4 wrap;      // repeat s, repeat t, flip s, flip t
	vec4 c;         // toon, highlight, front, back
	vec4 d;         // wbuf
	vec4 e;         // a backdrop sprite's depth, the own depth of its first cell
	vec4 sfog;
	vec4 cap;
	vec4 capmap;
	vec4 tsz;       // the bound texture's size (host)
	vec4 toontab[32];
} pc;

float wrapc(float v, float size, float rep, float flip)
{
	float k = mod(v, size * 2.0);
	float flipped = k >= size ? size * 2.0 - 1.0 - k : k;
	float r = rep < 0.5 ? clamp(v, 0.0, size - 1.0) : (flip > 0.5 ? flipped : mod(v, size));
	return size <= 0.0 ? 0.0 : r;
}

float mod6(float a8, float b8)
{
	float r = floor(((floor(a8 / 4.0) + 1.0) * (floor(b8 / 4.0) + 1.0) - 1.0) / 64.0);
	return floor(min(r, 63.0) * 255.0 / 63.0 + 0.004);	// (the GPU's 1/63 lands a hair under: xsdk docs/HARDWARE.md, "rcp")
}

float mod5(float x, float y)
{
	return min(floor(((x + 1.0) * (y + 1.0) - 1.0) / 32.0), 31.0);
}

void main()
{
	bool cull = gl_FrontFacing ? pc.c.z < 0.5 : pc.c.w < 0.5;
	vec3 col3 = clamp(floor(v_rgb + 0.001), vec3(0.0), vec3(255.0));
	vec3 e = floor(pc.toontab[int(floor(col3.r / 8.0))].rgb + 0.5);
	bool toon = pc.c.x > 0.5;
	bool high = pc.c.y > 0.5;
	vec3 hl = toon && high ? e : vec3(0.0);
	col3 = toon ? (high ? col3.rrr : e) : col3;
	float a5 = pc.a.y;
	vec3 colr = col3;

	vec2 pcap = v_st / 16.0 + pc.cap.xy;
	pcap.x = 128.0 + (pcap.x - 128.0) * pc.cap.z;
	vec4 tcap = floor(textureLod(u_captex, pc.capmap.xy + pcap * pc.capmap.zw, 0.0) * 255.0 + 0.5);
	tcap.a = 255.0;
	float x = wrapc(floor(v_st.x / 16.0), pc.b.x, pc.wrap.x, pc.wrap.z);
	float y = wrapc(floor(v_st.y / 16.0), pc.b.y, pc.wrap.y, pc.wrap.w);
	vec4 tt = floor(textureLod(u_tex, (vec2(x, y) + 0.5) / pc.tsz.xy, 0.0) * 255.0 + 0.5);
	vec4 tc = pc.cap.w > 0.5 ? tcap : tt;
	float ta = floor(tc.a / 8.0);
	vec3 decal = floor((tc.rgb * ta + col3 * (31.0 - ta)) / 31.0 + 0.004);
	vec3 modu = vec3(mod6(tc.r, col3.r), mod6(tc.g, col3.g), mod6(tc.b, col3.b));
	bool textured = pc.a.z > 0.5 && pc.a.z < 1.5;
	bool isdecal = pc.a.x > 0.5 && pc.a.x < 1.5;
	colr = textured ? (isdecal ? decal : modu) : colr;
	a5 = textured && !isdecal ? mod5(ta, pc.a.y) : a5;
	colr = min(colr + hl, vec3(255.0));

	bool pass1 = pc.a.w > 0.5 && pc.a.w < 1.5;
	bool pass2 = pc.a.w > 1.5;
	bool kill = cull || (pass1 && a5 < 31.0) || (pass2 && a5 >= 31.0) || a5 < 0.5 || a5 <= pc.b.z;
	if (kill)
		discard;
	float al = a5 / 31.0;
	o_color = vec4(mix(colr / 255.0, pc.sfog.rgb, pc.sfog.a) * al, al);
	o_id = vec4(pc.b.w / 255.0);
	float own = v_zw.x / v_zw.y;
	float z = pc.e.x > 0.0 ? clamp(pc.e.x + (own - pc.e.y) * 0.05, 0.0, 1.0)
		: (pc.d.x > 0.5 ? clamp(v_zw.y / 16777216.0, 0.0, 1.0) : own);
	gl_FragDepth = z;
	o_depth = vec4(z);
}
