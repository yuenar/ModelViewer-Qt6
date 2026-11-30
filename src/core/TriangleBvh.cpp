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

#include "TriangleBvh.h"

#include "CpuMesh.h"

#include <algorithm>
#include <limits>

namespace {

constexpr int kLeafSize = 8;

/// @brief 单个三角形的轴对齐包围盒
void triangleBounds(const CpuMesh& mesh, int tri, QVector3D* bmin,
                    QVector3D* bmax, QVector3D* centroid) {
  const int base = tri * 3;
  const quint32 i0 = mesh.indices[base + 0];
  const quint32 i1 = mesh.indices[base + 1];
  const quint32 i2 = mesh.indices[base + 2];
  const QVector3D& v0 = mesh.vertices[int(i0)].position;
  const QVector3D& v1 = mesh.vertices[int(i1)].position;
  const QVector3D& v2 = mesh.vertices[int(i2)].position;

  bmin->setX(qMin(v0.x(), qMin(v1.x(), v2.x())));
  bmin->setY(qMin(v0.y(), qMin(v1.y(), v2.y())));
  bmin->setZ(qMin(v0.z(), qMin(v1.z(), v2.z())));
  bmax->setX(qMax(v0.x(), qMax(v1.x(), v2.x())));
  bmax->setY(qMax(v0.y(), qMax(v1.y(), v2.y())));
  bmax->setZ(qMax(v0.z(), qMax(v1.z(), v2.z())));
  *centroid = (v0 + v1 + v2) / 3.0f;
}

}  // namespace

/// @brief 为网格构建 BVH：收集有效三角形及其质心，再递归二分
/// 索引越界的三角形会被跳过；空网格直接返回空树
void TriangleBvh::build(const CpuMesh& mesh) {
  m_nodes.clear();
  m_triangles.clear();

  const int triCount = int(mesh.indices.size() / 3);
  if (triCount <= 0 || mesh.vertices.isEmpty()) {
    return;
  }

  QVector<QVector3D> centroids;
  centroids.resize(triCount);
  m_triangles.reserve(triCount);

  const int vertexCount = mesh.vertices.size();
  for (int tri = 0; tri < triCount; ++tri) {
    const int base = tri * 3;
    const quint32 i0 = mesh.indices[base + 0];
    const quint32 i1 = mesh.indices[base + 1];
    const quint32 i2 = mesh.indices[base + 2];
    if (i0 >= quint32(vertexCount) || i1 >= quint32(vertexCount) ||
        i2 >= quint32(vertexCount)) {
      continue;
    }
    QVector3D bmin;
    QVector3D bmax;
    QVector3D centroid;
    triangleBounds(mesh, tri, &bmin, &bmax, &centroid);
    centroids[tri] = centroid;
    m_triangles.append(tri);
  }

  if (m_triangles.isEmpty()) {
    return;
  }
  m_nodes.reserve(m_triangles.size() * 2);
  buildNode(mesh, centroids, 0, m_triangles.size());
}

/// @brief 递归建树节点：包围盒覆盖所有子三角形，超过叶子上限时按质心最长轴二分
/// 节点先入 m_nodes 再递归（vector 可能扩容），最后回填左右子节点索引
int TriangleBvh::buildNode(const CpuMesh& mesh,
                           const QVector<QVector3D>& centroids, int start,
                           int end) {
  Node node;
  node.start = start;
  node.count = end - start;

  QVector3D bmin(std::numeric_limits<float>::max(),
                 std::numeric_limits<float>::max(),
                 std::numeric_limits<float>::max());
  QVector3D bmax(-std::numeric_limits<float>::max(),
                 -std::numeric_limits<float>::max(),
                 -std::numeric_limits<float>::max());
  QVector3D cmin = bmin;
  QVector3D cmax = bmax;
  for (int i = start; i < end; ++i) {
    const int tri = m_triangles[i];
    QVector3D tmin;
    QVector3D tmax;
    QVector3D centroid;
    triangleBounds(mesh, tri, &tmin, &tmax, &centroid);
    for (int c = 0; c < 3; ++c) {
      bmin[c] = qMin(bmin[c], tmin[c]);
      bmax[c] = qMax(bmax[c], tmax[c]);
      cmin[c] = qMin(cmin[c], centroid[c]);
      cmax[c] = qMax(cmax[c], centroid[c]);
    }
  }
  node.bmin = bmin;
  node.bmax = bmax;

  const int index = m_nodes.size();
  m_nodes.append(node);

  if (end - start <= kLeafSize) {
    return index;
  }

  const QVector3D extent = cmax - cmin;
  int axis = 0;
  if (extent.y() > extent.x()) {
    axis = 1;
  }
  if (extent.z() > extent[axis]) {
    axis = 2;
  }
  const int mid = start + (end - start) / 2;
  std::nth_element(m_triangles.begin() + start, m_triangles.begin() + mid,
                   m_triangles.begin() + end,
                   [&centroids, axis](int a, int b) {
                     return centroids[a][axis] < centroids[b][axis];
                   });

  const int left = buildNode(mesh, centroids, start, mid);
  const int right = buildNode(mesh, centroids, mid, end);
  m_nodes[index].left = left;
  m_nodes[index].right = right;
  return index;
}

