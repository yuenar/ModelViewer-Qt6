#version 460

layout(location = 0) in  vec3 fragPos;
layout(location = 1) in  vec3 fragNormal;
layout(location = 2) in  vec2 vTexCoord;
layout(location = 0) out vec4 outColor;

layout(binding = 3) uniform sampler2D diffuseMap;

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
};

layout(std140, binding = 2) uniform ClipUBO {
    vec4 plane;      // 世界空间平面：dot(plane, vec4(pos,1)) >= 0 保留
};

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
    if (dot(plane, vec4(fragPos, 1.0)) < 0.0) {
        discard;
    }

    vec3 N = normalize(fragNormal);
    vec3 V = normalize(viewPos - fragPos);

    vec3 direct = vec3(0.0);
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
        vec3 R = reflect(-L, N);
        float diff = max(dot(N, L), 0.0);
        float spec = pow(max(dot(R, V), 0.0), max(shininess, 1.0));
        direct += (diffuse * diff + specular * spec) * radiance;
    }

    vec3 ambientTerm = ambient;
    if (count > 0) {
        ambientTerm *= lightColor * lightDirection[0].w;
    }

    vec4 texel = resolveTexel(vTexCoord, opacity, alphaMode, alphaCutoff);
    outColor = vec4((ambientTerm + direct) * texel.rgb, texel.a);
}
