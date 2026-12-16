#version 450
// engine/platform/shaders/fog.hlsl's fs_main for Xenos: fog over the frame after the edge marking. The host adds the
// targets' size as `dims`. ID bits as float maths: & 0x40 is mod(floor(id / 64), 2), & 0x80 is >= 128.
layout(location = 0) out vec4 o_color;
layout(set = 0, binding = 0) uniform sampler2D u_col;
layout(set = 0, binding = 1) uniform sampler2D u_id;
layout(set = 0, binding = 2) uniform sampler2D u_dep;
layout(push_constant) uniform Push {
	vec4 fogc;       // FOG_COLOR, alpha in .a
	vec4 p0;         // offset, step, alpha only (0 or 1)
	vec4 clearc;     // the clear colour
	vec4 table[32];  // FOG_TABLE in .x
	vec4 dims;       // the targets' size (host)
} pc;

void main()
{
	vec2 uv = (floor(gl_FragCoord.xy) + 0.5) / pc.dims.xy;
	vec4 c = textureLod(u_col, uv, 0.0);
	float id = floor(textureLod(u_id, uv, 0.0).r * 255.0 + 0.5);
	if (mod(floor(id / 64.0), 2.0) < 0.5) {
		o_color = c;
		return;
	}
	float d = min(floor(textureLod(u_dep, uv, 0.0).r * 32768.0), 32767.0);
	float offset = pc.p0.x, step = pc.p0.y;
	float den;
	if (step <= 0.0) {
		den = d > offset ? pc.table[31].x : pc.table[0].x;
	} else if (d <= offset + step) {
		den = pc.table[0].x;
	} else if (d >= offset + step * 32.0) {
		den = pc.table[31].x;
	} else {
		float rel = d - offset - step;
		float kf = min(floor(rel / step), 30.0);
		int k = int(kf);
		float f = rel - kf * step;
		den = floor((pc.table[k].x * (step - f) + pc.table[k + 1].x * f) / step);
	}
	if (den >= 127.0) den = 128.0;
	vec3 sc = c.a > 0.0 ? c.rgb / c.a : (id < 128.0 ? pc.clearc.rgb : vec3(0.0));
	float a5 = floor(c.a * 31.0 + 0.5);
	float na = floor((pc.fogc.a * 31.0 * den + a5 * (128.0 - den)) / 128.0) / 31.0;
	vec3 nc = pc.p0.z > 0.5 ? sc : (pc.fogc.rgb * den + sc * (128.0 - den)) / 128.0;
	o_color = vec4(nc * na, na);
}
