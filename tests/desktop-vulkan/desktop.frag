#version 450
layout(set=0,binding=0,std430) readonly buffer Input { uint pixels[]; };
layout(push_constant) uniform Layout { uint width; };
layout(location=0) out vec4 color;
void main() {
    uint p = uint(gl_FragCoord.y) * width + uint(gl_FragCoord.x);
    color = vec4(unpackUnorm4x8(pixels[p]).bgr, 1.0);
}
