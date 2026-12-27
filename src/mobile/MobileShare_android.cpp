// Copyright 2026 ModelViewer Project
// SPDX-License-Identifier: Apache-2.0
//
// Android 系统分享实现：把文件插入 MediaStore，再以 content:// URI 发
// ACTION_SEND。这样不需要 FileProvider，也不触发 FileUriExposedException。

#include <QtCore/qglobal.h>

#if defined(Q_OS_ANDROID)

#include "MobileShare.h"

#include <QFile>
#include <QFileInfo>
#include <QJniEnvironment>
#include <QJniObject>
// QNativeInterface::QAndroidApplication::context()
#include <QtCore/qcoreapplication_platform.h>

namespace {

constexpr jint kFlagGrantRead = 0x00000001;
constexpr jint kFlagNewTask = 0x10000000;

QJniObject stringArg(const QString& text) {
  return QJniObject::fromString(text);
}

}  // namespace

namespace MobileShare {

bool shareFile(const QString& localPath, const QString& mimeType,
               QString* errorMessage) {
  auto fail = [errorMessage](const QString& reason) {
    if (errorMessage) {
      *errorMessage = reason;
    }
    return false;
  };

  QFile file(localPath);
  if (!file.open(QIODevice::ReadOnly)) {
    return fail(QStringLiteral("无法读取文件: %1").arg(localPath));
  }
  const QByteArray bytes = file.readAll();
  file.close();
  if (bytes.isEmpty()) {
    return fail(QStringLiteral("文件为空"));
  }

  const QJniObject context =
      QNativeInterface::QAndroidApplication::context();
  if (!context.isValid()) {
    return fail(QStringLiteral("无法获取 Android 上下文"));
  }
  const QJniObject resolver = context.callObjectMethod(
      "getContentResolver", "()Landroid/content/ContentResolver;");
  if (!resolver.isValid()) {
    return fail(QStringLiteral("无法获取 ContentResolver"));
  }

  const bool isImage = mimeType.startsWith(QStringLiteral("image/"));
  const QString displayName = QFileInfo(localPath).fileName();
  const QString relativePath = isImage
                                   ? QStringLiteral("Pictures/ModelViewer")
                                   : QStringLiteral("Download/ModelViewer");

  const QJniObject values("android/content/ContentValues");
  values.callMethod<void>("put", "(Ljava/lang/String;Ljava/lang/String;)V",
                          stringArg(QStringLiteral("_display_name"))
                              .object<jstring>(),
                          stringArg(displayName).object<jstring>());
  values.callMethod<void>("put", "(Ljava/lang/String;Ljava/lang/String;)V",
                          stringArg(QStringLiteral("mime_type"))
                              .object<jstring>(),
                          stringArg(mimeType).object<jstring>());

  const jint sdkInt = QJniObject::getStaticField<jint>(
      "android/os/Build$VERSION", "SDK_INT");
  if (sdkInt >= 29) {
    values.callMethod<void>("put", "(Ljava/lang/String;Ljava/lang/String;)V",
                            stringArg(QStringLiteral("relative_path"))
                                .object<jstring>(),
                            stringArg(relativePath).object<jstring>());
    const QJniObject pendingOne = QJniObject::callStaticObjectMethod(
        "java/lang/Integer", "valueOf", "(I)Ljava/lang/Integer;", jint(1));
    values.callMethod<void>("put", "(Ljava/lang/String;Ljava/lang/Integer;)V",
                            stringArg(QStringLiteral("is_pending"))
                                .object<jstring>(),
                            pendingOne.object<jobject>());
  }

  const QJniObject collection = QJniObject::getStaticObjectField(
      isImage ? "android/provider/MediaStore$Images$Media"
              : "android/provider/MediaStore$Downloads",
      "EXTERNAL_CONTENT_URI", "Landroid/net/Uri;");
  if (!collection.isValid()) {
    return fail(QStringLiteral("无法访问 MediaStore"));
  }

  QJniEnvironment env;
  const QJniObject uri = resolver.callObjectMethod(
      "insert",
      "(Landroid/net/Uri;Landroid/content/ContentValues;)Landroid/net/Uri;",
      collection.object<jobject>(), values.object<jobject>());
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return fail(QStringLiteral("MediaStore 插入异常"));
  }
  if (!uri.isValid()) {
    return fail(QStringLiteral("MediaStore 插入失败"));
  }

