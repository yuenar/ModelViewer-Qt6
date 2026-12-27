#include "RhiRenderer.h"
#include "RhiMesh.h"

#include <QColor>
#include <QDebug>
#include <QElapsedTimer>
#include <QFile>
#include <QFont>
#include <QHash>
#include <QHashFunctions>
#include <QPainter>
#include <QtCore/qfloat16.h>
#include <QtMath>
#include <algorithm>
#include <cstring>

namespace {

/// @brief 线性 RGBA 浮点像素编码为 RGBA16F 字节流
QByteArray encodeRgba16f(const QVector<float>& pixels) {
    QVector<qfloat16> half;
    half.resize(pixels.size());
    for (qsizetype i = 0; i < pixels.size(); ++i) {
        half[i] = qfloat16(pixels[i]);
    }
    return QByteArray(reinterpret_cast<const char*>(half.constData()),
                      int(half.size() * sizeof(qfloat16)));
}

/// @brief 线性 RGBA 浮点像素编码为 RGBA8（HDR 值被截断到 0..1）
QByteArray encodeRgba8(const QVector<float>& pixels) {
    QByteArray bytes(pixels.size(), Qt::Uninitialized);
    uchar* dst = reinterpret_cast<uchar*>(bytes.data());
    for (qsizetype i = 0; i < pixels.size(); ++i) {
        const float value = qBound(0.0f, pixels[i], 1.0f);
        dst[i] = uchar(qRound(value * 255.0f));
    }
    return bytes;
}

/// @brief 盒式滤波生成下一级 mip（尺寸减半）
QVector<float> downsampleLevel(const QVector<float>& src, int width,
                               int height, int* outWidth, int* outHeight) {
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

struct AxisVertex {
    QVector3D position;
    QVector3D color;
};

struct LabelVertex {
    QVector3D center;
    QVector2D corner;
    QVector2D uv;
    QVector3D color;
    float scale;
};

void copyMatrix(float dst[16], const QMatrix4x4& m) {
    std::memcpy(dst, m.constData(), 16 * sizeof(float));
}

}  // namespace

RhiRenderer::RhiRenderer(QRhi* rhi, QRhiRenderTarget* rt)
    : m_rhi(rhi), m_rt(rt) {
}

RhiRenderer::~RhiRenderer() {
    releaseResources();
}

QShader RhiRenderer::loadShader(const QString& qsbPath) {
    QString filePath = qsbPath;
    {
        QMutexLocker locker(&m_shaderMutex);
        auto it = m_shaderOverrides.constFind(qsbPath);
        if (it != m_shaderOverrides.constEnd()) {
            filePath = it.value();
        }
    }

    QFile file(filePath);
    if (!file.open(QIODevice::ReadOnly)) {
        qWarning() << "Cannot open shader:" << filePath;
        return QShader();
    }
    const QShader shader = QShader::fromSerialized(file.readAll());
    if (!shader.isValid()) {
        qWarning() << "Invalid shader:" << filePath;
    }
    return shader;
}

void RhiRenderer::setShaderOverride(const QString& resourcePath,
                                    const QString& filePath) {
    QMutexLocker locker(&m_shaderMutex);
    m_shaderOverrides.insert(resourcePath, filePath);
}

namespace {

/// @brief 创建深度纹理，低配 GLES 不支持 D32F 时依次回退 D24 / D16
QRhiTexture* createDepthTextureWithFallback(QRhi* rhi, const QSize& size) {
    if (!rhi || size.isEmpty()) {
        return nullptr;
    }
    const QRhiTexture::Format candidates[] = {
        QRhiTexture::D32F, QRhiTexture::D24, QRhiTexture::D16};
    for (QRhiTexture::Format fmt : candidates) {
        QRhiTexture* tex =
            rhi->newTexture(fmt, size, 1, QRhiTexture::RenderTarget);
        if (tex->create()) {
            return tex;
        }
        delete tex;
    }
    return nullptr;
}

}  // namespace

void RhiRenderer::clearShaderOverride(const QString& resourcePath) {
    QMutexLocker locker(&m_shaderMutex);
    m_shaderOverrides.remove(resourcePath);
}

void RhiRenderer::clearShaderOverrides() {
    QMutexLocker locker(&m_shaderMutex);
    m_shaderOverrides.clear();
}

void RhiRenderer::initialize(QRhiCommandBuffer* cb) {
    if (m_initialized || !m_rhi || !m_rt) {
        return;
    }

    createBuffers(cb);
    // 阴影贴图按需分配：仅当初始模式就是阴影映射时立即创建，节省启动显存
    if (m_renderMode == RenderMode::ShadowMapping) {
        createShadowResources();
    }
    createSkyboxGeometry(cb);
    createDiffuseTexture();
    createLabelResources(cb);

    if (isPostEnabled()) {
        ensureSceneTarget(m_rt->pixelSize());
        m_pipelineRp = m_sceneRp;
    } else {
        m_pipelineRp = nullptr;
    }
    buildAllPipelines();

    m_diffuseDirty = false;
    m_initialized = true;
}

void RhiRenderer::releaseResources() {
    destroyPipelines();
    destroyBloomResources();
    destroyTextureSlots();
    destroySceneTarget();
    destroySkyboxGeometry();
    destroyShadowResources();
    destroyEnvironmentTexture();
    destroyEnvironmentIblTexture();
    delete m_envFallbackTexture;
    delete m_envSampler;
    m_envFallbackTexture = nullptr;
    m_envSampler = nullptr;
    m_envEnabled = false;
    destroyDiffuseTexture();
    destroyLabelResources();
    destroyBuffers();
    m_bufferPool.clear();
    m_initialized = false;
    m_meshesUploaded = false;
}

void RhiRenderer::setRenderTarget(QRhiRenderTarget* rt) {
    m_rt = rt;
}

void RhiRenderer::rebuildPipelines() {
    if (!m_initialized) {
        return;
    }
    destroyPipelines();
    buildAllPipelines();
}

void RhiRenderer::buildShadowPipelines() {
    destroyShadowPipelines();
    if (!m_rhi || !m_shadowTexture[0] || !m_shadowTexture[1] ||
        !m_shadowRt[0] || !m_shadowRt[1] || !m_shadowRp[0] ||
        !m_shadowSampler || !m_diffuseTexture || !m_diffuseSampler ||
        !m_defaultNormalTexture || !m_defaultMetalRoughTexture ||
        !m_envSampler) {
        return;
    }

    m_shadowSrb = m_rhi->newShaderResourceBindings();
    m_shadowSrb->setBindings({
        QRhiShaderResourceBinding::uniformBuffer(
            0, QRhiShaderResourceBinding::VertexStage, m_shadowUBO),
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
            4, QRhiShaderResourceBinding::VertexStage, m_skinUBO,
            sizeof(SkinUBOData)),
    });
    m_shadowSrb->create();

    PipelineDesc shadowDesc;
    shadowDesc.vertShader = ":/shaders/shadow_depth.vert.qsb";
    shadowDesc.fragShader = ":/shaders/shadow_depth.frag.qsb";
    shadowDesc.layout = meshInputLayout();
    shadowDesc.srb = m_shadowSrb;
    shadowDesc.depthOp = QRhiGraphicsPipeline::LessOrEqual;
    shadowDesc.cull = QRhiGraphicsPipeline::None;
    shadowDesc.renderPass = m_shadowRp[0];
    shadowDesc.sampleCount = 1;
    m_shadowPipeline = createPipeline(shadowDesc);

    m_shadowedPhongSrb = m_rhi->newShaderResourceBindings();
    m_shadowedPhongSrb->setBindings({
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
            0,
            QRhiShaderResourceBinding::VertexStage |
                QRhiShaderResourceBinding::FragmentStage,
            m_frameUBO, sizeof(FrameUBOData)),
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
            1, QRhiShaderResourceBinding::FragmentStage, m_materialUBO,
            sizeof(MaterialUBOData)),
        QRhiShaderResourceBinding::sampledTexture(
            2, QRhiShaderResourceBinding::FragmentStage, m_shadowTexture[0],
            m_shadowSampler),
        QRhiShaderResourceBinding::sampledTexture(
            9, QRhiShaderResourceBinding::FragmentStage, m_shadowTexture[1],
            m_shadowSampler),
        QRhiShaderResourceBinding::sampledTexture(
            3, QRhiShaderResourceBinding::FragmentStage, m_diffuseTexture,
            m_diffuseSampler),
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
            4, QRhiShaderResourceBinding::VertexStage, m_skinUBO,
            sizeof(SkinUBOData)),
        QRhiShaderResourceBinding::sampledTexture(
            5, QRhiShaderResourceBinding::FragmentStage,
            m_defaultNormalTexture, m_diffuseSampler),
        QRhiShaderResourceBinding::sampledTexture(
            6, QRhiShaderResourceBinding::FragmentStage,
            m_defaultMetalRoughTexture, m_diffuseSampler),
        QRhiShaderResourceBinding::sampledTexture(
            7, QRhiShaderResourceBinding::FragmentStage,
            m_iblTexture ? m_iblTexture : m_envFallbackTexture, m_envSampler),
        QRhiShaderResourceBinding::uniformBuffer(
            8, QRhiShaderResourceBinding::FragmentStage, m_envUBO, 0,
            sizeof(EnvironmentUBOData)),
    });
    m_shadowedPhongSrb->create();

    PipelineDesc shadowedDesc;
    shadowedDesc.vertShader = ":/shaders/shadowed_phong.vert.qsb";
    shadowedDesc.fragShader = ":/shaders/shadowed_phong.frag.qsb";
    shadowedDesc.layout = meshInputLayout();
    shadowedDesc.srb = m_shadowedPhongSrb;
    m_shadowedPhongPipeline = createPipeline(shadowedDesc);

    PipelineDesc shadowedBlendDesc = shadowedDesc;
    shadowedBlendDesc.blending = true;
    shadowedBlendDesc.depthWrite = false;
    m_shadowedPhongBlendPipeline = createPipeline(shadowedBlendDesc);
}

void RhiRenderer::destroyShadowPipelines() {
    delete m_shadowedPhongBlendPipeline;
    m_shadowedPhongBlendPipeline = nullptr;
    delete m_shadowedPhongPipeline;
    m_shadowedPhongPipeline = nullptr;
    delete m_shadowedPhongSrb;
    m_shadowedPhongSrb = nullptr;
    delete m_shadowPipeline;
    m_shadowPipeline = nullptr;
    delete m_shadowSrb;
    m_shadowSrb = nullptr;
}

void RhiRenderer::trimMemory(const QVector<RhiMesh*>& meshes) {
    m_bufferPool.clear();

    // 不在阴影模式时释放阴影贴图与阴影管线（Android 默认 1024px = 8MB，桌面 32MB）
    if (m_renderMode != RenderMode::ShadowMapping && m_shadowTexture[0]) {
        destroyShadowPipelines();
        destroyShadowResources();
        if (m_initialized) {
            buildTextureSrbVariants();
        }
    }

    if (!m_bloomEnabled && m_bloomColorA) {
        destroyBloomResources();
    }

    if (!isPostEnabled() && m_sceneRt) {
        destroyPipelines();
        m_pipelineRp = nullptr;
        destroySceneTarget();
        if (m_initialized) {
            buildAllPipelines();
            buildTextureSrbVariants();
        }
    }

    const bool keepOptional =
        m_renderMode == RenderMode::Wireframe ||
        m_renderMode == RenderMode::SplitScreen ||
        m_renderMode == RenderMode::FaceNormals ||
        m_renderMode == RenderMode::VertexNormals ||
        m_displayStyle == DisplayStyle::Wireframe ||
        m_displayStyle == DisplayStyle::WireShaded;
    if (!keepOptional) {
        for (RhiMesh* mesh : meshes) {
            if (mesh) {
                mesh->releaseOptionalBuffers();
            }
        }
    }
}

QRhiVertexInputLayout RhiRenderer::meshInputLayout() {
    QRhiVertexInputLayout layout;
    layout.setBindings({{sizeof(CpuMesh::Vertex)},
                        {sizeof(RhiMesh::SkinGpuVertex)}});
    layout.setAttributes({
        {0, 0, QRhiVertexInputAttribute::Float3, 0},
        {0, 1, QRhiVertexInputAttribute::Float3, 12},
        {0, 2, QRhiVertexInputAttribute::Float2, 24},
        {0, 5, QRhiVertexInputAttribute::Float4, 32},
        {1, 3, QRhiVertexInputAttribute::UInt4, 0},
        {1, 4, QRhiVertexInputAttribute::Float4, 16},
    });
    return layout;
}

QRhiVertexInputLayout RhiRenderer::lineInputLayout() {
    QRhiVertexInputLayout layout;
    layout.setBindings({{sizeof(RhiMesh::LineVertex)}});
    layout.setAttributes({
        {0, 0, QRhiVertexInputAttribute::Float3, 0},
        {0, 1, QRhiVertexInputAttribute::Float3, 12},
    });
    return layout;
}

QRhiVertexInputLayout RhiRenderer::backgroundInputLayout() {
    QRhiVertexInputLayout layout;
    layout.setBindings({{2 * sizeof(float)}});
    layout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float2, 0}});
    return layout;
}

QRhiVertexInputLayout RhiRenderer::skyboxInputLayout() {
    QRhiVertexInputLayout layout;
    layout.setBindings({{3 * sizeof(float)}});
    layout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float3, 0}});
    return layout;
}

QRhiVertexInputLayout RhiRenderer::colorVertexInputLayout() {
    QRhiVertexInputLayout layout;
    layout.setBindings({{sizeof(AxisVertex)}});
    layout.setAttributes({
        {0, 0, QRhiVertexInputAttribute::Float3, 0},
        {0, 1, QRhiVertexInputAttribute::Float3, 12},
    });
    return layout;
}

QRhiGraphicsPipeline* RhiRenderer::createPipeline(const PipelineDesc& desc) {
    if (!m_rhi || !m_rt || !desc.srb) {
        return nullptr;
    }

    QRhiGraphicsPipeline* pipeline = m_rhi->newGraphicsPipeline();
    pipeline->setShaderStages({
        {QRhiShaderStage::Vertex, loadShader(desc.vertShader)},
        {QRhiShaderStage::Fragment, loadShader(desc.fragShader)},
    });
    pipeline->setVertexInputLayout(desc.layout);
    pipeline->setShaderResourceBindings(desc.srb);
    QRhiRenderPassDescriptor* renderPass =
        desc.renderPass ? desc.renderPass
                        : (m_pipelineRp ? m_pipelineRp
                                        : m_rt->renderPassDescriptor());
    pipeline->setRenderPassDescriptor(renderPass);
    // 离屏场景通道固定为单采样；直接渲染时使用交换链的采样数（MSAA）
    const int sampleCount =
        desc.sampleCount >= 0
            ? desc.sampleCount
            : ((m_pipelineRp && m_pipelineRp == m_sceneRp)
                   ? 1
                   : m_rt->sampleCount());
    pipeline->setSampleCount(sampleCount);
    pipeline->setTopology(desc.topology);
    pipeline->setDepthTest(desc.depthTest);
    pipeline->setDepthWrite(desc.depthWrite);
    pipeline->setDepthOp(desc.depthOp);
    pipeline->setCullMode(desc.cull);
    pipeline->setFrontFace(desc.frontFace);

    if (desc.blending) {
        // 标准 alpha 混合：透明对象在不透明对象之后绘制，深度写入由 desc 关闭
        QRhiGraphicsPipeline::TargetBlend blend;
        blend.enable = true;
        blend.srcColor = QRhiGraphicsPipeline::SrcAlpha;
        blend.dstColor = QRhiGraphicsPipeline::OneMinusSrcAlpha;
        blend.opColor = QRhiGraphicsPipeline::Add;
        blend.srcAlpha = QRhiGraphicsPipeline::One;
        blend.dstAlpha = QRhiGraphicsPipeline::OneMinusSrcAlpha;
        blend.opAlpha = QRhiGraphicsPipeline::Add;
        pipeline->setTargetBlends({blend});
    }

    if (!pipeline->create()) {
        qWarning() << "Failed to create pipeline:" << desc.vertShader << desc.fragShader;
        delete pipeline;
        return nullptr;
    }
    return pipeline;
}