/// @brief 射线与 AABB 的 slab 测试；invDir 为预计算的 1/方向（0 分量用大值代替）
bool TriangleBvh::rayBox(const QVector3D& origin, const QVector3D& invDir,
                         const QVector3D& bmin, const QVector3D& bmax,
                         float maxT) {
  float t0 = 0.0f;
  float t1 = maxT;
  for (int c = 0; c < 3; ++c) {
    const float inv = invDir[c];
    if (qAbs(inv) < 1e-12f) {
      if (origin[c] < bmin[c] || origin[c] > bmax[c]) {
        return false;
      }
      continue;
    }
    float nearT = (bmin[c] - origin[c]) * inv;
    float farT = (bmax[c] - origin[c]) * inv;
    if (nearT > farT) {
      std::swap(nearT, farT);
    }
    t0 = qMax(t0, nearT);
    t1 = qMin(t1, farT);
    if (t0 > t1) {
      return false;
    }
  }
  return true;
}

/// @brief 查询最近命中距离：显式栈遍历 BVH，叶子内做 Möller–Trumbore 求交
/// 用 bestT 实时收紧射线-AABB 测试的上界；栈满时丢弃剩余节点（深度有界时不会触发）
float TriangleBvh::intersect(const CpuMesh& mesh, const QVector3D& origin,
                             const QVector3D& direction, float maxT) const {
  if (m_nodes.isEmpty() || m_triangles.isEmpty()) {
    return maxT;
  }

  QVector3D invDir;
  for (int c = 0; c < 3; ++c) {
    invDir[c] = qAbs(direction[c]) > 1e-12f ? 1.0f / direction[c] : 1e12f;
  }

  float bestT = maxT;
  int stack[64];
  int stackSize = 0;
  stack[stackSize++] = 0;

  while (stackSize > 0) {
    const Node& node = m_nodes[stack[--stackSize]];
    if (!rayBox(origin, invDir, node.bmin, node.bmax, bestT)) {
      continue;
    }

    if (node.left < 0) {
      for (int i = node.start; i < node.start + node.count; ++i) {
        const int tri = m_triangles[i];
        const int base = tri * 3;
        const QVector3D& v0 = mesh.vertices[int(mesh.indices[base + 0])].position;
        const QVector3D& v1 = mesh.vertices[int(mesh.indices[base + 1])].position;
        const QVector3D& v2 = mesh.vertices[int(mesh.indices[base + 2])].position;

        const QVector3D edge1 = v1 - v0;
        const QVector3D edge2 = v2 - v0;
        const QVector3D h = QVector3D::crossProduct(direction, edge2);
        const float a = QVector3D::dotProduct(edge1, h);
        if (qAbs(a) < 1e-7f) {
          continue;
        }
        const float invA = 1.0f / a;
        const QVector3D s = origin - v0;
        const float u = invA * QVector3D::dotProduct(s, h);
        if (u < 0.0f || u > 1.0f) {
          continue;
        }
        const QVector3D q = QVector3D::crossProduct(s, edge1);
        const float v = invA * QVector3D::dotProduct(direction, q);
        if (v < 0.0f || u + v > 1.0f) {
          continue;
        }
        const float t = invA * QVector3D::dotProduct(edge2, q);
        if (t > 1e-4f && t < bestT) {
          bestT = t;
        }
      }
      continue;
    }

    if (stackSize + 2 <= int(sizeof(stack) / sizeof(stack[0]))) {
      stack[stackSize++] = node.left;
      stack[stackSize++] = node.right;
    }
  }
  return bestT;
}
