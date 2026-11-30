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

// 核心数学与 I/O 的单元测试：不创建窗口、不依赖 GPU。
// 覆盖包围盒、相机投影/反投影、BVH 与暴力求交一致性、OBJ/STL 导出可解析。

#include <QtTest>

#include <QDataStream>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTranslator>

#include <assimp/Importer.hpp>
#include <assimp/postprocess.h>
#include <assimp/scene.h>

#include <limits>

#include "../src/core/CpuMesh.h"
#include "../src/core/Log.h"
#include "../src/core/Material.h"
#include "../src/core/TriangleBvh.h"
#include "../src/loader/ModelExporter.h"
#include "../src/loader/ModelLoader.h"
#include "../src/math/BoundingBox.h"
#include "../src/math/Camera.h"

namespace {

/// @brief 生成 z=0 平面上的规则网格（每格两个三角形）
CpuMesh makeGrid(int cells) {
  CpuMesh mesh;
  mesh.name = "Grid";
  const int side = cells + 1;
  const float offset = float(cells) * 0.5f;
  for (int y = 0; y < side; ++y) {
    for (int x = 0; x < side; ++x) {
      CpuMesh::Vertex vertex;
      vertex.position = QVector3D(float(x) - offset, float(y) - offset, 0.0f);
      vertex.normal = QVector3D(0, 0, 1);
      mesh.vertices.append(vertex);
      mesh.bbox.expand(vertex.position);
    }
  }
  for (int y = 0; y < cells; ++y) {
    for (int x = 0; x < cells; ++x) {
      const quint32 i0 = quint32(y * side + x);
      const quint32 i1 = i0 + 1;
      const quint32 i2 = i0 + quint32(side);
      const quint32 i3 = i2 + 1;
      mesh.indices << i0 << i1 << i3;
      mesh.indices << i0 << i3 << i2;
    }
  }
  return mesh;
}

/// @brief 单位立方体（8 顶点 / 12 三角形），用于导出测试
CpuMesh makeCube(const QString& name) {
  CpuMesh mesh;
  mesh.name = name;
  const QVector3D corners[8] = {
      {-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1},
      {-1, -1, 1},  {1, -1, 1},  {1, 1, 1},  {-1, 1, 1}};
  for (const QVector3D& corner : corners) {
    CpuMesh::Vertex vertex;
    vertex.position = corner;
    vertex.normal = corner.normalized();
    mesh.vertices.append(vertex);
    mesh.bbox.expand(corner);
  }
  const int faces[12][3] = {
      {0, 2, 1}, {0, 3, 2}, {4, 5, 6}, {4, 6, 7},
      {0, 1, 5}, {0, 5, 4}, {2, 3, 7}, {2, 7, 6},
      {0, 4, 7}, {0, 7, 3}, {1, 2, 6}, {1, 6, 5}};
  for (const auto& face : faces) {
    mesh.indices << quint32(face[0]) << quint32(face[1]) << quint32(face[2]);
  }
  return mesh;
}

/// @brief 与 TriangleBvh 相同的 Möller–Trumbore，用于交叉验证
float bruteForceIntersect(const CpuMesh& mesh, const QVector3D& origin,
                          const QVector3D& direction, float maxT) {
  float bestT = maxT;
  for (int tri = 0; tri * 3 + 2 < mesh.indices.size(); ++tri) {
    const int base = tri * 3;
    const QVector3D& v0 = mesh.vertices[int(mesh.indices[base + 0])].position;
    const QVector3D& v1 = mesh.vertices[int(mesh.indices[base + 1])].position;
    const QVector3D& v2 = mesh.vertices[int(mesh.indices[base + 2])].position;

    const QVector3D edge1 = v1 - v0;
    const QVector3D edge2 = v2 - v0;
    const QVector3D h = QVector3D::crossProduct(direction, edge2);
    const float a = QVector3D::dotProduct(edge1, h);
    if (qAbs(a) < 1e-7f) {
      continue;
    }
    const float invA = 1.0f / a;
    const QVector3D s = origin - v0;
    const float u = invA * QVector3D::dotProduct(s, h);
    if (u < 0.0f || u > 1.0f) {
      continue;
    }
    const QVector3D q = QVector3D::crossProduct(s, edge1);
    const float v = invA * QVector3D::dotProduct(direction, q);
    if (v < 0.0f || u + v > 1.0f) {
      continue;
    }
    const float t = invA * QVector3D::dotProduct(edge2, q);
    if (t > 1e-4f && t < bestT) {
      bestT = t;
    }
  }
  return bestT;
}

}  // namespace