void RhiRenderer::createBuffers(QRhiCommandBuffer* cb) {
    m_bufferPool.setRhi(m_rhi);
    m_frameStride = int(m_rhi->ubufAligned(sizeof(FrameUBOData)));
    m_materialStride = int(m_rhi->ubufAligned(sizeof(MaterialUBOData)));

    m_frameUBO = m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer,
                                  quint32(m_frameStride * m_frameSlots));
    m_materialUBO = m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer,
                                     quint32(m_materialStride * m_materialSlots));
    m_skinStride = int(m_rhi->ubufAligned(sizeof(SkinUBOData)));
    m_skinUBO = m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer,
                                 quint32(m_skinStride * m_skinSlots));
    m_bgUBO = m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer,
                               sizeof(BackgroundUBOData));
    m_normalUBO = m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer,
                                   sizeof(NormalUBOData));
    m_clipUBO = m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer,
                                 sizeof(ClipUBOData));
    m_selectionUBO = m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer,
                                      sizeof(SelectionUBOData));
    m_shadowUBO = m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer,
                                   sizeof(ShadowUBOData));
    m_skyboxUBO = m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer,
                                   sizeof(SkyboxUBOData));
    m_envUBO = m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer,
                                sizeof(EnvironmentUBOData));
    m_bgVBuf = m_rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer,
                                6 * 2 * sizeof(float));
    m_postUBO = m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer,
                                 sizeof(PostUBOData));
    m_postVBuf = m_rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer,
                                  6 * 2 * sizeof(float));

    m_frameUBO->create();
    m_materialUBO->create();
    m_skinUBO->create();
    m_bgUBO->create();
    m_normalUBO->create();
    m_clipUBO->create();
    m_selectionUBO->create();
    m_shadowUBO->create();
    m_skyboxUBO->create();
    m_envUBO->create();
    m_bgVBuf->create();
    m_postUBO->create();
    m_postVBuf->create();

    static const float bgVerts[] = {
        -1.0f, -1.0f,  1.0f, -1.0f, -1.0f, 1.0f,
        -1.0f,  1.0f,  1.0f, -1.0f,  1.0f, 1.0f,
    };
    static const float postVerts[] = {
        -1.0f, -1.0f,  1.0f, -1.0f, -1.0f, 1.0f,
        -1.0f,  1.0f,  1.0f, -1.0f,  1.0f, 1.0f,
    };

    if (cb) {
        auto* batch = m_rhi->nextResourceUpdateBatch();
        batch->uploadStaticBuffer(m_bgVBuf, bgVerts);
        batch->uploadStaticBuffer(m_postVBuf, postVerts);
        cb->resourceUpdate(batch);
    }
}

void RhiRenderer::destroyBuffers() {
    delete m_frameUBO;
    delete m_materialUBO;
    delete m_skinUBO;
    delete m_bgUBO;
    delete m_normalUBO;
    delete m_clipUBO;
    delete m_selectionUBO;
    delete m_shadowUBO;
    delete m_skyboxUBO;
    delete m_envUBO;
    delete m_bgVBuf;
    delete m_axisVBuf;
    delete m_gridVBuf;
    delete m_capVBuf;
    delete m_labelVBuf;
    delete m_postUBO;
    delete m_postVBuf;

    m_frameUBO = nullptr;
    m_materialUBO = nullptr;
    m_skinUBO = nullptr;
    m_bgUBO = nullptr;
    m_normalUBO = nullptr;
    m_clipUBO = nullptr;
    m_selectionUBO = nullptr;
    m_shadowUBO = nullptr;
    m_skyboxUBO = nullptr;
    m_bgVBuf = nullptr;
    m_axisVBuf = nullptr;
    m_gridVBuf = nullptr;
    m_capVBuf = nullptr;
    m_labelVBuf = nullptr;
    m_postUBO = nullptr;
    m_postVBuf = nullptr;
    m_axisVertexCount = 0;
    m_gridVertexCount = 0;
    m_capVertexCount = 0;
    m_labelVertexCount = 0;
}

void RhiRenderer::createShadowResources() {
    const int size = qBound(256, m_shadowResolution, 4096);

    m_shadowSampler = m_rhi->newSampler(QRhiSampler::Nearest, QRhiSampler::Nearest,
                                        QRhiSampler::None, QRhiSampler::ClampToEdge,
                                        QRhiSampler::ClampToEdge);
    m_shadowSampler->setTextureCompareOp(QRhiSampler::Less);
    if (!m_shadowSampler->create()) {
        qWarning() << "Failed to create shadow sampler";
        return;
    }

    for (int c = 0; c < kShadowCascades; ++c) {
        m_shadowTexture[c] =
            createDepthTextureWithFallback(m_rhi, QSize(size, size));
        if (!m_shadowTexture[c]) {
            qWarning() << "Failed to create shadow texture" << c;
            destroyShadowResources();
            return;
        }

        QRhiTextureRenderTargetDescription rtDesc;
        rtDesc.setDepthTexture(m_shadowTexture[c]);
        m_shadowRt[c] = m_rhi->newTextureRenderTarget(rtDesc);
        m_shadowRp[c] = m_shadowRt[c]->newCompatibleRenderPassDescriptor();
        m_shadowRt[c]->setRenderPassDescriptor(m_shadowRp[c]);
        if (!m_shadowRt[c]->create()) {
            qWarning() << "Failed to create shadow render target" << c;
            destroyShadowResources();
            return;
        }
    }
}

void RhiRenderer::destroyShadowResources() {
    for (int c = 0; c < kShadowCascades; ++c) {
        delete m_shadowRt[c];
        delete m_shadowRp[c];
        delete m_shadowTexture[c];
        m_shadowRt[c] = nullptr;
        m_shadowRp[c] = nullptr;
        m_shadowTexture[c] = nullptr;
    }
    delete m_shadowSampler;
    m_shadowSampler = nullptr;
}

void RhiRenderer::createSkyboxGeometry(QRhiCommandBuffer* cb) {
    static const float skyboxVerts[] = {
        -1, -1, -1,   1, -1, -1,   1,  1, -1,
        -1, -1, -1,   1,  1, -1,  -1,  1, -1,
        -1, -1,  1,   1,  1,  1,   1, -1,  1,
        -1, -1,  1,  -1,  1,  1,   1,  1,  1,
        -1, -1, -1,  -1,  1, -1,  -1,  1,  1,
        -1, -1, -1,  -1,  1,  1,  -1, -1,  1,
         1, -1, -1,   1,  1,  1,   1,  1, -1,
         1, -1, -1,   1, -1,  1,   1,  1,  1,
        -1,  1, -1,   1,  1, -1,   1,  1,  1,
        -1,  1, -1,   1,  1,  1,  -1,  1,  1,
        -1, -1, -1,  -1, -1,  1,   1, -1,  1,
        -1, -1, -1,   1, -1,  1,   1, -1, -1,
    };

    m_skyboxVBuf = m_rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer,
                                    sizeof(skyboxVerts));
    m_skyboxVBuf->create();

    if (cb) {
        auto* batch = m_rhi->nextResourceUpdateBatch();
        batch->uploadStaticBuffer(m_skyboxVBuf, skyboxVerts);
        cb->resourceUpdate(batch);
    }
}

void RhiRenderer::destroySkyboxGeometry() {
    delete m_skyboxVBuf;
    m_skyboxVBuf = nullptr;
}

void RhiRenderer::createDiffuseTexture() {
    destroyDiffuseTexture();

    QImage image = m_diffuseImage;
    if (image.isNull()) {
        image = QImage(1, 1, QImage::Format_RGBA8888);
        image.fill(Qt::white);
    } else {
        image = image.convertToFormat(QImage::Format_RGBA8888);
    }

    // 回退贴图固定单级（通常就是 1x1 白图）；多级 mip 由逐对象贴图槽承担
    m_diffuseTexture = m_rhi->newTexture(QRhiTexture::RGBA8, image.size(), 1);
    m_diffuseTexture->create();

    // 三线性过滤：远处贴图平滑过渡，避免高频闪烁。
    m_diffuseSampler = m_rhi->newSampler(QRhiSampler::Linear, QRhiSampler::Linear,
                                         QRhiSampler::Linear, QRhiSampler::Repeat,
                                         QRhiSampler::Repeat);
    m_diffuseSampler->create();

    // 中性回退贴图：无法线贴图时取 (0.5,0.5,1)（切线空间法线朝外），
    // 无金属粗糙度贴图时取 (1,1,1)（因子原样生效）。
    m_defaultNormalTexture = m_rhi->newTexture(
        QRhiTexture::RGBA8, QSize(1, 1), 1);
    m_defaultMetalRoughTexture = m_rhi->newTexture(
        QRhiTexture::RGBA8, QSize(1, 1), 1);
    m_defaultNormalTexture->create();
    m_defaultMetalRoughTexture->create();
    m_defaultAuxUploadPending = true;

    // 环境贴图采样器与占位纹理只创建一次（加载 HDRI 时只替换 m_envTexture）
    if (!m_envSampler) {
        m_envSampler = m_rhi->newSampler(
            QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::Linear,
            QRhiSampler::Repeat, QRhiSampler::ClampToEdge);
        m_envSampler->create();
    }
    if (!m_envFallbackTexture) {
        m_envFallbackTexture = m_rhi->newTexture(
            QRhiTexture::RGBA8, QSize(1, 1), 1);
        m_envFallbackTexture->create();
    }

    m_diffuseUploadPending = true;
}

void RhiRenderer::destroyDiffuseTexture() {
    delete m_diffuseSampler;
    delete m_diffuseTexture;
    delete m_defaultNormalTexture;
    delete m_defaultMetalRoughTexture;
    m_diffuseSampler = nullptr;
    m_diffuseTexture = nullptr;
    m_defaultNormalTexture = nullptr;
    m_defaultMetalRoughTexture = nullptr;
    m_diffuseUploadPending = false;
    m_defaultAuxUploadPending = false;
}

void RhiRenderer::setDiffuseTexture(const QImage& image) {
    m_diffuseImage = image;
    m_diffuseDirty = true;
}

// ══════════════════════════════════════════════════════════════
//  环境贴图（等距柱状投影，线性浮点 + mip 近似预过滤）
// ══════════════════════════════════════════════════════════════

void RhiRenderer::setEnvironmentMap(const QVector<float>& rgba, int width,
                                    int height, const QString& source) {
    if (rgba.isEmpty() || width <= 0 || height <= 0) {
        clearEnvironmentMap();
        return;
    }
    m_envPixels = rgba;
    m_envWidth = width;
    m_envHeight = height;
    m_envSource = source;
    m_envEnabled = true;
    m_envDirty = true;
}

void RhiRenderer::setEnvironmentIbl(const EnvironmentIbl& ibl) {
    m_ibl = ibl;
    if (!m_ibl.isValid()) {
        m_ibl = EnvironmentIbl();
        return;
    }
    m_envDirty = true;
}

void RhiRenderer::clearEnvironmentMap() {
    m_envPixels.clear();
    m_envPixels.squeeze();
    m_ibl = EnvironmentIbl();
    m_envWidth = 0;
    m_envHeight = 0;
    m_envSource.clear();
    if (!m_envEnabled && !m_envTexture && !m_iblTexture) {
        return;
    }
    m_envEnabled = false;
    m_envDirty = true;
}

void RhiRenderer::createEnvironmentTexture() {
    destroyEnvironmentTexture();
    if (!m_rhi || m_envPixels.isEmpty() || m_envWidth <= 0 ||
        m_envHeight <= 0) {
        return;
    }

    const QSize size(m_envWidth, m_envHeight);
    int levels = QRhi::mipLevelsForSize(size);
    QRhiTexture::Flags flags;
    if (levels > 1) {
        flags |= QRhiTexture::MipMapped;
    }

    m_envHdr = true;
    m_envTexture = m_rhi->newTexture(QRhiTexture::RGBA16F, size, levels, flags);
    bool ok = m_envTexture->create();
    if (!ok) {
        // 部分后端/老显卡不支持 RGBA16F 采样，退化为 RGBA8
        delete m_envTexture;
        m_envHdr = false;
        m_envTexture = m_rhi->newTexture(QRhiTexture::RGBA8, size, levels,
                                         flags);
        ok = m_envTexture->create();
    }
    if (!ok) {
        qWarning() << "Failed to create environment texture" << size;
        delete m_envTexture;
        m_envTexture = nullptr;
        m_envEnabled = false;
        return;
    }

    m_envMipLevels = levels;
    m_envUploadPending = true;
}

void RhiRenderer::destroyEnvironmentTexture() {
    delete m_envTexture;
    m_envTexture = nullptr;
    m_envMipLevels = 1;
    m_envUploadPending = false;
}

void RhiRenderer::createEnvironmentIblTexture() {
    destroyEnvironmentIblTexture();
    if (!m_rhi || !m_ibl.isValid()) {
        return;
    }

    const QSize size(m_ibl.width, m_ibl.height);
    const int levels = int(m_ibl.mipLevels());
    QRhiTexture::Flags flags;
    if (levels > 1) {
        flags |= QRhiTexture::MipMapped;
    }

    m_envHdr = true;
    m_iblTexture = m_rhi->newTexture(QRhiTexture::RGBA16F, size, levels, flags);
    bool ok = m_iblTexture->create();
    if (!ok) {
        delete m_iblTexture;
        m_iblHdr = false;
        m_iblTexture = m_rhi->newTexture(QRhiTexture::RGBA8, size, levels,
                                         flags);
        ok = m_iblTexture->create();
    }
    if (!ok) {
        qWarning() << "Failed to create IBL texture" << size;
        delete m_iblTexture;
        m_iblTexture = nullptr;
        return;
    }

    m_iblMipLevels = levels;
    m_iblUploadPending = true;
}

void RhiRenderer::destroyEnvironmentIblTexture() {
    delete m_iblTexture;
    m_iblTexture = nullptr;
    m_iblMipLevels = 0;
    m_iblUploadPending = false;
}

void RhiRenderer::uploadEnvironmentIblTexture(
    QRhiResourceUpdateBatch* batch) {
    if (!m_iblUploadPending || !m_iblTexture || !batch) {
        return;
    }
    QVector<QRhiTextureUploadEntry> entries;
    entries.reserve(m_ibl.levels.size());
    for (int l = 0; l < int(m_ibl.levels.size()); ++l) {
        const QByteArray bytes = m_iblHdr
                                     ? encodeRgba16f(m_ibl.levels[l])
                                     : encodeRgba8(m_ibl.levels[l]);
        entries.append(QRhiTextureUploadEntry(
            0, l, QRhiTextureSubresourceUploadDescription(bytes)));
    }
    QRhiTextureUploadDescription desc;
    desc.setEntries(entries.cbegin(), entries.cend());
    batch->uploadTexture(m_iblTexture, desc);
    m_iblUploadPending = false;
}

void RhiRenderer::uploadEnvironmentTexture(QRhiResourceUpdateBatch* batch) {
    if (!m_envUploadPending || !m_envTexture || !batch) {
        return;
    }

    QVector<float> level = m_envPixels;
    int width = m_envWidth;
    int height = m_envHeight;
    QVector<QRhiTextureUploadEntry> entries;
    entries.reserve(m_envMipLevels);

    for (int l = 0; l < m_envMipLevels; ++l) {
        // QByteArray 版本会复制数据，保证资源更新批次提交前数据有效
        const QByteArray bytes = m_envHdr ? encodeRgba16f(level)
                                          : encodeRgba8(level);
        entries.append(QRhiTextureUploadEntry(
            0, l, QRhiTextureSubresourceUploadDescription(bytes)));
        if (l + 1 < m_envMipLevels) {
            int nextWidth = width;
            int nextHeight = height;
            level = downsampleLevel(level, width, height, &nextWidth,
                                    &nextHeight);
            width = nextWidth;
            height = nextHeight;
        }
    }

    QRhiTextureUploadDescription desc;
    desc.setEntries(entries.cbegin(), entries.cend());
    batch->uploadTexture(m_envTexture, desc);

    m_envUploadPending = false;
    m_envPixels.clear();
    m_envPixels.squeeze();
}

// ══════════════════════════════════════════════════════════════
//  逐对象贴图
//  槽 0 固定为回退贴图（m_diffuseTexture，未带贴图或超出上限时使用），
//  每个不同的贴图内容建一个槽，同内容共享，避免重复上传。
// ══════════════════════════════════════════════════════════════

quint64 RhiRenderer::imageKey(const QImage& image) {
    if (image.isNull()) {
        return 0;
    }
    const QImage rgba = (image.format() == QImage::Format_RGBA8888)
                            ? image
                            : image.convertToFormat(QImage::Format_RGBA8888);
    size_t key = qHashBits(rgba.constBits(), size_t(rgba.sizeInBytes()), 0x9e3779b9U);
    key ^= size_t(rgba.width()) * 73856093U;
    key ^= size_t(rgba.height()) * 19349663U;
    return quint64(key) ? quint64(key) : quint64(1);
}

QRhiTexture* RhiRenderer::createTextureWithMips(
    QRhiResourceUpdateBatch* batch, const QImage& image) {
    if (!m_rhi || image.isNull()) {
        return nullptr;
    }
    const QImage rgba = (image.format() == QImage::Format_RGBA8888)
                            ? image
                            : image.convertToFormat(QImage::Format_RGBA8888);

    int mipLevels = QRhi::mipLevelsForSize(rgba.size());
    QRhiTexture* texture = m_rhi->newTexture(QRhiTexture::RGBA8, rgba.size(),
                                             mipLevels, QRhiTexture::MipMapped);
    bool textureOk = texture->create();
    if (!textureOk) {
        // 某些后端不接受多级 mip 的采样纹理，降级为单级
        delete texture;
        mipLevels = 1;
        texture = m_rhi->newTexture(QRhiTexture::RGBA8, rgba.size(), 1);
        textureOk = texture->create();
    }
    if (!textureOk) {
        delete texture;
        return nullptr;
    }
    if (!batch) {
        return texture;
    }

    if (mipLevels > 1) {
        // Qt 6.11 的多级 mip 采样纹理在部分后端创建失败，
        // 因此这里用 QImage 逐级降采样后分层上传（仅加载时一次）。
        QVector<QRhiTextureUploadEntry> levels;
        for (int level = 0; level < mipLevels; ++level) {
            QImage levelImage = (level == 0)
                                    ? rgba
                                    : rgba.scaled(qMax(1, rgba.width() >> level),
                                                  qMax(1, rgba.height() >> level),
                                                  Qt::IgnoreAspectRatio,
                                                  Qt::SmoothTransformation);
            levels.append(QRhiTextureUploadEntry(
                0, level, QRhiTextureSubresourceUploadDescription(levelImage)));
        }
        QRhiTextureUploadDescription desc;
        desc.setEntries(levels.cbegin(), levels.cend());
        batch->uploadTexture(texture, desc);
    } else {
        batch->uploadTexture(texture, rgba);
    }
    return texture;
}

