#version 460

// 基于物理的 Cook-Torrance 光照（解析光源 + 颜色/法线/金属粗糙度贴图）
layout(location = 0) in  vec3 fragPos;
layout(location = 1) in  vec3 fragNormal;
layout(location = 2) in  vec2 vTexCoord;
layout(location = 3) in  vec3 vTangent;
layout(location = 4) in  vec3 vBitangent;
layout(location = 0) out vec4 outColor;

layout(binding = 3) uniform sampler2D diffuseMap;
layout(binding = 5) uniform sampler2D normalMap;
layout(binding = 6) uniform sampler2D metalRoughMap;
layout(binding = 7) uniform sampler2D environmentMap;

layout(std140, binding = 8) uniform EnvironmentUBO {
    float envIntensity;  // 环境光强度
    float envRotation;   // 绕 Y 轴旋转（弧度）
    float envEnabled;    // 1 = 使用 HDRI
    float envMaxMip;     // 环境纹理最大 mip 级别
};

layout(std140, binding = 0) uniform FrameUBO {
    mat4 model; mat4 view; mat4 projection; mat4 normalMatrix;
    vec3 lightPos;   float _p0;
    vec3 lightColor; float _p1;
    vec3 viewPos;    float lightCount;
    mat4 lightSpace; mat4 shadowBias;
    vec4 lightPosition[8];
    vec4 lightDirection[8];
    vec4 lightColorArr[8];
    vec4 lightSpot[8];
};

layout(std140, binding = 1) uniform MaterialUBO {
    vec3  ambient;   float shininess;
    vec3  diffuse;   float metallic;
    vec3  specular;  float roughness;
    float opacity;      // 不透明度（1 完全不透明）
    float alphaMode;    // 0 不透明 / 1 遮罩 / 2 混合
    float alphaCutoff;  // 遮罩丢弃阈值
    float matPadding;
    float normalMapEnabled;     // 1 使用法线贴图
    float normalFlipY;          // 1 翻转法线贴图 Y
    float normalScale;          // 法线贴图强度
    float metalRoughMapEnabled; // 1 使用金属度-粗糙度贴图（G=粗糙，B=金属）
};

const float PI = 3.14159265359;

float DistributionGGX(vec3 N, vec3 H, float rough) {
    float a  = rough * rough;
    float a2 = a * a;
    float NdotH = max(dot(N, H), 0.0);
    float denom = (NdotH * NdotH * (a2 - 1.0) + 1.0);
    return a2 / max(PI * denom * denom, 0.0001);
}

float GeometrySchlickGGX(float NdotV, float rough) {
    float r = rough + 1.0;
    float k = (r * r) / 8.0;
    return NdotV / (NdotV * (1.0 - k) + k);
}

float GeometrySmith(vec3 N, vec3 V, vec3 L, float rough) {
    float NdotV = max(dot(N, V), 0.0);
    float NdotL = max(dot(N, L), 0.0);
    return GeometrySchlickGGX(NdotV, rough) * GeometrySchlickGGX(NdotL, rough);
}

