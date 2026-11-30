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

#include "EnvironmentMap.h"

#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHashFunctions>
#include <QImage>
#include <QSaveFile>
#include <QStandardPaths>
#include <QtMath>
#include <cmath>

namespace {

/// @brief sRGB 8bit → 线性浮点
float srgbToLinear(uchar value) {
  const float c = float(value) / 255.0f;
  return (c <= 0.04045f) ? (c / 12.92f)
                         : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

/// @brief RGBE 分量转线性 RGB
void rgbeToLinear(uchar r, uchar g, uchar b, uchar e, float* out) {
  if (e == 0) {
    out[0] = out[1] = out[2] = 0.0f;
    return;
  }
  const float scale = std::ldexp(1.0f, int(e) - (128 + 8));
  out[0] = float(r) * scale;
  out[1] = float(g) * scale;
  out[2] = float(b) * scale;
}

/// @brief 读取一行（以 \n 结尾），返回去掉行尾符的内容
bool readHeaderLine(const QByteArray& data, int* pos, QByteArray* line) {
  if (*pos >= data.size()) {
    return false;
  }
  const int start = *pos;
  int end = data.indexOf('\n', start);
  if (end < 0) {
    end = data.size();
  }
  int lineEnd = end;
  if (lineEnd > start && data[lineEnd - 1] == '\r') {
    --lineEnd;
  }
  *line = data.mid(start, lineEnd - start);
  *pos = (end < data.size()) ? end + 1 : data.size();
  return true;
}

/// @brief 解码 Radiance HDR (.hdr)
bool decodeRadianceHdr(const QByteArray& data, EnvironmentMap* map,
                       QString* error) {
  int pos = 0;
  QByteArray line;
  bool isRadiance = false;
  bool formatOk = false;

  // 头部：直到空行为止
  while (readHeaderLine(data, &pos, &line)) {
    if (line.isEmpty()) {
      break;
    }
    if (line.startsWith("#?")) {
      isRadiance = line.contains("RADIANCE") || line.contains("RGBE");
    } else if (line.startsWith("FORMAT=")) {
      formatOk = line.contains("32-bit_rle_rgbe") ||
                 line.contains("32-bit_rle_xyze");
    }
  }
  if (!isRadiance) {
    if (error) *error = "不是 Radiance HDR 文件";
    return false;
  }
  if (!formatOk) {
    if (error) *error = "HDR 像素格式不受支持（需要 32-bit_rle_rgbe）";
    return false;
  }

  // 分辨率行，例如 "-Y 1024 +X 2048"
  QByteArray resolution;
  if (!readHeaderLine(data, &pos, &resolution)) {
    if (error) *error = "HDR 缺少分辨率信息";
    return false;
  }
  const QList<QByteArray> tokens =
      resolution.simplified().split(' ');
  if (tokens.size() != 4) {
    if (error) *error = "无法解析 HDR 分辨率行";
    return false;
  }
  int width = 0;
  int height = 0;
  bool topDown = true;
  for (int i = 0; i + 1 < tokens.size(); i += 2) {
    const QByteArray& axis = tokens[i];
    const int value = tokens[i + 1].toInt();
    if (axis.size() != 2) {
      continue;
    }
    const char sign = axis[0];
    const char name = axis[1];
    if (name == 'Y' || name == 'y') {
      height = value;
      topDown = (sign == '-');
    } else if (name == 'X' || name == 'x') {
      width = value;
    }
  }
  if (width <= 0 || height <= 0) {
    if (error) *error = "HDR 分辨率无效";
    return false;
  }

  map->width = width;
  map->height = height;
  map->rgba.resize(qsizetype(width) * height * 4);
  map->rgba.fill(0.0f);

  const int size = data.size();

  bool rle = (width >= 8 && width < 32768);
  QVector<uchar> channels[4];
  for (int c = 0; c < 4; ++c) {
    channels[c].resize(width);
  }

  for (int y = 0; y < height; ++y) {
    const int row = topDown ? y : (height - 1 - y);

    bool decoded = false;
    if (rle && pos + 4 <= size) {
      const uchar a = uchar(data[pos]);
      const uchar b = uchar(data[pos + 1]);
      const uchar c = uchar(data[pos + 2]);
      const uchar d = uchar(data[pos + 3]);
      if (a == 2 && b == 2 && (((int(c) << 8) | int(d)) == width)) {
        pos += 4;
        for (int ch = 0; ch < 4; ++ch) {
          int x = 0;
          while (x < width && pos < size) {
            int count = int(uchar(data[pos++]));
            if (count > 128) {
              count -= 128;
              if (pos >= size) {
                break;
              }
              const uchar value = uchar(data[pos++]);
              for (int i = 0; i < count && x < width; ++i) {
                channels[ch][x++] = value;
              }
            } else {
              for (int i = 0; i < count && x < width && pos < size; ++i) {
                channels[ch][x++] = uchar(data[pos++]);
              }
            }
          }
        }
        decoded = true;
      } else {
        rle = false;   // 老式未压缩数据
      }
    }

    if (!decoded) {
      for (int x = 0; x < width; ++x) {
        if (pos + 4 > size) {
          break;
        }
        channels[0][x] = uchar(data[pos]);
        channels[1][x] = uchar(data[pos + 1]);
        channels[2][x] = uchar(data[pos + 2]);
        channels[3][x] = uchar(data[pos + 3]);
        pos += 4;
      }
    }

    float* dst = map->rgba.data() + (qint64(row) * width) * 4;
    for (int x = 0; x < width; ++x) {
      rgbeToLinear(channels[0][x], channels[1][x], channels[2][x],
                   channels[3][x], dst + x * 4);
      dst[x * 4 + 3] = 1.0f;
    }
  }

  return true;
}

/// @brief 盒式滤波缩小到目标宽度
EnvironmentMap downsampleTo(const EnvironmentMap& source, int maxWidth) {
  if (source.width <= maxWidth || source.width <= 0) {
    return source;
  }
  EnvironmentMap result;
  result.width = maxWidth;
  result.height = qMax(1, int(qRound(double(source.height) * maxWidth /
                                     double(source.width))));
  result.rgba.resize(qsizetype(result.width) * result.height * 4);
  result.rgba.fill(0.0f);

  for (int y = 0; y < result.height; ++y) {
    const int y0 = int(qint64(y) * source.height / result.height);
    int y1 = int(qint64(y + 1) * source.height / result.height);
    y1 = qBound(y0 + 1, y1, source.height);
    for (int x = 0; x < result.width; ++x) {
      const int x0 = int(qint64(x) * source.width / result.width);
      int x1 = int(qint64(x + 1) * source.width / result.width);
      x1 = qBound(x0 + 1, x1, source.width);
      float sum[4] = {0.0f, 0.0f, 0.0f, 0.0f};
      int count = 0;
      for (int sy = y0; sy < y1; ++sy) {
        const float* row = source.rgba.constData() +
                           (qint64(sy) * source.width) * 4;
        for (int sx = x0; sx < x1; ++sx) {
          const float* texel = row + sx * 4;
          sum[0] += texel[0];
          sum[1] += texel[1];
          sum[2] += texel[2];
          sum[3] += texel[3];
          ++count;
        }
      }
      if (count > 0) {
        float* dst = result.rgba.data() +
                     (qint64(y) * result.width + x) * 4;
        dst[0] = sum[0] / count;
        dst[1] = sum[1] / count;
        dst[2] = sum[2] / count;
        dst[3] = sum[3] / count;
      }
    }
  }
  return result;
}

/// @brief 可分离盒式模糊（u 方向环绕，v 方向夹取），用于球面粗糙度卷积
QVector<float> boxBlurRgba(const QVector<float>& src, int width, int height,
                           int radius) {
  if (radius < 1 || width <= 0 || height <= 0) {
    return src;
  }
  QVector<float> tmp(src.size(), 0.0f);
  QVector<float> dst(src.size(), 0.0f);
  const int span = radius * 2 + 1;

  // 水平：环绕
  for (int y = 0; y < height; ++y) {
    const float* row = src.constData() + (qint64(y) * width) * 4;
    float* out = tmp.data() + (qint64(y) * width) * 4;
    for (int x = 0; x < width; ++x) {
      float sum[4] = {0.0f, 0.0f, 0.0f, 0.0f};
      for (int k = -radius; k <= radius; ++k) {
        int sx = (x + k) % width;
        if (sx < 0) {
          sx += width;
        }
        const float* texel = row + sx * 4;
        sum[0] += texel[0];
        sum[1] += texel[1];
        sum[2] += texel[2];
        sum[3] += texel[3];
      }
      out[x * 4 + 0] = sum[0] / span;
      out[x * 4 + 1] = sum[1] / span;
      out[x * 4 + 2] = sum[2] / span;
      out[x * 4 + 3] = sum[3] / span;
    }
  }

  // 垂直：边缘夹取
  for (int y = 0; y < height; ++y) {
    float* out = dst.data() + (qint64(y) * width) * 4;
    for (int x = 0; x < width; ++x) {
      float sum[4] = {0.0f, 0.0f, 0.0f, 0.0f};
      for (int k = -radius; k <= radius; ++k) {
        const int sy = qBound(0, y + k, height - 1);
        const float* texel =
            tmp.constData() + (qint64(sy) * width + x) * 4;
        sum[0] += texel[0];
        sum[1] += texel[1];
        sum[2] += texel[2];
        sum[3] += texel[3];
      }
      out[x * 4 + 0] = sum[0] / span;
      out[x * 4 + 1] = sum[1] / span;
      out[x * 4 + 2] = sum[2] / span;
      out[x * 4 + 3] = sum[3] / span;
    }
  }
  return dst;
}

/// @brief 2x2 平均降采样一级
QVector<float> halveImage(const QVector<float>& src, int width, int height,
                          int* outWidth, int* outHeight) {
  const int w = qMax(1, width / 2);
  const int h = qMax(1, height / 2);
  *outWidth = w;
  *outHeight = h;
  QVector<float> dst(qsizetype(w) * h * 4, 0.0f);
  for (int y = 0; y < h; ++y) {
    const int y0 = qMin(y * 2, height - 1);
    const int y1 = qMin(y * 2 + 1, height - 1);
    const float* row0 = src.constData() + (qint64(y0) * width) * 4;
    const float* row1 = src.constData() + (qint64(y1) * width) * 4;
    float* out = dst.data() + (qint64(y) * w) * 4;
    for (int x = 0; x < w; ++x) {
      const int x0 = qMin(x * 2, width - 1);
      const int x1 = qMin(x * 2 + 1, width - 1);
      for (int c = 0; c < 4; ++c) {
        out[x * 4 + c] = 0.25f * (row0[x0 * 4 + c] + row0[x1 * 4 + c] +
                                  row1[x0 * 4 + c] + row1[x1 * 4 + c]);
      }
    }
  }
  return dst;
}

}  // namespace

EnvironmentMap EnvironmentMap::load(const QString& path, QString* error) {
  EnvironmentMap map;
  const QString suffix = QFileInfo(path).suffix().toLower();

  if (suffix == QStringLiteral("hdr") || suffix == QStringLiteral("rgbe")) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
      if (error) *error = "无法打开 HDR 文件";
      return map;
    }
    const QByteArray data = file.readAll();
    if (!decodeRadianceHdr(data, &map, error)) {
      return EnvironmentMap();
    }
  } else {
    // EXR 依赖 Qt imageformats 插件；PNG/JPG 等作为 LDR 环境图使用
    QImage image(path);
    if (image.isNull()) {
      if (error) {
        *error = (suffix == QStringLiteral("exr"))
                     ? "无法解码 EXR（当前 Qt 未安装 EXR 插件），请改用 .hdr"
                     : "无法解码环境贴图";
      }
      return map;
    }
    image = image.convertToFormat(QImage::Format_RGBA8888);
    map.width = image.width();
    map.height = image.height();
    map.rgba.assign(map.width * map.height * 4, 0.0f);
    for (int y = 0; y < map.height; ++y) {
      const uchar* row = image.constScanLine(y);
      float* dst = map.rgba.data() + (qint64(y) * map.width) * 4;
      for (int x = 0; x < map.width; ++x) {
        dst[x * 4 + 0] = srgbToLinear(row[x * 4 + 0]);
        dst[x * 4 + 1] = srgbToLinear(row[x * 4 + 1]);
        dst[x * 4 + 2] = srgbToLinear(row[x * 4 + 2]);
        dst[x * 4 + 3] = 1.0f;
      }
    }
  }

  if (!map.isValid()) {
    if (error && error->isEmpty()) *error = "环境贴图为空";
    return EnvironmentMap();
  }
  return downsampleTo(map, EnvironmentMap::kMaxWidth);
}

