// Copyright 2026 ModelViewer Project
// SPDX-License-Identifier: Apache-2.0
//
// 移动端系统分享：Android 通过 MediaStore 插入文件后发 ACTION_SEND，
// 避免依赖 FileProvider；非 Android 平台返回不支持。

#ifndef MODELVIEWER_SRC_MOBILE_MOBILESHARE_H_
#define MODELVIEWER_SRC_MOBILE_MOBILESHARE_H_

#include <QString>

namespace MobileShare {

/// @brief 将本地文件分享到系统分享面板
bool shareFile(const QString& localPath, const QString& mimeType,
               QString* errorMessage = nullptr);

}  // namespace MobileShare

#endif  // MODELVIEWER_SRC_MOBILE_MOBILESHARE_H_
