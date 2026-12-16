#version 450
// engine/platform/shaders/present.hlsl's vs_main for Xenos: a rectangle's corner from the vertex index (0 to 3, a
// triangle strip), x0, y0, x1, y1 in NDC.
layout(location = 0) out vec2 v_uv;
layout(push_constant) uniform Push { vec4 rect; } pc;

void main()
{
	float id = float(gl_VertexIndex);
	vec2 c = vec2(mod(id, 2.0), mod(floor(id / 2.0), 2.0));
	v_uv = vec2(c.x, 1.0 - c.y);
	gl_Position = vec4(mix(pc.rect.xy, pc.rect.zw, c), 0.0, 1.0);
}
