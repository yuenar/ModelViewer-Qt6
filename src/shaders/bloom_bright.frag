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

void main() {
    vec2 uv = vPos * 0.5 + 0.5;
    if (flipY > 0.5) {
        uv.y = 1.0 - uv.y;
    }
    vec3 color = texture(sourceTex, uv).rgb;
    float luminance = dot(color, vec3(0.2126, 0.7152, 0.0722));
    float contribution = max(luminance - threshold, 0.0);
    // 软阈值：只保留超阈值部分，避免整体变亮
    color *= contribution / max(luminance, 1e-4);
    outColor = vec4(color * intensity, 1.0);
}