  const QJniObject stream = resolver.callObjectMethod(
      "openOutputStream", "(Landroid/net/Uri;)Ljava/io/OutputStream;",
      uri.object<jobject>());
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return fail(QStringLiteral("打开 MediaStore 输出流异常"));
  }
  if (!stream.isValid()) {
    return fail(QStringLiteral("无法写入 MediaStore"));
  }

  {
    jbyteArray array = env->NewByteArray(jsize(bytes.size()));
    env->SetByteArrayRegion(array, 0, jsize(bytes.size()),
                            reinterpret_cast<const jbyte*>(bytes.constData()));
    stream.callMethod<void>("write", "([B)V", array);
    env->DeleteLocalRef(array);
    stream.callMethod<void>("close");
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      return fail(QStringLiteral("写入 MediaStore 失败"));
    }
  }

  if (sdkInt >= 29) {
    const QJniObject doneValues("android/content/ContentValues");
    const QJniObject pendingZero = QJniObject::callStaticObjectMethod(
        "java/lang/Integer", "valueOf", "(I)Ljava/lang/Integer;", jint(0));
    doneValues.callMethod<void>(
        "put", "(Ljava/lang/String;Ljava/lang/Integer;)V",
        stringArg(QStringLiteral("is_pending")).object<jstring>(),
        pendingZero.object<jobject>());
    resolver.callMethod<jint>(
        "update",
        "(Landroid/net/Uri;Landroid/content/ContentValues;"
        "Ljava/lang/String;[Ljava/lang/String;)I",
        uri.object<jobject>(), doneValues.object<jobject>(), jobject(nullptr),
        jobjectArray(nullptr));
    if (env->ExceptionCheck()) {
      env->ExceptionClear();
      return fail(QStringLiteral("更新 MediaStore 状态失败"));
    }
  }

  const QJniObject intent(
      "android/content/Intent", "(Ljava/lang/String;)V",
      stringArg(QStringLiteral("android.intent.action.SEND"))
          .object<jstring>());
  intent.callObjectMethod("setType",
                          "(Ljava/lang/String;)Landroid/content/Intent;",
                          stringArg(mimeType).object<jstring>());
  intent.callObjectMethod(
      "putExtra",
      "(Ljava/lang/String;Landroid/os/Parcelable;)Landroid/content/Intent;",
      stringArg(QStringLiteral("android.intent.extra.STREAM"))
          .object<jstring>(),
      uri.object<jobject>());
  intent.callObjectMethod("addFlags", "(I)Landroid/content/Intent;",
                          kFlagGrantRead);

  const QJniObject chooser = QJniObject::callStaticObjectMethod(
      "android/content/Intent", "createChooser",
      "(Landroid/content/Intent;Ljava/lang/CharSequence;)"
      "Landroid/content/Intent;",
      intent.object<jobject>(), stringArg(QStringLiteral("分享")).object<jstring>());
  if (!chooser.isValid()) {
    return fail(QStringLiteral("无法创建分享面板"));
  }
  chooser.callObjectMethod("addFlags", "(I)Landroid/content/Intent;",
                           kFlagNewTask | kFlagGrantRead);
  context.callMethod<void>("startActivity", "(Landroid/content/Intent;)V",
                           chooser.object<jobject>());
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    return fail(QStringLiteral("启动分享面板失败"));
  }
  return true;
}

}  // namespace MobileShare

#endif  // Q_OS_ANDROID