QRhiShaderResourceBindings* RhiRenderer::createTexturedSrb(TexturedSrbKind kind,
                                                           QRhiTexture* texture,
                                                           QRhiTexture* normalTexture,
                                                           QRhiTexture* metalRoughTexture,
                                                           QRhiSampler* sampler) {
    if (!sampler || !m_rhi) {
        return nullptr;
    }
    // 缺省通道回退到全局中性贴图，保证着色器始终能取到采样器
    QRhiTexture* diffuseTex = texture ? texture : m_diffuseTexture;
    QRhiTexture* normalTex = normalTexture ? normalTexture
                                           : m_defaultNormalTexture;
    QRhiTexture* metalRoughTex = metalRoughTexture
                                     ? metalRoughTexture
                                     : m_defaultMetalRoughTexture;
    if (!diffuseTex || !normalTex || !metalRoughTex) {
        return nullptr;
    }

    QVector<QRhiShaderResourceBinding> bindings;
    bindings.append(QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
        0, QRhiShaderResourceBinding::VertexStage |
               QRhiShaderResourceBinding::FragmentStage,
        m_frameUBO, sizeof(FrameUBOData)));
    bindings.append(QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
        1, QRhiShaderResourceBinding::FragmentStage, m_materialUBO,
        sizeof(MaterialUBOData)));

    if (kind == kTexturedShadowed) {
        if (!m_shadowTexture[0] || !m_shadowTexture[1] || !m_shadowSampler) {
            return nullptr;
        }
        bindings.append(QRhiShaderResourceBinding::sampledTexture(
            2, QRhiShaderResourceBinding::FragmentStage, m_shadowTexture[0],
            m_shadowSampler));
        bindings.append(QRhiShaderResourceBinding::sampledTexture(
            9, QRhiShaderResourceBinding::FragmentStage, m_shadowTexture[1],
            m_shadowSampler));
    } else if (kind == kTexturedClipped) {
        bindings.append(QRhiShaderResourceBinding::uniformBuffer(
            2, QRhiShaderResourceBinding::FragmentStage, m_clipUBO));
    }

    bindings.append(QRhiShaderResourceBinding::sampledTexture(
        3, QRhiShaderResourceBinding::FragmentStage, diffuseTex, sampler));
    bindings.append(QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
        4, QRhiShaderResourceBinding::VertexStage, m_skinUBO,
        sizeof(SkinUBOData)));
    bindings.append(QRhiShaderResourceBinding::sampledTexture(
        5, QRhiShaderResourceBinding::FragmentStage, normalTex, sampler));
    bindings.append(QRhiShaderResourceBinding::sampledTexture(
        6, QRhiShaderResourceBinding::FragmentStage, metalRoughTex, sampler));
    bindings.append(QRhiShaderResourceBinding::sampledTexture(
        7, QRhiShaderResourceBinding::FragmentStage,
        m_iblTexture ? m_iblTexture : m_envFallbackTexture, m_envSampler));
    bindings.append(QRhiShaderResourceBinding::uniformBuffer(
        8, QRhiShaderResourceBinding::FragmentStage, m_envUBO, 0,
        sizeof(EnvironmentUBOData)));

    auto* srb = m_rhi->newShaderResourceBindings();
    srb->setBindings(bindings.cbegin(), bindings.cend());
    if (!srb->create()) {
        qWarning() << "Failed to create textured SRB variant";
        delete srb;
        return nullptr;
    }
    return srb;
}

void RhiRenderer::rebuildTextureSlots(QRhiResourceUpdateBatch* batch,
                                      const QVector<RhiMesh*>& meshes) {
    destroyTextureSlots();

    m_meshTextureSlot.fill(0, meshes.size());
    // 槽 0 为回退占位，实际纹理是 m_diffuseTexture，不在此表内
    m_textureSlots.append(TextureSlot{});

    // 上限保护：超出后其余对象回退到默认贴图，避免 SRB 数量失控
    constexpr int kMaxTextureSlots = 96;

    for (int i = 0; i < meshes.size(); ++i) {
        RhiMesh* mesh = meshes[i];
        if (!mesh) {
            continue;
        }
        const QImage diffuse = mesh->cpuMesh().diffuseTexture;
        const QImage normal = mesh->cpuMesh().normalTexture;
        const QImage metalRough = mesh->cpuMesh().metallicRoughnessTexture;
        if (diffuse.isNull() && normal.isNull() && metalRough.isNull()) {
            continue;
        }

        // 三类贴图共同决定槽位：同一组内容共享纹理与 SRB
        quint64 key = imageKey(diffuse);
        key = (key ^ imageKey(normal)) * 1099511628211ull;
        key = (key ^ imageKey(metalRough)) * 1099511628211ull;
        if (key == 0) {
            key = 1;
        }

        int slot = m_textureSlotByKey.value(key, 0);
        if (slot == 0) {
            if (m_textureSlots.size() >= kMaxTextureSlots) {
                continue;
            }
            TextureSlot entry;
            entry.sampler = m_rhi->newSampler(
                QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::Linear,
                QRhiSampler::Repeat, QRhiSampler::Repeat);
            if (!entry.sampler->create()) {
                qWarning() << "Failed to create sampler for texture slot";
                delete entry.sampler;
                continue;
            }
            entry.texture = createTextureWithMips(batch, diffuse);
            entry.normalTexture = createTextureWithMips(batch, normal);
            entry.metalRoughTexture = createTextureWithMips(batch, metalRough);
            if (!entry.texture && !entry.normalTexture &&
                !entry.metalRoughTexture) {
                qWarning() << "Failed to create texture slot for mesh" << i;
                delete entry.sampler;
                continue;
            }

            m_textureSlots.append(entry);
            slot = m_textureSlots.size() - 1;
            m_textureSlotByKey.insert(key, slot);
        }
        m_meshTextureSlot[i] = slot;
    }

    buildTextureSrbVariants();

    if (qEnvironmentVariableIsSet("MODELVIEWER_DEBUG_TEXTURES")) {
        QStringList assign;
        for (int slot : m_meshTextureSlot) {
            assign.append(QString::number(slot));
        }
        qInfo().noquote() << "[TEX] slots:" << m_textureSlots.size()
                          << "meshes:" << meshes.size()
                          << "assign:" << assign.join(',');
    }
}

void RhiRenderer::buildTextureSrbVariants() {
    for (int kind = 0; kind < kTexturedKindCount; ++kind) {
        qDeleteAll(m_srbVariants[kind]);
        m_srbVariants[kind].clear();
    }
    if (m_textureSlots.size() <= 1) {
        return;
    }

    for (int kind = 0; kind < kTexturedKindCount; ++kind) {
        QVector<QRhiShaderResourceBindings*>& variants = m_srbVariants[kind];
        variants.resize(m_textureSlots.size());
        for (int slot = 1; slot < m_textureSlots.size(); ++slot) {
            variants[slot] = createTexturedSrb(
                static_cast<TexturedSrbKind>(kind), m_textureSlots[slot].texture,
                m_textureSlots[slot].normalTexture,
                m_textureSlots[slot].metalRoughTexture,
                m_textureSlots[slot].sampler);
        }
    }
}

void RhiRenderer::destroyTextureSlots() {
    for (int kind = 0; kind < kTexturedKindCount; ++kind) {
        qDeleteAll(m_srbVariants[kind]);
        m_srbVariants[kind].clear();
    }
    for (const TextureSlot& slot : m_textureSlots) {
        delete slot.sampler;
        delete slot.texture;
        delete slot.normalTexture;
        delete slot.metalRoughTexture;
    }
    m_textureSlots.clear();
    m_textureSlotByKey.clear();
    m_meshTextureSlot.clear();
}

int RhiRenderer::texturedKindOf(QRhiShaderResourceBindings* base) const {
    if (!base) {
        return -1;
    }
    if (base == m_phongSrb || base == m_flatSrb || base == m_pbrSrb) {
        return kTexturedBasic;
    }
    if (base == m_shadowedPhongSrb) {
        return kTexturedShadowed;
    }
    if (base == m_clippedSrb) {
        return kTexturedClipped;
    }
    return -1;
}

QRhiShaderResourceBindings* RhiRenderer::srbForMesh(
    QRhiShaderResourceBindings* base, int meshIndex) const {
    const int slot = m_meshTextureSlot.value(meshIndex, 0);
    if (slot <= 0) {
        return base;
    }
    const int kind = texturedKindOf(base);
    if (kind < 0) {
        return base;
    }
    const QVector<QRhiShaderResourceBindings*>& variants = m_srbVariants[kind];
    if (slot >= variants.size() || !variants[slot]) {
        return base;
    }
    return variants[slot];
}

void RhiRenderer::setBloom(bool enabled, float intensity) {
    const bool changed = (m_bloomEnabled != enabled);
    m_bloomEnabled = enabled;
    m_bloomIntensity = qBound(0.0f, intensity, 4.0f);
    if (changed) {
        updatePostState();
    }
}

void RhiRenderer::setVignette(float strength) {
    const bool enabled = strength > 0.001f;
    const bool changed = (m_vignetteEnabled != enabled);
    m_vignetteEnabled = enabled;
    m_vignetteStrength = qBound(0.0f, strength, 1.0f);
    if (changed) {
        updatePostState();
    }
}

void RhiRenderer::setOutline(bool enabled, float strength, float width) {
    const bool changed = (m_outlineEnabled != enabled);
    m_outlineEnabled = enabled;
    m_outlineStrength = qBound(0.0f, strength, 1.0f);
    m_outlineWidth = qBound(0.5f, width, 8.0f);
    if (changed) {
        updatePostState();
    }
}

void RhiRenderer::setShadowMapResolution(int resolution) {    const int value = qBound(256, resolution, 4096);
    if (value == m_shadowResolution) {
        return;
    }
    m_shadowResolution = value;
    m_shadowDirty = true;
}

void RhiRenderer::setPostProcessing(bool fxaa, bool ao, float aoStrength) {
    m_aoStrength = aoStrength;
    if (m_fxaaEnabled == fxaa && m_aoEnabled == ao) {
        return;
    }

    m_fxaaEnabled = fxaa;
    m_aoEnabled = ao;
    updatePostState();
}

void RhiRenderer::setToneMapping(bool enabled) {
    if (m_tonemapEnabled == enabled) {
        return;
    }
    m_tonemapEnabled = enabled;
    updatePostState();
}

/// @brief 后处理开关变化后的统一重建流程
///
/// 场景管线与离屏目标共享同一个渲染通道描述（m_pipelineRp），
/// 因此切换开关时必须先销毁管线、按需重建离屏目标，再整体重建。
void RhiRenderer::updatePostState() {
    if (!m_initialized || !m_rhi || !m_rt) {
        return;
    }

    destroyPipelines();
    if (isPostEnabled()) {
        ensureSceneTarget(m_rt->pixelSize());
        m_pipelineRp = m_sceneRp;
    } else {
        m_pipelineRp = nullptr;
        destroySceneTarget();
    }
    buildAllPipelines();
}

void RhiRenderer::ensureSceneTarget(const QSize& size) {
    if (!m_rhi || size.isEmpty()) {
        return;
    }
    if (m_sceneRt && m_sceneSize == size && m_sceneColor && m_sceneDepth) {
        return;
    }

    destroySceneTarget();

    // 色调映射需要 HDR 中间目标才能保留高光滚降；设备不支持时退化为 RGBA8。
    m_sceneHdr = false;
    bool colorCreated = false;
    if (m_tonemapEnabled) {
        m_sceneColor = m_rhi->newTexture(QRhiTexture::RGBA16F, size, 1,
                                         QRhiTexture::RenderTarget);
        if (m_sceneColor->create()) {
            m_sceneHdr = true;
            colorCreated = true;
        } else {
            delete m_sceneColor;
            m_sceneColor = nullptr;
        }
    }
    if (!m_sceneColor) {
        m_sceneColor = m_rhi->newTexture(QRhiTexture::RGBA8, size, 1,
                                         QRhiTexture::RenderTarget);
    }

    m_sceneDepth = createDepthTextureWithFallback(m_rhi, size);

    if ((!colorCreated && !m_sceneColor->create()) || !m_sceneDepth) {
        qWarning() << "Failed to create post-processing scene textures";
        destroySceneTarget();
        return;
    }

    m_sceneColorSampler = m_rhi->newSampler(
        QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None,
        QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge);
    m_sceneDepthSampler = m_rhi->newSampler(
        QRhiSampler::Nearest, QRhiSampler::Nearest, QRhiSampler::None,
        QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge);
    m_sceneColorSampler->create();
    m_sceneDepthSampler->create();

    QRhiTextureRenderTargetDescription rtDesc;
    rtDesc.setColorAttachments({QRhiColorAttachment(m_sceneColor)});
    rtDesc.setDepthTexture(m_sceneDepth);

    m_sceneRt = m_rhi->newTextureRenderTarget(rtDesc);
    m_sceneRp = m_sceneRt->newCompatibleRenderPassDescriptor();
    m_sceneRt->setRenderPassDescriptor(m_sceneRp);
    if (!m_sceneRt->create()) {
        qWarning() << "Failed to create post-processing render target";
        destroySceneTarget();
        return;
    }

    m_sceneSize = size;
}

void RhiRenderer::destroySceneTarget() {
    delete m_sceneRt;
    delete m_sceneRp;
    delete m_sceneColorSampler;
    delete m_sceneDepthSampler;
    delete m_sceneColor;
    delete m_sceneDepth;

    m_sceneRt = nullptr;
    m_sceneRp = nullptr;
    m_sceneColorSampler = nullptr;
    m_sceneDepthSampler = nullptr;
    m_sceneColor = nullptr;
    m_sceneDepth = nullptr;
    m_sceneSize = QSize();
}

void RhiRenderer::createPostResources() {
    if (!isPostEnabled() || !m_sceneRt || !m_postUBO ||
        !m_sceneColor || !m_sceneDepth) {
        return;
    }

    // 仅在开启 Bloom 时分配两张半分辨率离屏纹理
    if (m_bloomEnabled) {
        createBloomResources();
    } else {
        destroyBloomResources();
    }

    m_postSrb = m_rhi->newShaderResourceBindings();
    m_postSrb->setBindings({
        QRhiShaderResourceBinding::uniformBuffer(
            0, QRhiShaderResourceBinding::VertexStage |
                   QRhiShaderResourceBinding::FragmentStage,
            m_postUBO),
        QRhiShaderResourceBinding::sampledTexture(
            1, QRhiShaderResourceBinding::FragmentStage, m_sceneColor,
            m_sceneColorSampler),
        QRhiShaderResourceBinding::sampledTexture(
            2, QRhiShaderResourceBinding::FragmentStage, m_sceneDepth,
            m_sceneDepthSampler),
        QRhiShaderResourceBinding::sampledTexture(
            3, QRhiShaderResourceBinding::FragmentStage,
            m_bloomColorA ? m_bloomColorA : m_sceneColor,
            m_bloomSampler ? m_bloomSampler : m_sceneColorSampler),
    });
    m_postSrb->create();

    PipelineDesc desc;
    desc.vertShader = ":/shaders/post.vert.qsb";
    desc.fragShader = ":/shaders/post.frag.qsb";
    desc.layout = backgroundInputLayout();
    desc.srb = m_postSrb;
    desc.depthTest = false;
    desc.depthWrite = false;
    desc.cull = QRhiGraphicsPipeline::None;
    desc.renderPass = m_rt->renderPassDescriptor();
    desc.sampleCount = qMax(1, m_rt->sampleCount());
    m_postPipeline = createPipeline(desc);
}

void RhiRenderer::destroyPostResources() {
    destroyBloomResources();
    delete m_postPipeline;
    delete m_postSrb;
    m_postPipeline = nullptr;
    m_postSrb = nullptr;
}

