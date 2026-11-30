#version 460

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inTexCoord;
layout(location = 5) in vec4 inTangent;

layout(std140, binding = 0) uniform FrameUBO {
    mat4 model;
    mat4 view;
    mat4 projection;
    mat4 normalMatrix;
    vec3 lightPos;   float _p0;
    vec3 lightColor; float _p1;
    vec3 viewPos;    float _p2;
};

layout(location = 3) in uvec4 inBoneIndices;
layout(location = 4) in vec4 inBoneWeights;

layout(std140, binding = 4) uniform SkinUBO {
    mat4 bones[128];
    mat4 objectMatrix;
    mat4 objectNormalMatrix;
    int boneCount;
    int skinEnabled;
    vec2 _skinPad;
};

void applySkin(inout vec3 position, inout vec3 normal, inout vec3 tangent) {
    if (skinEnabled == 0) {
        return;
    }

    int maxIndex = max(boneCount - 1, 0);
    vec4 accumulated = vec4(0.0);
    vec3 accumulatedNormal = vec3(0.0);
    vec3 accumulatedTangent = vec3(0.0);
    float total = 0.0;
    for (int i = 0; i < 4; ++i) {
        float w = inBoneWeights[i];
        if (w <= 0.0) {
            continue;
        }
        int index = clamp(int(inBoneIndices[i]), 0, maxIndex);
        mat4 bone = bones[index];
        accumulated += w * (bone * vec4(position, 1.0));
        accumulatedNormal += w * (mat3(bone) * normal);
        accumulatedTangent += w * (mat3(bone) * tangent);
        total += w;
    }

    vec3 skinnedPosition = position;
    vec3 skinnedNormal = normal;
    vec3 skinnedTangent = tangent;
    if (total > 0.0) {
        skinnedPosition = accumulated.xyz / total;
        skinnedNormal = accumulatedNormal;
        skinnedTangent = accumulatedTangent;
    }
    position = (objectMatrix * vec4(skinnedPosition, 1.0)).xyz;
    normal = mat3(objectNormalMatrix) * skinnedNormal;
    tangent = mat3(objectNormalMatrix) * skinnedTangent;
}

layout(location = 0) out vec3 fragPos;
layout(location = 1) out vec3 fragNormal;
layout(location = 2) out vec2 vTexCoord;
layout(location = 3) out vec3 vTangent;
layout(location = 4) out vec3 vBitangent;

void main() {
    vec3 position = inPosition;
    vec3 normal = inNormal;
    vec3 tangent = inTangent.xyz;
    applySkin(position, normal, tangent);

    vec4 worldPos = model * vec4(position, 1.0);
    fragPos       = worldPos.xyz;

    vec3 N = normalize(mat3(normalMatrix) * normal);
    vec3 T = mat3(normalMatrix) * tangent;

    // 无切线（平面/退化网格）时构造替代切向基，避免 TBN 退化
    if (dot(T, T) < 1e-8) {
        vec3 axis = abs(N.y) > 0.99 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 1.0, 0.0);
        T = cross(axis, N);
    }
    T = normalize(T - N * dot(N, T));
    vec3 B = cross(N, T) * (inTangent.w < 0.0 ? -1.0 : 1.0);

    fragNormal  = N;
    vTangent    = T;
    vBitangent  = B;
    vTexCoord   = inTexCoord;
    gl_Position = projection * view * worldPos;
}