vec3 FresnelSchlick(float cosTheta, vec3 F0) {
    return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

// 程序化环境（与天空盒一致的天空/地面渐变），用作简易 IBL
vec3 environmentColor(vec3 dir) {
    float t = clamp(dir.y, -1.0, 1.0);
    vec3 horizon = vec3(0.55, 0.62, 0.72);
    vec3 zenith  = vec3(0.15, 0.28, 0.55);
    vec3 ground  = vec3(0.16, 0.15, 0.14);
    vec3 color = (t >= 0.0) ? mix(horizon, zenith, pow(t, 0.8))
                            : mix(horizon, ground, pow(-t, 0.8));
    float sun = pow(max(dot(dir, normalize(vec3(0.5, 0.7, 0.4))), 0.0), 256.0);
    return color + vec3(1.0, 0.9, 0.7) * sun;
}

/// 方向 → 等距柱状投影 UV（带环境旋转）
vec2 envEquirectUv(vec3 dir) {
    vec3 d = normalize(dir);
    float u = atan(d.z, d.x) / (2.0 * PI) + 0.5;
    float v = acos(clamp(d.y, -1.0, 1.0)) / PI;
    return vec2(fract(u + envRotation / (2.0 * PI)), v);
}

/// 从 HDRI 环境采样（lod 用于近似粗糙度预过滤）
vec3 hdrEnvironment(vec3 dir, float lod) {
    return textureLod(environmentMap, envEquirectUv(dir), lod).rgb *
           envIntensity;
}

/// 计算第 i 盏灯在片元 P 处的入射方向与辐射度
bool sampleLight(int i, vec3 P, out vec3 L, out vec3 radiance) {
    vec4 posPack = lightPosition[i];
    vec4 dirPack = lightDirection[i];
    vec4 colPack = lightColorArr[i];
    vec4 spotPack = lightSpot[i];
    if (spotPack.w < 0.5) {
        return false;
    }

    const int type = int(posPack.w + 0.5);
    float attenuation = 1.0;
    if (type == 0) {
        L = -normalize(dirPack.xyz);
    } else {
        vec3 toLight = posPack.xyz - P;
        float dist = max(length(toLight), 1e-4);
        L = toLight / dist;
        if (colPack.w > 0.0) {
            float ratio = dist / colPack.w;
            attenuation = clamp(1.0 - ratio * ratio, 0.0, 1.0);
            attenuation *= attenuation;
        }
        if (type == 2) {
            float cd = dot(-L, normalize(dirPack.xyz));
            attenuation *= smoothstep(spotPack.y, spotPack.x, cd);
        }
    }
    radiance = colPack.rgb * dirPack.w * attenuation;
    return attenuation > 0.0001;
}

/// 取贴图颜色并按材质的 alpha 模式处理透明度
/// @return rgb 为贴图颜色，a 为最终不透明度（不透明/遮罩模式恒为 1）
vec4 resolveTexel(vec2 uv, float opacity, float alphaMode, float alphaCutoff) {
    vec4 texel = texture(diffuseMap, uv);
    float alpha = texel.a * opacity;
    if (alphaMode > 0.5 && alphaMode < 1.5 && alpha < alphaCutoff) {
        discard;   // 遮罩模式：低于阈值直接丢弃片元
    }
    float outAlpha = (alphaMode > 1.5) ? alpha : 1.0;
    return vec4(texel.rgb, outAlpha);
}

void main() {
    vec3 N = normalize(fragNormal);
    // 切线空间法线贴图：无贴图时 N 保持顶点法线
    if (normalMapEnabled > 0.5) {
        vec3 nm = texture(normalMap, vTexCoord).rgb * 2.0 - 1.0;
        if (normalFlipY > 0.5) {
            nm.y = -nm.y;
        }
        nm.xy *= max(normalScale, 0.0);
        mat3 tbn = mat3(normalize(vTangent), normalize(vBitangent), N);
        N = normalize(tbn * nm);
    }

    vec3 V = normalize(viewPos - fragPos);
    float NdotV = max(dot(N, V), 0.0);

    float rough = clamp(roughness, 0.05, 1.0);
    float metal = clamp(metallic, 0.0, 1.0);

    // glTF 约定：G 通道为粗糙度、B 通道为金属度，并与材质标量因子相乘
    if (metalRoughMapEnabled > 0.5) {
        vec2 mr = texture(metalRoughMap, vTexCoord).gb;
        rough = clamp(roughness * mr.x, 0.05, 1.0);
        metal = clamp(metallic * mr.y, 0.0, 1.0);
    }

    vec4 texel = resolveTexel(vTexCoord, opacity, alphaMode, alphaCutoff);
    vec3 baseColor = diffuse * texel.rgb;
    vec3 F0 = mix(vec3(0.04), baseColor, metal);

    vec3 Lo = vec3(0.0);
    const int count = int(lightCount);
    for (int i = 0; i < 8; ++i) {
        if (i >= count) {
            break;
        }
        vec3 L;
        vec3 radiance;
        if (!sampleLight(i, fragPos, L, radiance)) {
            continue;
        }
        vec3 H = normalize(V + L);

        float NDF = DistributionGGX(N, H, rough);
        float G   = GeometrySmith(N, V, L, rough);
        vec3  F   = FresnelSchlick(max(dot(H, V), 0.0), F0);

        vec3 numerator   = NDF * G * F;
        float denominator =
            4.0 * max(dot(N, V), 0.0) * max(dot(N, L), 0.0) + 0.0001;
        vec3 specularTerm = numerator / denominator;

        vec3 kS = F;
        vec3 kD = (vec3(1.0) - kS) * (1.0 - metal);

        float NdotL = max(dot(N, L), 0.0);
        Lo += (kD * baseColor / PI + specularTerm) * radiance * NdotL;
    }

    // 预卷积 IBL：漫反射取最粗一级（球面模糊后的平均辐射）并乘 π 得到辐照度，
    // 镜面按 sqrt(roughness) 选取对应粗糙度的 mip
    vec3 irradiance;
    vec3 reflection;
    if (envEnabled > 0.5) {
        irradiance = hdrEnvironment(N, envMaxMip) * PI;
        reflection = hdrEnvironment(reflect(-V, N), sqrt(rough) * envMaxMip);
    } else {
        irradiance = environmentColor(N);
        reflection = environmentColor(reflect(-V, N));
    }
    vec3 Fr = F0 + (max(vec3(1.0 - rough), F0) - F0) *
                     pow(clamp(1.0 - NdotV, 0.0, 1.0), 5.0);
    vec3 kDr = (vec3(1.0) - Fr) * (1.0 - metal);
    vec3 ambientTerm = kDr * baseColor * irradiance + Fr * reflection;

    vec3 color = ambientTerm + Lo;
    color *= 2.0;
    color = color / (color + vec3(1.0));
    outColor = vec4(color, texel.a);
}
