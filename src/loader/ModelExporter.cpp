// 模型导出实现：OBJ / STL 文本格式与 glTF 2.0 二进制（GLB）。
// GLB 路径由 MainWindow::exportMeshesTo() 传入节点层级、逐网格材质与局部变换，
// 这里负责打包 bufferView/accessor、贴图 PNG 与 GLB 头，不改动场景数据。

#include "ModelExporter.h"

#include <QBuffer>
#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QTextStream>
#include <QVector2D>
#include <QVector3D>
#include <QVector4D>

#include <cstring>

namespace {

/// @brief 把失败原因写回可选的错误字符串，避免调用方收到空提示
void setError(QString* errorMessage, const QString& message) {
    if (errorMessage) {
        *errorMessage = message;
    }
}

}  // namespace

namespace ModelExporter {

/// @brief 导出 Wavefront OBJ：每个网格一个 o 段，写出位置/法线与三角面索引
/// @note OBJ 不携带贴图与材质参数；索引用 vertexOffset 做全局偏移
bool exportOBJ(const QVector<CpuMesh>& meshes, const QString& path,
               QString* errorMessage) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        setError(errorMessage, file.errorString());
        return false;
    }

    QTextStream out(&file);
    out.setRealNumberPrecision(6);
    out.setRealNumberNotation(QTextStream::FixedNotation);

    out << "# ModelViewer Qt6 RHI export\n";

    quint32 vertexOffset = 1;
    int objectIndex = 0;

    for (const CpuMesh& mesh : meshes) {
        const QString name = mesh.name.isEmpty()
            ? QString("Mesh_%1").arg(objectIndex)
            : mesh.name;
        out << "o " << name << "\n";

        for (const auto& vertex : mesh.vertices) {
            out << "v " << vertex.position.x() << ' ' << vertex.position.y()
                << ' ' << vertex.position.z() << "\n";
            out << "vn " << vertex.normal.x() << ' ' << vertex.normal.y()
                << ' ' << vertex.normal.z() << "\n";
        }

        for (int i = 0; i + 2 < mesh.indices.size(); i += 3) {
            const quint32 a = vertexOffset + mesh.indices[i];
            const quint32 b = vertexOffset + mesh.indices[i + 1];
            const quint32 c = vertexOffset + mesh.indices[i + 2];
            out << "f " << a << "//" << a << ' '
                << b << "//" << b << ' '
                << c << "//" << c << "\n";
        }

        vertexOffset += quint32(mesh.vertices.size());
        ++objectIndex;
    }

    out.flush();
    if (file.error() != QFileDevice::NoError) {
        setError(errorMessage, file.errorString());
        return false;
    }
    return file.commit();
}

/// @brief 导出 ASCII STL：逐三角面写出面法线与三个顶点
/// @note 退化三角形回退为 (0,1,0) 法线，避免除零
bool exportSTL(const QVector<CpuMesh>& meshes, const QString& path,
               QString* errorMessage) {
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        setError(errorMessage, file.errorString());
        return false;
    }

    QTextStream out(&file);
    out.setRealNumberPrecision(6);
    out.setRealNumberNotation(QTextStream::FixedNotation);

    out << "solid ModelViewer\n";

    for (const CpuMesh& mesh : meshes) {
        for (int i = 0; i + 2 < mesh.indices.size(); i += 3) {
            const QVector3D& p0 = mesh.vertices[mesh.indices[i]].position;
            const QVector3D& p1 = mesh.vertices[mesh.indices[i + 1]].position;
            const QVector3D& p2 = mesh.vertices[mesh.indices[i + 2]].position;

            QVector3D normal = QVector3D::crossProduct(p1 - p0, p2 - p0);
            if (normal.lengthSquared() > 1e-12f) {
                normal.normalize();
            } else {
                normal = QVector3D(0, 1, 0);
            }

            out << "  facet normal " << normal.x() << ' ' << normal.y()
                << ' ' << normal.z() << "\n";
            out << "    outer loop\n";
            out << "      vertex " << p0.x() << ' ' << p0.y() << ' ' << p0.z() << "\n";
            out << "      vertex " << p1.x() << ' ' << p1.y() << ' ' << p1.z() << "\n";
            out << "      vertex " << p2.x() << ' ' << p2.y() << ' ' << p2.z() << "\n";
            out << "    endloop\n";
            out << "  endfacet\n";
        }
    }

    out << "endsolid ModelViewer\n";
    out.flush();

    if (file.error() != QFileDevice::NoError) {
        setError(errorMessage, file.errorString());
        return false;
    }
    return file.commit();
}

