// Copyright 2026 ModelViewer Project
// 
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

#include "ModelLoader.h"
#include "../core/CpuMesh.h"

// Assimp 库头文件，用于 3D 模型导入
#include <assimp/Importer.hpp>
#include <assimp/scene.h>
#include <assimp/postprocess.h>
#include <assimp/material.h>
#include <assimp/GltfMaterial.h>

// Qt 头文件
#include <QFileInfo>
#include <QDir>
#include <QDebug>
#include <QHash>
#include <QMatrix4x4>
#include <QSet>
#include <QQuaternion>
#include <functional>

namespace {

/// @brief Assimp 矩阵（行主序）转 Qt 矩阵（构造函数按行主序）
QMatrix4x4 toQtMatrix(const aiMatrix4x4& m) {
  return QMatrix4x4(
      m.a1, m.a2, m.a3, m.a4,
      m.b1, m.b2, m.b3, m.b4,
      m.c1, m.c2, m.c3, m.c4,
      m.d1, m.d2, m.d3, m.d4);
}

/// @brief 读取材质漫反射颜色
QVector3D materialDiffuse(const aiScene* scene, unsigned int materialIndex) {
  if (!scene || materialIndex >= scene->mNumMaterials || !scene->mMaterials) {
    return QVector3D(0.8f, 0.8f, 0.8f);
  }
  aiColor4D color;
  if (aiGetMaterialColor(scene->mMaterials[materialIndex],
                         AI_MATKEY_COLOR_DIFFUSE, &color) == AI_SUCCESS) {
    return QVector3D(color.r, color.g, color.b);
  }
  return QVector3D(0.8f, 0.8f, 0.8f);
}

/// @brief 读取材质的透明度信息（不透明度 / alpha 模式 / 遮罩阈值）
///
/// 优先级：glTF 的 alphaMode 字段 > 常规 opacity / baseColorFactor.a 推断。
/// - glTF "MASK"  → 遮罩（alpha test）
/// - glTF "BLEND" → 混合
/// - 显式声明的 "OPAQUE" 不再按贴图 alpha 推断，避免带 alpha 通道的颜色贴图被误判
/// - 其它格式只要 opacity < 1 就按混合处理
///
/// @param[out] hasExplicitMode 材质是否显式声明了 alphaMode（glTF 专属字段）
void materialAlpha(const aiScene* scene, unsigned int materialIndex,
                   float* opacity, int* alphaMode, float* alphaCutoff,
                   bool* hasExplicitMode) {
  *opacity = 1.0f;
  *alphaMode = 0;
  *alphaCutoff = 0.5f;
  if (hasExplicitMode) {
    *hasExplicitMode = false;
  }
  if (!scene || materialIndex >= scene->mNumMaterials || !scene->mMaterials) {
    return;
  }
  aiMaterial* material = scene->mMaterials[materialIndex];

  bool explicitMode = false;
  aiString gltfAlphaMode;
  if (material->Get(AI_MATKEY_GLTF_ALPHAMODE, gltfAlphaMode) == AI_SUCCESS) {
    explicitMode = true;   // 即使值为 OPAQUE 也算显式声明
    const QString mode = QString::fromUtf8(gltfAlphaMode.C_Str()).toUpper();
    if (mode == QStringLiteral("MASK")) {
      *alphaMode = 1;
    } else if (mode == QStringLiteral("BLEND")) {
      *alphaMode = 2;
    }
  }

  float cutoff = 0.5f;
  if (material->Get(AI_MATKEY_GLTF_ALPHACUTOFF, cutoff) == AI_SUCCESS) {
    *alphaCutoff = qBound(0.0f, cutoff, 1.0f);
  }

  float dissolve = 1.0f;
  if (material->Get(AI_MATKEY_OPACITY, dissolve) == AI_SUCCESS) {
    *opacity = qBound(0.0f, dissolve, 1.0f);
  }

  // glTF 的 baseColorFactor 透明度存放在漫反射颜色的 alpha 分量里；
  // 只在显式声明了 MASK/BLEND 时取用，避免其它格式把未使用的
  // aiColor4D.a（可能为 0）误当成全透明。
  aiColor4D baseColor;
  if (explicitMode && *alphaMode != 0 &&
      material->Get(AI_MATKEY_COLOR_DIFFUSE, baseColor) == AI_SUCCESS &&
      baseColor.a < 0.999f) {
    *opacity = qMin(*opacity, qBound(0.0f, baseColor.a, 1.0f));
  }

  if (!explicitMode && *alphaMode == 0 && *opacity < 0.999f) {
    *alphaMode = 2;
  }
  if (hasExplicitMode) {
    *hasExplicitMode = explicitMode;
  }
}

/// @brief 按漫反射贴图的 alpha 通道推断 alpha 模式
///
/// 很多格式（OBJ/FBX）不携带 alphaMode 语义，但贴图本身带透明信息：
/// - 存在大量 alpha == 0 的像素 → 视为镂空（遮罩模式，alpha test）
/// - alpha 连续变化 → 视为半透明（混合模式）
/// 只有在材质本身没有给出透明度信息时才推断，避免覆盖 glTF 的显式声明。
void inferAlphaModeFromTexture(CpuMesh* mesh, bool hasExplicitMode) {
  if (hasExplicitMode || !mesh || mesh->alphaMode != 0 ||
      mesh->opacity < 0.999f || mesh->diffuseTexture.isNull()) {
    return;
  }
  const QImage image = mesh->diffuseTexture.convertToFormat(QImage::Format_RGBA8888);
  if (!image.hasAlphaChannel()) {
    return;
  }

  qint64 zero = 0;
  qint64 partial = 0;
  qint64 total = 0;
  // 隔行隔列采样，避免大贴图在加载线程上做整幅扫描
  for (int y = 0; y < image.height(); y += 2) {
    const uchar* row = image.constScanLine(y);
    for (int x = 0; x < image.width(); x += 2) {
      const int alpha = row[x * 4 + 3];
      ++total;
      if (alpha == 0) {
        ++zero;
      } else if (alpha < 250) {
        ++partial;
      }
    }
  }
  if (total == 0) {
    return;
  }

  if (zero * 100 > total * 5) {
    mesh->alphaMode = 1;   // 镂空：遮罩剔除
    mesh->alphaCutoff = 0.5f;
  } else if (partial * 100 > total * 5) {
    mesh->alphaMode = 2;   // 半透明：混合
  }
}

/// @brief 读取 PBR 金属度/粗糙度因子（glTF metallicFactor / roughnessFactor）
///
/// 这两个因子是金属粗糙度贴图的乘数。非 PBR 格式通常没有该属性，
/// 此时保留材质默认值（金属 0、粗糙 0.5）。
void materialPbrFactors(const aiScene* scene, unsigned int materialIndex,
                        float* metallic, float* roughness) {
  *metallic = 0.0f;
  *roughness = 0.5f;
  if (!scene || materialIndex >= scene->mNumMaterials || !scene->mMaterials) {
    return;
  }
  aiMaterial* material = scene->mMaterials[materialIndex];
  float value = 0.0f;
  if (material->Get(AI_MATKEY_METALLIC_FACTOR, value) == AI_SUCCESS) {
    *metallic = qBound(0.0f, value, 1.0f);
  }
  if (material->Get(AI_MATKEY_ROUGHNESS_FACTOR, value) == AI_SUCCESS) {
    *roughness = qBound(0.0f, value, 1.0f);
  }
}

/// @brief 读取材质指定类型的贴图（内嵌或外部文件）
QImage loadMaterialTexture(const aiScene* scene, unsigned int materialIndex,
                           aiTextureType type, const QString& modelPath) {
  if (!scene || materialIndex >= scene->mNumMaterials || !scene->mMaterials) {
    return QImage();
  }

  aiString texturePath;
  if (aiGetMaterialTexture(scene->mMaterials[materialIndex], type,
                           0, &texturePath) != AI_SUCCESS) {
    return QImage();
  }

  const aiTexture* texture = scene->GetEmbeddedTexture(texturePath.C_Str());
  if (texture) {
    if (texture->mHeight == 0) {
      return QImage::fromData(reinterpret_cast<const uchar*>(texture->pcData),
                              int(texture->mWidth));
    }
    QImage image(int(texture->mWidth), int(texture->mHeight),
                 QImage::Format_ARGB32);
    for (unsigned int y = 0; y < texture->mHeight; ++y) {
      for (unsigned int x = 0; x < texture->mWidth; ++x) {
        const aiTexel& texel = texture->pcData[y * texture->mWidth + x];
        image.setPixel(int(x), int(y),
                       qRgba(texel.r, texel.g, texel.b, texel.a));
      }
    }
    return image;
  }

  QString path = QString::fromUtf8(texturePath.C_Str());
  path.replace('\\', '/');
  const QString resolved = QFileInfo(modelPath).dir().filePath(path);
  const QImage image(resolved);
  if (image.isNull()) {
    qWarning().noquote()
        << QString("Texture missing or unreadable: %1 (material %2, model %3)")
               .arg(resolved)
               .arg(materialIndex)
               .arg(modelPath);
  }
  return image;
}

/// @brief 读取金属度-粗糙度贴图
///
/// 不同 Assimp 版本/格式把 PBR 的 metallicRoughness 贴图放在不同槽位：
/// glTF 常见于 UNKNOWN（ORM 打包图），部分导入器放进 METALNESS 或
/// DIFFUSE_ROUGHNESS。按顺序尝试，取第一个能读到的。
QImage loadMetallicRoughnessTexture(const aiScene* scene,
                                    unsigned int materialIndex,
                                    const QString& modelPath) {
  const aiTextureType candidates[] = {
      aiTextureType_METALNESS,
      aiTextureType_DIFFUSE_ROUGHNESS,
      aiTextureType_UNKNOWN,
  };
  for (aiTextureType type : candidates) {
    const QImage image = loadMaterialTexture(scene, materialIndex, type,
                                             modelPath);
    if (!image.isNull()) {
      return image;
    }
  }
  return QImage();
}

/// @brief 按 UV 推导顶点切线（Assimp 未提供切线时使用）
///
/// 先按三角形累加切线/副切线，再做 Gram-Schmidt 正交化；无 UV 或
/// 退化三角形保留零切线，由着色器根据法线构造替代基。
void computeTangents(CpuMesh& mesh) {
  const int vertexCount = mesh.vertices.size();
  if (vertexCount == 0) {
    return;
  }

  QVector<QVector3D> tangents(vertexCount, QVector3D());
  QVector<QVector3D> bitangents(vertexCount, QVector3D());

  const int indexCount = int(mesh.indices.size());
  for (int i = 0; i + 2 < indexCount; i += 3) {
    const quint32 i0 = mesh.indices[i];
    const quint32 i1 = mesh.indices[i + 1];
    const quint32 i2 = mesh.indices[i + 2];
    if (i0 >= quint32(vertexCount) || i1 >= quint32(vertexCount) ||
        i2 >= quint32(vertexCount)) {
      continue;
    }
    const CpuMesh::Vertex& v0 = mesh.vertices[int(i0)];
    const CpuMesh::Vertex& v1 = mesh.vertices[int(i1)];
    const CpuMesh::Vertex& v2 = mesh.vertices[int(i2)];

    const QVector3D edge1 = v1.position - v0.position;
    const QVector3D edge2 = v2.position - v0.position;
    const QVector2D duv1 = v1.texCoord - v0.texCoord;
    const QVector2D duv2 = v2.texCoord - v0.texCoord;

    const float det = duv1.x() * duv2.y() - duv2.x() * duv1.y();
    if (qAbs(det) < 1e-8f) {
      continue;
    }
    const float invDet = 1.0f / det;
    const QVector3D tangent =
        (edge1 * duv2.y() - edge2 * duv1.y()) * invDet;
    const QVector3D bitangent =
        (edge2 * duv1.x() - edge1 * duv2.x()) * invDet;

    tangents[int(i0)] += tangent;
    tangents[int(i1)] += tangent;
    tangents[int(i2)] += tangent;
    bitangents[int(i0)] += bitangent;
    bitangents[int(i1)] += bitangent;
    bitangents[int(i2)] += bitangent;
  }

  for (int i = 0; i < vertexCount; ++i) {
    CpuMesh::Vertex& vertex = mesh.vertices[i];
    const QVector3D n = vertex.normal.normalized();
    QVector3D t = tangents[i] - n * QVector3D::dotProduct(n, tangents[i]);
    if (t.lengthSquared() < 1e-10f) {
      // 退化：任取一个与法线正交的方向
      const QVector3D axis =
          qAbs(n.y()) > 0.99f ? QVector3D(1, 0, 0) : QVector3D(0, 1, 0);
      t = QVector3D::crossProduct(axis, n);
    }
    if (t.lengthSquared() < 1e-10f) {
      vertex.tangent = QVector4D(0.0f, 0.0f, 0.0f, 1.0f);
      continue;
    }
    t.normalize();
    const float w = QVector3D::dotProduct(QVector3D::crossProduct(n, t),
                                          bitangents[i]) < 0.0f
                        ? -1.0f
                        : 1.0f;
    vertex.tangent = QVector4D(t, w);
  }
}

/// @brief 将 aiMesh 转成 CpuMesh，并应用节点累积变换
///
/// @param[in] bakeTransform 为 false 时保留网格局部坐标（骨骼蒙皮网格），
///            包围盒仍按世界空间计算，供相机适配使用。
CpuMesh buildMesh(const aiScene* scene, const aiMesh* aiMesh,
                  const QMatrix4x4& transform, const QString& name,
                  const QImage& diffuseTexture,
                  const QImage& normalTexture,
                  const QImage& metallicRoughnessTexture,
                  bool bakeTransform) {
  CpuMesh cpuMesh;
  cpuMesh.name = name;
  cpuMesh.baseColor = materialDiffuse(scene, aiMesh->mMaterialIndex);
  cpuMesh.diffuseTexture = diffuseTexture;
  cpuMesh.normalTexture = normalTexture;
  cpuMesh.metallicRoughnessTexture = metallicRoughnessTexture;
  bool hasExplicitMode = false;
  materialAlpha(scene, aiMesh->mMaterialIndex, &cpuMesh.opacity,
                &cpuMesh.alphaMode, &cpuMesh.alphaCutoff, &hasExplicitMode);
  inferAlphaModeFromTexture(&cpuMesh, hasExplicitMode);
  materialPbrFactors(scene, aiMesh->mMaterialIndex, &cpuMesh.metallic,
                     &cpuMesh.roughness);

  const QMatrix4x4 normalMatrix = transform.inverted().transposed();
  const bool hasTangents =
      aiMesh->HasTangentsAndBitangents() && aiMesh->mTangents;

  cpuMesh.vertices.reserve(aiMesh->mNumVertices);
  for (unsigned int j = 0; j < aiMesh->mNumVertices; ++j) {
    CpuMesh::Vertex vertex;
    const QVector3D raw(aiMesh->mVertices[j].x, aiMesh->mVertices[j].y,
                        aiMesh->mVertices[j].z);
    const QVector3D world = transform.map(raw);

    if (bakeTransform) {
      vertex.position = world;
    } else {
      vertex.position = raw;
    }

    if (aiMesh->HasNormals()) {
      const QVector3D normal(aiMesh->mNormals[j].x, aiMesh->mNormals[j].y,
                             aiMesh->mNormals[j].z);
      vertex.normal = bakeTransform
                          ? normalMatrix.mapVector(normal).normalized()
                          : normal.normalized();
    } else {
      vertex.normal = QVector3D(0, 0, 1);
    }

    if (aiMesh->HasTextureCoords(0)) {
      vertex.texCoord = QVector2D(aiMesh->mTextureCoords[0][j].x,
                                  aiMesh->mTextureCoords[0][j].y);
    }

    if (hasTangents) {
      QVector3D tangent(aiMesh->mTangents[j].x, aiMesh->mTangents[j].y,
                        aiMesh->mTangents[j].z);
      const QVector3D bitangent(aiMesh->mBitangents[j].x,
                                aiMesh->mBitangents[j].y,
                                aiMesh->mBitangents[j].z);
      if (bakeTransform) {
        tangent = normalMatrix.mapVector(tangent).normalized();
      }
      const float w =
          QVector3D::dotProduct(
              QVector3D::crossProduct(vertex.normal.normalized(), tangent),
              bitangent) < 0.0f
              ? -1.0f
              : 1.0f;
      vertex.tangent = QVector4D(tangent, w);
    }

    cpuMesh.vertices.append(vertex);
    cpuMesh.bbox.expand(world);
  }

  cpuMesh.indices.reserve(aiMesh->mNumFaces * 3);
  for (unsigned int j = 0; j < aiMesh->mNumFaces; ++j) {
    const aiFace& face = aiMesh->mFaces[j];
    if (face.mNumIndices == 3) {
      for (unsigned int k = 0; k < face.mNumIndices; ++k) {
        cpuMesh.indices.append(face.mIndices[k]);
      }
    }
  }

  // Assimp 未提供切线（或未开启 CalcTangentSpace）时按 UV 推导
  if (!hasTangents) {
    computeTangents(cpuMesh);
  }

  return cpuMesh;
}

/// @brief 从 aiBone 提取骨骼蒙皮数据
void fillSkinData(
    CpuMesh& mesh, const aiMesh* aiMesh, const QMatrix4x4& meshWorld,
    const QHash<QString, QPair<QVector<QString>, QVector<QMatrix4x4>>>&
        nodeChains) {
  mesh.skinWeights.clear();
  mesh.skinWeights.resize(mesh.vertices.size());

  for (unsigned int b = 0; b < aiMesh->mNumBones; ++b) {
    const aiBone* bone = aiMesh->mBones[b];
    if (!bone) {
      continue;
    }

    const QString boneName = QString::fromUtf8(bone->mName.C_Str());
    const QMatrix4x4 offset = toQtMatrix(bone->mOffsetMatrix);

    QVector<QString> path;
    QVector<QMatrix4x4> restLocals;
    QMatrix4x4 boneWorld = meshWorld;

    auto chainIt = nodeChains.constFind(boneName);
    if (chainIt != nodeChains.constEnd()) {
      path = chainIt.value().first;
      restLocals = chainIt.value().second;
      boneWorld = QMatrix4x4();
      for (const QMatrix4x4& local : restLocals) {
        boneWorld *= local;
      }
    }

    const int boneIndex = mesh.boneNames.size();
    mesh.boneNames.append(boneName);
    mesh.boneOffsets.append(offset);
    mesh.boneBindMatrices.append(boneWorld * offset);
    mesh.bonePaths.append(path);
    mesh.boneRestLocals.append(restLocals);

    for (unsigned int w = 0; w < bone->mNumWeights; ++w) {
      const aiVertexWeight& weight = bone->mWeights[w];
      if (weight.mVertexId >= mesh.skinWeights.size() ||
          weight.mWeight <= 1e-6f) {
        continue;
      }

      CpuMesh::SkinVertex& skin = mesh.skinWeights[weight.mVertexId];
      int slot = -1;
      for (int k = 0; k < 4; ++k) {
        if (skin.weight[k] <= 1e-6f) {
          slot = k;
          break;
        }
      }
      if (slot < 0) {
        slot = 0;
        for (int k = 1; k < 4; ++k) {
          if (skin.weight[k] < skin.weight[slot]) {
            slot = k;
          }
        }
      }
      skin.boneIndex[slot] = quint32(boneIndex);
      skin.weight[slot] = weight.mWeight;
    }
  }

  // 归一化权重；无权重顶点回退到第一根骨骼
  for (CpuMesh::SkinVertex& skin : mesh.skinWeights) {
    float sum = 0.0f;
    for (int k = 0; k < 4; ++k) {
      sum += skin.weight[k];
    }
    if (sum <= 1e-6f) {
      skin.boneIndex[0] = 0;
      skin.weight[0] = 1.0f;
    } else {
      for (int k = 0; k < 4; ++k) {
        skin.weight[k] /= sum;
      }
    }
  }
}

}  // namespace