class CoreTests : public QObject {
  Q_OBJECT

 private slots:
  void loggingWritesFile();
  void translationProvidesChinese();
  void modelLoaderReportsCorruptFile();
  void boundingBoxBasics();
  void cameraProjectionRoundTrip();
  void cameraFitOrthographicContainsBox();
  void triangleBvhMatchesBruteForce();
  void exportObjAndStlAreParseable();
  void exportGlbIsParseable();
};

void CoreTests::loggingWritesFile() {
  QStandardPaths::setTestModeEnabled(true);
  Log::install();

  qWarning().noquote() << "unit-test-log-marker";

  QVERIFY(!Log::logFilePath().isEmpty());
  QVERIFY(QFileInfo::exists(Log::logFilePath()));
  const QStringList lines = Log::recentLines(50);
  QCOMPARE(lines.filter("unit-test-log-marker").size(), 1);

  Log::shutdown();
}

void CoreTests::translationProvidesChinese() {
  QTranslator translator;
  QVERIFY2(translator.load(QString::fromUtf8(MODELVIEWER_QM_PATH)),
           qPrintable(QString("cannot load %1").arg(MODELVIEWER_QM_PATH)));
  QCOMPARE(translator.translate("MainWindow", "&File"),
           QString::fromUtf8("文件(&F)"));
  QCOMPARE(translator.translate("PreferencesDialog", "Preferences"),
           QString::fromUtf8("偏好设置"));
  QCOMPARE(translator.translate("MainWindow", "&Wireframe"),
           QString::fromUtf8("线框(&W)"));
}

void CoreTests::modelLoaderReportsCorruptFile() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString path = dir.filePath("broken.gltf");
  QFile file(path);
  QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Text));
  QVERIFY(file.write("{ \"asset\": { \"version\": \"2.0\" }, \"buffers\": [") > 0);
  file.close();

  ModelLoader loader;
  const ModelAsset asset = loader.loadCPU(path);
  QVERIFY(asset.meshes.isEmpty());
  QVERIFY2(!asset.errorMessage.isEmpty(), "loader returned no error message");
  QVERIFY(asset.errorMessage.contains("Failed to read model"));
  QVERIFY(asset.errorMessage.contains("Reason:"));
}

void CoreTests::boundingBoxBasics() {
  BoundingBox box;
  QVERIFY(box.isEmpty());
  QCOMPARE(box.center(), QVector3D(0, 0, 0));
  QCOMPARE(box.size(), QVector3D(0, 0, 0));
  QCOMPARE(box.radius(), 0.0f);

  box.expand(QVector3D(1, 2, 3));
  QVERIFY(!box.isEmpty());
  QCOMPARE(box.min(), QVector3D(1, 2, 3));
  QCOMPARE(box.max(), QVector3D(1, 2, 3));

  box.expand(QVector3D(-1, -4, 0));
  QCOMPARE(box.min(), QVector3D(-1, -4, 0));
  QCOMPARE(box.max(), QVector3D(1, 2, 3));
  QCOMPARE(box.center(), QVector3D(0, -1, 1.5f));
  QCOMPARE(box.size(), QVector3D(2, 6, 3));
  QVERIFY(qAbs(box.radius() - QVector3D(2, 6, 3).length() * 0.5f) < 1e-5f);

  BoundingBox other;
  other.expand(QVector3D(8, 8, 8));
  other.expand(QVector3D(10, 10, 10));
  box.expand(other);
  QCOMPARE(box.min(), QVector3D(-1, -4, 0));
  QCOMPARE(box.max(), QVector3D(10, 10, 10));

  box.reset();
  QVERIFY(box.isEmpty());
}

