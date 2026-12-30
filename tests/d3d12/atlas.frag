#version 450
layout(set = 0, binding = 0) uniform sampler2D atlas;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;

void main() {
#ifdef TWO_SAMPLES
    color = texture(atlas, uv) + texture(atlas, uv.yx);
#elif defined(QUERY_SIZE)
    color = texture(atlas, uv) * float(textureSize(atlas, 0).x);
#else
    color = texture(atlas, uv);
#endif
}
