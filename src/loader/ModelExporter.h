#ifndef MODELVIEWER_SRC_LOADER_MODELEXPORTER_H_
#define MODELVIEWER_SRC_LOADER_MODELEXPORTER_H_

#include <QMatrix4x4>
#include <QString>
#include <QVector>
#include "../core/CpuMesh.h"
#include "../core/Material.h"

/// @brief 将 CpuMesh 导出为常见格式
namespace ModelExporter {

bool exportOBJ(const QVector<CpuMesh>& meshes, const QString& path,
               QString* errorMessage = nullptr);
bool exportSTL(const QVector<CpuMesh>& meshes, const QString& path,
               QString* errorMessage = nullptr);

/// @brief glTF 节点（层级 + 直接挂载的网格索引）
struct GltfNode {
  QString name;
  int parent = -1;
  QMatrix4x4 localTransform;
  QVector<int> meshes;
};

/// @brief glTF/GLB 导出场景：网格、逐网格材质与局部变换、节点层级
struct GltfScene {
  QVector<CpuMesh> meshes;
  QVector<Material> materials;
  QVector<QMatrix4x4> meshTransforms;
  QVector<GltfNode> nodes;
};

/// @brief 导出 glTF 2.0 二进制（.glb），贴图内嵌、材质映射为 PBR
///
/// 说明：不导出骨骼动画与蒙皮（网格按静止姿态写出）；Phong 的
/// specular/shininess/ambient 不在 glTF PBR 模型内，会被忽略。
bool exportGLB(const GltfScene& scene, const QString& path,
               QString* errorMessage = nullptr);

}  // namespace ModelExporter

#endif  // MODELVIEWER_SRC_LOADER_MODELEXPORTER_H_