void RhiRenderer::createBloomResources() {
    destroyBloomResources();
    if (!m_rhi || !m_sceneColor) {
        return;
    }
    m_bloomSize = QSize(qMax(1, m_sceneSize.width() / 2),
                        qMax(1, m_sceneSize.height() / 2));

    const QRhiTexture::Format format =
        m_sceneHdr ? QRhiTexture::RGBA16F : QRhiTexture::RGBA8;
    m_bloomColorA = m_rhi->newTexture(format, m_bloomSize, 1,
                                      QRhiTexture::RenderTarget);
    m_bloomColorB = m_rhi->newTexture(format, m_bloomSize, 1,
                                      QRhiTexture::RenderTarget);
    if (!m_bloomColorA->create() || !m_bloomColorB->create()) {
        qWarning() << "Failed to create bloom textures";
        destroyBloomResources();
        return;
    }

    m_bloomSampler = m_rhi->newSampler(
        QRhiSampler::Linear, QRhiSampler::Linear, QRhiSampler::None,
        QRhiSampler::ClampToEdge, QRhiSampler::ClampToEdge);
    m_bloomSampler->create();

    m_bloomUBO = m_rhi->newBuffer(QRhiBuffer::Dynamic, QRhiBuffer::UniformBuffer,
                                  sizeof(BloomUBOData));
    m_bloomUBO->create();

    QRhiColorAttachment bloomAttA(m_bloomColorA);
    QRhiTextureRenderTargetDescription descA(bloomAttA);
    m_bloomRtA = m_rhi->newTextureRenderTarget(descA);
    m_bloomRpA = m_bloomRtA->newCompatibleRenderPassDescriptor();
    m_bloomRtA->setRenderPassDescriptor(m_bloomRpA);
    if (!m_bloomRtA->create()) {
        destroyBloomResources();
        return;
    }

    QRhiColorAttachment bloomAttB(m_bloomColorB);
    QRhiTextureRenderTargetDescription descB(bloomAttB);
    m_bloomRtB = m_rhi->newTextureRenderTarget(descB);
    m_bloomRpB = m_bloomRtB->newCompatibleRenderPassDescriptor();
    m_bloomRtB->setRenderPassDescriptor(m_bloomRpB);
    if (!m_bloomRtB->create()) {
        destroyBloomResources();
        return;
    }

    auto makeSrb = [this](QRhiTexture* source,
                          QRhiSampler* sampler) {
        auto* srb = m_rhi->newShaderResourceBindings();
        srb->setBindings({
            QRhiShaderResourceBinding::uniformBuffer(
                0, QRhiShaderResourceBinding::VertexStage |
                       QRhiShaderResourceBinding::FragmentStage,
                m_bloomUBO),
            QRhiShaderResourceBinding::sampledTexture(
                1, QRhiShaderResourceBinding::FragmentStage, source, sampler),
        });
        if (!srb->create()) {
            delete srb;
            return static_cast<QRhiShaderResourceBindings*>(nullptr);
        }
        return srb;
    };

    m_bloomBrightSrb = makeSrb(m_sceneColor, m_sceneColorSampler);
    m_bloomBlurSrbA = makeSrb(m_bloomColorA, m_bloomSampler);
    m_bloomBlurSrbB = makeSrb(m_bloomColorB, m_bloomSampler);
    if (!m_bloomBrightSrb || !m_bloomBlurSrbA || !m_bloomBlurSrbB) {
        destroyBloomResources();
        return;
    }

    PipelineDesc brightDesc;
    brightDesc.vertShader = ":/shaders/post.vert.qsb";
    brightDesc.fragShader = ":/shaders/bloom_bright.frag.qsb";
    brightDesc.layout = backgroundInputLayout();
    brightDesc.srb = m_bloomBrightSrb;
    brightDesc.depthTest = false;
    brightDesc.depthWrite = false;
    brightDesc.cull = QRhiGraphicsPipeline::None;
    brightDesc.renderPass = m_bloomRpA;
    brightDesc.sampleCount = 1;
    m_bloomBrightPipeline = createPipeline(brightDesc);

    PipelineDesc blurDesc = brightDesc;
    blurDesc.fragShader = ":/shaders/bloom_blur.frag.qsb";
    blurDesc.srb = m_bloomBlurSrbA;
    blurDesc.renderPass = m_bloomRpB;
    m_bloomBlurPipeline = createPipeline(blurDesc);
}

void RhiRenderer::destroyBloomResources() {
    delete m_bloomBrightPipeline;
    delete m_bloomBlurPipeline;
    delete m_bloomBrightSrb;
    delete m_bloomBlurSrbA;
    delete m_bloomBlurSrbB;
    delete m_bloomRtA;
    delete m_bloomRtB;
    delete m_bloomRpA;
    delete m_bloomRpB;
    delete m_bloomSampler;
    delete m_bloomColorA;
    delete m_bloomColorB;
    delete m_bloomUBO;

    m_bloomBrightPipeline = nullptr;
    m_bloomBlurPipeline = nullptr;
    m_bloomBrightSrb = nullptr;
    m_bloomBlurSrbA = nullptr;
    m_bloomBlurSrbB = nullptr;
    m_bloomRtA = nullptr;
    m_bloomRtB = nullptr;
    m_bloomRpA = nullptr;
    m_bloomRpB = nullptr;
    m_bloomSampler = nullptr;
    m_bloomColorA = nullptr;
    m_bloomColorB = nullptr;
    m_bloomUBO = nullptr;
    m_bloomSize = QSize();
}

void RhiRenderer::drawBloomPasses(QRhiCommandBuffer* cb) {
    if (!m_bloomEnabled || !m_bloomBrightPipeline || !m_bloomBlurPipeline ||
        !m_bloomRtA || !m_bloomRtB || !m_postVBuf || m_bloomSize.isEmpty()) {
        return;
    }

    const QSize size = m_bloomSize;
    auto runPass = [&](QRhiTextureRenderTarget* rt,
                       QRhiGraphicsPipeline* pipeline,
                       QRhiShaderResourceBindings* srb,
                       const BloomUBOData& data) {
        auto* batch = m_rhi->nextResourceUpdateBatch();
        batch->updateDynamicBuffer(m_bloomUBO, 0, sizeof(data), &data);
        cb->beginPass(rt, QColor(), QRhiDepthStencilClearValue(1.0f, 0), batch);
        cb->setGraphicsPipeline(pipeline);
        cb->setShaderResources(srb);
        cb->setViewport({0, 0, float(size.width()), float(size.height())});
        cb->setScissor({0, 0, size.width(), size.height()});
        const QRhiCommandBuffer::VertexInput binding(m_postVBuf, 0);
        cb->setVertexInput(0, 1, &binding);
        cb->draw(6);
        cb->endPass();
    };

    BloomUBOData data{};
    data.texelX = 1.0f / float(size.width());
    data.texelY = 1.0f / float(size.height());
    data.threshold = 0.8f;
    data.intensity = 1.0f;
    // 复用 padding0 作为 flipY，保证亮部提取与场景方向一致
    data.padding0 = m_rhi->isYUpInNDC() ? 1.0f : 0.0f;

    // 亮部提取：sceneColor → A
    runPass(m_bloomRtA, m_bloomBrightPipeline, m_bloomBrightSrb, data);

    // 水平模糊：A → B
    data.dirX = 1.0f;
    data.dirY = 0.0f;
    runPass(m_bloomRtB, m_bloomBlurPipeline, m_bloomBlurSrbA, data);

    // 垂直模糊：B → A
    data.dirX = 0.0f;
    data.dirY = 1.0f;
    runPass(m_bloomRtA, m_bloomBlurPipeline, m_bloomBlurSrbB, data);
}

void RhiRenderer::drawPost(QRhiCommandBuffer* cb) {
    if (!m_postPipeline || !m_postSrb || !m_postVBuf) {
        return;
    }
    cb->setGraphicsPipeline(m_postPipeline);
    cb->setShaderResources(m_postSrb);
    // 先管线后视口：同步 Vulkan 动态 scissor
    const QSize targetSize = m_rt->pixelSize();
    cb->setViewport({0, 0, float(targetSize.width()),
                     float(targetSize.height())});
    const QRhiCommandBuffer::VertexInput binding(m_postVBuf, 0);
    cb->setVertexInput(0, 1, &binding);
    cb->draw(6);
}

void RhiRenderer::createLabelResources(QRhiCommandBuffer* cb) {
    QImage atlas(384, 128, QImage::Format_RGBA8888);
    atlas.fill(Qt::transparent);
    {
        QPainter painter(&atlas);
        painter.setRenderHint(QPainter::Antialiasing, true);
        QFont font("Arial", 84, QFont::Bold);
        painter.setFont(font);

        painter.setPen(QColor(230, 70, 70));
        painter.drawText(QRect(0, 0, 128, 128), Qt::AlignCenter, "X");
        painter.setPen(QColor(70, 210, 90));
        painter.drawText(QRect(128, 0, 128, 128), Qt::AlignCenter, "Y");
        painter.setPen(QColor(80, 140, 240));
        painter.drawText(QRect(256, 0, 128, 128), Qt::AlignCenter, "Z");
    }

    m_labelTexture = m_rhi->newTexture(QRhiTexture::RGBA8, atlas.size(), 1);
    m_labelTexture->create();

    m_labelSampler = m_rhi->newSampler(QRhiSampler::Linear, QRhiSampler::Linear,
                                       QRhiSampler::Linear, QRhiSampler::ClampToEdge,
                                       QRhiSampler::ClampToEdge);
    m_labelSampler->create();

    if (cb) {
        auto* batch = m_rhi->nextResourceUpdateBatch();
        batch->uploadTexture(m_labelTexture, atlas);
        cb->resourceUpdate(batch);
    }
}

void RhiRenderer::destroyLabelResources() {
    delete m_labelSampler;
    delete m_labelTexture;
    m_labelSampler = nullptr;
    m_labelTexture = nullptr;
}

