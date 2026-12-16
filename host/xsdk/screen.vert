#version 450
// A corner of a picture the game drew with SDL_RenderTexture: where it sits, in pixels from the frame's top left, and
// where it sits in its texture (host/xsdk/xsdk_video.c).
layout(location = 0) in vec2 a_position;
layout(location = 2) in vec2 a_uv;
layout(location = 0) out vec2 v_uv;
// Pixels to clip space: scaled by xy, then moved by zw.
layout(push_constant) uniform Push { vec4 to_clip; } pc;

void main()
{
	gl_Position = vec4(a_position * pc.to_clip.xy + pc.to_clip.zw, 0.0, 1.0);
	v_uv = a_uv;
}