/// @brief 导出 glTF 2.0 二进制（.glb）
///
/// 步骤：① 把顶点属性与索引写入连续 BIN 段并登记 bufferView/accessor；
/// ② 把逐网格材质映射为 pbrMetallicRoughness，贴图编码为 PNG 内嵌；
/// ③ 还原场景节点层级与网格局部变换；④ 按 GLB 规范拼接 JSON/BIN 两个 chunk。
/// @note 不导出骨骼、蒙皮与动画（网格按静止顶点写出）；Phong 的
/// specular/shininess/ambient 不在 glTF PBR 模型内，会被忽略。
bool exportGLB(const GltfScene& scene, const QString& path,
               QString* errorMessage) {
    const int meshCount = scene.meshes.size();
    if (meshCount <= 0) {
        setError(errorMessage, "No mesh to export.");
        return false;
    }

    QByteArray bin;
    QJsonArray bufferViews;
    QJsonArray accessors;
    QJsonArray meshesJson;
    QJsonArray materialsJson;
    QJsonArray imagesJson;
    QJsonArray texturesJson;
    // QImage cacheKey -> image index；同一内容的多张贴图只内嵌一次
    QHash<qint64, int> imageCache;

    // glTF 要求 bufferView 起始偏移按 4 字节对齐
    auto alignBin = [&bin]() {
        while (bin.size() % 4 != 0) {
            bin.append('\0');
        }
    };
    // target：34962 = ARRAY_BUFFER（顶点属性），34963 = ELEMENT_ARRAY_BUFFER（索引）
    auto addView = [&bin, &bufferViews, &alignBin](const QByteArray& data,
                                                   int target) {
        alignBin();
        const int offset = bin.size();
        bin.append(data);
        QJsonObject view;
        view.insert("buffer", 0);
        view.insert("byteOffset", offset);
        view.insert("byteLength", data.size());
        if (target >= 0) {
            view.insert("target", target);
        }
        bufferViews.append(view);
        return bufferViews.size() - 1;
    };
    // componentType：5126 = FLOAT，5125 = UNSIGNED_INT；type 如 VEC3 / SCALAR
    auto addAccessor = [&accessors](int view, int componentType, int count,
                                    const QString& type) {
        QJsonObject accessor;
        accessor.insert("bufferView", view);
        accessor.insert("byteOffset", 0);
        accessor.insert("componentType", componentType);
        accessor.insert("count", count);
        accessor.insert("type", type);
        accessors.append(accessor);
        return accessors.size() - 1;
    };
    // 把 QImage 编码为 PNG 写入 BIN，并建立 image/texture/sampler 三项；返回 -1 表示跳过
    auto addImage = [&](QImage image) -> int {
        if (image.isNull()) {
            return -1;
        }
        const qint64 key = image.cacheKey();
        const auto cached = imageCache.constFind(key);
        if (cached != imageCache.constEnd()) {
            return cached.value();
        }
        QByteArray png;
        QBuffer buffer(&png);
        buffer.open(QIODevice::WriteOnly);
        if (!image.save(&buffer, "PNG")) {
            return -1;
        }
        const int view = addView(png, -1);
        QJsonObject imageJson;
        imageJson.insert("bufferView", view);
        imageJson.insert("mimeType", "image/png");
        imagesJson.append(imageJson);
        const int index = imagesJson.size() - 1;
        QJsonObject textureJson;
        textureJson.insert("sampler", 0);
        textureJson.insert("source", index);
        texturesJson.append(textureJson);
        imageCache.insert(key, index);
        return index;
    };

    for (int meshIndex = 0; meshIndex < meshCount; ++meshIndex) {
        const CpuMesh& mesh = scene.meshes[meshIndex];
        if (mesh.vertices.isEmpty() || mesh.indices.isEmpty()) {
            continue;
        }

        // 顶点属性按 float 小端写入：位置/法线 VEC3、UV VEC2、切线 VEC4
        QByteArray positions;
        QByteArray normals;
        QByteArray uvs;
        QByteArray tangents;
        positions.reserve(mesh.vertices.size() * 12);
        normals.reserve(mesh.vertices.size() * 12);
        uvs.reserve(mesh.vertices.size() * 8);
        tangents.reserve(mesh.vertices.size() * 16);
        QVector3D bmin = mesh.vertices.first().position;
        QVector3D bmax = bmin;
        for (const CpuMesh::Vertex& vertex : mesh.vertices) {
            const float p[3] = {vertex.position.x(), vertex.position.y(),
                                vertex.position.z()};
            positions.append(reinterpret_cast<const char*>(p), sizeof(p));
            const float n[3] = {vertex.normal.x(), vertex.normal.y(),
                                vertex.normal.z()};
            normals.append(reinterpret_cast<const char*>(n), sizeof(n));
            const float uv[2] = {vertex.texCoord.x(), vertex.texCoord.y()};
            uvs.append(reinterpret_cast<const char*>(uv), sizeof(uv));
            const float t[4] = {vertex.tangent.x(), vertex.tangent.y(),
                                vertex.tangent.z(), vertex.tangent.w()};
            tangents.append(reinterpret_cast<const char*>(t), sizeof(t));
            bmin.setX(qMin(bmin.x(), vertex.position.x()));
            bmin.setY(qMin(bmin.y(), vertex.position.y()));
            bmin.setZ(qMin(bmin.z(), vertex.position.z()));
            bmax.setX(qMax(bmax.x(), vertex.position.x()));
            bmax.setY(qMax(bmax.y(), vertex.position.y()));
            bmax.setZ(qMax(bmax.z(), vertex.position.z()));
        }

        QByteArray indices;
        indices.reserve(mesh.indices.size() * 4);
        for (quint32 index : mesh.indices) {
            indices.append(reinterpret_cast<const char*>(&index), 4);
        }

        const int positionView = addView(positions, 34962);
        const int normalView = addView(normals, 34962);
        const int uvView = addView(uvs, 34962);
        const int tangentView = addView(tangents, 34962);
        const int indexView = addView(indices, 34963);

        const int vertexCount = mesh.vertices.size();
        const int positionAccessor =
            addAccessor(positionView, 5126, vertexCount, "VEC3");
        // glTF 规范要求 POSITION accessor 带 min/max，供客户端快速计算包围盒
        QJsonObject positionAccessorJson =
            accessors.at(positionAccessor).toObject();
        QJsonArray minArray{double(bmin.x()), double(bmin.y()),
                            double(bmin.z())};
        QJsonArray maxArray{double(bmax.x()), double(bmax.y()),
                            double(bmax.z())};
        positionAccessorJson.insert("min", minArray);
        positionAccessorJson.insert("max", maxArray);
        accessors.replace(positionAccessor, positionAccessorJson);

        const int normalAccessor =
            addAccessor(normalView, 5126, vertexCount, "VEC3");
        const int uvAccessor = addAccessor(uvView, 5126, vertexCount, "VEC2");
        const int tangentAccessor =
            addAccessor(tangentView, 5126, vertexCount, "VEC4");
        const int indexAccessor =
            addAccessor(indexView, 5125, mesh.indices.size(), "SCALAR");

        // 材质按网格下标一一对应；缺失时使用默认材质
        const Material material =
            meshIndex < scene.materials.size() ? scene.materials[meshIndex]
                                               : Material();

        QJsonObject pbr;
        pbr.insert("baseColorFactor",
                   QJsonArray{double(material.diffuse.x()),
                              double(material.diffuse.y()),
                              double(material.diffuse.z()),
                              double(material.opacity)});
        pbr.insert("metallicFactor", double(material.metallic));
        pbr.insert("roughnessFactor", double(material.roughness));

        const int diffuseTexture = addImage(mesh.diffuseTexture);
        if (diffuseTexture >= 0) {
            pbr.insert("baseColorTexture", QJsonObject{{"index", diffuseTexture}});
        }
        const int mrTexture = addImage(mesh.metallicRoughnessTexture);
        if (mrTexture >= 0) {
            pbr.insert("metallicRoughnessTexture",
                       QJsonObject{{"index", mrTexture}});
        }

        QJsonObject materialJson;
        materialJson.insert("name", mesh.name);
        materialJson.insert("pbrMetallicRoughness", pbr);
        const int alphaMode = qBound(0, material.alphaMode, 2);
        materialJson.insert(
            "alphaMode", alphaMode == 1 ? "MASK"
                                        : (alphaMode == 2 ? "BLEND" : "OPAQUE"));
        if (alphaMode == 1) {
            materialJson.insert("alphaCutoff", double(material.alphaCutoff));
        }
        // DirectX 约定的法线图需要沿 Y 镜像后再导出为 glTF 约定
        QImage normalImage = mesh.normalTexture;
        if (!normalImage.isNull()) {
            if (material.normalFlipY) {
                normalImage = normalImage.mirrored(false, true);
            }
            const int normalTexture = addImage(normalImage);
            if (normalTexture >= 0) {
                materialJson.insert(
                    "normalTexture",
                    QJsonObject{{"index", normalTexture},
                                {"scale", double(material.normalScale)}});
            }
        }
        materialsJson.append(materialJson);

        QJsonObject attributes;
        attributes.insert("POSITION", positionAccessor);
        attributes.insert("NORMAL", normalAccessor);
        attributes.insert("TEXCOORD_0", uvAccessor);
        attributes.insert("TANGENT", tangentAccessor);
        QJsonObject primitive;
        primitive.insert("attributes", attributes);
        primitive.insert("indices", indexAccessor);
        primitive.insert("material", materialsJson.size() - 1);
        QJsonObject meshJson;
        meshJson.insert("name", mesh.name);
        meshJson.insert("primitives", QJsonArray{primitive});
        meshesJson.append(meshJson);
    }

    if (meshesJson.isEmpty()) {
        setError(errorMessage, "All meshes are empty.");
        return false;
    }

    // 节点：先写场景节点，再为每个直接挂载的网格建子节点
    struct NodeBuild {
        QString name;
        int parent = -1;
        QMatrix4x4 local;
        QJsonArray children;
        int mesh = -1;
    };
    QVector<NodeBuild> nodes;
    nodes.reserve(scene.nodes.size() + meshCount);
    for (const GltfNode& node : scene.nodes) {
        NodeBuild build;
        build.name = node.name;
        build.parent = node.parent;
        build.local = node.localTransform;
        nodes.append(build);
    }
    // 先建立场景节点之间的父子引用，否则子节点会成为不可达的孤儿
    for (int i = 0; i < scene.nodes.size(); ++i) {
        const int parent = scene.nodes[i].parent;
        if (parent >= 0 && parent < nodes.size()) {
            nodes[parent].children.append(i);
        }
    }
    if (nodes.isEmpty()) {
        for (int i = 0; i < meshCount; ++i) {
            NodeBuild build;
            build.name = scene.meshes[i].name.isEmpty()
                             ? QString("Mesh %1").arg(i)
                             : scene.meshes[i].name;
            nodes.append(build);
        }
    }

    int exportedMeshes = 0;
    for (int meshIndex = 0; meshIndex < meshCount; ++meshIndex) {
        const CpuMesh& mesh = scene.meshes[meshIndex];
        if (mesh.vertices.isEmpty() || mesh.indices.isEmpty()) {
            continue;
        }
        int parent = -1;
        for (int nodeIndex = 0; nodeIndex < scene.nodes.size(); ++nodeIndex) {
            if (scene.nodes[nodeIndex].meshes.contains(meshIndex)) {
                parent = nodeIndex;
                break;
            }
        }
        if (scene.nodes.isEmpty()) {
            parent = -1;
        }
        NodeBuild build;
        build.name = mesh.name.isEmpty()
                         ? QString("Mesh %1").arg(meshIndex)
                         : mesh.name;
        build.parent = parent;
        build.local = meshIndex < scene.meshTransforms.size()
                          ? scene.meshTransforms[meshIndex]
                          : QMatrix4x4();
        build.mesh = exportedMeshes++;
        const int newNodeIndex = nodes.size();
        nodes.append(build);
        if (parent >= 0 && parent < newNodeIndex) {
            nodes[parent].children.append(newNodeIndex);
        }
    }

    QJsonArray nodesJson;
    QJsonArray rootIndices;
    for (int i = 0; i < nodes.size(); ++i) {
        const NodeBuild& build = nodes[i];
        QJsonObject nodeJson;
        if (!build.name.isEmpty()) {
            nodeJson.insert("name", build.name);
        }
        if (!build.children.isEmpty()) {
            nodeJson.insert("children", build.children);
        }
        if (build.mesh >= 0) {
            nodeJson.insert("mesh", build.mesh);
        }
        if (build.local != QMatrix4x4()) {
            QJsonArray matrix;
            const float* data = build.local.data();
            for (int k = 0; k < 16; ++k) {
                matrix.append(double(data[k]));
            }
            nodeJson.insert("matrix", matrix);
        }
        nodesJson.append(nodeJson);
        if (build.parent < 0) {
            rootIndices.append(i);
        }
    }

    QJsonObject root;
    root.insert("asset", QJsonObject{{"version", "2.0"},
                                     {"generator", "ModelViewer Qt6 RHI"}});
    QJsonObject sceneJson;
    sceneJson.insert("nodes", rootIndices);
    root.insert("scene", 0);
    root.insert("scenes", QJsonArray{sceneJson});
    root.insert("nodes", nodesJson);
    root.insert("meshes", meshesJson);
    if (!materialsJson.isEmpty()) {
        root.insert("materials", materialsJson);
    }
    if (!texturesJson.isEmpty()) {
        root.insert("textures", texturesJson);
        root.insert("images", imagesJson);
        root.insert("samplers",
                    QJsonArray{QJsonObject{{"magFilter", 9729},
                                           {"minFilter", 9987},
                                           {"wrapS", 10497},
                                           {"wrapT", 10497}}});
    }
    root.insert("accessors", accessors);
    root.insert("bufferViews", bufferViews);

    alignBin();
    root.insert("buffers", QJsonArray{QJsonObject{{"byteLength", bin.size()}}});

    // JSON chunk 也必须用空格补到 4 字节边界（BIN chunk 紧随其后）
    QByteArray json = QJsonDocument(root).toJson(QJsonDocument::Compact);
    while (json.size() % 4 != 0) {
        json.append(' ');
    }

    // GLB = 12 字节头 + JSON chunk 头/数据 + BIN chunk 头/数据
    QByteArray glb;
    // 以小端序写 32 位长度与 chunk 类型
    auto appendU32 = [](QByteArray& out, quint32 value) {
        out.append(char(value & 0xFF));
        out.append(char((value >> 8) & 0xFF));
        out.append(char((value >> 16) & 0xFF));
        out.append(char((value >> 24) & 0xFF));
    };
    const quint32 totalLength = quint32(12 + 8 + json.size() + 8 + bin.size());
    appendU32(glb, 0x46546C67);  // 魔数 'glTF'
    appendU32(glb, 2);           // glTF 版本 2.0
    appendU32(glb, totalLength); // 文件总长度
    appendU32(glb, quint32(json.size()));
    appendU32(glb, 0x4E4F534A);  // chunk 类型 'JSON'
    glb.append(json);
    appendU32(glb, quint32(bin.size()));
    appendU32(glb, 0x004E4942);  // chunk 类型 'BIN\0'
    glb.append(bin);

    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        setError(errorMessage, file.errorString());
        return false;
    }
    if (file.write(glb) != glb.size()) {
        setError(errorMessage, file.errorString());
        return false;
    }
    if (!file.commit()) {
        setError(errorMessage, file.errorString());
        return false;
    }
    return true;
}

}  // namespace ModelExporter