void RhiRenderer::buildAllPipelines() {
    // ── 背景 ────────────────────────────────────────────────
    m_bgSrb = m_rhi->newShaderResourceBindings();
    m_bgSrb->setBindings({
        QRhiShaderResourceBinding::uniformBuffer(0, QRhiShaderResourceBinding::FragmentStage,
                                                 m_bgUBO),
    });
    m_bgSrb->create();

    PipelineDesc bgDesc;
    bgDesc.vertShader = ":/shaders/background.vert.qsb";
    bgDesc.fragShader = ":/shaders/background.frag.qsb";
    bgDesc.layout = backgroundInputLayout();
    bgDesc.srb = m_bgSrb;
    bgDesc.depthTest = false;
    bgDesc.depthWrite = false;
    bgDesc.cull = QRhiGraphicsPipeline::None;
    m_bgPipeline = createPipeline(bgDesc);

    // ── Phong ──────────────────────────────────────────────
    m_phongSrb = m_rhi->newShaderResourceBindings();
    m_phongSrb->setBindings({
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
            0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage,
            m_frameUBO, sizeof(FrameUBOData)),
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(1, QRhiShaderResourceBinding::FragmentStage, m_materialUBO, sizeof(MaterialUBOData)),
            QRhiShaderResourceBinding::sampledTexture(3, QRhiShaderResourceBinding::FragmentStage, m_diffuseTexture, m_diffuseSampler),
            QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
                4, QRhiShaderResourceBinding::VertexStage, m_skinUBO,
                sizeof(SkinUBOData)),
            QRhiShaderResourceBinding::sampledTexture(
                5, QRhiShaderResourceBinding::FragmentStage,
                m_defaultNormalTexture, m_diffuseSampler),
            QRhiShaderResourceBinding::sampledTexture(
                6, QRhiShaderResourceBinding::FragmentStage,
                m_defaultMetalRoughTexture, m_diffuseSampler),
            QRhiShaderResourceBinding::sampledTexture(
                7, QRhiShaderResourceBinding::FragmentStage,
                m_iblTexture ? m_iblTexture : m_envFallbackTexture,
                m_envSampler),
            QRhiShaderResourceBinding::uniformBuffer(
                8, QRhiShaderResourceBinding::FragmentStage,
                m_envUBO, 0,
                sizeof(EnvironmentUBOData)),
    });
    m_phongSrb->create();

    PipelineDesc phongDesc;
    phongDesc.vertShader = ":/shaders/phong.vert.qsb";
    phongDesc.fragShader = ":/shaders/phong.frag.qsb";
    phongDesc.layout = meshInputLayout();
    phongDesc.srb = m_phongSrb;
    m_phongPipeline = createPipeline(phongDesc);

    PipelineDesc phongBlendDesc = phongDesc;
    phongBlendDesc.blending = true;
    phongBlendDesc.depthWrite = false;
    m_phongBlendPipeline = createPipeline(phongBlendDesc);

    // ── 线框 ────────────────────────────────────────────────
    m_wireframeSrb = m_rhi->newShaderResourceBindings();
    m_wireframeSrb->setBindings({
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
            0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage,
            m_frameUBO, sizeof(FrameUBOData)),
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
            4, QRhiShaderResourceBinding::VertexStage, m_skinUBO,
            sizeof(SkinUBOData)),
    });
    m_wireframeSrb->create();

    PipelineDesc wireDesc;
    wireDesc.vertShader = ":/shaders/wireframe.vert.qsb";
    wireDesc.fragShader = ":/shaders/wireframe.frag.qsb";
    wireDesc.layout = meshInputLayout();
    wireDesc.srb = m_wireframeSrb;
    wireDesc.topology = QRhiGraphicsPipeline::Lines;
    wireDesc.cull = QRhiGraphicsPipeline::None;
    m_wireframePipeline = createPipeline(wireDesc);

    PipelineDesc wireOverlayDesc = wireDesc;
    wireOverlayDesc.fragShader = ":/shaders/wire_overlay.frag.qsb";
    wireOverlayDesc.depthTest = false;
    wireOverlayDesc.depthWrite = false;
    m_wireOverlayPipeline = createPipeline(wireOverlayDesc);

    // ── 法线（RGB 着色）────────────────────────────────────
    m_normalsSrb = m_rhi->newShaderResourceBindings();
    m_normalsSrb->setBindings({
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
            0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage,
            m_frameUBO, sizeof(FrameUBOData)),
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
            4, QRhiShaderResourceBinding::VertexStage, m_skinUBO,
            sizeof(SkinUBOData)),
    });
    m_normalsSrb->create();

    PipelineDesc normalsDesc;
    normalsDesc.vertShader = ":/shaders/normals.vert.qsb";
    normalsDesc.fragShader = ":/shaders/normals.frag.qsb";
    normalsDesc.layout = meshInputLayout();
    normalsDesc.srb = m_normalsSrb;
    m_normalsPipeline = createPipeline(normalsDesc);

    // ── 平面着色 ────────────────────────────────────────────
    m_flatSrb = m_rhi->newShaderResourceBindings();
    m_flatSrb->setBindings({
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
            0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage,
            m_frameUBO, sizeof(FrameUBOData)),
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(1, QRhiShaderResourceBinding::FragmentStage, m_materialUBO, sizeof(MaterialUBOData)),
            QRhiShaderResourceBinding::sampledTexture(3, QRhiShaderResourceBinding::FragmentStage, m_diffuseTexture, m_diffuseSampler),
            QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
                4, QRhiShaderResourceBinding::VertexStage, m_skinUBO,
                sizeof(SkinUBOData)),
            QRhiShaderResourceBinding::sampledTexture(
                5, QRhiShaderResourceBinding::FragmentStage,
                m_defaultNormalTexture, m_diffuseSampler),
            QRhiShaderResourceBinding::sampledTexture(
                6, QRhiShaderResourceBinding::FragmentStage,
                m_defaultMetalRoughTexture, m_diffuseSampler),
            QRhiShaderResourceBinding::sampledTexture(
                7, QRhiShaderResourceBinding::FragmentStage,
                m_iblTexture ? m_iblTexture : m_envFallbackTexture,
                m_envSampler),
            QRhiShaderResourceBinding::uniformBuffer(
                8, QRhiShaderResourceBinding::FragmentStage,
                m_envUBO, 0,
                sizeof(EnvironmentUBOData)),
    });
    m_flatSrb->create();

    PipelineDesc flatDesc;
    flatDesc.vertShader = ":/shaders/flat.vert.qsb";
    flatDesc.fragShader = ":/shaders/flat.frag.qsb";
    flatDesc.layout = meshInputLayout();
    flatDesc.srb = m_flatSrb;
    m_flatPipeline = createPipeline(flatDesc);

    PipelineDesc flatBlendDesc = flatDesc;
    flatBlendDesc.blending = true;
    flatBlendDesc.depthWrite = false;
    m_flatBlendPipeline = createPipeline(flatBlendDesc);

    // ── PBR ────────────────────────────────────────────────
    m_pbrSrb = m_rhi->newShaderResourceBindings();
    m_pbrSrb->setBindings({
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
            0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage,
            m_frameUBO, sizeof(FrameUBOData)),
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(1, QRhiShaderResourceBinding::FragmentStage, m_materialUBO, sizeof(MaterialUBOData)),
            QRhiShaderResourceBinding::sampledTexture(3, QRhiShaderResourceBinding::FragmentStage, m_diffuseTexture, m_diffuseSampler),
            QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
                4, QRhiShaderResourceBinding::VertexStage, m_skinUBO,
                sizeof(SkinUBOData)),
            QRhiShaderResourceBinding::sampledTexture(
                5, QRhiShaderResourceBinding::FragmentStage,
                m_defaultNormalTexture, m_diffuseSampler),
            QRhiShaderResourceBinding::sampledTexture(
                6, QRhiShaderResourceBinding::FragmentStage,
                m_defaultMetalRoughTexture, m_diffuseSampler),
            QRhiShaderResourceBinding::sampledTexture(
                7, QRhiShaderResourceBinding::FragmentStage,
                m_iblTexture ? m_iblTexture : m_envFallbackTexture,
                m_envSampler),
            QRhiShaderResourceBinding::uniformBuffer(
                8, QRhiShaderResourceBinding::FragmentStage,
                m_envUBO, 0,
                sizeof(EnvironmentUBOData)),
    });
    m_pbrSrb->create();

    PipelineDesc pbrDesc;
    pbrDesc.vertShader = ":/shaders/pbr.vert.qsb";
    pbrDesc.fragShader = ":/shaders/pbr.frag.qsb";
    pbrDesc.layout = meshInputLayout();
    pbrDesc.srb = m_pbrSrb;
    m_pbrPipeline = createPipeline(pbrDesc);

    PipelineDesc pbrBlendDesc = pbrDesc;
    pbrBlendDesc.blending = true;
    pbrBlendDesc.depthWrite = false;
    m_pbrBlendPipeline = createPipeline(pbrBlendDesc);

    // ── 法线线段 ────────────────────────────────────────────
    m_normalLinesSrb = m_rhi->newShaderResourceBindings();
    m_normalLinesSrb->setBindings({
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
            0, QRhiShaderResourceBinding::VertexStage, m_frameUBO, sizeof(FrameUBOData)),
        QRhiShaderResourceBinding::uniformBuffer(
            2, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage,
            m_normalUBO),
    });
    m_normalLinesSrb->create();

    PipelineDesc normalLinesDesc;
    normalLinesDesc.vertShader = ":/shaders/normal_lines.vert.qsb";
    normalLinesDesc.fragShader = ":/shaders/normal_lines.frag.qsb";
    normalLinesDesc.layout = lineInputLayout();
    normalLinesDesc.srb = m_normalLinesSrb;
    normalLinesDesc.topology = QRhiGraphicsPipeline::Lines;
    normalLinesDesc.depthWrite = false;
    normalLinesDesc.depthOp = QRhiGraphicsPipeline::LessOrEqual;
    normalLinesDesc.cull = QRhiGraphicsPipeline::None;
    m_normalLinesPipeline = createPipeline(normalLinesDesc);

    // ── 坐标轴 / 网格 ───────────────────────────────────────
    m_axisSrb = m_rhi->newShaderResourceBindings();
    m_axisSrb->setBindings({
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
            0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage,
            m_frameUBO, sizeof(FrameUBOData)),
    });
    m_axisSrb->create();

    PipelineDesc axisDesc;
    axisDesc.vertShader = ":/shaders/axis.vert.qsb";
    axisDesc.fragShader = ":/shaders/axis.frag.qsb";
    axisDesc.layout = colorVertexInputLayout();
    axisDesc.srb = m_axisSrb;
    axisDesc.topology = QRhiGraphicsPipeline::Lines;
    axisDesc.depthWrite = false;
    axisDesc.depthOp = QRhiGraphicsPipeline::LessOrEqual;
    axisDesc.cull = QRhiGraphicsPipeline::None;
    m_axisPipeline = createPipeline(axisDesc);

    // ── 阴影（按需创建，见 buildShadowPipelines）──────────────
    buildShadowPipelines();

    // ── 天空盒 ──────────────────────────────────────────────
    m_skyboxSrb = m_rhi->newShaderResourceBindings();
    m_skyboxSrb->setBindings({
        QRhiShaderResourceBinding::uniformBuffer(0, QRhiShaderResourceBinding::VertexStage,
                                                 m_skyboxUBO),
        QRhiShaderResourceBinding::sampledTexture(
            1, QRhiShaderResourceBinding::FragmentStage,
            m_envTexture ? m_envTexture : m_envFallbackTexture, m_envSampler),
        QRhiShaderResourceBinding::uniformBuffer(
            2, QRhiShaderResourceBinding::FragmentStage, m_envUBO, 0,
            sizeof(EnvironmentUBOData)),
    });
    m_skyboxSrb->create();

    PipelineDesc skyboxDesc;
    skyboxDesc.vertShader = ":/shaders/skybox.vert.qsb";
    skyboxDesc.fragShader = ":/shaders/skybox.frag.qsb";
    skyboxDesc.layout = skyboxInputLayout();
    skyboxDesc.srb = m_skyboxSrb;
    skyboxDesc.depthWrite = false;
    skyboxDesc.depthOp = QRhiGraphicsPipeline::LessOrEqual;
    skyboxDesc.cull = QRhiGraphicsPipeline::None;
    m_skyboxPipeline = createPipeline(skyboxDesc);

    // ── 选择高亮 ────────────────────────────────────────────
    m_selectionSrb = m_rhi->newShaderResourceBindings();
    m_selectionSrb->setBindings({
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
            0, QRhiShaderResourceBinding::VertexStage, m_frameUBO, sizeof(FrameUBOData)),
        QRhiShaderResourceBinding::uniformBuffer(1, QRhiShaderResourceBinding::FragmentStage,
                                                 m_selectionUBO),
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
            4, QRhiShaderResourceBinding::VertexStage, m_skinUBO,
            sizeof(SkinUBOData)),
    });
    m_selectionSrb->create();

    PipelineDesc selectionDesc;
    selectionDesc.vertShader = ":/shaders/selection.vert.qsb";
    selectionDesc.fragShader = ":/shaders/selection.frag.qsb";
    selectionDesc.layout = meshInputLayout();
    selectionDesc.srb = m_selectionSrb;
    selectionDesc.depthWrite = false;
    selectionDesc.depthOp = QRhiGraphicsPipeline::LessOrEqual;
    selectionDesc.cull = QRhiGraphicsPipeline::None;
    m_selectionPipeline = createPipeline(selectionDesc);

    // ── 裁剪平面 ────────────────────────────────────────────
    m_clippedSrb = m_rhi->newShaderResourceBindings();
    m_clippedSrb->setBindings({
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
            0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage,
            m_frameUBO, sizeof(FrameUBOData)),
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(1, QRhiShaderResourceBinding::FragmentStage, m_materialUBO, sizeof(MaterialUBOData)),
            QRhiShaderResourceBinding::sampledTexture(3, QRhiShaderResourceBinding::FragmentStage, m_diffuseTexture, m_diffuseSampler),
            QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
                4, QRhiShaderResourceBinding::VertexStage, m_skinUBO,
                sizeof(SkinUBOData)),
            QRhiShaderResourceBinding::sampledTexture(
                5, QRhiShaderResourceBinding::FragmentStage,
                m_defaultNormalTexture, m_diffuseSampler),
            QRhiShaderResourceBinding::sampledTexture(
                6, QRhiShaderResourceBinding::FragmentStage,
                m_defaultMetalRoughTexture, m_diffuseSampler),
            QRhiShaderResourceBinding::sampledTexture(
                7, QRhiShaderResourceBinding::FragmentStage,
                m_iblTexture ? m_iblTexture : m_envFallbackTexture,
                m_envSampler),
            QRhiShaderResourceBinding::uniformBuffer(
                8, QRhiShaderResourceBinding::FragmentStage,
                m_envUBO, 0,
                sizeof(EnvironmentUBOData)),
        QRhiShaderResourceBinding::uniformBuffer(2, QRhiShaderResourceBinding::FragmentStage,
                                                 m_clipUBO),
    });
    m_clippedSrb->create();

    PipelineDesc clippedDesc;
    clippedDesc.vertShader = ":/shaders/clipped_mesh.vert.qsb";
    clippedDesc.fragShader = ":/shaders/clipped_mesh.frag.qsb";
    clippedDesc.layout = meshInputLayout();
    clippedDesc.srb = m_clippedSrb;
    clippedDesc.cull = QRhiGraphicsPipeline::None;
    m_clippedPipeline = createPipeline(clippedDesc);

    PipelineDesc clippedBlendDesc = clippedDesc;
    clippedBlendDesc.blending = true;
    clippedBlendDesc.depthWrite = false;
    m_clippedBlendPipeline = createPipeline(clippedBlendDesc);

    // ── 剖面封盖 ────────────────────────────────────────────
    m_capSrb = m_rhi->newShaderResourceBindings();
    m_capSrb->setBindings({
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
            0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage,
            m_frameUBO, sizeof(FrameUBOData)),
    });
    m_capSrb->create();

    QRhiVertexInputLayout capLayout;
    capLayout.setBindings({{3 * sizeof(float)}});
    capLayout.setAttributes({{0, 0, QRhiVertexInputAttribute::Float3, 0}});

    PipelineDesc capDesc;
    capDesc.vertShader = ":/shaders/cap.vert.qsb";
    capDesc.fragShader = ":/shaders/cap.frag.qsb";
    capDesc.layout = capLayout;
    capDesc.srb = m_capSrb;
    capDesc.cull = QRhiGraphicsPipeline::None;
    m_capPipeline = createPipeline(capDesc);

    // ── 3D 轴标签 ───────────────────────────────────────────
    m_labelSrb = m_rhi->newShaderResourceBindings();
    m_labelSrb->setBindings({
        QRhiShaderResourceBinding::uniformBufferWithDynamicOffset(
            0, QRhiShaderResourceBinding::VertexStage | QRhiShaderResourceBinding::FragmentStage,
            m_frameUBO, sizeof(FrameUBOData)),
        QRhiShaderResourceBinding::sampledTexture(1, QRhiShaderResourceBinding::FragmentStage,
                                                  m_labelTexture, m_labelSampler),
    });
    m_labelSrb->create();

    QRhiVertexInputLayout labelLayout;
    labelLayout.setBindings({{sizeof(LabelVertex)}});
    labelLayout.setAttributes({
        {0, 0, QRhiVertexInputAttribute::Float3, 0},
        {0, 1, QRhiVertexInputAttribute::Float2, 12},
        {0, 2, QRhiVertexInputAttribute::Float2, 20},
        {0, 3, QRhiVertexInputAttribute::Float3, 28},
        {0, 4, QRhiVertexInputAttribute::Float, 40},
    });

    PipelineDesc labelDesc;
    labelDesc.vertShader = ":/shaders/text3d.vert.qsb";
    labelDesc.fragShader = ":/shaders/text3d.frag.qsb";
    labelDesc.layout = labelLayout;
    labelDesc.srb = m_labelSrb;
    labelDesc.depthWrite = false;
    labelDesc.depthOp = QRhiGraphicsPipeline::LessOrEqual;
    labelDesc.cull = QRhiGraphicsPipeline::None;
    m_labelPipeline = createPipeline(labelDesc);

    createPostResources();
}

void RhiRenderer::destroyPipelines() {
    delete m_bgPipeline; m_bgPipeline = nullptr;
    delete m_bgSrb; m_bgSrb = nullptr;
    delete m_phongPipeline; m_phongPipeline = nullptr;
    delete m_phongSrb; m_phongSrb = nullptr;
    delete m_wireframePipeline; m_wireframePipeline = nullptr;
    delete m_wireOverlayPipeline; m_wireOverlayPipeline = nullptr;
    delete m_wireframeSrb; m_wireframeSrb = nullptr;
    delete m_normalsPipeline; m_normalsPipeline = nullptr;
    delete m_normalsSrb; m_normalsSrb = nullptr;
    delete m_flatPipeline; m_flatPipeline = nullptr;
    delete m_flatSrb; m_flatSrb = nullptr;
    delete m_pbrPipeline; m_pbrPipeline = nullptr;
    delete m_phongBlendPipeline; m_phongBlendPipeline = nullptr;
    delete m_flatBlendPipeline; m_flatBlendPipeline = nullptr;
    delete m_pbrBlendPipeline; m_pbrBlendPipeline = nullptr;
    delete m_shadowedPhongBlendPipeline; m_shadowedPhongBlendPipeline = nullptr;
    delete m_clippedBlendPipeline; m_clippedBlendPipeline = nullptr;
    delete m_pbrSrb; m_pbrSrb = nullptr;
    delete m_normalLinesPipeline; m_normalLinesPipeline = nullptr;
    delete m_normalLinesSrb; m_normalLinesSrb = nullptr;
    delete m_axisPipeline; m_axisPipeline = nullptr;
    delete m_axisSrb; m_axisSrb = nullptr;
    destroyShadowPipelines();
    delete m_skyboxPipeline; m_skyboxPipeline = nullptr;
    delete m_skyboxSrb; m_skyboxSrb = nullptr;
    delete m_selectionPipeline; m_selectionPipeline = nullptr;
    delete m_selectionSrb; m_selectionSrb = nullptr;
    delete m_clippedPipeline; m_clippedPipeline = nullptr;
    delete m_clippedSrb; m_clippedSrb = nullptr;
    delete m_capPipeline; m_capPipeline = nullptr;
    delete m_capSrb; m_capSrb = nullptr;
    delete m_labelPipeline; m_labelPipeline = nullptr;
    delete m_labelSrb; m_labelSrb = nullptr;
    delete m_postPipeline; m_postPipeline = nullptr;
    delete m_postSrb; m_postSrb = nullptr;
}

void RhiRenderer::setRenderMode(int mode) {
    if (mode < 0 || mode > 11) {
        return;
    }
    m_renderMode = static_cast<RenderMode>(mode);
}

void RhiRenderer::setDisplayStyle(int style) {
    if (style < 0 || style > 3) {
        return;
    }
    m_displayStyle = static_cast<DisplayStyle>(style);
}

void RhiRenderer::setMultiView(bool enabled) {
    m_multiView = enabled;
}

void RhiRenderer::setAxisVisible(bool visible) {
    m_axisVisible = visible;
}

void RhiRenderer::setGridVisible(bool visible) {
    m_gridVisible = visible;
}

void RhiRenderer::setBackgroundColors(const QVector3D& topColor,
                                      const QVector3D& botColor) {
    m_bgTopColor = topColor;
    m_bgBotColor = botColor;
}

void RhiRenderer::setNormalLength(float length) {
    m_normalLength = qBound(0.0001f, length, 1.0e6f);
}

void RhiRenderer::setClipPlane(const QVector4D& plane) {
    m_clipPlane = plane;
    m_capDirty = true;
}

void RhiRenderer::resetMeshUploadFlag() {
    m_meshesUploaded = false;
    m_axisDirty = true;
    m_capDirty = true;
}

void RhiRenderer::updateSceneBounds(const QVector<RhiMesh*>& meshes) {
    BoundingBox bbox;
    for (const RhiMesh* mesh : meshes) {
        if (mesh) {
            bbox.expand(mesh->cpuMesh().bbox);
        }
    }
    if (bbox.isEmpty()) {
        m_sceneCenter = QVector3D(0, 0, 0);
        m_sceneRadius = 1.0f;
        m_sceneMin = QVector3D(-1, -1, -1);
    } else {
        m_sceneCenter = bbox.center();
        m_sceneRadius = qMax(bbox.radius(), 0.001f);
        m_sceneMin = bbox.min();
    }
}

void RhiRenderer::uploadMeshes(QRhiCommandBuffer* cb,
                               const QVector<RhiMesh*>& meshes) {
    if (meshes.isEmpty()) {
        return;
    }

    if (!m_meshesUploaded) {
        auto* batch = m_rhi->nextResourceUpdateBatch();
        for (RhiMesh* mesh : meshes) {
            if (!mesh) {
                continue;
            }
            mesh->setRhi(m_rhi);
            mesh->setBufferPool(&m_bufferPool);
            mesh->upload(batch);
        }
        // 逐对象贴图：把每个网格自带的漫反射贴图建到独立槽位（同内容复用）
        rebuildTextureSlots(batch, meshes);
        cb->resourceUpdate(batch);
        m_meshesUploaded = true;
        m_axisDirty = true;
    }

    updateSceneBounds(meshes);
}

void RhiRenderer::uploadAxisGrid(QRhiResourceUpdateBatch* batch) {
    QVector<AxisVertex> grid;
    QVector<AxisVertex> axis;

    const float extent = qMax(m_sceneRadius * 2.0f, 1.0f);
    const int divisions = 10;
    const float step = (extent * 2.0f) / float(divisions);
    const float y = m_sceneMin.y() - 0.001f;
    const QVector3D gridColor(0.35f, 0.35f, 0.38f);

    for (int i = 0; i <= divisions; ++i) {
        const float x = -extent + float(i) * step;
        grid.append({{x, y, -extent}, gridColor});
        grid.append({{x, y, extent}, gridColor});
        const float z = -extent + float(i) * step;
        grid.append({{-extent, y, z}, gridColor});
        grid.append({{extent, y, z}, gridColor});
    }

    const float axisLength = qMax(m_sceneRadius * 1.05f, 1.0f);
    axis.append({{0, 0, 0}, {0.9f, 0.25f, 0.25f}});
    axis.append({{axisLength, 0, 0}, {0.9f, 0.25f, 0.25f}});
    axis.append({{0, 0, 0}, {0.3f, 0.85f, 0.35f}});
    axis.append({{0, axisLength, 0}, {0.3f, 0.85f, 0.35f}});
    axis.append({{0, 0, 0}, {0.3f, 0.55f, 0.95f}});
    axis.append({{0, 0, axisLength}, {0.3f, 0.55f, 0.95f}});

    m_axisVertexCount = axis.size();
    m_gridVertexCount = grid.size();

    delete m_gridVBuf;
    m_gridVBuf = m_rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer,
                                  quint32(grid.size() * sizeof(AxisVertex)));
    m_gridVBuf->create();
    batch->uploadStaticBuffer(m_gridVBuf, grid.constData());

    delete m_axisVBuf;
    m_axisVBuf = m_rhi->newBuffer(QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer,
                                  quint32(axis.size() * sizeof(AxisVertex)));
    m_axisVBuf->create();
    batch->uploadStaticBuffer(m_axisVBuf, axis.constData());

    // 轴末端的 X/Y/Z 文字标签（公告板四边形）
    QVector<LabelVertex> labels;
    const float labelScale = qMax(m_sceneRadius * 0.12f, 0.15f);

    auto addLabel = [&labels, labelScale](const QVector3D& center, int cell,
                                          const QVector3D& color) {
        const float u0 = float(cell) / 3.0f;
        const float u1 = float(cell + 1) / 3.0f;
        const QVector2D corners[4] = {
            {-0.5f, -0.5f}, {0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, 0.5f}};
        const QVector2D uvs[4] = {
            {u0, 1}, {u1, 1}, {u1, 0}, {u0, 0}};
        const int order[6] = {0, 1, 2, 0, 2, 3};
        for (int i : order) {
            labels.append({center, corners[i], uvs[i], color, labelScale});
        }
    };

    addLabel({axisLength, 0, 0}, 0, {0.9f, 0.3f, 0.3f});
    addLabel({0, axisLength, 0}, 1, {0.3f, 0.85f, 0.35f});
    addLabel({0, 0, axisLength}, 2, {0.35f, 0.55f, 0.95f});

    delete m_labelVBuf;
    m_labelVBuf = m_rhi->newBuffer(
        QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer,
        quint32(labels.size() * sizeof(LabelVertex)));
    m_labelVBuf->create();
    batch->uploadStaticBuffer(m_labelVBuf, labels.constData());
    m_labelVertexCount = labels.size();

    m_axisVertexCount = axis.size();
    m_axisDirty = false;
}