EnvironmentIbl EnvironmentMap::computeIbl(int baseWidth, int mipLevels) const {
  EnvironmentIbl ibl;
  if (!isValid() || baseWidth <= 0 || mipLevels <= 0) {
    return ibl;
  }

  const EnvironmentMap base =
      (width > baseWidth) ? downsampleTo(*this, baseWidth) : *this;
  ibl.width = base.width;
  ibl.height = base.height;
  ibl.levels.append(base.rgba);

  int w = base.width;
  int h = base.height;
  QVector<float> current = base.rgba;

  // 逐级“球面模糊 + 降采样”：半径相对当前宽度，累积后等效于粗糙度递增
  for (int l = 1; l < mipLevels && (w > 1 || h > 1); ++l) {
    const int radius = qMax(1, w / 64);
    const QVector<float> blurred = boxBlurRgba(current, w, h, radius);
    int nextWidth = w;
    int nextHeight = h;
    QVector<float> next =
        halveImage(blurred, w, h, &nextWidth, &nextHeight);
    ibl.levels.append(next);
    current = next;
    w = nextWidth;
    h = nextHeight;
  }
  return ibl;
}

namespace {

/// @brief IBL 缓存目录（不存在则创建）
QString iblCacheDir() {
  QString base =
      QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
  if (base.isEmpty()) {
    base = QDir::tempPath() + QStringLiteral("/ModelViewer");
  }
  const QString dir = base + QStringLiteral("/ibl");
  QDir().mkpath(dir);
  return dir;
}

/// @brief IBL 缓存键：源像素内容哈希 + 源尺寸 + IBL 参数
/// 用内容而非路径做键，源文件改名不会导致缓存失效，内容变化则必然失效
quint64 iblCacheKey(const EnvironmentMap& map, int baseWidth, int mipLevels) {
  size_t hash = qHashBits(map.rgba.constData(),
                          size_t(map.rgba.size() * sizeof(float)),
                          0x9e3779b1U);
  hash ^= size_t(map.width) * 73856093U;
  hash ^= size_t(map.height) * 19349663U;
  hash ^= size_t(baseWidth) * 83492791U;
  hash ^= size_t(mipLevels) * 2654435761U;
  return quint64(hash) ? quint64(hash) : quint64(1);
}

/// @brief 读取磁盘缓存并校验魔数/版本/尺寸/层级尺寸，任一不符即视为未命中
bool readIblCache(const QString& path, int expectWidth, int expectHeight,
                  EnvironmentIbl* out) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) {
    return false;
  }
  QDataStream stream(&file);
  stream.setVersion(QDataStream::Qt_6_0);
  quint32 magic = 0;
  quint32 version = 0;
  qint32 width = 0;
  qint32 height = 0;
  qint32 levelCount = 0;
  stream >> magic >> version >> width >> height >> levelCount;
  if (stream.status() != QDataStream::Ok || magic != 0x4D564942U ||
      version != 1 || width != expectWidth || height != expectHeight ||
      levelCount <= 0 || levelCount > 16) {
    return false;
  }

  EnvironmentIbl ibl;
  ibl.width = width;
  ibl.height = height;
  int w = width;
  int h = height;
  for (int l = 0; l < levelCount; ++l) {
    qint32 lw = 0;
    qint32 lh = 0;
    stream >> lw >> lh;
    const qsizetype count = qsizetype(lw) * lh * 4;
    if (stream.status() != QDataStream::Ok || lw != w || lh != h ||
        count <= 0) {
      return false;
    }
    QVector<float> level(count, 0.0f);
    const int bytes = int(count * sizeof(float));
    if (stream.readRawData(reinterpret_cast<char*>(level.data()), bytes) !=
        bytes) {
      return false;
    }
    ibl.levels.append(level);
    w = qMax(1, w / 2);
    h = qMax(1, h / 2);
  }

  if (!ibl.isValid()) {
    return false;
  }
  *out = ibl;
  return true;
}

