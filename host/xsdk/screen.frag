#version 450
// The texture as it is; the blend lays it over what is under it by its alpha, as SDL's default blend mode does.
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 0, binding = 0) uniform sampler2D u_texture;

void main()
{
	o_color = texture(u_texture, v_uv);
}
