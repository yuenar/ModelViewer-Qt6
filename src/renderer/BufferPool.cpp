#include "BufferPool.h"

QRhiBuffer* BufferPool::acquire(QRhiBuffer::UsageFlag usage, quint32 size) {
    if (!m_rhi || size == 0) {
        return nullptr;
    }

    const quint32 bucket = bucketSize(size);
    auto& entries = m_free[makeKey(usage, bucket)];
    for (int i = 0; i < entries.size(); ++i) {
        const Entry& entry = entries[i];
        if (entry.capacity >= size && entry.releasedFrame + 2 <= m_frame) {
            QRhiBuffer* buffer = entry.buffer;
            m_cachedBytes = (m_cachedBytes >= entry.capacity)
                                ? (m_cachedBytes - entry.capacity)
                                : 0;
            entries.removeAt(i);
            return buffer;
        }
    }

    QRhiBuffer* buffer =
        m_rhi->newBuffer(QRhiBuffer::Dynamic, usage, bucket);
    if (!buffer->create()) {
        delete buffer;
        return nullptr;
    }
    return buffer;
}

void BufferPool::release(QRhiBuffer* buffer, QRhiBuffer::UsageFlag usage,
                         quint32 capacity) {
    if (!buffer) {
        return;
    }
    if (!m_rhi || capacity == 0 || capacity > m_maxCachedBytes) {
        delete buffer;
        return;
    }

    const quint32 storedCap = bucketSize(capacity);
    if (storedCap > m_maxCachedBytes) {
        delete buffer;
        return;
    }

    // 超出缓存预算时优先淘汰最早释放的旧缓冲
    while (m_cachedBytes + storedCap > m_maxCachedBytes) {
        bool evicted = false;
        auto oldestIt = m_free.end();
        int oldestIdx = -1;
        quint64 oldestFrame = ~quint64(0);
        for (auto it = m_free.begin(); it != m_free.end(); ++it) {
            const auto& vec = it.value();
            for (int i = 0; i < vec.size(); ++i) {
                if (vec[i].releasedFrame < oldestFrame) {
                    oldestFrame = vec[i].releasedFrame;
                    oldestIt = it;
                    oldestIdx = i;
                }
            }
        }
        if (oldestIt != m_free.end() && oldestIdx >= 0) {
            const Entry& victim = oldestIt.value().at(oldestIdx);
            m_cachedBytes = (m_cachedBytes >= victim.capacity)
                                ? (m_cachedBytes - victim.capacity)
                                : 0;
            delete victim.buffer;
            oldestIt.value().removeAt(oldestIdx);
            if (oldestIt.value().isEmpty()) {
                m_free.erase(oldestIt);
            }
            evicted = true;
        }
        if (!evicted) {
            delete buffer;
            return;
        }
    }

    Entry entry;
    entry.buffer = buffer;
    entry.capacity = storedCap;
    entry.releasedFrame = m_frame;
    m_free[makeKey(usage, storedCap)].append(entry);
    m_cachedBytes += storedCap;
}

void BufferPool::clear() {
    for (auto it = m_free.begin(); it != m_free.end(); ++it) {
        for (const Entry& entry : it.value()) {
            delete entry.buffer;
        }
    }
    m_free.clear();
    m_cachedBytes = 0;
}

int BufferPool::cachedCount() const {
    int count = 0;
    for (auto it = m_free.begin(); it != m_free.end(); ++it) {
        count += it.value().size();
    }
    return count;
}