/// @brief 用 QSaveFile 原子写入 IBL 缓存，层级尺寸按递推公式写入供读取端校验
void writeIblCache(const QString& path, const EnvironmentIbl& ibl) {
  QSaveFile file(path);
  if (!file.open(QIODevice::WriteOnly)) {
    return;
  }
  QDataStream stream(&file);
  stream.setVersion(QDataStream::Qt_6_0);
  stream << quint32(0x4D564942U) << quint32(1) << qint32(ibl.width)
         << qint32(ibl.height) << qint32(int(ibl.levels.size()));
  for (int l = 0; l < int(ibl.levels.size()); ++l) {
    const QVector<float>& level = ibl.levels[l];
    // 写入时按级别递推尺寸（读取端据此校验）
    const int lw = qMax(1, ibl.width >> l);
    const int lh = qMax(1, ibl.height >> l);
    stream << qint32(lw) << qint32(lh);
    stream.writeRawData(reinterpret_cast<const char*>(level.constData()),
                        int(level.size() * sizeof(float)));
  }
  file.commit();
}

}  // namespace

/// @brief 先查磁盘缓存，未命中则计算球面卷积 IBL 并写回缓存
/// sourcePath 仅保留给诊断使用：缓存键基于像素内容，因而同名不同内容不会误命中
EnvironmentIbl EnvironmentMap::loadOrComputeIbl(const QString& sourcePath,
                                                const EnvironmentMap& map,
                                                QString* error) {
  (void)sourcePath;   // 缓存键使用像素内容哈希，源路径仅用于诊断
  constexpr int kBaseWidth = 512;
  constexpr int kMipLevels = 6;

  EnvironmentIbl ibl;
  if (!map.isValid()) {
    if (error) *error = "环境贴图为空";
    return ibl;
  }

  const quint64 key = iblCacheKey(map, kBaseWidth, kMipLevels);
  const QString file =
      iblCacheDir() +
      QStringLiteral("/ibl_%1_%2x%3_%4_%5.bin")
          .arg(key, 16, 16, QLatin1Char('0'))
          .arg(map.width)
          .arg(map.height)
          .arg(kBaseWidth)
          .arg(kMipLevels);
  if (readIblCache(file, qMin(map.width, kBaseWidth),
                   qMax(1, int(qRound(double(map.height) *
                                      qMin(map.width, kBaseWidth) /
                                      double(map.width)))),
                   &ibl)) {
    return ibl;
  }

  ibl = map.computeIbl(kBaseWidth, kMipLevels);
  if (!ibl.isValid()) {
    if (error) *error = "IBL 卷积失败";
    return EnvironmentIbl();
  }
  writeIblCache(file, ibl);
  return ibl;
}
