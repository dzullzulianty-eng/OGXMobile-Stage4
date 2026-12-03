#version 450

layout(location = 0) out vec2 outUv;

const vec2 positions[3] = vec2[](
    vec2(0.0, -0.58),
    vec2(0.58, 0.48),
    vec2(-0.58, 0.48)
);

const vec2 uvs[3] = vec2[](
    vec2(0.5, 0.0),
    vec2(1.0, 1.0),
    vec2(0.0, 1.0)
);

void main() {
    gl_Position = vec4(positions[gl_VertexIndex], 0.0, 1.0);
    outUv = uvs[gl_VertexIndex];
}
