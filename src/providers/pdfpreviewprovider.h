#pragma once

#include <QQuickAsyncImageProvider>
#include <QQuickImageResponse>
#include <QImage>
#include <QMutex>
#include <QSize>
#include <QString>
#include <atomic>
#include <memory>

class QRunnable;
class QThreadPool;

class PdfPreviewResponse : public QQuickImageResponse
{
    Q_OBJECT

public:
    struct SharedState {
        QMutex mutex;
        PdfPreviewResponse *owner = nullptr;
        QRunnable *task = nullptr;
        std::atomic_bool cancelled{false};
        QString path;
        int page = 0;
        QSize requestedSize;
    };

    PdfPreviewResponse(const QString &id, const QSize &requestedSize);
    ~PdfPreviewResponse() override;

    void cancel() override;
    QQuickTextureFactory *textureFactory() const override;
    void completeWithImage(QImage image);

private:
    std::shared_ptr<SharedState> m_state;
    QImage m_image;
    QThreadPool *m_pool = nullptr;
};

class PdfPreviewProvider : public QQuickAsyncImageProvider
{
public:
    QQuickImageResponse *requestImageResponse(const QString &id,
                                              const QSize &requestedSize) override;

    static void clearMemoryCacheForTesting();
};