void CoreTests::cameraProjectionRoundTrip() {
  Camera camera;
  camera.setAspectRatio(16.0f / 9.0f);
  camera.setTarget(QVector3D(0, 0, 0));
  camera.setPosition(QVector3D(0, 0, 10));
  camera.setUp(QVector3D(0, 1, 0));

  const QMatrix4x4 view = camera.viewMatrix();
  const QVector3D pivotInView = view.map(QVector3D(0, 0, 0));
  QVERIFY((pivotInView - QVector3D(0, 0, -10)).length() < 1e-4f);

  const QMatrix4x4 projection = camera.projectionMatrix();
  const QVector3D pivotNdc = projection.map(pivotInView);
  QVERIFY(qAbs(pivotNdc.x()) < 1e-5f);
  QVERIFY(qAbs(pivotNdc.y()) < 1e-5f);
  QVERIFY(pivotNdc.z() >= -1.0f && pivotNdc.z() <= 1.0f);

  // 裁剪空间 -> NDC -> 逆变换回世界坐标
  const QVector3D world(1.3f, -0.7f, 2.0f);
  const QVector3D ndc = projection.map(view.map(world));
  QVERIFY(qAbs(ndc.x()) <= 1.0f);
  QVERIFY(qAbs(ndc.y()) <= 1.0f);
  QVERIFY(ndc.z() >= -1.0f && ndc.z() <= 1.0f);

  const QMatrix4x4 inverse = (projection * view).inverted();
  const QVector3D restored = inverse.map(ndc);
  QVERIFY((restored - world).length() < 1e-3f);
}

void CoreTests::cameraFitOrthographicContainsBox() {
  BoundingBox box;
  box.expand(QVector3D(-2, -1, -3));
  box.expand(QVector3D(2, 1, 3));

  Camera camera;
  camera.setAspectRatio(4.0f / 3.0f);
  camera.setProjectionType(ProjectionType::Orthographic);
  camera.fitToView(box);

  const QMatrix4x4 mvp = camera.projectionMatrix() * camera.viewMatrix();
  const QVector3D corners[8] = {
      {box.min().x(), box.min().y(), box.min().z()},
      {box.max().x(), box.min().y(), box.min().z()},
      {box.min().x(), box.max().y(), box.min().z()},
      {box.max().x(), box.max().y(), box.min().z()},
      {box.min().x(), box.min().y(), box.max().z()},
      {box.max().x(), box.min().y(), box.max().z()},
      {box.min().x(), box.max().y(), box.max().z()},
      {box.max().x(), box.max().y(), box.max().z()}};
  for (const QVector3D& corner : corners) {
    const QVector3D ndc = mvp.map(corner);
    QVERIFY2(qAbs(ndc.x()) <= 1.02f, "corner outside NDC x");
    QVERIFY2(qAbs(ndc.y()) <= 1.02f, "corner outside NDC y");
    QVERIFY2(ndc.z() >= -1.02f && ndc.z() <= 1.02f, "corner outside NDC z");
  }
}

