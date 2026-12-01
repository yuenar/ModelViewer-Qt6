#version 460

layout(location = 0) in vec2 vPos;

layout(location = 0) out vec4 outColor;

layout(std140, binding = 0) uniform PostUBO {
    vec2 texelSize;
    float flipY;          // > 0.5: NDC +Y 朝上
    float aoStrength;
    float nearPlane;
    float farPlane;
    float aoRadius;
    float fxaaEnabled;
    float aoEnabled;
    float exposure;
    float tonemapEnabled;  // > 0.5: ACES 色调映射 + sRGB 编码
    float transparentEnabled;  // > 0.5: 保留场景 alpha（透明背景导出）
    float bloomEnabled;
    float bloomIntensity;
    float vignetteStrength;
    float outlineStrength;
    float outlineWidth;
    float padding2;
    float padding3;
    float padding4;
};

layout(binding = 1) uniform sampler2D sceneColor;
layout(binding = 2) uniform sampler2D sceneDepth;
layout(binding = 3) uniform sampler2D bloomColor;

/// ACES 电影级色调映射近似（Narkowicz 拟合）
///
/// 作用：把线性 HDR 值压回 [0,1]，高光平滑滚降而不硬切白。
vec3 acesFilm(vec3 x) {
    const float a = 2.51;
    const float b = 0.03;
    const float c = 2.43;
    const float d = 0.59;
    const float e = 0.14;
    return clamp((x * (a * x + b)) / (x * (c * x + d) + e), 0.0, 1.0);
}

float luma(vec3 color) {
    return dot(color, vec3(0.299, 0.587, 0.114));
}

vec2 uvOf(vec2 pos) {
    vec2 uv = pos * 0.5 + 0.5;
    if (flipY > 0.5) {
        uv.y = 1.0 - uv.y;
    }
    return uv;
}

/// 轻量 FXAA（基于亮度边缘的 3x3 采样）
vec3 applyFxaa(vec2 uv, vec3 center) {
    vec2 t = texelSize;
    vec3 nw = texture(sceneColor, uv + vec2(-1.0, -1.0) * t).rgb;
    vec3 ne = texture(sceneColor, uv + vec2( 1.0, -1.0) * t).rgb;
    vec3 sw = texture(sceneColor, uv + vec2(-1.0,  1.0) * t).rgb;
    vec3 se = texture(sceneColor, uv + vec2( 1.0,  1.0) * t).rgb;

    float lNW = luma(nw);
    float lNE = luma(ne);
    float lSW = luma(sw);
    float lSE = luma(se);
    float lM = luma(center);

    float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE)));
    float lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));

    if (lMax - lMin < max(0.0312, lMax * 0.125)) {
        return center;
    }

    vec2 dir = vec2(-((lNW + lNE) - (lSW + lSE)),
                     ((lNW + lSW) - (lNE + lSE)));
    float dirReduce = max((lNW + lNE + lSW + lSE) * 0.25 * 0.03125,
                          1.0 / 128.0);
    float rcpDirMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + dirReduce);
    dir = clamp(dir * rcpDirMin, vec2(-8.0), vec2(8.0)) * t;

    vec3 rgbA = 0.5 * (texture(sceneColor, uv + dir * (1.0 / 3.0 - 0.5)).rgb +
                       texture(sceneColor, uv + dir * (2.0 / 3.0 - 0.5)).rgb);
    vec3 rgbB = rgbA * 0.5 +
                0.25 * (texture(sceneColor, uv - dir * 0.5).rgb +
                        texture(sceneColor, uv + dir * 0.5).rgb);

    float lB = luma(rgbB);
    return (lB < lMin || lB > lMax) ? rgbA : rgbB;
}

/// 基于深度的屏幕空间环境光遮蔽（8 次采样）
float applyAo(vec2 uv) {
    if (aoEnabled < 0.5) {
        return 1.0;
    }

    float centerDepth = texture(sceneDepth, uv).r;
    if (centerDepth <= 0.0 || centerDepth >= 1.0) {
        return 1.0;
    }

    const vec2 offsets[8] = vec2[](
        vec2( 1.0,  0.0), vec2(-1.0,  0.0),
        vec2( 0.0,  1.0), vec2( 0.0, -1.0),
        vec2( 0.7071,  0.7071), vec2(-0.7071,  0.7071),
        vec2( 0.7071, -0.7071), vec2(-0.7071, -0.7071));

    float occlusion = 0.0;
    for (int i = 0; i < 8; ++i) {
        vec2 offset = offsets[i] * texelSize * aoRadius;
        float sampleDepth = texture(sceneDepth, uv + offset).r;
        float diff = centerDepth - sampleDepth;   // > 0：邻居更靠近相机
        if (diff > 0.0004 && diff < 0.02) {
            occlusion += 1.0 - diff / 0.02;
        }
    }

    return clamp(1.0 - aoStrength * occlusion / 8.0, 0.0, 1.0);
}

void main() {
    vec2 uv = uvOf(vPos);
    vec3 color = texture(sceneColor, uv).rgb;

    float ao = applyAo(uv);
    color *= ao;

    color *= exposure;

    // Bloom：在曝光后、色调映射前叠加（纹理与输出屏幕同向）
    if (bloomEnabled > 0.5) {
        vec2 screenUv = vPos * 0.5 + 0.5;
        color += texture(bloomColor, screenUv).rgb * bloomIntensity;
    }

    if (fxaaEnabled > 0.5) {
        color = applyFxaa(uv, color);
    }

    // 暗角
    if (vignetteStrength > 0.001) {
        float d = length(uv - 0.5) * 1.41421356;
        float v = smoothstep(1.0, 0.25, d);
        color *= mix(1.0, v, vignetteStrength);
    }

    // 深度描边：邻域深度突变处压暗
    if (outlineStrength > 0.001) {
        vec2 px = texelSize * outlineWidth;
        float dc = texture(sceneDepth, uv).r;
        float edge = abs(texture(sceneDepth, uv + vec2(px.x, 0.0)).r - dc) +
                     abs(texture(sceneDepth, uv - vec2(px.x, 0.0)).r - dc) +
                     abs(texture(sceneDepth, uv + vec2(0.0, px.y)).r - dc) +
                     abs(texture(sceneDepth, uv - vec2(0.0, px.y)).r - dc);
        if (edge > 0.002) {
            color = mix(color, vec3(0.0), outlineStrength);
        }
    }

    if (tonemapEnabled > 0.5) {
        // 线性 → 色调映射 → sRGB 编码，形成完整的显示输出链
        color = acesFilm(max(color, vec3(0.0)));
        color = pow(color, vec3(1.0 / 2.2));
    }

    float alpha = 1.0;
    if (transparentEnabled > 0.5) {
        alpha = texture(sceneColor, uv).a;
    }
    outColor = vec4(color, alpha);
}
