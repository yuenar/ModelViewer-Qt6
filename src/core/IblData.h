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

#ifndef MODELVIEWER_SRC_CORE_IBLDATA_H_
#define MODELVIEWER_SRC_CORE_IBLDATA_H_

#include <QVector>

/// @brief 预计算的 IBL 环境数据（等距柱状投影，线性 RGBA 浮点）
///
/// levels[0] 为原始环境；后续每一级是上一级经球面模糊后的结果，
/// 对应递增的粗糙度。渲染器按级上传成带 mip 链的纹理：
/// - 漫反射取最粗一级近似辐照度
/// - 镜面反射按 sqrt(roughness) 选级
///
/// 这样无需立方体卷积渲染通道，也能获得真正的球面卷积结果，
/// 并能把结果按“源内容哈希 + 分辨率”缓存到磁盘。
struct EnvironmentIbl {
  int width = 0;
  int height = 0;
  /// @brief 每一级的 RGBA 浮点像素（长度 = width*height*4，逐级减半）
  QVector<QVector<float>> levels;

  bool isValid() const {
    if (width <= 0 || height <= 0 || levels.isEmpty()) {
      return false;
    }
    int w = width;
    int h = height;
    for (const QVector<float>& level : levels) {
      if (level.size() != qsizetype(w) * h * 4) {
        return false;
      }
      w = qMax(1, w / 2);
      h = qMax(1, h / 2);
    }
    return true;
  }

  int mipLevels() const { return levels.size(); }
};

#endif  // MODELVIEWER_SRC_CORE_IBLDATA_H_