void RhiRenderer::drawAxisGrid(QRhiCommandBuffer* cb, int slot) {
    if (!m_axisPipeline || (!m_axisVisible && !m_gridVisible)) {
        return;
    }

    const auto offset = frameOffset(slot);
    cb->setGraphicsPipeline(m_axisPipeline);
    cb->setShaderResources(m_axisSrb, 1, &offset);

    if (m_gridVisible && m_gridVBuf && m_gridVertexCount > 0) {
        const QRhiCommandBuffer::VertexInput binding(m_gridVBuf, 0);
        cb->setVertexInput(0, 1, &binding);
        cb->draw(m_gridVertexCount);
    }
    if (m_axisVisible && m_axisVBuf && m_axisVertexCount > 0) {
        const QRhiCommandBuffer::VertexInput binding(m_axisVBuf, 0);
        cb->setVertexInput(0, 1, &binding);
        cb->draw(m_axisVertexCount);
    }
}

void RhiRenderer::rebuildCapGeometry(const QVector<RhiMesh*>& meshes) {
    m_capVerts.clear();

    QVector3D normal(m_clipPlane.x(), m_clipPlane.y(), m_clipPlane.z());
    const float length = normal.length();
    if (length < 1e-8f) {
        m_capVertexCount = 0;
        return;
    }
    normal /= length;
    const float planeD = m_clipPlane.w() / length;

    QVector3D u = QVector3D::crossProduct(
        normal, qAbs(normal.y()) > 0.9f ? QVector3D(1, 0, 0) : QVector3D(0, 1, 0));
    if (u.lengthSquared() < 1e-8f) {
        u = QVector3D::crossProduct(normal, QVector3D(0, 0, 1));
    }
    u.normalize();
    const QVector3D v = QVector3D::crossProduct(normal, u).normalized();

    for (RhiMesh* mesh : meshes) {
        if (!mesh || !mesh->isVisible()) {
            continue;
        }
        // GPU 蒙皮：封盖几何需要当前姿态的 CPU 顶点
        if (mesh->isSkinned()) {
            mesh->syncCpuSkinFromBones();
        }
        const CpuMesh& cpu = mesh->cpuMesh();
        QVector<QVector3D> points;

        auto addEdge = [&points, &normal, planeD](const QVector3D& a,
                                                  const QVector3D& b,
                                                  float da, float db) {
            if ((da > 0.0f) == (db > 0.0f)) {
                return;
            }
            const float denom = da - db;
            if (qAbs(denom) < 1e-8f) {
                return;
            }
            const float t = da / denom;
            points.append(a + (b - a) * t);
        };

        for (int i = 0; i + 2 < cpu.indices.size(); i += 3) {
            const QVector3D& a = cpu.vertices[cpu.indices[i]].position;
            const QVector3D& b = cpu.vertices[cpu.indices[i + 1]].position;
            const QVector3D& c = cpu.vertices[cpu.indices[i + 2]].position;
            const float da = QVector3D::dotProduct(normal, a) + planeD;
            const float db = QVector3D::dotProduct(normal, b) + planeD;
            const float dc = QVector3D::dotProduct(normal, c) + planeD;

            addEdge(a, b, da, db);
            addEdge(b, c, db, dc);
            addEdge(c, a, dc, da);
        }

        if (points.size() < 3) {
            continue;
        }

        QVector3D centroid;
        for (const QVector3D& p : points) {
            centroid += p;
        }
        centroid /= float(points.size());

        std::sort(points.begin(), points.end(),
                  [&centroid, &u, &v](const QVector3D& a, const QVector3D& b) {
                      const QVector3D da = a - centroid;
                      const QVector3D db = b - centroid;
                      return qAtan2(QVector3D::dotProduct(da, v),
                                    QVector3D::dotProduct(da, u)) <
                             qAtan2(QVector3D::dotProduct(db, v),
                                    QVector3D::dotProduct(db, u));
                  });

        for (int i = 0; i < points.size(); ++i) {
            m_capVerts.append(centroid);
            m_capVerts.append(points[i]);
            m_capVerts.append(points[(i + 1) % points.size()]);
        }
    }

    m_capVertexCount = m_capVerts.size();
}

void RhiRenderer::uploadCapGeometry(QRhiResourceUpdateBatch* batch) {
    delete m_capVBuf;
    m_capVBuf = nullptr;

    if (m_capVertexCount > 0) {
        m_capVBuf = m_rhi->newBuffer(
            QRhiBuffer::Immutable, QRhiBuffer::VertexBuffer,
            quint32(m_capVertexCount * sizeof(QVector3D)));
        m_capVBuf->create();
        batch->uploadStaticBuffer(m_capVBuf, m_capVerts.constData());
    }
    m_capDirty = false;
}

void RhiRenderer::drawCap(QRhiCommandBuffer* cb, int slot) {
    if (!m_capPipeline || !m_capVBuf || m_capVertexCount <= 0) {
        return;
    }
    cb->setGraphicsPipeline(m_capPipeline);
    const auto offset = frameOffset(slot);
    cb->setShaderResources(m_capSrb, 1, &offset);
    const QRhiCommandBuffer::VertexInput binding(m_capVBuf, 0);
    cb->setVertexInput(0, 1, &binding);
    cb->draw(m_capVertexCount);
}

void RhiRenderer::drawAxisLabels(QRhiCommandBuffer* cb, int slot) {
    if (!m_axisVisible || !m_labelPipeline || !m_labelVBuf ||
        m_labelVertexCount <= 0) {
        return;
    }
    cb->setGraphicsPipeline(m_labelPipeline);
    const auto offset = frameOffset(slot);
    cb->setShaderResources(m_labelSrb, 1, &offset);
    const QRhiCommandBuffer::VertexInput binding(m_labelVBuf, 0);
    cb->setVertexInput(0, 1, &binding);
    cb->draw(m_labelVertexCount);
}

void RhiRenderer::beginSlot(int slot) {
    m_currentSlot = qBound(0, slot, 3);
    m_frustum = Frustum::fromMatrix(m_slotViewProj[m_currentSlot]);
    m_frustumValid = m_cullEnabled;
}

bool RhiRenderer::isMeshCulled(const RhiMesh* mesh) const {
    if (!mesh || !mesh->isVisible()) {
        return true;
    }
    if (!m_frustumValid) {
        return false;
    }
    return !m_frustum.intersectsSphere(mesh->boundingCenter(),
                                       mesh->boundingRadius());
}

int RhiRenderer::lodLevelFor(const RhiMesh* mesh) const {
    if (!m_lodEnabled || !mesh) {
        return 0;
    }

    // 投影半径（相对屏幕高度）：radius / (dist * tan(fov/2))
    const float dist = qMax(
        (mesh->boundingCenter() - m_slotEye[m_currentSlot]).length(), 1e-4f);
    const float scale = qMax(m_slotProjScale[m_currentSlot], 1e-4f);
    const float projected = mesh->boundingRadius() / dist / scale;

    if (projected < 0.05f && mesh->lodIndexCount(2) > 0) {
        return 2;
    }
    if (projected < 0.14f && mesh->lodIndexCount(1) > 0) {
        return 1;
    }
    return 0;
}

void RhiRenderer::drawMeshesIndexed(QRhiCommandBuffer* cb,
                                    const QVector<RhiMesh*>& meshes,
                                    QRhiShaderResourceBindings* srb, int slot,
                                    bool useMaterial,
                                    QRhiGraphicsPipeline* blendPipeline) {
    if (!srb) {
        return;
    }

    beginSlot(slot);

    int lastMaterialSlot = -1;
    int lastSkinSlot = -1;
    QRhiShaderResourceBindings* lastSrb = nullptr;

    auto drawOne = [&](int i) {
        RhiMesh* mesh = meshes[i];
        const int skinSlot = m_meshSkinSlot.value(i, 0);

        // 逐对象贴图：换了贴图槽就要换 SRB（其余绑定与动态偏移完全一致）
        QRhiShaderResourceBindings* meshSrb =
            useMaterial ? srbForMesh(srb, i) : srb;

        if (useMaterial) {
            const int materialSlot = m_meshMaterialSlot.value(i, i);
            if (meshSrb != lastSrb || materialSlot != lastMaterialSlot ||
                skinSlot != lastSkinSlot) {
                const QRhiCommandBuffer::DynamicOffset offsets[3] = {
                    frameOffset(slot), materialOffset(materialSlot),
                    skinOffset(skinSlot)};
                cb->setShaderResources(meshSrb, 3, offsets);
                lastSrb = meshSrb;
                lastMaterialSlot = materialSlot;
                lastSkinSlot = skinSlot;
                ++m_stats.materialBatches;
            }
        } else {
            const QRhiCommandBuffer::DynamicOffset offsets[2] = {
                frameOffset(slot), skinOffset(skinSlot)};
            cb->setShaderResources(srb, 2, offsets);
        }

        const int lod = lodLevelFor(mesh);
        QRhiBuffer* indexBuffer = mesh->indexBuffer();
        int indexCount = mesh->indexCount();
        if (lod > 0 && mesh->lodIndexBuffer(lod)) {
            indexBuffer = mesh->lodIndexBuffer(lod);
            indexCount = mesh->lodIndexCount(lod);
        }

        if (indexCount <= 0) {
            return;
        }

        const QRhiCommandBuffer::VertexInput bindings[2] = {
            {mesh->vertexBuffer(), 0},
            {mesh->skinVertexBuffer(), 0},
        };
        cb->setVertexInput(0, 2, bindings, indexBuffer, 0,
                           QRhiCommandBuffer::IndexUInt32);
        cb->drawIndexed(indexCount);

        ++m_stats.drawn;
        ++m_stats.drawCalls;
        m_stats.triangles += indexCount / 3;
        if (lod == 0) {
            ++m_stats.lod0;
        } else if (lod == 1) {
            ++m_stats.lod1;
        } else {
            ++m_stats.lod2;
        }
    };

    // 第一阶段：不透明与遮罩对象
    QVector<int> blended;
    for (int i = 0; i < meshes.size(); ++i) {
        RhiMesh* mesh = meshes[i];
        if (isMeshCulled(mesh) || !mesh->vertexBuffer() ||
            !mesh->indexBuffer()) {
            ++m_stats.culled;
            continue;
        }
        if (useMaterial && blendPipeline && m_meshBlended.value(i, false)) {
            blended.append(i);
            continue;
        }
        drawOne(i);
    }

    // 第二阶段：混合对象，按距离由远到近绘制（关闭深度写入避免自遮挡）
    if (blended.isEmpty() || !blendPipeline) {
        return;
    }

    const QVector3D eye = m_slotEye[m_currentSlot];
    std::sort(blended.begin(), blended.end(), [&](int a, int b) {
        const float da =
            (meshes[a]->boundingCenter() - eye).lengthSquared();
        const float db =
            (meshes[b]->boundingCenter() - eye).lengthSquared();
        return da > db;
    });

    cb->setGraphicsPipeline(blendPipeline);
    lastSrb = nullptr;
    lastMaterialSlot = -1;
    lastSkinSlot = -1;
    for (int i : blended) {
        drawOne(i);
    }
}

void RhiRenderer::drawWireframe(QRhiCommandBuffer* cb,
                                const QVector<RhiMesh*>& meshes,
                                QRhiShaderResourceBindings* srb, int slot) {
    if (!srb) {
        return;
    }
    beginSlot(slot);

    for (int i = 0; i < meshes.size(); ++i) {
        RhiMesh* mesh = meshes[i];
        if (!mesh || isMeshCulled(mesh) || !mesh->vertexBuffer() ||
            !mesh->lineIndexBuffer()) {
            if (mesh && mesh->isVisible()) {
                ++m_stats.culled;
            }
            continue;
        }

        const QRhiCommandBuffer::DynamicOffset offsets[2] = {
            frameOffset(slot), skinOffset(m_meshSkinSlot.value(i, 0))};
        cb->setShaderResources(srb, 2, offsets);

        const QRhiCommandBuffer::VertexInput bindings[2] = {
            {mesh->vertexBuffer(), 0},
            {mesh->skinVertexBuffer(), 0},
        };
        cb->setVertexInput(0, 2, bindings, mesh->lineIndexBuffer(), 0,
                           QRhiCommandBuffer::IndexUInt32);
        cb->drawIndexed(mesh->lineIndexCount());
        ++m_stats.drawn;
        ++m_stats.drawCalls;
    }
}

void RhiRenderer::drawNormalLines(QRhiCommandBuffer* cb,
                                  const QVector<RhiMesh*>& meshes,
                                  bool faceNormals,
                                  QRhiShaderResourceBindings* srb, int slot) {
    if (!srb) {
        return;
    }
    beginSlot(slot);
    const auto offset = frameOffset(slot);
    cb->setShaderResources(srb, 1, &offset);

    for (RhiMesh* mesh : meshes) {
        if (isMeshCulled(mesh)) {
            continue;
        }
        QRhiBuffer* buffer = faceNormals ? mesh->faceNormalBuffer()
                                         : mesh->vertexNormalBuffer();
        const int count = faceNormals ? mesh->faceNormalVertexCount()
                                      : mesh->vertexNormalVertexCount();
        if (!buffer || count <= 0) {
            continue;
        }
        const QRhiCommandBuffer::VertexInput binding(buffer, 0);
        cb->setVertexInput(0, 1, &binding);
        cb->draw(count);
        ++m_stats.drawCalls;
    }
}

void RhiRenderer::drawBackground(QRhiCommandBuffer* cb) {
    if (!m_bgPipeline || !m_bgVBuf) {
        return;
    }
    cb->setGraphicsPipeline(m_bgPipeline);
    cb->setShaderResources(m_bgSrb);
    // 先管线后视口：Vulkan 后端借此同步动态 scissor（见 renderShadowPass）
    const QSize targetSize = m_rt->pixelSize();
    cb->setViewport({0, 0, float(targetSize.width()),
                     float(targetSize.height())});
    const QRhiCommandBuffer::VertexInput binding(m_bgVBuf, 0);
    cb->setVertexInput(0, 1, &binding);
    cb->draw(6);
}

void RhiRenderer::drawSkybox(QRhiCommandBuffer* cb) {
    if (!m_skyboxPipeline || !m_skyboxVBuf) {
        return;
    }
    cb->setGraphicsPipeline(m_skyboxPipeline);
    cb->setShaderResources(m_skyboxSrb);
    // 先管线后视口：同步 Vulkan 动态 scissor
    const QSize targetSize = m_rt->pixelSize();
    cb->setViewport({0, 0, float(targetSize.width()),
                     float(targetSize.height())});
    const QRhiCommandBuffer::VertexInput binding(m_skyboxVBuf, 0);
    cb->setVertexInput(0, 1, &binding);
    cb->draw(36);
}

void RhiRenderer::drawSurface(QRhiCommandBuffer* cb,
                              const QVector<RhiMesh*>& meshes, int slot) {
    const bool usePbr = (m_displayStyle == DisplayStyle::Realistic) && m_pbrPipeline;
    QRhiGraphicsPipeline* pipeline = usePbr ? m_pbrPipeline : m_phongPipeline;
    QRhiShaderResourceBindings* srb = usePbr ? m_pbrSrb : m_phongSrb;
    if (!pipeline || !srb) {
        return;
    }
    cb->setGraphicsPipeline(pipeline);
    drawMeshesIndexed(cb, meshes, srb, slot, true,
                      usePbr ? m_pbrBlendPipeline : m_phongBlendPipeline);
}

