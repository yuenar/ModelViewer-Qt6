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

#ifndef MODELVIEWER_SRC_CORE_LIGHT_H_
#define MODELVIEWER_SRC_CORE_LIGHT_H_

#include <QVector3D>

/// @brief 光源类型
enum class LightType {
  Directional = 0,  ///< 方向光（太阳），无位置衰减
  Point = 1,        ///< 点光源
  Spot = 2          ///< 聚光灯
};

/// @brief 光源数据结构，用于定义场景中的光照参数
///
/// 支持方向光 / 点光源 / 聚光灯三类。渲染器最多接收 8 盏灯，
/// 第一盏（light[0]）作为主光，阴影只由主光产生。
///
/// 使用示例：
/// @code
/// Light light;
/// light.type = LightType::Point;
/// light.position = QVector3D(5, 5, 5);
/// light.color = QVector3D(1.0f, 0.9f, 0.8f);
/// light.intensity = 2.0f;
/// light.range = 20.0f;
/// @endcode
struct Light {
  /// @brief 光源类型
  LightType type = LightType::Point;

  /// @brief 光源在世界坐标系中的位置（点光 / 聚光使用）
  QVector3D position{5.0f, 5.0f, 5.0f};

  /// @brief 光照方向（方向光 / 聚光使用），非零即可，使用时归一化
  QVector3D direction{0.0f, -1.0f, 0.0f};

  /// @brief 光源颜色（RGB）
  QVector3D color{1.0f, 1.0f, 1.0f};

  /// @brief 强度倍率
  float intensity = 1.0f;

  /// @brief 衰减半径（点光 / 聚光）；<= 0 表示不衰减，保持旧版效果
  float range = 0.0f;

  /// @brief 聚光内锥角（度）
  float innerConeDegrees = 25.0f;

  /// @brief 聚光外锥角（度）
  float outerConeDegrees = 35.0f;

  /// @brief 是否启用
  bool enabled = true;

  /// @brief 是否投射阴影（仅第一盏灯生效）
  bool castShadow = true;
};

#endif  // MODELVIEWER_SRC_CORE_LIGHT_H_