void CoreTests::triangleBvhMatchesBruteForce() {
  const CpuMesh mesh = makeGrid(20);
  QCOMPARE(mesh.indices.size(), quint32(20 * 20 * 2 * 3));

  TriangleBvh bvh;
  bvh.build(mesh);
  QVERIFY(!bvh.isEmpty());

  // 垂直射线应命中 z=0 平面，距离为 5
  const float centerHit =
      bvh.intersect(mesh, QVector3D(0, 0, 5), QVector3D(0, 0, -1), 100.0f);
  QVERIFY(qAbs(centerHit - 5.0f) < 1e-3f);

  // 未命中任何三角形的射线返回 maxT
  const float miss = bvh.intersect(mesh, QVector3D(100, 100, 100),
                                   QVector3D(0, 0, -1), 50.0f);
  QCOMPARE(miss, 50.0f);

  QRandomGenerator random(0xC0FFEEu);
  for (int i = 0; i < 200; ++i) {
    const QVector3D origin(
        float(random.generateDouble() * 60.0 - 30.0),
        float(random.generateDouble() * 60.0 - 30.0),
        float(random.generateDouble() * 60.0 - 30.0));
    QVector3D direction(
        float(random.generateDouble() * 2.0 - 1.0),
        float(random.generateDouble() * 2.0 - 1.0),
        float(random.generateDouble() * 2.0 - 1.0));
    if (direction.lengthSquared() < 1e-4f) {
      direction = QVector3D(0, 0, -1);
    }
    direction.normalize();

    const float bvhT = bvh.intersect(mesh, origin, direction, 500.0f);
    const float bruteT = bruteForceIntersect(mesh, origin, direction, 500.0f);
    if (qAbs(bvhT - bruteT) > 1e-2f) {
      QFAIL(qPrintable(QString("ray %1 mismatch: bvh=%2 brute=%3")
                           .arg(i)
                           .arg(double(bvhT))
                           .arg(double(bruteT))));
    }
  }
}

void CoreTests::exportObjAndStlAreParseable() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());

  const QVector<CpuMesh> meshes{makeCube("CubeA"), makeCube("CubeB")};

  const QString objPath = dir.filePath("export_test.obj");
  QString error;
  QVERIFY2(ModelExporter::exportOBJ(meshes, objPath, &error),
           qPrintable(error));

  QFile objFile(objPath);
  QVERIFY(objFile.open(QIODevice::ReadOnly | QIODevice::Text));
  const QString objText = QString::fromUtf8(objFile.readAll());
  objFile.close();

  int vertexLines = 0;
  int normalLines = 0;
  int faceLines = 0;
  int objectLines = 0;
  for (const QString& line : objText.split('\n')) {
    if (line.startsWith("v ")) {
      ++vertexLines;
    } else if (line.startsWith("vn ")) {
      ++normalLines;
    } else if (line.startsWith("f ")) {
      ++faceLines;
    } else if (line.startsWith("o ")) {
      ++objectLines;
    }
  }
  QCOMPARE(vertexLines, 16);
  QCOMPARE(normalLines, 16);
  QCOMPARE(faceLines, 24);
  QCOMPARE(objectLines, 2);

  const QString stlPath = dir.filePath("export_test.stl");
  QVERIFY2(ModelExporter::exportSTL(meshes, stlPath, &error), qPrintable(error));

  QFile stlFile(stlPath);
  QVERIFY(stlFile.open(QIODevice::ReadOnly | QIODevice::Text));
  const QString stlText = QString::fromUtf8(stlFile.readAll());
  stlFile.close();
  QCOMPARE(stlText.count("facet normal"), 24);
  QVERIFY(stlText.startsWith("solid "));
  QVERIFY(stlText.contains("endsolid"));

  // 用 assimp 重新读回，确认导出文件在真实导入器中可解析
  auto countImportedFaces = [](const QString& path, QString* reason) -> int {
    Assimp::Importer importer;
    const aiScene* scene =
        importer.ReadFile(path.toStdString(), aiProcess_Triangulate);
    if (!scene) {
      if (reason) {
        *reason = QString::fromUtf8(importer.GetErrorString());
      }
      return -1;
    }
    int faces = 0;
    for (unsigned int i = 0; i < scene->mNumMeshes; ++i) {
      faces += int(scene->mMeshes[i]->mNumFaces);
    }
    return faces;
  };

  const int objFaces = countImportedFaces(objPath, &error);
  QVERIFY2(objFaces >= 0, qPrintable(error));
  QCOMPARE(objFaces, 24);

  const int stlFaces = countImportedFaces(stlPath, &error);
  QVERIFY2(stlFaces >= 0, qPrintable(error));
  QCOMPARE(stlFaces, 24);
}

