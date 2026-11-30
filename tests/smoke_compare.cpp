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

// 截图冒烟比对工具：
//   1. 用固定参数启动 ModelViewer，输出 PNG；
//   2. 与 tests/baseline 下的基线图逐像素比较（允许驱动差异容差）；
//   3. 失败时输出差异图，便于人工确认。
//
// 用法：
//   ModelViewerSmoke --app <ModelViewer.exe> --baseline <dir> --work <dir> [--update]
// --update 会用当前渲染结果覆盖基线（仅在确认改动符合预期后使用）。

#include <QCoreApplication>
#include <QCommandLineOption>
#include <QCommandLineParser>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStringList>
#include <QVector>
#include <cstdio>

namespace {

/// @brief 单个冒烟用例：固定曲面、视角、渲染模式，必要时叠加坐标轴/网格
struct SmokeCase {
  const char* name;
  QStringList sceneArgs;
  double meanThreshold = 10.0;     ///< 全图平均绝对差（0-255）
  double diffRatioThreshold = 0.05;  ///< 单像素最大通道差 >24 的占比上限
};

/// @brief 逐像素比较结果
struct CompareResult {
  bool ok = false;
  QString message;
  double meanDiff = 0.0;
  double diffRatio = 0.0;
};

CompareResult compareImages(const QImage& baseline, const QImage& actual,
                            const QString& diffPath, double meanThreshold,
                            double diffRatioThreshold) {
  CompareResult result;
  if (baseline.size() != actual.size()) {
    result.message = QString("size mismatch: baseline %1x%2, actual %3x%4")
                         .arg(baseline.width())
                         .arg(baseline.height())
                         .arg(actual.width())
                         .arg(actual.height());
    return result;
  }

  const QImage expected = baseline.convertToFormat(QImage::Format_RGB32);
  const QImage rendered = actual.convertToFormat(QImage::Format_RGB32);
  QImage diffImage(expected.size(), QImage::Format_RGB32);

  quint64 sum = 0;
  quint64 changedPixels = 0;
  const quint64 totalPixels =
      quint64(expected.width()) * quint64(expected.height());

  for (int y = 0; y < expected.height(); ++y) {
    const QRgb* expectedRow =
        reinterpret_cast<const QRgb*>(expected.constScanLine(y));
    const QRgb* renderedRow =
        reinterpret_cast<const QRgb*>(rendered.constScanLine(y));
    QRgb* diffRow = reinterpret_cast<QRgb*>(diffImage.scanLine(y));
    for (int x = 0; x < expected.width(); ++x) {
      const int dr = qAbs(qRed(expectedRow[x]) - qRed(renderedRow[x]));
      const int dg = qAbs(qGreen(expectedRow[x]) - qGreen(renderedRow[x]));
      const int db = qAbs(qBlue(expectedRow[x]) - qBlue(renderedRow[x]));
      const int maxDiff = qMax(dr, qMax(dg, db));
      sum += quint64(dr + dg + db);
      if (maxDiff > 24) {
        ++changedPixels;
      }
      if (maxDiff > 24) {
        diffRow[x] = qRgb(255, 60, 40);
      } else {
        const int gray = qGray(expectedRow[x]) / 4;
        diffRow[x] = qRgb(gray, gray, gray);
      }
    }
  }

  result.meanDiff = double(sum) / double(totalPixels * 3);
  result.diffRatio = double(changedPixels) / double(totalPixels);
  result.ok = result.meanDiff <= meanThreshold &&
              result.diffRatio <= diffRatioThreshold;
  if (!result.ok) {
    diffImage.save(diffPath);
    result.message =
        QString("mean=%1 (>%2) or diffRatio=%3% (>%4%)")
            .arg(result.meanDiff, 0, 'f', 2)
            .arg(meanThreshold, 0, 'f', 1)
            .arg(result.diffRatio * 100.0, 0, 'f', 2)
            .arg(diffRatioThreshold * 100.0, 0, 'f', 1);
  }
  return result;
}

QString readProcessOutput(QProcess& process) {
  const QString out = QString::fromLocal8Bit(process.readAllStandardOutput());
  const QString err = QString::fromLocal8Bit(process.readAllStandardError());
  return (out + err).trimmed();
}

}  // namespace

