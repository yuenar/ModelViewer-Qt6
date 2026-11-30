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

#include <QFile>
#include <QFileInfo>
#include <QImage>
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
