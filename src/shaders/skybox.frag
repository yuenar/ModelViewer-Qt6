#version 460

layout(location = 0) in  vec3 vDirection;
layout(location = 0) out vec4 fragColor;

layout(binding = 1) uniform sampler2D environmentMap;

layout(std140, binding = 2) uniform EnvironmentUBO {
    float intensity;   // 环境光强度
    float rotation;    // 绕 Y 轴旋转（弧度）
    float enabled;     // 1 = 使用 HDRI
    float maxMip;
};

const float PI = 3.14159265359;

/// 方向 → 等距柱状投影 UV
vec2 equirectUv(vec3 dir) {
    vec3 d = normalize(dir);
    float u = atan(d.z, d.x) / (2.0 * PI) + 0.5;
    float v = acos(clamp(d.y, -1.0, 1.0)) / PI;
    return vec2(fract(u + rotation / (2.0 * PI)), v);
}

void main() {
    vec3 dir = normalize(vDirection);

    if (enabled > 0.5) {
        fragColor = vec4(texture(environmentMap, equirectUv(dir)).rgb *
                             intensity, 1.0);
        return;
    }

    vec3 horizon = vec3(0.55, 0.62, 0.72);
    vec3 zenith  = vec3(0.15, 0.28, 0.55);
    vec3 ground  = vec3(0.16, 0.15, 0.14);

    float t = clamp(dir.y, -1.0, 1.0);
    vec3 color;
    if (t >= 0.0) {
        color = mix(horizon, zenith, pow(t, 0.8));
    } else {
        color = mix(horizon, ground, pow(-t, 0.8));
    }

    // 模拟太阳方向光晕
    float sun = pow(max(dot(dir, normalize(vec3(0.5, 0.7, 0.4))), 0.0), 256.0);
    color += vec3(1.0, 0.9, 0.7) * sun;

    fragColor = vec4(color, 1.0);
}
