#version 450
layout(set = 2, binding = 0) uniform sampler2D image;
layout(std140, set = 3, binding = 0) uniform Settings {
    vec2 invSize;
    float swapChannels;
};
layout(location = 0) out vec4 color;

void main()
{
    vec4 value = texture(image, gl_FragCoord.xy * invSize);
    color = mix(value, value.bgra, swapChannels);
}
