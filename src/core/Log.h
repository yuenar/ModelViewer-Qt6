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

#ifndef MODELVIEWER_SRC_CORE_LOG_H_
#define MODELVIEWER_SRC_CORE_LOG_H_

#include <QString>
#include <QStringList>

/// @brief 统一日志入口：分级、落盘轮转、内存最近记录与环境快照
///
/// 安装后接管 qDebug/qInfo/qWarning/qCritical：
/// - 级别：Debug < Info < Warning < Error，默认 Info，可用环境变量
///   MODELVIEWER_LOG_LEVEL 或菜单运行时切换；
/// - 文件：<AppLocalData>/logs/modelviewer.log，超过 2 MB 轮转，保留 3 份历史；
/// - 内存：保留最近 500 行，供“导出诊断包”直接携带。
namespace Log {

enum class Level { Debug = 0, Info = 1, Warning = 2, Error = 3 };

/// @brief 安装消息处理器（应在 QApplication 创建、应用名设置后尽早调用）
void install();

/// @brief 关闭日志文件（进程退出前可选调用）
void shutdown();

void setLevel(Level level);
Level level();
QString levelName(Level level);
bool levelFromString(const QString& text, Level* level);

/// @brief 当前日志文件绝对路径（未安装时为空）
QString logFilePath();

/// @brief 应用 / Qt / 系统 / 路径等环境快照文本
QString environmentSnapshot();

/// @brief 最近的内存日志行（按时间正序）
QStringList recentLines(int maxLines = 500);

}  // namespace Log

#endif  // MODELVIEWER_SRC_CORE_LOG_H_