void RhiRenderer::drawWireOverlay(QRhiCommandBuffer* cb,
                                  const QVector<RhiMesh*>& meshes, int slot) {
    if (!m_wireOverlayPipeline || !m_wireframeSrb) {
        return;
    }
    cb->setGraphicsPipeline(m_wireOverlayPipeline);
    drawWireframe(cb, meshes, m_wireframeSrb, slot);
}

FrameUBOData RhiRenderer::makeFrameData(const Camera& cam,
                                        const QVector<Light>& lights,
                                        float aspect,
                                        const QMatrix4x4& lightSpace0,
                                        const QMatrix4x4& bias0,
                                        const QMatrix4x4& lightSpace1,
                                        const QMatrix4x4& bias1,
                                        float splitDistance) const {
    FrameUBOData data{};

    const QMatrix4x4 model;
    const QMatrix4x4 view = cam.viewMatrix();
    const QMatrix4x4 proj =
        m_rhi->clipSpaceCorrMatrix() * cam.projectionMatrix(aspect);
    const QMatrix4x4 normalMat = (view * model).inverted().transposed();

    copyMatrix(data.model, model);
    copyMatrix(data.view, view);
    copyMatrix(data.projection, proj);
    copyMatrix(data.normalMatrix, normalMat);
    copyMatrix(data.lightSpace, lightSpace0);
    copyMatrix(data.shadowBias, bias0);
    copyMatrix(data.lightSpaceCascade1, lightSpace1);
    copyMatrix(data.shadowBiasCascade1, bias1);

    data.shadowParams[0] = splitDistance;
    data.shadowParams[1] =
        m_shadowSoftness * (float(m_shadowResolution) / 2048.0f);
    data.shadowParams[2] = m_shadowDebug ? 1.0f : 0.0f;
    data.shadowParams[3] = splitDistance > 0.0f ? 1.0f : 0.0f;

    data.viewPos[0] = cam.position().x();
    data.viewPos[1] = cam.position().y();
    data.viewPos[2] = cam.position().z();

    const int count = qMin(int(lights.size()), int(FrameUBOData::kMaxLights));
    data.lightCount = float(count);

    // 旧版单光字段：取第一盏灯，保证未改造的着色器（cap/text3d 等）行为不变
    if (count > 0) {
        data.lightPos[0] = lights[0].position.x();
        data.lightPos[1] = lights[0].position.y();
        data.lightPos[2] = lights[0].position.z();
        data.legacyLightColor[0] = lights[0].color.x();
        data.legacyLightColor[1] = lights[0].color.y();
        data.legacyLightColor[2] = lights[0].color.z();
    }
    for (int i = 0; i < count; ++i) {
        const Light& light = lights[i];
        const float type = float(int(light.type));
        const float spotInner =
            std::cos(qDegreesToRadians(qBound(0.0f, light.innerConeDegrees, 89.0f)));
        const float spotOuter =
            std::cos(qDegreesToRadians(qBound(0.0f, light.outerConeDegrees, 89.9f)));

        data.lightPosition[i][0] = light.position.x();
        data.lightPosition[i][1] = light.position.y();
        data.lightPosition[i][2] = light.position.z();
        data.lightPosition[i][3] = type;

        data.lightDirection[i][0] = light.direction.x();
        data.lightDirection[i][1] = light.direction.y();
        data.lightDirection[i][2] = light.direction.z();
        data.lightDirection[i][3] = light.intensity;

        data.lightColor[i][0] = light.color.x();
        data.lightColor[i][1] = light.color.y();
        data.lightColor[i][2] = light.color.z();
        data.lightColor[i][3] = light.range;

        data.lightSpot[i][0] = spotInner;
        data.lightSpot[i][1] = spotOuter;
        data.lightSpot[i][2] = (i == 0 && light.castShadow) ? 1.0f : 0.0f;
        data.lightSpot[i][3] = light.enabled ? 1.0f : 0.0f;
    }

    return data;
}

void RhiRenderer::renderShadowPass(QRhiCommandBuffer* cb,
                                   const QVector<RhiMesh*>& meshes,
                                   const QMatrix4x4& lightSpace0,
                                   const QMatrix4x4& bias0,
                                   const QMatrix4x4& lightSpace1,
                                   const QMatrix4x4& bias1) {
    if (!m_shadowPipeline || !m_shadowRt[0] || !m_shadowRt[1]) {
        return;
    }

    const QMatrix4x4 spaces[kShadowCascades] = {lightSpace0, lightSpace1};
    const QMatrix4x4 biases[kShadowCascades] = {bias0, bias1};

    for (int c = 0; c < kShadowCascades; ++c) {
        ShadowUBOData shadowData{};
        copyMatrix(shadowData.lightSpace, spaces[c]);
        copyMatrix(shadowData.shadowBias, biases[c]);

        auto* batch = m_rhi->nextResourceUpdateBatch();
        batch->updateDynamicBuffer(m_shadowUBO, 0, sizeof(shadowData),
                                   &shadowData);

        cb->beginPass(m_shadowRt[c], QColor(),
                      QRhiDepthStencilClearValue(1.0f, 0), batch);
        cb->setGraphicsPipeline(m_shadowPipeline);
        // 必须先绑管线再设视口：QRhi 的 Vulkan 后端只有在存在当前管线时才会
        // 同步动态 scissor，否则整个 pass 的绘制都会被裁掉（只剩清屏色）。
        const float size = float(qBound(256, m_shadowResolution, 4096));
        cb->setViewport({0, 0, size, size});
        cb->setScissor({0, 0, int(size), int(size)});

        for (int i = 0; i < meshes.size(); ++i) {
            RhiMesh* mesh = meshes[i];
            if (!mesh || !mesh->isVisible() || !mesh->vertexBuffer() ||
                !mesh->indexBuffer()) {
                continue;
            }
            const QRhiCommandBuffer::DynamicOffset offset =
                skinOffset(m_meshSkinSlot.value(i, 0));
            cb->setShaderResources(m_shadowSrb, 1, &offset);

            const QRhiCommandBuffer::VertexInput bindings[2] = {
                {mesh->vertexBuffer(), 0},
                {mesh->skinVertexBuffer(), 0},
            };
            cb->setVertexInput(0, 2, bindings, mesh->indexBuffer(), 0,
                               QRhiCommandBuffer::IndexUInt32);
            cb->drawIndexed(mesh->indexCount());
        }

        cb->endPass();
    }
}

void RhiRenderer::drawMultiView(QRhiCommandBuffer* cb,
                                const QVector<RhiMesh*>& meshes,
                                float width, float height) {
    const float halfWidth = width * 0.5f;
    const float halfHeight = height * 0.5f;

    for (int i = 0; i < 4; ++i) {
        const float x = (i % 2) * halfWidth;
        const float y = (i / 2) * halfHeight;
        cb->setViewport({x, y, halfWidth, halfHeight});
        cb->setScissor({int(x), int(y), int(halfWidth), int(halfHeight)});
        beginSlot(i);

        if (m_displayStyle == DisplayStyle::Wireframe) {
            if (m_wireframePipeline) {
                cb->setGraphicsPipeline(m_wireframePipeline);
                drawWireframe(cb, meshes, m_wireframeSrb, i);
            }
        } else {
            drawSurface(cb, meshes, i);
            if (m_displayStyle == DisplayStyle::WireShaded) {
                drawWireOverlay(cb, meshes, i);
            }
        }
        drawAxisGrid(cb, i);
        drawAxisLabels(cb, i);
    }

    cb->setViewport({0, 0, width, height});
    cb->setScissor({0, 0, int(width), int(height)});
}