void CoreTests::exportGlbIsParseable() {
  QTemporaryDir dir;
  QVERIFY(dir.isValid());
  const QString path = dir.filePath("scene.glb");

  ModelExporter::GltfScene scene;
  scene.meshes = {makeCube("CubeA"), makeCube("CubeB")};

  Material materialA;
  materialA.diffuse = QVector3D(0.8f, 0.2f, 0.2f);
  materialA.metallic = 0.3f;
  materialA.roughness = 0.4f;
  materialA.alphaMode = 2;
  materialA.opacity = 0.5f;
  QImage texture(4, 4, QImage::Format_RGB32);
  texture.fill(Qt::red);
  scene.meshes[0].diffuseTexture = texture;
  scene.materials = {materialA, Material()};
  scene.meshTransforms = {QMatrix4x4(), QMatrix4x4()};

  ModelExporter::GltfNode root;
  root.name = "Root";
  root.meshes = {0, 1};
  scene.nodes = {root};

  QString error;
  QVERIFY2(ModelExporter::exportGLB(scene, path, &error), qPrintable(error));

  QFile file(path);
  QVERIFY(file.open(QIODevice::ReadOnly));
  const QByteArray data = file.readAll();
  file.close();
  QVERIFY(data.size() > 20);

  QDataStream stream(data);
  stream.setByteOrder(QDataStream::LittleEndian);
  quint32 magic = 0;
  quint32 version = 0;
  quint32 totalLength = 0;
  stream >> magic >> version >> totalLength;
  QCOMPARE(magic, 0x46546C67u);
  QCOMPARE(version, 2u);
  QCOMPARE(totalLength, quint32(data.size()));

  quint32 jsonLength = 0;
  quint32 jsonType = 0;
  stream >> jsonLength >> jsonType;
  QCOMPARE(jsonType, 0x4E4F534Au);
  const QByteArray json = data.mid(20, int(jsonLength));
  QJsonParseError parseError;
  const QJsonDocument document = QJsonDocument::fromJson(json, &parseError);
  QVERIFY2(parseError.error == QJsonParseError::NoError,
           qPrintable(parseError.errorString()));

  const QJsonObject rootObject = document.object();
  QCOMPARE(rootObject.value("asset").toObject().value("version").toString(),
           QString("2.0"));
  QCOMPARE(rootObject.value("meshes").toArray().size(), 2);
  QCOMPARE(rootObject.value("materials").toArray().size(), 2);
  QVERIFY(rootObject.value("images").toArray().size() >= 1);
  QCOMPARE(rootObject.value("materials")
               .toArray()
               .at(0)
               .toObject()
               .value("alphaMode")
               .toString(),
           QString("BLEND"));
  const QJsonArray nodes = rootObject.value("nodes").toArray();
  QVERIFY(nodes.size() >= 3);
  // 根节点必须通过 children 引用到子节点，否则网格不可达
  QVERIFY(nodes.at(0).toObject().value("children").toArray().contains(1));

  // 用 assimp 的 glTF2 导入器验证 GLB 容器与网格可解析
  Assimp::Importer importer;
  const aiScene* imported =
      importer.ReadFile(path.toStdString(), aiProcess_Triangulate);
  QVERIFY2(imported != nullptr, importer.GetErrorString());
  QCOMPARE(int(imported->mNumMeshes), 2);
  int faces = 0;
  for (unsigned int i = 0; i < imported->mNumMeshes; ++i) {
    faces += int(imported->mMeshes[i]->mNumFaces);
  }
  QCOMPARE(faces, 24);
}

QTEST_GUILESS_MAIN(CoreTests)

#include "test_core.moc"
