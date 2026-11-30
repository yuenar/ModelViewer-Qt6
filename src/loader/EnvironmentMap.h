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

#ifndef MODELVIEWER_SRC_LOADER_ENVIRONMENTMAP_H_
#define MODELVIEWER_SRC_LOADER_ENVIRONMENTMAP_H_

#include <QString>
#include <QVector>

/// @brief 等距柱状投影（equirectangular）环境贴图
///
/// 像素以线性空间 RGBA 浮点保存（1x1 贴图跨度为 UV 全图）。
/// 支持 Radiance HDR (.hdr) 与 Qt 能解码的 LDR 图片（.png/.jpg 等）；
/// EXR 依赖 Qt 的 imageformats 插件，插件缺失时加载失败并返回原因。
///
/// 用途：作为天空盒背景与 PBR 的简易 IBL 来源。为避免显存与解码耗时
/// 失控，加载时会把宽度限制在 kMaxWidth 以内。
struct EnvironmentMap {
  /// @brief 加载上限宽度（更大尺寸按盒式滤波缩小）
  static constexpr int kMaxWidth = 2048;

  int width = 0;
  int height = 0;

  /// @brief 线性空间 RGBA 浮点像素，长度为 width * height * 4
  QVector<float> rgba;

  bool isValid() const {
    return width > 0 && height > 0 && rgba.size() == width * height * 4;
  }

  /// @brief 从文件加载并按需缩小
  /// @param[in] path 图片路径
  /// @param[out] error 失败原因（可为空）
  static EnvironmentMap load(const QString& path, QString* error = nullptr);
};

#endif  // MODELVIEWER_SRC_LOADER_ENVIRONMENTMAP_H_
