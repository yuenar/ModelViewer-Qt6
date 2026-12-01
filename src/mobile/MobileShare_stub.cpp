// Copyright 2026 ModelViewer Project
// SPDX-License-Identifier: Apache-2.0

#include <QtCore/qglobal.h>

#if !defined(Q_OS_ANDROID)

#include "MobileShare.h"

namespace MobileShare {

bool shareFile(const QString&, const QString&, QString* errorMessage) {
  if (errorMessage) {
    *errorMessage = QStringLiteral("System share is only available on Android");
  }
  return false;
}

}  // namespace MobileShare

#endif
