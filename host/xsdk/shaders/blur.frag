#version 450
// engine/platform/shaders/blur.hlsl's fs_main for Xenos: 13 taps along dir, weights exp(-k^2 / 18), times tint.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 0, binding = 0) uniform sampler2D u_src;
layout(push_constant) uniform Push {
	vec4 a;         // win.xy, dir.xy
	vec4 b;         // tint
} pc;

void main()
{
	vec2 q = gl_FragCoord.xy / pc.a.xy;
	vec3 sum = vec3(0.0);
	float wsum = 0.0;
	for (int k = -6; k <= 6; k++) {
		float fk = float(k);
		float w = exp(-fk * fk / 18.0);
		sum += w * textureLod(u_src, q + pc.a.zw * fk / pc.a.xy, 0.0).rgb;
		wsum += w;
	}
	o_color = vec4(pc.b.x * sum / wsum, 1.0);
}