ModelAsset ModelLoader::loadCPU(const QString& filePath) {
  // 提取文件扩展名并转换为小写，用于格式检测
  const QFileInfo info(filePath);
  const QString ext = info.suffix().toLower();
  
  // 检查是否为 Assimp 支持的格式
  if (isAssimpFormat(ext)) {
    return loadWithAssimp(filePath);
  }
  
  // 不支持的文件格式，输出明确原因与建议
  ModelAsset asset;
  asset.errorMessage =
      QString("Unsupported file format: .%1\n"
              "Supported formats include OBJ, STL, FBX, glTF/GLB, DAE, PLY, "
              "3DS, OFF and more. Convert the file or open a supported one.")
          .arg(ext);
  qWarning().noquote() << asset.errorMessage;
  return asset;
}

ModelAsset ModelLoader::loadWithAssimp(const QString& path) {
  ModelAsset asset;

  // 创建 Assimp 导入器实例
  Assimp::Importer importer;
  
  // 设置后处理标志，优化导入的模型数据
  const unsigned int flags = aiProcess_Triangulate |           // 将所有图元转换为三角形
                             aiProcess_GenNormals |              // 为缺失法线的网格生成法线
                             aiProcess_CalcTangentSpace |        // 生成切线（法线贴图用）
                             aiProcess_JoinIdenticalVertices |   // 合并重复顶点
                             aiProcess_SortByPType;              // 按图元类型排序
  
  // 读取模型文件，应用指定的后处理
  const aiScene* scene = importer.ReadFile(path.toStdString(), flags);
  
  // 检查导入是否成功
  if (!scene || scene->mFlags & AI_SCENE_FLAGS_INCOMPLETE || !scene->mRootNode) {
    const QString reason = QString::fromUtf8(importer.GetErrorString()).trimmed();
    asset.errorMessage =
        QString("Failed to read model:\n%1\n\nReason: %2\n"
                "Check that the file is not corrupted, that referenced "
                "textures exist next to it, and that the format is supported.")
            .arg(path, reason.isEmpty() ? QStringLiteral("unknown importer error")
                                        : reason);
    qCritical().noquote() << asset.errorMessage;
    return asset;
  }
  
  QVector<CpuMesh>& meshes = asset.meshes;
  // 每个材质的贴图集合：漫反射 / 法线 / 金属度-粗糙度
  struct MaterialTextures {
    QImage diffuse;
    QImage normal;
    QImage metallicRoughness;
  };
  QHash<unsigned int, MaterialTextures> textureCache;
  QHash<QString, aiNode*> nodeMap;
  // 节点名 -> (根到该节点的名称链, 静止局部变换)
  QHash<QString, QPair<QVector<QString>, QVector<QMatrix4x4>>> nodeChains;

  // 蒙皮数据需要等整棵节点树遍历完（骨骼节点可能在网格节点之后）再填充
  struct PendingSkin {
    int meshIndex = 0;
    const aiMesh* mesh = nullptr;
    QMatrix4x4 world;
  };
  QVector<PendingSkin> pendingSkins;

  // 当前遍历路径（根 → 当前节点）及其静止局部变换
  QVector<QString> nodePath;
  QVector<QMatrix4x4> nodeLocals;

  // 递归遍历节点树，累积节点变换（修复多节点模型位置错误）
  std::function<void(aiNode*, const QMatrix4x4&)> processNode =
      [&](aiNode* node, const QMatrix4x4& parent) {
        if (!node) {
          return;
        }

        const QMatrix4x4 local = toQtMatrix(node->mTransformation);
        const QMatrix4x4 global = parent * local;

        QString nodeName = QString::fromUtf8(node->mName.C_Str());
        if (nodeName.isEmpty()) {
          nodeName = QString("Node %1").arg(nodeMap.size());
        }
        nodeMap.insert(nodeName, node);
        nodePath.append(nodeName);
        nodeLocals.append(local);
        nodeChains.insert(nodeName, qMakePair(nodePath, nodeLocals));

        for (unsigned int i = 0; i < node->mNumMeshes; ++i) {
          const unsigned int meshIndex = node->mMeshes[i];
          if (meshIndex >= scene->mNumMeshes) {
            continue;
          }
          const aiMesh* aiMesh = scene->mMeshes[meshIndex];

          QString meshName = aiMesh->mName.length > 0
              ? QString::fromUtf8(aiMesh->mName.C_Str())
              : nodeName;
          if (meshName.isEmpty()) {
            meshName = QString("Mesh %1").arg(meshes.size());
          }

          const unsigned int materialIndex = aiMesh->mMaterialIndex;
          auto it = textureCache.find(materialIndex);
          if (it == textureCache.end()) {
            MaterialTextures set;
            set.diffuse = loadMaterialTexture(
                scene, materialIndex, aiTextureType_DIFFUSE, path);
            if (set.diffuse.isNull()) {
              // 新版 Assimp 的 glTF 导入器使用 BASE_COLOR 槽
              set.diffuse = loadMaterialTexture(
                  scene, materialIndex, aiTextureType_BASE_COLOR, path);
            }
            set.normal = loadMaterialTexture(
                scene, materialIndex, aiTextureType_NORMALS, path);
            if (set.normal.isNull()) {
              // 部分格式把法线图放在 HEIGHT 槽（旧版 OBJ/FBX 常见）
              set.normal = loadMaterialTexture(
                  scene, materialIndex, aiTextureType_HEIGHT, path);
            }
            set.metallicRoughness =
                loadMetallicRoughnessTexture(scene, materialIndex, path);
            it = textureCache.insert(materialIndex, set);
          }

          CpuMesh cpuMesh = buildMesh(scene, aiMesh, global, meshName,
                                      it.value().diffuse, it.value().normal,
                                      it.value().metallicRoughness,
                                      aiMesh->mNumBones == 0);
          if (!cpuMesh.vertices.isEmpty() && !cpuMesh.indices.isEmpty()) {
            cpuMesh.nodeName = nodeName;
            cpuMesh.nodePath = nodePath;
            cpuMesh.nodeRestLocals = nodeLocals;
            cpuMesh.restWorld = global;
            if (aiMesh->mNumBones > 0) {
              pendingSkins.append({int(meshes.size()), aiMesh, global});
            }
            meshes.append(cpuMesh);
          }
        }

        for (unsigned int c = 0; c < node->mNumChildren; ++c) {
          processNode(node->mChildren[c], global);
        }

        nodePath.removeLast();
        nodeLocals.removeLast();
      };

  processNode(scene->mRootNode, QMatrix4x4());

  for (const PendingSkin& pending : pendingSkins) {
    if (pending.meshIndex >= 0 && pending.meshIndex < meshes.size() &&
        pending.mesh) {
      fillSkinData(meshes[pending.meshIndex], pending.mesh, pending.world,
                   nodeChains);
    }
  }

  // ── 提取节点关键帧动画 ───────────────────────────────────
  const double defaultTicksPerSecond = 25.0;
  for (unsigned int ai = 0; ai < scene->mNumAnimations; ++ai) {
    const aiAnimation* anim = scene->mAnimations[ai];
    if (!anim) {
      continue;
    }

    const double ticksPerSecond =
        anim->mTicksPerSecond > 1e-6 ? anim->mTicksPerSecond
                                     : defaultTicksPerSecond;

    AnimationClip clip;
    clip.name = anim->mName.length > 0
                    ? QString::fromUtf8(anim->mName.C_Str())
                    : QString("Animation %1").arg(ai);
    clip.duration = float(anim->mDuration / ticksPerSecond);

    float maxChannelTime = 0.0f;

    for (unsigned int ci = 0; ci < anim->mNumChannels; ++ci) {
      const aiNodeAnim* nodeAnim = anim->mChannels[ci];
      if (!nodeAnim) {
        continue;
      }

      AnimationChannel channel;
      channel.nodeName = QString::fromUtf8(nodeAnim->mNodeName.C_Str());

      // 静止姿态：用于补齐缺失的关键帧分量
      auto nodeIt = nodeMap.find(channel.nodeName);
      if (nodeIt != nodeMap.end() && nodeIt.value()) {
        aiVector3D scale;
        aiQuaternion rotation;
        aiVector3D position;
        nodeIt.value()->mTransformation.Decompose(scale, rotation, position);
        channel.restPosition = QVector3D(position.x, position.y, position.z);
        channel.restRotation =
            QQuaternion(rotation.w, rotation.x, rotation.y, rotation.z);
        channel.restScale = QVector3D(scale.x, scale.y, scale.z);
      }

      channel.positionTimes.reserve(int(nodeAnim->mNumPositionKeys));
      channel.positionValues.reserve(int(nodeAnim->mNumPositionKeys));
      for (unsigned int k = 0; k < nodeAnim->mNumPositionKeys; ++k) {
        const aiVectorKey& key = nodeAnim->mPositionKeys[k];
        const float time = float(key.mTime / ticksPerSecond);
        channel.positionTimes.append(time);
        channel.positionValues.append(
            QVector3D(key.mValue.x, key.mValue.y, key.mValue.z));
        maxChannelTime = qMax(maxChannelTime, time);
      }

      channel.rotationTimes.reserve(int(nodeAnim->mNumRotationKeys));
      channel.rotationValues.reserve(int(nodeAnim->mNumRotationKeys));
      for (unsigned int k = 0; k < nodeAnim->mNumRotationKeys; ++k) {
        const aiQuatKey& key = nodeAnim->mRotationKeys[k];
        const float time = float(key.mTime / ticksPerSecond);
        channel.rotationTimes.append(time);
        channel.rotationValues.append(
            QQuaternion(key.mValue.w, key.mValue.x, key.mValue.y,
                        key.mValue.z));
        maxChannelTime = qMax(maxChannelTime, time);
      }

      channel.scaleTimes.reserve(int(nodeAnim->mNumScalingKeys));
      channel.scaleValues.reserve(int(nodeAnim->mNumScalingKeys));
      for (unsigned int k = 0; k < nodeAnim->mNumScalingKeys; ++k) {
        const aiVectorKey& key = nodeAnim->mScalingKeys[k];
        const float time = float(key.mTime / ticksPerSecond);
        channel.scaleTimes.append(time);
        channel.scaleValues.append(
            QVector3D(key.mValue.x, key.mValue.y, key.mValue.z));
        maxChannelTime = qMax(maxChannelTime, time);
      }

      if (!channel.positionTimes.isEmpty() ||
          !channel.rotationTimes.isEmpty() ||
          !channel.scaleTimes.isEmpty()) {
        clip.channels.append(channel);
      }
    }

    clip.duration = qMax(clip.duration, maxChannelTime);
    if (!clip.channels.isEmpty() && clip.duration > 0.0f) {
      asset.animations.append(clip);
    }
  }

  return asset;
}

bool ModelLoader::isAssimpFormat(const QString& ext) const {
  // 使用静态集合存储支持的文件格式，避免重复创建
  static const QSet<QString> supportedFormats = {
    // 常用 3D 模型格式
    "obj", "stl", "fbx", "dae", "ply", "x", "3ds", "blend", "ase",
    // 现代格式
    "ifc", "gltf", "glb", "bvh", "csm", "md3", "md5mesh", "md5anim",
    "md5camera", "nff", "nff", "off", "raw", "ac", "ac3d", "kmz",
    // 游戏引擎格式
    "cob", "csm", "bvh", "cmo", "xgl", "zgl", "q3o", "q3s", "ndo",
    "smd", "vta", "mdl", "mdl2", "hmp", "mesh.xml", "ogex", "irrmesh",
    "irr", "q3d", "q3s", "off", "ter", "dxf", "lwo", "lws", "lxo",
    // 其他格式
    "sto", "x", "x3d", "3mf", "mmd", "pmd", "pmx", "vmd", "vpd"
  };
  
  // 检查扩展名是否在支持列表中
  return supportedFormats.contains(ext);
}
