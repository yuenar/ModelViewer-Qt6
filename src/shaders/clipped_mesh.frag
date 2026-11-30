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
    vec3 viewPos;    float _p2;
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
    vec3 L = normalize(lightPos - fragPos);
    vec3 V = normalize(viewPos - fragPos);
    vec3 R = reflect(-L, N);

    vec3 a = ambient * lightColor;
    vec3 d = diffuse * lightColor * max(dot(N, L), 0.0);
    vec3 s = specular * lightColor * pow(max(dot(R, V), 0.0), max(shininess, 1.0));

    vec4 texel = resolveTexel(vTexCoord, opacity, alphaMode, alphaCutoff);
    outColor = vec4((a + d + s) * texel.rgb, texel.a);
}
