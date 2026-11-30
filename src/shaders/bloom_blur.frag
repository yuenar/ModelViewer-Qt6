#version 460

layout(location = 0) in vec2 vPos;
layout(location = 0) out vec4 outColor;

layout(std140, binding = 0) uniform BloomUBO {
    vec2 texelSize;
    float threshold;
    float intensity;
    vec2 direction;
    float flipY;
    float padding;};

layout(binding = 1) uniform sampler2D sourceTex;

// 9 抽头高斯权重
const float weights[5] = float[](
    0.2270270, 0.1945946, 0.1216216, 0.0540540, 0.0162162);

void main() {
    vec2 uv = vPos * 0.5 + 0.5;
    vec2 step = direction * texelSize;

    vec3 color = texture(sourceTex, uv).rgb * weights[0];
    for (int i = 1; i < 5; ++i) {
        vec2 offset = step * float(i);
        color += texture(sourceTex, uv + offset).rgb * weights[i];
        color += texture(sourceTex, uv - offset).rgb * weights[i];
    }
    outColor = vec4(color, 1.0);
}
