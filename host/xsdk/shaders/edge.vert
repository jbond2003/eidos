#version 450
// engine/platform/shaders/edge.hlsl's vs_main for Xenos: one triangle over the whole target from the vertex index.
void main()
{
	float id = float(gl_VertexIndex);
	vec2 p = vec2(id > 0.5 && id < 1.5 ? 2.0 : 0.0, id > 1.5 ? 2.0 : 0.0);
	gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0);
}