int main(int argc, char* argv[]) {
  QCoreApplication app(argc, argv);
  QCoreApplication::setApplicationName("ModelViewerSmoke");

  QCommandLineParser parser;
  parser.setApplicationDescription(
      "Render fixed scenes and compare against baseline screenshots.");
  parser.addHelpOption();

  QCommandLineOption appOption("app", "Path to ModelViewer executable.", "path");
  QCommandLineOption baselineOption("baseline", "Baseline PNG directory.", "dir");
  QCommandLineOption workOption("work", "Working directory for renders.", "dir");
  QCommandLineOption updateOption(
      "update", "Write current renders as new baselines instead of comparing.");
  parser.addOption(appOption);
  parser.addOption(baselineOption);
  parser.addOption(workOption);
  parser.addOption(updateOption);
  parser.process(app);

  if (!parser.isSet(appOption) || !parser.isSet(baselineOption) ||
      !parser.isSet(workOption)) {
    std::fprintf(stderr,
                 "--app, --baseline and --work are required.\n");
    return 2;
  }

  const QString appPath = QFileInfo(parser.value(appOption)).absoluteFilePath();
  const QDir baselineDir(parser.value(baselineOption));
  const QDir workDir(parser.value(workOption));
  const bool update = parser.isSet(updateOption);

  if (!QFileInfo::exists(appPath)) {
    std::fprintf(stderr, "ModelViewer not found: %s\n",
                 qPrintable(appPath));
    return 2;
  }
  QDir().mkpath(workDir.absolutePath());
  QDir().mkpath(baselineDir.absolutePath());

  const QVector<SmokeCase> cases = {
      {"shaded_sphere", {"--surface", "1", "--view", "6", "--mode", "0"}},
      {"wireframe_torus", {"--surface", "2", "--view", "0", "--mode", "1"}},
      {"pbr_cone_axes", {"--surface", "4", "--view", "6", "--mode", "6",
                         "--axis", "--grid"}},
      {"flat_cylinder", {"--surface", "3", "--view", "8", "--mode", "5"}},
  };

  int failures = 0;
  for (const SmokeCase& smokeCase : cases) {
    const QString name = QString::fromLatin1(smokeCase.name);
    const QString renderPath = workDir.filePath(name + ".png");
    const QString diffPath = workDir.filePath(name + "_diff.png");
    QFile::remove(renderPath);
    QFile::remove(diffPath);

    // 每次使用全新配置目录，避免上一次的窗口几何影响截图尺寸
    const QString settingsDir = workDir.filePath("settings_" + name);
    QDir(settingsDir).removeRecursively();

    QStringList args = smokeCase.sceneArgs;
    args << "--screenshot" << renderPath << "--delay" << "1200"
         << "--window-size" << "800x500" << "--hide-panels"
         << "--language" << "en"
         << "--settings-dir" << settingsDir;

    QProcess process;
    QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
    environment.insert("QT_SCALE_FACTOR", "1");
    environment.insert("QT_ENABLE_HIGHDPI_SCALING", "0");
    process.setProcessEnvironment(environment);
    process.setWorkingDirectory(QFileInfo(appPath).absolutePath());
    process.start(appPath, args);
    if (!process.waitForStarted(10000)) {
      std::fprintf(stderr, "[FAIL] %s: cannot start ModelViewer\n",
                   qPrintable(name));
      ++failures;
      continue;
    }
    if (!process.waitForFinished(60000) || process.exitStatus() !=
                                               QProcess::NormalExit ||
        process.exitCode() != 0) {
      std::fprintf(stderr, "[FAIL] %s: renderer exited abnormally: %s\n",
                   qPrintable(name),
                   qPrintable(readProcessOutput(process)));
      ++failures;
      continue;
    }

    QImage rendered(renderPath);
    if (rendered.isNull()) {
      std::fprintf(stderr, "[FAIL] %s: screenshot missing or unreadable: %s\n",
                   qPrintable(name), qPrintable(renderPath));
      ++failures;
      continue;
    }

    if (update) {
      const QString baselinePath = baselineDir.filePath(name + ".png");
      if (!rendered.save(baselinePath, "PNG")) {
        std::fprintf(stderr, "[FAIL] %s: cannot write baseline %s\n",
                     qPrintable(name), qPrintable(baselinePath));
        ++failures;
        continue;
      }
      std::printf("[UPDATED] %s (%dx%d)\n", qPrintable(name), rendered.width(),
                  rendered.height());
      continue;
    }

    const QString baselinePath = baselineDir.filePath(name + ".png");
    QImage baseline(baselinePath);
    if (baseline.isNull()) {
      std::fprintf(stderr,
                   "[FAIL] %s: baseline missing: %s (run with --update)\n",
                   qPrintable(name), qPrintable(baselinePath));
      ++failures;
      continue;
    }

    const CompareResult result =
        compareImages(baseline, rendered, diffPath, smokeCase.meanThreshold,
                      smokeCase.diffRatioThreshold);
    if (result.ok) {
      std::printf("[PASS] %s mean=%.2f diffRatio=%.2f%%\n", qPrintable(name),
                  result.meanDiff, result.diffRatio * 100.0);
    } else {
      std::fprintf(stderr,
                   "[FAIL] %s: %s; diff image: %s\n", qPrintable(name),
                   qPrintable(result.message), qPrintable(diffPath));
      ++failures;
    }
  }

  if (failures > 0) {
    std::fprintf(stderr, "%d screenshot smoke case(s) failed.\n", failures);
    return 1;
  }
  std::printf("All screenshot smoke cases passed.\n");
  return 0;
}
