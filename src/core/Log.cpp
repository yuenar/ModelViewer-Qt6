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

#include "Log.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QMutex>
#include <QSettings>
#include <QStandardPaths>
#include <QSysInfo>

#include <cstdio>

namespace {

constexpr qint64 kMaxLogBytes = 2 * 1024 * 1024;
constexpr int kBackupCount = 3;
constexpr int kRecentCapacity = 500;

QMutex g_mutex;
QFile g_file;
QString g_logPath;
QStringList g_recent;
Log::Level g_level = Log::Level::Info;
bool g_installed = false;
QtMessageHandler g_prevHandler = nullptr;

/// @brief 把 Qt 消息类型映射到统一日志级别（Fatal 按 Error 处理）
Log::Level levelFromQt(QtMsgType type) {
  switch (type) {
    case QtDebugMsg:
      return Log::Level::Debug;
    case QtInfoMsg:
      return Log::Level::Info;
    case QtWarningMsg:
      return Log::Level::Warning;
    case QtCriticalMsg:
    case QtFatalMsg:
      return Log::Level::Error;
  }
  return Log::Level::Info;
}

/// @brief 日志行中的单字符级别标记：D/I/W/E
QString levelTag(Log::Level level) {
  switch (level) {
    case Log::Level::Debug:
      return "D";
    case Log::Level::Info:
      return "I";
    case Log::Level::Warning:
      return "W";
    case Log::Level::Error:
      return "E";
  }
  return "I";
}

/// @brief 按大小轮转日志文件（调用方须持有 g_mutex）
/// 保留 modelviewer.log.1 ~ .3，覆盖最旧的 .3 后依次前移
void rotateLocked() {
  if (!g_file.isOpen() || g_file.size() < kMaxLogBytes) {
    return;
  }
  g_file.close();
  QFile::remove(g_logPath + QString(".%1").arg(kBackupCount));
  for (int i = kBackupCount - 1; i >= 1; --i) {
    QFile::rename(g_logPath + QString(".%1").arg(i),
                  g_logPath + QString(".%1").arg(i + 1));
  }
  QFile::rename(g_logPath, g_logPath + ".1");
  g_file.setFileName(g_logPath);
  (void)g_file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text);
}

/// @brief 接管 qDebug/qInfo/qWarning/qCritical 的消息处理器
/// 内存记录最近 500 行供诊断包使用；Warning 及以上同时输出到 stderr
void messageHandler(QtMsgType type, const QMessageLogContext& context,
                    const QString& msg) {
  const Log::Level level = levelFromQt(type);
  // 错误始终记录，其余按当前级别过滤
  if (level < g_level && level != Log::Level::Error) {
    return;
  }

  const QString timestamp =
      QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss.zzz");
  const QString line =
      QString("%1 [%2] %3").arg(timestamp, levelTag(level), msg);

  {
    QMutexLocker locker(&g_mutex);
    g_recent.append(line);
    while (g_recent.size() > kRecentCapacity) {
      g_recent.removeFirst();
    }
    if (g_file.isOpen()) {
      (void)g_file.write(line.toUtf8());
      (void)g_file.write("\n");
      g_file.flush();
      rotateLocked();
    }
  }

#if defined(Q_OS_ANDROID)
  // Android 上 stderr 不会进入 logcat，转发给 Qt 默认处理器输出到 logcat
  if (g_prevHandler) {
    g_prevHandler(type, context, msg);
  }
#else
  if (level >= Log::Level::Warning) {
    std::fprintf(stderr, "%s\n", line.toLocal8Bit().constData());
  }
#endif
}

}  // namespace

namespace Log {

/// @brief 安装日志系统：先定级别，再创建 AppLocalData/logs 并接管 Qt 消息处理器
/// 级别优先级：MODELVIEWER_LOG_LEVEL 环境变量 > 构建类型默认值
void install() {
  if (g_installed) {
    return;
  }
  g_installed = true;

  Level envLevel = Level::Info;
  if (levelFromString(qEnvironmentVariable("MODELVIEWER_LOG_LEVEL"), &envLevel)) {
    g_level = envLevel;
  } else {
#ifdef QT_DEBUG
    g_level = Level::Debug;
#else
    g_level = Level::Info;
#endif
  }

  QString base =
      QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
  if (base.isEmpty()) {
    base = QDir::tempPath() + "/ModelViewer";
  }
  const QString logDir = base + "/logs";
  (void)QDir().mkpath(logDir);
  g_logPath = logDir + "/modelviewer.log";

  g_file.setFileName(g_logPath);
  (void)g_file.open(QIODevice::WriteOnly | QIODevice::Append | QIODevice::Text);

  g_prevHandler = qInstallMessageHandler(messageHandler);
}

void shutdown() {
  QMutexLocker locker(&g_mutex);
  if (g_file.isOpen()) {
    g_file.flush();
    g_file.close();
  }
}

void setLevel(Level level) {
  g_level = level;
}

Level level() {
  return g_level;
}

QString levelName(Level level) {
  switch (level) {
    case Level::Debug:
      return "Debug";
    case Level::Info:
      return "Info";
    case Level::Warning:
      return "Warning";
    case Level::Error:
      return "Error";
  }
  return "Info";
}

/// @brief 解析级别字符串；支持 debug/info/warning(warn)/error，空串视为失败
bool levelFromString(const QString& text, Level* level) {
  const QString normalized = text.trimmed().toLower();
  if (normalized.isEmpty() || !level) {
    return false;
  }
  if (normalized == "debug") {
    *level = Level::Debug;
  } else if (normalized == "info") {
    *level = Level::Info;
  } else if (normalized == "warning" || normalized == "warn") {
    *level = Level::Warning;
  } else if (normalized == "error") {
    *level = Level::Error;
  } else {
    return false;
  }
  return true;
}

QString logFilePath() {
  return g_logPath;
}

/// @brief 生成诊断包用的环境快照：应用、Qt、OS、CPU、可执行文件路径与配置路径
QString environmentSnapshot() {
  QStringList lines;
  lines << "Application: " +
               QCoreApplication::applicationName() + " " +
               QCoreApplication::applicationVersion();
  lines << "Organization: " + QCoreApplication::organizationName();
  lines << QString("Qt runtime: %1 (built with %2)")
               .arg(QString::fromLatin1(qVersion()),
                    QString::fromLatin1(QT_VERSION_STR));
  lines << "OS: " + QSysInfo::prettyProductName() + " / " +
               QSysInfo::kernelType() + " " + QSysInfo::kernelVersion();
  lines << "CPU architecture: " + QSysInfo::currentCpuArchitecture();
  lines << "Executable: " + QCoreApplication::applicationDirPath();
  lines << "Log file: " + g_logPath;
  QSettings settings;
  lines << "Settings: " + settings.fileName();
  return lines.join('\n');
}

/// @brief 返回内存中最新的 maxLines 行（按时间正序），供导出诊断包使用
QStringList recentLines(int maxLines) {
  QMutexLocker locker(&g_mutex);
  if (maxLines <= 0 || maxLines >= g_recent.size()) {
    return g_recent;
  }
  return g_recent.mid(g_recent.size() - maxLines);
}

}  // namespace Log
