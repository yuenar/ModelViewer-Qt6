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

#ifndef MODELVIEWER_SRC_CORE_TRIANGLEBVH_H_
#define MODELVIEWER_SRC_CORE_TRIANGLEBVH_H_

#include <QVector>
#include <QVector3D>

struct CpuMesh;

/// @brief 网格三角形 BVH（射线拾取加速）
///
/// 构建时把三角形按质心中位数递归二分，叶子最多 8 个三角形。
/// 查询时先做射线-AABB 测试，再在叶子内做 Möller–Trumbore 精确求交，
/// 返回最近命中距离。百万面网格的单次点击从全量遍历降到对数级。
class TriangleBvh {
 public:
  struct Node {
    QVector3D bmin;
    QVector3D bmax;
    int left = -1;
    int right = -1;
    int start = 0;
    int count = 0;
  };

  void build(const CpuMesh& mesh);
  bool isEmpty() const { return m_nodes.isEmpty(); }

  /// @brief 返回最近命中距离；未命中返回 maxT
  float intersect(const CpuMesh& mesh, const QVector3D& origin,
                  const QVector3D& direction, float maxT) const;

 private:
  int buildNode(const CpuMesh& mesh, const QVector<QVector3D>& centroids,
                int start, int end);
  static bool rayBox(const QVector3D& origin, const QVector3D& invDir,
                     const QVector3D& bmin, const QVector3D& bmax,
                     float maxT);

  QVector<Node> m_nodes;
  QVector<int> m_triangles;   ///< 三角形索引（按节点区间连续排列）
};

#endif  // MODELVIEWER_SRC_CORE_TRIANGLEBVH_H_