void RhiRenderer::render(QRhiCommandBuffer* cb,
                         const QVector<RhiMesh*>& meshes,
                         const Camera& cam,
                         const QVector<Light>& lights,
                         const Material& mat) {
    if (!m_initialized || !m_rt) {
        return;
    }

    // D1：分别在阴影 / 主场景 / 后处理 pass 前后采样 CPU 录制耗时
    m_shadowPassMs = 0.0f;
    m_scenePassMs = 0.0f;
    m_postPassMs = 0.0f;
    QElapsedTimer passClock;

    if (m_pipelineRebuildRequested) {
        destroyPipelines();
        buildAllPipelines();
        m_pipelineRebuildRequested = false;
    }

    // 环境贴图变更（加载/清除）：重建纹理与全部绑定了环境资源的 SRB
    if (m_envDirty && m_initialized) {
        destroyPipelines();
        if (m_envEnabled) {
            createEnvironmentTexture();
            createEnvironmentIblTexture();
        } else {
            destroyEnvironmentTexture();
            destroyEnvironmentIblTexture();
        }
        buildAllPipelines();
        buildTextureSrbVariants();
        m_envDirty = false;
    }

    // 阴影贴图分辨率变更 / 按需进入阴影模式：创建或重建阴影资源与管线
    if (m_initialized && m_renderMode == RenderMode::ShadowMapping &&
        (!m_shadowTexture[0] || m_shadowDirty)) {
        destroyShadowPipelines();
        destroyShadowResources();
        createShadowResources();
        buildShadowPipelines();
        buildTextureSrbVariants();
        m_shadowDirty = false;
    } else if (m_shadowDirty && m_initialized && m_shadowTexture[0]) {
        destroyShadowPipelines();
        destroyShadowResources();
        m_shadowDirty = false;
    }

    uploadMeshes(cb, meshes);

    // 按当前渲染模式/显示风格懒创建线框边索引与法线线段缓冲
    const bool needWireframe =
        m_renderMode == RenderMode::Wireframe ||
        m_renderMode == RenderMode::SplitScreen ||
        m_displayStyle == DisplayStyle::Wireframe ||
        m_displayStyle == DisplayStyle::WireShaded;
    const bool needFaceNormals = (m_renderMode == RenderMode::FaceNormals);
    const bool needVertexNormals = (m_renderMode == RenderMode::VertexNormals);
    if (needWireframe || needFaceNormals || needVertexNormals) {
        auto* optBatch = m_rhi->nextResourceUpdateBatch();
        for (RhiMesh* mesh : meshes) {
            if (!mesh) {
                continue;
            }
            if (needWireframe) {
                mesh->ensureLineBuffer(optBatch);
            }
            if (needFaceNormals) {
                mesh->ensureNormalLineBuffer(optBatch, true);
            }
            if (needVertexNormals) {
                mesh->ensureNormalLineBuffer(optBatch, false);
            }
        }
        cb->resourceUpdate(optBatch);
    }

    m_bufferPool.beginFrame();
    m_stats = RenderStats();
    m_stats.objects = meshes.size();
    m_stats.pooledBuffers = m_bufferPool.cachedCount();

    (void)mat;   // 材质已按对象存储

    if (m_diffuseDirty && m_initialized) {
        destroyPipelines();
        createDiffuseTexture();
        buildAllPipelines();
        // 回退贴图已重建：重刷贴图槽变体，避免其继续引用旧纹理
        buildTextureSrbVariants();
        m_diffuseDirty = false;
    }

    const QSize size = m_rt->pixelSize();
    const float width = qMax(1.0f, float(size.width()));
    const float height = qMax(1.0f, float(size.height()));

    // 后处理开启时，尺寸变化需要同步重建离屏目标与场景管线
    if (isPostEnabled() && (!m_sceneRt || m_sceneSize != size)) {
        destroyPipelines();
        ensureSceneTarget(size);
        m_pipelineRp = m_sceneRp;
        buildAllPipelines();
    }

    const bool usePost = isPostEnabled() && m_sceneRt && m_postPipeline;
    QRhiRenderTarget* sceneTarget = usePost ? m_sceneRt : m_rt;

    const bool splitScreen = (m_renderMode == RenderMode::SplitScreen);
    const float aspect = splitScreen ? (width * 0.5f) / height : width / height;

    // ── 相机集合（多视图时 4 个）────────────────────────────
    const int slotCount = m_multiView ? 4 : 1;
    Camera viewCameras[4];
    int presets[4] = {6, 0, 4, 3};   // 等轴测 / 前 / 顶 / 右

    BoundingBox sceneBox;
    sceneBox.expand(m_sceneCenter - QVector3D(m_sceneRadius, m_sceneRadius, m_sceneRadius));
    sceneBox.expand(m_sceneCenter + QVector3D(m_sceneRadius, m_sceneRadius, m_sceneRadius));

    for (int i = 0; i < slotCount; ++i) {
        viewCameras[i].setAspectRatio(aspect);
        viewCameras[i].setProjectionType(cam.projectionType());
        if (m_multiView) {
            viewCameras[i].setViewPreset(presets[i], sceneBox);
        } else {
            viewCameras[i].setTarget(cam.target());
            viewCameras[i].setPosition(cam.position());
            viewCameras[i].setUp(cam.upDirection());
        }
    }

    // 记录各视口的相机状态，供视锥剔除与距离 LOD 使用
    for (int i = 0; i < 4; ++i) {
        const Camera& camera = viewCameras[i < slotCount ? i : 0];
        const QMatrix4x4 view = camera.viewMatrix();
        // 视锥剔除只依赖裁剪空间平面：这里必须用 GL 约定（-1..1 深度、
        // Y 向上）的投影，与 Frustum::fromMatrix 的提取公式配套。
        // 若把 clipSpaceCorrMatrix 乘进来（Vulkan/D3D 为 0..1 深度 + Y 翻转），
        // 提取出的近/远平面会偏移，可能把可见模型误剔。
        const QMatrix4x4 proj = camera.projectionMatrix(aspect);
        m_slotViewProj[i] = proj * view;
        m_slotEye[i] = camera.position();
        const float p11 = proj(1, 1);
        m_slotProjScale[i] = (qAbs(p11) > 1e-6f) ? 1.0f / qAbs(p11) : 0.4f;
    }

    // ── GPU 蒙皮槽位（必须在阴影 Pass 之前提交） ────────────
    m_meshSkinSlot.resize(meshes.size());
    m_meshSkinSlot.fill(0);

    {
        auto* skinBatch = m_rhi->nextResourceUpdateBatch();
        int nextSkinSlot = 1;
        SkinUBOData zeroSkin{};
        skinBatch->updateDynamicBuffer(m_skinUBO, 0, sizeof(SkinUBOData),
                                       &zeroSkin);

        for (int i = 0; i < meshes.size(); ++i) {
            RhiMesh* mesh = meshes[i];
            if (!mesh || !mesh->gpuSkinEnabled()) {
                continue;
            }
            if (nextSkinSlot >= m_skinSlots) {
                break;
            }

            const int slot = nextSkinSlot++;
            m_meshSkinSlot[i] = slot;

            SkinUBOData data{};
            const QVector<QMatrix4x4>& bones = mesh->boneMatrices();
            const int boneCount = qMin(bones.size(), 128);
            for (int b = 0; b < boneCount; ++b) {
                std::memcpy(data.bones[b], bones[b].constData(),
                            sizeof(float) * 16);
            }

            const QMatrix4x4 object = mesh->objectMatrix();
            std::memcpy(data.objectMatrix, object.constData(),
                        sizeof(float) * 16);
            const QMatrix4x4 objectNormal = object.inverted().transposed();
            std::memcpy(data.objectNormalMatrix, objectNormal.constData(),
                        sizeof(float) * 16);

            data.boneCount = boneCount;
            data.skinEnabled = boneCount > 0 ? 1 : 0;
            skinBatch->updateDynamicBuffer(
                m_skinUBO, quint32(slot * m_skinStride), sizeof(SkinUBOData),
                &data);
        }

        cb->resourceUpdate(skinBatch);
    }

    // ── 阴影矩阵（两级级联，仅主光产生阴影）──────────────────
    QMatrix4x4 lightSpace0;
    QMatrix4x4 lightSpace1;
    QMatrix4x4 shadowBias;
    float shadowSplit = 0.0f;
    if (m_renderMode == RenderMode::ShadowMapping && !m_multiView &&
        m_shadowedPhongPipeline && !lights.isEmpty()) {
        const Light& mainLight = lights.first();
        // toLight：从场景中心指向光源的方向（方向光取光照方向的反向）
        QVector3D toLight = mainLight.direction;
        if (mainLight.type == LightType::Point ||
            mainLight.type == LightType::Spot) {
            toLight = mainLight.position - m_sceneCenter;
        } else {
            toLight = -toLight;
        }
        if (toLight.lengthSquared() < 1e-8f) {
            toLight = QVector3D(0, 1, 0);
        }
        toLight.normalize();

        const float radius = qMax(m_sceneRadius, 1.0f);
        const QVector3D up =
            (qAbs(toLight.y()) > 0.99f) ? QVector3D(0, 0, 1)
                                        : QVector3D(0, 1, 0);

        auto makeCascade = [&](float eyeScale, float extentScale,
                               float farScale) {
            const QVector3D eye = m_sceneCenter + toLight * radius * eyeScale;
            QMatrix4x4 view;
            view.lookAt(eye, m_sceneCenter, up);
            QMatrix4x4 proj;
            proj.ortho(-radius * extentScale, radius * extentScale,
                       -radius * extentScale, radius * extentScale,
                       0.01f, radius * farScale);
            return m_rhi->clipSpaceCorrMatrix() * proj * view;
        };

        // 级联 0：近处高精度；级联 1：更远的覆盖范围
        lightSpace0 = makeCascade(2.6f, 1.3f, 7.0f);
        lightSpace1 = makeCascade(5.0f, 3.6f, 14.0f);
        shadowSplit = radius * 1.8f;

        shadowBias.setToIdentity();
        shadowBias(0, 0) = 0.5f;
        shadowBias(0, 3) = 0.5f;
        if (m_rhi->isClipDepthZeroToOne()) {
            shadowBias(1, 1) = m_rhi->isYUpInNDC() ? -0.5f : 0.5f;
            shadowBias(1, 3) = 0.5f;
        } else {
            shadowBias(1, 1) = 0.5f;
            shadowBias(1, 3) = 0.5f;
            shadowBias(2, 2) = 0.5f;
            shadowBias(2, 3) = 0.5f;
        }

        passClock.start();
        renderShadowPass(cb, meshes, lightSpace0, shadowBias, lightSpace1,
                         shadowBias);
        m_shadowPassMs = float(passClock.nsecsElapsed()) / 1.0e6f;
    }

    // ── 材质/背景/法线/裁剪/选择 UBO ────────────────────────
    BackgroundUBOData bgData{};
    bgData.topColor[0] = m_bgTopColor.x();
    bgData.topColor[1] = m_bgTopColor.y();
    bgData.topColor[2] = m_bgTopColor.z();
    bgData.topColor[3] = 1.0f;
    bgData.botColor[0] = m_bgBotColor.x();
    bgData.botColor[1] = m_bgBotColor.y();
    bgData.botColor[2] = m_bgBotColor.z();
    bgData.botColor[3] = 1.0f;

    NormalUBOData normalData{};
    normalData.length = m_normalLength;
    if (m_renderMode == RenderMode::FaceNormals) {
        normalData.color[0] = 1.0f;
        normalData.color[1] = 0.85f;
        normalData.color[2] = 0.2f;
    } else {
        normalData.color[0] = 0.2f;
        normalData.color[1] = 0.9f;
        normalData.color[2] = 1.0f;
    }

    ClipUBOData clipData{};
    clipData.plane[0] = m_clipPlane.x();
    clipData.plane[1] = m_clipPlane.y();
    clipData.plane[2] = m_clipPlane.z();
    clipData.plane[3] = m_clipPlane.w();

    SelectionUBOData selectionData{};
    selectionData.color[0] = 1.0f;
    selectionData.color[1] = 0.55f;
    selectionData.color[2] = 0.1f;
    selectionData.color[3] = 1.0f;

    // ── 主 Pass 资源更新 ────────────────────────────────────
    auto* updates = m_rhi->nextResourceUpdateBatch();

    for (int i = 0; i < slotCount; ++i) {
        const FrameUBOData frame =
            makeFrameData(viewCameras[i], lights, aspect, lightSpace0,
                          shadowBias, lightSpace1, shadowBias, shadowSplit);
        updates->updateDynamicBuffer(m_frameUBO, quint32(i * m_frameStride),
                                     sizeof(FrameUBOData), &frame);
    }

    // 逐对象材质：相同材质复用同一槽位，绘制时可合并状态切换（批处理）
    m_meshMaterialSlot.resize(meshes.size());
    m_meshMaterialSlot.fill(-1);

    QHash<quint64, int> materialSlotMap;
    QVector<MaterialUBOData> materialSlots;
    m_meshBlended.fill(false, meshes.size());
    for (int i = 0; i < meshes.size(); ++i) {
        if (!meshes[i]) {
            continue;
        }
        const Material& meshMaterial = meshes[i]->material();
        const bool hasNormalMap = meshHasNormalTexture(i);
        const bool hasMetalRoughMap = meshHasMetalRoughTexture(i);
        const float values[19] = {
            meshMaterial.ambient.x(), meshMaterial.ambient.y(),
            meshMaterial.ambient.z(), meshMaterial.diffuse.x(),
            meshMaterial.diffuse.y(), meshMaterial.diffuse.z(),
            meshMaterial.specular.x(), meshMaterial.specular.y(),
            meshMaterial.specular.z(), meshMaterial.shininess,
            meshMaterial.metallic, meshMaterial.roughness,
            meshMaterial.opacity, float(meshMaterial.alphaMode),
            meshMaterial.alphaCutoff, float(hasNormalMap ? 1 : 0),
            float(hasMetalRoughMap ? 1 : 0), meshMaterial.normalScale,
            meshMaterial.normalFlipY ? 1.0f : 0.0f};
        const quint64 hash =
            qHash(QByteArray(reinterpret_cast<const char*>(values),
                             sizeof(values)));

        // 混合模式的对象需要在不透明对象之后单独绘制
        m_meshBlended[i] = (meshMaterial.alphaMode == 2);

        auto it = materialSlotMap.find(hash);
        if (it != materialSlotMap.end()) {
            m_meshMaterialSlot[i] = it.value();
            continue;
        }

        if (materialSlots.size() >= m_materialSlots) {
            m_meshMaterialSlot[i] = m_materialSlots - 1;
            continue;
        }

        MaterialUBOData data{};
        data.shininess = meshMaterial.shininess;
        data.metallic = meshMaterial.metallic;
        data.roughness = meshMaterial.roughness;
        data.opacity = meshMaterial.opacity;
        data.alphaMode = float(meshMaterial.alphaMode);
        data.alphaCutoff = meshMaterial.alphaCutoff;
        data.normalMapEnabled = hasNormalMap ? 1.0f : 0.0f;
        data.normalFlipY = meshMaterial.normalFlipY ? 1.0f : 0.0f;
        data.normalScale = meshMaterial.normalScale;
        data.metalRoughMapEnabled = hasMetalRoughMap ? 1.0f : 0.0f;
        std::memcpy(data.ambient, &meshMaterial.ambient, sizeof(float) * 3);
        std::memcpy(data.diffuse, &meshMaterial.diffuse, sizeof(float) * 3);
        std::memcpy(data.specular, &meshMaterial.specular, sizeof(float) * 3);

        const int slot = materialSlots.size();
        materialSlots.append(data);
        materialSlotMap.insert(hash, slot);
        m_meshMaterialSlot[i] = slot;
    }

    for (int i = 0; i < materialSlots.size(); ++i) {
        updates->updateDynamicBuffer(m_materialUBO, quint32(i * m_materialStride),
                                     sizeof(MaterialUBOData), &materialSlots[i]);
    }

    if (m_diffuseUploadPending && m_diffuseTexture) {
        QImage image = m_diffuseImage;
        if (image.isNull()) {
            image = QImage(1, 1, QImage::Format_RGBA8888);
            image.fill(Qt::white);
        } else {
            image = image.convertToFormat(QImage::Format_RGBA8888);
        }
        updates->uploadTexture(m_diffuseTexture, image);
        m_diffuseUploadPending = false;
    }

    if (m_defaultAuxUploadPending && m_defaultNormalTexture &&
        m_defaultMetalRoughTexture) {
        QImage normalImage(1, 1, QImage::Format_RGBA8888);
        normalImage.setPixel(0, 0, qRgba(128, 128, 255, 255));
        QImage metalRoughImage(1, 1, QImage::Format_RGBA8888);
        metalRoughImage.fill(Qt::white);
        updates->uploadTexture(m_defaultNormalTexture, normalImage);
        updates->uploadTexture(m_defaultMetalRoughTexture, metalRoughImage);
        m_defaultAuxUploadPending = false;
    }

    uploadEnvironmentTexture(updates);
    uploadEnvironmentIblTexture(updates);

    EnvironmentUBOData envData{};
    envData.intensity = m_envEnabled ? m_envIntensity : 1.0f;
    envData.rotation = m_envRotation;
    envData.enabled = m_envEnabled ? 1.0f : 0.0f;
    envData.maxMip = (m_envEnabled && m_iblMipLevels > 1)
                         ? float(m_iblMipLevels - 1)
                         : 0.0f;
    updates->updateDynamicBuffer(m_envUBO, 0, sizeof(envData), &envData);

    updates->updateDynamicBuffer(m_bgUBO, 0, sizeof(bgData), &bgData);
    updates->updateDynamicBuffer(m_normalUBO, 0, sizeof(normalData), &normalData);
    updates->updateDynamicBuffer(m_clipUBO, 0, sizeof(clipData), &clipData);
    updates->updateDynamicBuffer(m_selectionUBO, 0, sizeof(selectionData), &selectionData);

    if (m_renderMode == RenderMode::Skybox || m_multiView) {
        QMatrix4x4 skyView = viewCameras[0].viewMatrix();
        skyView.setColumn(3, QVector4D(0, 0, 0, 1));
        SkyboxUBOData skyData{};
        copyMatrix(skyData.projection,
                   m_rhi->clipSpaceCorrMatrix() *
                       viewCameras[0].projectionMatrix(aspect));
        copyMatrix(skyData.view, skyView);
        updates->updateDynamicBuffer(m_skyboxUBO, 0, sizeof(skyData), &skyData);
    }

    if (m_axisDirty) {
        uploadAxisGrid(updates);
    }

    if (m_renderMode == RenderMode::ClippingPlane && m_capDirty) {
        rebuildCapGeometry(meshes);
        uploadCapGeometry(updates);
    }

    auto finishPost = [&]() {
        if (!usePost) {
            return;
        }

        PostUBOData postData{};
        postData.texelX = 1.0f / width;
        postData.texelY = 1.0f / height;
        postData.flipY = m_rhi->isYUpInNDC() ? 1.0f : 0.0f;
        postData.aoStrength = m_aoStrength;
        postData.nearPlane = 0.01f;
        postData.farPlane = 1000.0f;
        postData.aoRadius = 2.5f;
        postData.fxaaEnabled = m_fxaaEnabled ? 1.0f : 0.0f;
        postData.aoEnabled = m_aoEnabled ? 1.0f : 0.0f;
        postData.exposure = m_exposure;
        postData.tonemapEnabled = m_tonemapEnabled ? 1.0f : 0.0f;
        postData.transparentEnabled = m_transparentBackground ? 1.0f : 0.0f;
        postData.bloomEnabled = m_bloomEnabled ? 1.0f : 0.0f;
        postData.bloomIntensity = m_bloomIntensity;
        postData.vignetteStrength =
            m_vignetteEnabled ? m_vignetteStrength : 0.0f;
        postData.outlineStrength = m_outlineEnabled ? m_outlineStrength : 0.0f;
        postData.outlineWidth = m_outlineWidth;

        // Bloom 需要额外的离屏 pass，必须在最终输出 pass 之前完成
        drawBloomPasses(cb);

        auto* postBatch = m_rhi->nextResourceUpdateBatch();
        postBatch->updateDynamicBuffer(m_postUBO, 0, sizeof(postData), &postData);

        const QColor postClear = m_transparentBackground
                                     ? QColor(0, 0, 0, 0)
                                     : QColor(0, 0, 0);
        cb->beginPass(m_rt, postClear, QRhiDepthStencilClearValue(1.0f, 0),
                      postBatch);
        // 视口由 drawPost 在绑定管线后设置（Vulkan 需要借此同步 scissor）
        drawPost(cb);
        cb->endPass();
    };

    const QColor sceneClear = m_transparentBackground
                                  ? QColor(0, 0, 0, 0)
                                  : QColor(30, 30, 30);
    passClock.start();
    cb->beginPass(sceneTarget, sceneClear,
                  QRhiDepthStencilClearValue(1.0f, 0), updates);
    // 注意：这里不能先 setViewport——QRhi 的 Vulkan 后端只在已有当前管线时
    // 才会同步动态 scissor，否则整个 pass 的 draw 都会被裁掉。视口统一由
    // 第一个负责绘制的函数（drawBackground/drawSkybox）在绑定管线后设置。

    if (m_multiView) {
        if (!m_transparentBackground) {
            drawBackground(cb);
        }
        drawMultiView(cb, meshes, width, height);
        cb->endPass();
        m_scenePassMs = float(passClock.nsecsElapsed()) / 1.0e6f;
        passClock.start();
        finishPost();
        m_postPassMs = float(passClock.nsecsElapsed()) / 1.0e6f;
        return;
    }

    if (m_renderMode == RenderMode::Skybox) {
        if (!m_transparentBackground) {
            drawSkybox(cb);
        }
    } else if (!m_transparentBackground) {
        drawBackground(cb);
    }

    beginSlot(0);

    switch (m_renderMode) {
        case RenderMode::Phong:
            if (m_displayStyle == DisplayStyle::Wireframe) {
                if (m_wireframePipeline) {
                    cb->setGraphicsPipeline(m_wireframePipeline);
                    drawWireframe(cb, meshes, m_wireframeSrb, 0);
                }
            } else {
                drawSurface(cb, meshes, 0);
                if (m_displayStyle == DisplayStyle::WireShaded) {
                    drawWireOverlay(cb, meshes, 0);
                }
            }
            break;

        case RenderMode::Wireframe:
            if (m_wireframePipeline) {
                cb->setGraphicsPipeline(m_wireframePipeline);
                drawWireframe(cb, meshes, m_wireframeSrb, 0);
            }
            break;

        case RenderMode::Normals:
            if (m_normalsPipeline) {
                cb->setGraphicsPipeline(m_normalsPipeline);
                drawMeshesIndexed(cb, meshes, m_normalsSrb, 0);
            }
            break;

        case RenderMode::FaceNormals:
        case RenderMode::VertexNormals:
            drawSurface(cb, meshes, 0);
            if (m_displayStyle == DisplayStyle::WireShaded) {
                drawWireOverlay(cb, meshes, 0);
            }
            if (m_normalLinesPipeline) {
                cb->setGraphicsPipeline(m_normalLinesPipeline);
                drawNormalLines(cb, meshes, m_renderMode == RenderMode::FaceNormals,
                                m_normalLinesSrb, 0);
            }
            break;

        case RenderMode::FlatShading:
            if (m_flatPipeline) {
                cb->setGraphicsPipeline(m_flatPipeline);
                drawMeshesIndexed(cb, meshes, m_flatSrb, 0, true,
                              m_flatBlendPipeline);
            }
            break;

        case RenderMode::PBR:
            if (m_pbrPipeline) {
                cb->setGraphicsPipeline(m_pbrPipeline);
                drawMeshesIndexed(cb, meshes, m_pbrSrb, 0, true,
                              m_pbrBlendPipeline);
            }
            break;

        case RenderMode::ShadowMapping:
            if (m_shadowedPhongPipeline) {
                cb->setGraphicsPipeline(m_shadowedPhongPipeline);
                drawMeshesIndexed(cb, meshes, m_shadowedPhongSrb, 0, true,
                              m_shadowedPhongBlendPipeline);
            } else {
                drawSurface(cb, meshes, 0);
            }
            break;

        case RenderMode::Skybox:
            drawSurface(cb, meshes, 0);
            if (m_displayStyle == DisplayStyle::WireShaded) {
                drawWireOverlay(cb, meshes, 0);
            }
            break;

        case RenderMode::Selection:
            drawSurface(cb, meshes, 0);
            if (m_selectionPipeline) {
                cb->setGraphicsPipeline(m_selectionPipeline);
                for (int selectedIndex : m_selectedMeshes) {
                    if (selectedIndex < 0 || selectedIndex >= meshes.size() ||
                        !meshes[selectedIndex] ||
                        !meshes[selectedIndex]->isVisible()) {
                        continue;
                    }
                    const QRhiCommandBuffer::DynamicOffset offsets[2] = {
                        frameOffset(0),
                        skinOffset(m_meshSkinSlot.value(selectedIndex, 0))};
                    cb->setShaderResources(m_selectionSrb, 2, offsets);
                    RhiMesh* mesh = meshes[selectedIndex];
                    if (!mesh->vertexBuffer() || !mesh->indexBuffer()) {
                        continue;
                    }
                    const QRhiCommandBuffer::VertexInput bindings[2] = {
                        {mesh->vertexBuffer(), 0},
                        {mesh->skinVertexBuffer(), 0},
                    };
                    cb->setVertexInput(0, 2, bindings, mesh->indexBuffer(), 0,
                                       QRhiCommandBuffer::IndexUInt32);
                    cb->drawIndexed(mesh->indexCount());
                }
            }
            break;

        case RenderMode::ClippingPlane:
            if (m_clippedPipeline) {
                cb->setGraphicsPipeline(m_clippedPipeline);
                drawMeshesIndexed(cb, meshes, m_clippedSrb, 0, true,
                                  m_clippedBlendPipeline);
            }
            drawCap(cb, 0);
            break;

        case RenderMode::SplitScreen: {
            const float halfWidth = width * 0.5f;
            cb->setViewport({0, 0, halfWidth, height});
            cb->setScissor({0, 0, int(halfWidth), int(height)});
            drawSurface(cb, meshes, 0);

            if (m_wireframePipeline) {
                cb->setViewport({halfWidth, 0, halfWidth, height});
                cb->setScissor({int(halfWidth), 0, int(halfWidth), int(height)});
                cb->setGraphicsPipeline(m_wireframePipeline);
                drawWireframe(cb, meshes, m_wireframeSrb, 0);
            }
            cb->setViewport({0, 0, width, height});
            cb->setScissor({0, 0, int(width), int(height)});
            break;
        }
    }

    drawAxisGrid(cb, 0);
    drawAxisLabels(cb, 0);

    cb->endPass();
    m_scenePassMs = float(passClock.nsecsElapsed()) / 1.0e6f;
    passClock.start();
    finishPost();
    m_postPassMs = float(passClock.nsecsElapsed()) / 1.0e6f;
}
