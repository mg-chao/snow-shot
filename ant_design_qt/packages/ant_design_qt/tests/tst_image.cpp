#include "widgets/carousel.h"
#include "widgets/image.h"

#include <QBuffer>
#include <QLabel>
#include <QPainter>
#include <QRegularExpression>
#include <QSet>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QTranslator>
#include <QVBoxLayout>

#include <functional>

using namespace adqt::widgets;

namespace {
class ImageTranslator final : public QTranslator {
 public:
  QString translate(const char* context, const char* sourceText, const char*, int) const override {
    if (qstrcmp(context, "adqt::widgets::AdImage") == 0) {
      return QStringLiteral("translated:%1").arg(QString::fromUtf8(sourceText));
    }
    return {};
  }
};

class TestReply final : public AdImageReply {
 public:
  explicit TestReply(QObject* parent = nullptr) : AdImageReply(parent) {}

  void complete(const QImage& image) { succeed(image); }
  void abort() override {
    if (isFinished()) {
      return;
    }
    if (aborted) {
      aborted();
    }
    fail(QStringLiteral("aborted"));
  }

  std::function<void()> aborted;
};

class CountingLoader : public AdImageLoader {
 public:
  using AdImageLoader::AdImageLoader;

  AdImageReply* load(const QUrl& source, const AdImageLoadOptions& options,
                     QObject* parent = nullptr) override {
    ++calls;
    sources.push_back(source);
    receivedOptions.push_back(options);
    auto* reply = new TestReply(parent);
    QTimer::singleShot(0, reply, [reply]() {
      QImage image(32, 24, QImage::Format_ARGB32_Premultiplied);
      image.fill(Qt::red);
      reply->complete(image);
    });
    return reply;
  }

  int calls = 0;
  QList<QUrl> sources;
  QList<AdImageLoadOptions> receivedOptions;
};

class DeferredLoader final : public AdImageLoader {
 public:
  using AdImageLoader::AdImageLoader;

  AdImageReply* load(const QUrl&, const AdImageLoadOptions&, QObject* parent = nullptr) override {
    auto* reply = new TestReply(parent);
    reply->aborted = [this]() { ++abortCalls; };
    replies.push_back(reply);
    return reply;
  }

  int abortCalls = 0;
  QList<QPointer<TestReply>> replies;
};

QUrl dataUrl(const QImage& image) {
  QByteArray bytes;
  QBuffer buffer(&bytes);
  buffer.open(QIODevice::WriteOnly);
  image.save(&buffer, "PNG");
  return QUrl(QStringLiteral("data:image/png;base64,") + QString::fromLatin1(bytes.toBase64()));
}
}  // namespace

class ImageTests final : public QObject {
  Q_OBJECT

 private slots:
  void fillPaintsToTheRoundedBounds() {
    CountingLoader loader;
    AdImage image;
    image.resize(96, 72);
    image.setPreviewEnabled(false);
    image.setImageLoader(&loader);
    image.setFitMode(AdImage::FitMode::Fill);
    AdImage::ComponentTokens tokens;
    tokens.borderRadius = 10;
    image.setComponentTokens(tokens);
    AdImage::SemanticStyles styles;
    styles.root.borderColor = Qt::transparent;
    image.setSemanticStyles(styles);
    QSignalSpy sizeChanged(&image, &AdImage::naturalImageSizeChanged);
    image.setSource(QUrl(QStringLiteral("test:cover")));
    QTRY_COMPARE(image.naturalImageSize(), QSize(32, 24));
    QCOMPARE(sizeChanged.size(), 1);

    const QImage painted = image.grab().toImage();
    QCOMPARE(painted.pixelColor(painted.width() - 1, painted.height() / 2), QColor(Qt::red));
    QCOMPARE(painted.pixelColor(painted.width() / 2, painted.height() - 1), QColor(Qt::red));
    QVERIFY(painted.pixelColor(0, 0) != QColor(Qt::red));

    image.setSource({});
    QVERIFY(image.naturalImageSize().isEmpty());
    QCOMPARE(sizeChanged.size(), 2);
  }

  void roundedBorderAlignsEveryEdgeAtFractionalDpi() {
    CountingLoader loader;
    AdImage image;
    image.resize(61, 45);
    image.setImageLoader(&loader);
    image.setPreviewEnabled(false);
    image.setFitMode(AdImage::FitMode::Fill);
    AdImage::ComponentTokens tokens;
    tokens.borderRadius = 6;
    tokens.borderWidth = 1.0;
    image.setComponentTokens(tokens);
    AdImage::SemanticStyles styles;
    styles.root.borderColor = Qt::blue;
    image.setSemanticStyles(styles);
    image.setSource(QUrl(QStringLiteral("test:cover")));
    QTRY_VERIFY(!image.naturalImageSize().isEmpty());

    constexpr qreal dpr = 1.5;
    const QPoint offset(1, 3);
    QImage painted((image.size() + QSize(8, 8)) * dpr, QImage::Format_ARGB32_Premultiplied);
    painted.setDevicePixelRatio(dpr);
    painted.fill(Qt::transparent);
    QPainter painter(&painted);
    image.render(&painter, offset, QRegion(), QWidget::DrawChildren);
    painter.end();

    const QPoint center = (offset + image.rect().center()) * dpr;
    int edges[4]{};
    for (int x = 0; x < painted.width(); ++x) {
      if (painted.pixelColor(x, center.y()) == QColor(Qt::blue)) ++edges[x < center.x() ? 0 : 1];
    }
    for (int y = 0; y < painted.height(); ++y) {
      if (painted.pixelColor(center.x(), y) == QColor(Qt::blue)) ++edges[y < center.y() ? 2 : 3];
    }
    for (int pixels : edges) {
      QCOMPARE(pixels, 2);
    }
    QCOMPARE(painted.pixelColor(center), QColor(Qt::red));
  }

  void closedTlsConnectionFailsCleanly() {
    QTest::failOnWarning(QRegularExpression(QStringLiteral("QIODevice::read.*device not open")));
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    connect(&server, &QTcpServer::newConnection, &server, [&server]() {
      auto* socket = server.nextPendingConnection();
      connect(socket, &QTcpSocket::readyRead, socket, [socket]() {
        socket->readAll();
        socket->disconnectFromHost();
      });
      connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    });
    QObject owner;
    auto* reply = defaultAdImageLoader()->load(
        QUrl(QStringLiteral("https://127.0.0.1:%1/image.png").arg(server.serverPort())),
        AdImageLoadOptions{}, &owner);
    QSignalSpy finished(reply, &AdImageReply::finished);
    QTRY_COMPARE_WITH_TIMEOUT(finished.size(), 1, 10000);
    QVERIFY(!reply->isSuccessful());
    QVERIFY(!reply->errorString().isEmpty());
  }

  void reloadDuringTlsHandshakeKeepsReplacementImage() {
    QTest::failOnWarning(QRegularExpression(QStringLiteral("QIODevice::read.*device not open")));
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost));
    bool handshakeStarted = false;
    QPointer<QTcpSocket> connection;
    connect(&server, &QTcpServer::newConnection, &server, [&]() {
      auto* socket = server.nextPendingConnection();
      connection = socket;
      connect(socket, &QTcpSocket::readyRead, socket,
              [&, socket]() { handshakeStarted = !socket->readAll().isEmpty(); });
      connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    });
    AdImage image;
    image.setLoadingPolicy(AdImage::LoadingPolicy::Immediate);
    image.setSource(
        QUrl(QStringLiteral("https://127.0.0.1:%1/image.png").arg(server.serverPort())));
    QTRY_VERIFY_WITH_TIMEOUT(handshakeStarted, 10000);
    auto* pendingReply = image.findChild<AdImageReply*>();
    QVERIFY(pendingReply);
    QImage replacement(32, 24, QImage::Format_ARGB32_Premultiplied);
    replacement.fill(Qt::green);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    QVERIFY(buffer.open(QIODevice::WriteOnly));
    QVERIFY(replacement.save(&buffer, "BMP"));
    image.setSource(
        QUrl(QStringLiteral("data:image/bmp;base64,") + QString::fromLatin1(bytes.toBase64())));
    QVERIFY(pendingReply->isFinished());
    QVERIFY(!pendingReply->isSuccessful());
    QTRY_VERIFY_WITH_TIMEOUT(!image.loading(), 10000);
    QVERIFY(!image.loadFailed());
    // The manager may retain a pooled connection after cancelling a request.
    // Closing that old connection must not fail the replacement image.
    if (connection) {
      connection->disconnectFromHost();
    }
    QCoreApplication::processEvents();
    QVERIFY(!image.loadFailed());
  }

  void defaultPreviewTextTracksLanguageAndPreservesOverrides() {
    AdImage image;
    QCOMPARE(image.previewText(), QStringLiteral("Preview"));

    QSignalSpy previewTextSpy(&image, &AdImage::previewTextChanged);
    ImageTranslator translator;
    QVERIFY(QCoreApplication::installTranslator(&translator));
    QEvent languageChange(QEvent::LanguageChange);
    QCoreApplication::sendEvent(&image, &languageChange);
    QCOMPARE(image.previewText(), QStringLiteral("translated:Preview"));
    QCOMPARE(image.accessibleDescription(), QStringLiteral("translated:Image"));
    QCOMPARE(previewTextSpy.count(), 1);
    QCOMPARE(previewTextSpy.constFirst().constFirst().toString(),
             QStringLiteral("translated:Preview"));

    image.setPreviewText(QStringLiteral("Inspect"));
    previewTextSpy.clear();
    QCoreApplication::sendEvent(&image, &languageChange);
    QCOMPARE(image.previewText(), QStringLiteral("Inspect"));
    QCOMPARE(previewTextSpy.count(), 0);
    QCoreApplication::removeTranslator(&translator);
  }

  void failedLoadWaitsForExplicitRetry() {
    DeferredLoader loader;
    AdImage image;
    image.setImageLoader(&loader);
    image.setDecodePolicy(AdImage::DecodePolicy::FitWidget);
    image.setRetryOnFailure(false);
    image.setSource(QUrl(QStringLiteral("test:missing")));
    QCOMPARE(loader.replies.size(), 1);
    loader.replies.front()->abort();
    QVERIFY(image.loadFailed());
    image.show();
    for (int i = 0; i < 5; ++i) {
      image.resize(150 + i, 100);
      image.grab();
      QCoreApplication::processEvents();
    }
    QCOMPARE(loader.replies.size(), 1);

    image.reload();
    QCOMPARE(loader.replies.size(), 2);
    loader.replies.back()->complete(QImage(40, 30, QImage::Format_RGB32));
    QVERIFY(!image.loadFailed());
    QCOMPARE(image.naturalImageSize(), QSize(40, 30));
  }

  void failedLoadRecoversOnRepaintByDefault() {
    DeferredLoader loader;
    AdImage image;
    image.setImageLoader(&loader);
    image.setSource(QUrl(QStringLiteral("test:temporary-failure")));
    QCOMPARE(loader.replies.size(), 1);
    loader.replies.front()->abort();
    QVERIFY(image.loadFailed());

    image.grab();
    QCOMPARE(loader.replies.size(), 2);
    loader.replies.back()->complete(QImage(40, 30, QImage::Format_RGB32));
    QVERIFY(!image.loadFailed());
    QCOMPARE(image.naturalImageSize(), QSize(40, 30));
  }

  void whenVisibleAndFitWidgetOptions() {
    CountingLoader loader;
    AdImage image;
    image.resize(101, 75);
    image.setImageLoader(&loader);
    image.setLoadingPolicy(AdImage::LoadingPolicy::WhenVisible);
    image.setDecodePolicy(AdImage::DecodePolicy::FitWidget);
    image.setSource(QUrl(QStringLiteral("test:fit")));
    QCoreApplication::processEvents();
    QCOMPARE(loader.calls, 0);

    image.show();
    QTRY_COMPARE(loader.calls, 1);
    QCOMPARE(loader.receivedOptions.size(), 1);
    const QSize target = loader.receivedOptions.front().targetPixelSize;
    const qreal dpr = image.devicePixelRatioF();
    QVERIFY(target.width() >= qCeil(image.width() * dpr));
    QVERIFY(target.height() >= qCeil(image.height() * dpr));
    QVERIFY(target.width() - qCeil(image.width() * dpr) < 64);
    QVERIFY(target.height() - qCeil(image.height() * dpr) < 64);
    QVERIFY(!loader.receivedOptions.front().allowUpscale);
    QTRY_VERIFY(!image.loading());

    image.resize(300, 220);
    image.update();
    QCoreApplication::processEvents();
    QCOMPARE(loader.calls, 1);
  }

  void hiddenCarouselSlidesDoNotLoad() {
    CountingLoader loader;
    AdCarousel carousel;
    carousel.resize(320, 180);
    carousel.setTransitionDuration(0);
    for (int index = 0; index < 2; ++index) {
      auto* image = new AdImage;
      image->setImageLoader(&loader);
      image->setLoadingPolicy(AdImage::LoadingPolicy::WhenVisible);
      image->setSource(QUrl(QStringLiteral("test:slide-%1").arg(index)));
      carousel.addSlide(image);
    }
    carousel.show();
    QTRY_COMPARE(loader.calls, 1);
    carousel.goTo(1, true);
    QTRY_COMPARE(loader.calls, 2);
  }

  void localAndDataSourcesDecodeAsynchronouslyAndScale() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("large.png"));
    QImage source(512, 256, QImage::Format_ARGB32_Premultiplied);
    source.fill(Qt::green);
    QVERIFY(source.save(path, "PNG"));

    AdImageLoadOptions options;
    options.targetPixelSize = QSize(128, 128);
    QObject owner;
    AdImageReply* local = defaultAdImageLoader()->load(QUrl::fromLocalFile(path), options, &owner);
    QVERIFY(!local->isFinished());
    QSignalSpy localFinished(local, &AdImageReply::finished);
    QVERIFY(localFinished.wait());
    QVERIFY(local->isSuccessful());
    QCOMPARE(local->image().size(), QSize(128, 64));
    QCOMPARE(local->naturalSize(), source.size());
    local->deleteLater();

    AdImageReply* encoded = defaultAdImageLoader()->load(dataUrl(source), options, &owner);
    QVERIFY(!encoded->isFinished());
    QSignalSpy encodedFinished(encoded, &AdImageReply::finished);
    QVERIFY(encodedFinished.wait());
    QVERIFY(encoded->isSuccessful());
    QCOMPARE(encoded->image().size(), QSize(128, 64));
    QCOMPARE(encoded->naturalSize(), source.size());
    encoded->deleteLater();
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCOMPARE(owner.findChildren<AdImageReply*>().size(), 0);
  }

  void identicalRequestsCompleteTogether() {
    QImage source(333, 177, QImage::Format_ARGB32_Premultiplied);
    source.fill(Qt::blue);
    const QUrl url = dataUrl(source);
    QObject owner;
    AdImageReply* first = defaultAdImageLoader()->load(url, AdImageLoadOptions{}, &owner);
    AdImageReply* second = defaultAdImageLoader()->load(url, AdImageLoadOptions{}, &owner);
    QVERIFY(!first->isFinished());
    QVERIFY(!second->isFinished());
    QSignalSpy firstFinished(first, &AdImageReply::finished);
    QSignalSpy secondFinished(second, &AdImageReply::finished);
    QVERIFY(firstFinished.wait());
    QTRY_COMPARE(secondFinished.size(), 1);
    QCOMPARE(first->image(), second->image());
  }

  void cancellingOneSubscriberKeepsSharedDecodeAlive() {
    QImage source(2048, 1024, QImage::Format_ARGB32_Premultiplied);
    source.fill(Qt::cyan);
    const QUrl url = dataUrl(source);
    QObject owner;
    AdImageReply* first = defaultAdImageLoader()->load(url, AdImageLoadOptions{}, &owner);
    AdImageReply* second = defaultAdImageLoader()->load(url, AdImageLoadOptions{}, &owner);
    QVERIFY(!second->isFinished());
    first->abort();
    first->deleteLater();

    QSignalSpy secondFinished(second, &AdImageReply::finished);
    QVERIFY(secondFinished.wait());
    QVERIFY(second->isSuccessful());
    QCOMPARE(second->image().size(), source.size());
  }

  void cancelledRequestCanBeReplacedImmediately() {
    QImage source(2048, 1024, QImage::Format_ARGB32_Premultiplied);
    source.fill(Qt::yellow);
    const QUrl url = dataUrl(source);
    QObject owner;
    AdImageLoadOptions options;
    options.targetPixelSize = QSize(64, 64);
    auto* abandoned = defaultAdImageLoader()->load(url, options, &owner);
    abandoned->abort();
    QVERIFY(abandoned->isFinished() && !abandoned->isSuccessful());
    auto* replacement = defaultAdImageLoader()->load(url, options, &owner);
    QSignalSpy finished(replacement, &AdImageReply::finished);
    QVERIFY(finished.wait());
    QVERIFY(replacement->isSuccessful());
    QCOMPARE(replacement->image().size(), QSize(64, 32));
    QCOMPARE(replacement->image().pixelColor(0, 0), QColor(Qt::yellow));
  }

  void localDecodesRequestedSizesAndReflectsModifiedFilesWithoutCache() {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    const QString path = directory.filePath(QStringLiteral("mutable.png"));
    QImage source(256, 128, QImage::Format_ARGB32_Premultiplied);
    source.fill(Qt::red);
    QVERIFY(source.save(path, "PNG"));

    QObject owner;
    AdImageLoadOptions smallOptions;
    smallOptions.targetPixelSize = QSize(64, 64);
    AdImageReply* small =
        defaultAdImageLoader()->load(QUrl::fromLocalFile(path), smallOptions, &owner);
    QSignalSpy smallFinished(small, &AdImageReply::finished);
    QVERIFY(smallFinished.wait());
    QCOMPARE(small->image().size(), QSize(64, 32));

    AdImageLoadOptions largeOptions;
    largeOptions.targetPixelSize = QSize(128, 128);
    AdImageReply* large =
        defaultAdImageLoader()->load(QUrl::fromLocalFile(path), largeOptions, &owner);
    QSignalSpy largeFinished(large, &AdImageReply::finished);
    QVERIFY(largeFinished.wait());
    QCOMPARE(large->image().size(), QSize(128, 64));

    QImage replacement(300, 100, QImage::Format_ARGB32_Premultiplied);
    replacement.fill(Qt::yellow);
    QVERIFY(replacement.save(path, "PNG"));
    AdImageReply* modified =
        defaultAdImageLoader()->load(QUrl::fromLocalFile(path), largeOptions, &owner);
    QSignalSpy modifiedFinished(modified, &AdImageReply::finished);
    QVERIFY(modifiedFinished.wait());
    QVERIFY(modified->isSuccessful());
    QCOMPARE(modified->image().size(), QSize(128, 42));
  }

  void sequentialRequestsDecodeAgainWithoutCompletedCache() {
    QImage source(96, 48, QImage::Format_ARGB32_Premultiplied);
    source.fill(Qt::magenta);
    const QUrl url = dataUrl(source);
    QObject owner;

    AdImageReply* first = defaultAdImageLoader()->load(url, AdImageLoadOptions{}, &owner);
    QSignalSpy firstFinished(first, &AdImageReply::finished);
    QVERIFY(firstFinished.wait());
    QVERIFY(first->isSuccessful());
    const qint64 firstKey = first->image().cacheKey();

    AdImageReply* second = defaultAdImageLoader()->load(url, AdImageLoadOptions{}, &owner);
    QVERIFY(!second->isFinished());
    QSignalSpy secondFinished(second, &AdImageReply::finished);
    QVERIFY(secondFinished.wait());
    QVERIFY(second->isSuccessful());
    QVERIFY(second->image().cacheKey() != firstKey);
  }

  void destroyedWidgetCancelsAndReleasesReply() {
    DeferredLoader loader;
    auto* image = new AdImage;
    image->setImageLoader(&loader);
    image->setSource(QUrl(QStringLiteral("test:destroyed")));
    QCOMPARE(loader.replies.size(), 1);
    const QPointer<TestReply> reply = loader.replies.constFirst();

    delete image;

    QCOMPARE(loader.abortCalls, 1);
    QVERIFY(reply.isNull());
  }

  void viewerRetranslatesWithoutRestartingTheLoad_data() {
    QTest::addColumn<QString>("locale");
    for (const char* locale : {"zh_CN", "zh_TW", "ru"}) {
      QTest::newRow(locale) << QString::fromLatin1(locale);
    }
  }

  void viewerRetranslatesWithoutRestartingTheLoad() {
    QFETCH(QString, locale);
    QTranslator translator;
    QVERIFY(
        translator.load(QStringLiteral(":/ant_design_qt/i18n/ant_design_qt_%1.qm").arg(locale)));
    const auto translated = [&translator](const char* source) {
      return translator.translate("adqt::widgets::ImagePreviewDialog", source);
    };
    QVERIFY(QCoreApplication::installTranslator(&translator));

    DeferredLoader loader;
    QWidget owner;
    owner.resize(480, 320);
    owner.show();
    AdImageListModel model;
    model.setItems({{QUrl(QStringLiteral("test:preview")), QStringLiteral("Preview")}});
    AdImageViewer viewer;
    viewer.setOwnerWindow(&owner);
    viewer.setImageLoader(&loader);
    viewer.setModel(&model);
    viewer.openAt(0);
    QTRY_VERIFY(viewer.isVisible());

    auto* status = owner.findChild<QLabel*>(QStringLiteral("ad-image-preview-loading"));
    auto* zoom = owner.findChild<QToolButton*>(QStringLiteral("ad-image-preview-zoom-in"));
    QVERIFY(status && status->isVisible() && zoom);
    QCOMPARE(status->text(), translated("Loading image..."));
    QCOMPARE(zoom->toolTip(), translated("Zoom in"));

    QVERIFY(QCoreApplication::removeTranslator(&translator));
    QTRY_COMPARE(status->text(), QStringLiteral("Loading image..."));
    QCOMPARE(zoom->toolTip(), QStringLiteral("Zoom in"));
    QCOMPARE(loader.replies.size(), 1);
    loader.replies.front()->abort();
    QCOMPARE(status->text(), QStringLiteral("Failed to load image"));

    QVERIFY(QCoreApplication::installTranslator(&translator));
    QTRY_COMPARE(status->text(), translated("Failed to load image"));
    QCOMPARE(zoom->toolTip(), translated("Zoom in"));
    QCOMPARE(loader.replies.size(), 1);
    model.setItems({});
    QCOMPARE(status->text(), translated("No preview available"));
    QVERIFY(QCoreApplication::removeTranslator(&translator));
  }

  void viewerNavigationAndCloseReleaseReplies() {
    DeferredLoader loader;
    QWidget owner;
    owner.resize(480, 320);
    owner.show();

    AdImageListModel model;
    model.setItems({{QUrl(QStringLiteral("test:viewer-0")), QStringLiteral("First")},
                    {QUrl(QStringLiteral("test:viewer-1")), QStringLiteral("Second")}});
    AdImageViewer viewer;
    viewer.setOwnerWindow(&owner);
    viewer.setImageLoader(&loader);
    viewer.setModel(&model);

    viewer.openAt(0);
    QTRY_VERIFY(viewer.isVisible());
    QCOMPARE(loader.replies.size(), 1);
    QImage firstImage(80, 60, QImage::Format_ARGB32_Premultiplied);
    firstImage.fill(Qt::green);
    loader.replies[0]->complete(firstImage);
    QTRY_VERIFY(loader.replies[0].isNull());

    viewer.activate(1);
    QCOMPARE(loader.replies.size(), 2);
    viewer.close();
    QTRY_VERIFY(!viewer.isVisible());
    QCOMPARE(loader.abortCalls, 1);
    QTRY_VERIFY(loader.replies[1].isNull());

    viewer.openAt(0);
    QTRY_VERIFY(viewer.isVisible());
    QCOMPARE(loader.replies.size(), 3);
    QImage reopenedImage(64, 48, QImage::Format_ARGB32_Premultiplied);
    reopenedImage.fill(Qt::blue);
    loader.replies[2]->complete(reopenedImage);
    QTRY_VERIFY(loader.replies[2].isNull());
    viewer.close();
    QTRY_VERIFY(!viewer.isVisible());
  }

  void pendingPreviewUsesTheSelectionAtShowTime() {
    CountingLoader loader;
    QWidget owner;
    AdImageListModel model;
    model.setItems({{QUrl(QStringLiteral("test:A")), {}}, {QUrl(QStringLiteral("test:B")), {}}});
    AdImageViewer viewer;
    viewer.setOwnerWindow(&owner);
    viewer.setImageLoader(&loader);
    viewer.setModel(&model);
    QList<QUrl> delivered;
    connect(&viewer, &AdImageViewer::currentItemChanged, this,
            [&](int row, int count, const AdImageItem& item, const QSize& size) {
              QCOMPARE(row, viewer.currentRow());
              QCOMPARE(count, viewer.rowCount());
              QCOMPARE(item.source, viewer.itemAt(row).source);
              QVERIFY(!size.isEmpty());
              delivered.append(item.source);
            });

    viewer.openAt(0);
    model.setItems({{QUrl(QStringLiteral("test:C")), {}}, {QUrl(QStringLiteral("test:D")), {}}});
    QVERIFY(!viewer.isVisible());
    QCOMPARE(loader.calls, 0);
    owner.show();
    QTRY_COMPARE(delivered.size(), 1);
    QCOMPARE(delivered.back(), QUrl(QStringLiteral("test:C")));
    QCOMPARE(loader.sources, delivered);

    owner.hide();
    viewer.openAt(0);
    viewer.setCurrentRow(1);
    QCOMPARE(loader.calls, 1);
    owner.show();
    QTRY_COMPARE(delivered.size(), 2);
    QCOMPARE(delivered.back(), QUrl(QStringLiteral("test:D")));
    QCOMPARE(loader.sources, delivered);

    owner.hide();
    viewer.openAt(0);
    model.setItems({});
    owner.show();
    QCoreApplication::processEvents();
    QVERIFY(!viewer.isVisible());
    QCOMPARE(viewer.currentRow(), -1);
    QCOMPARE(loader.calls, 2);
  }

  void pendingPreviewFollowsOwnerAndLoaderChanges() {
    QWidget first;
    QWidget second;
    CountingLoader original;
    CountingLoader replacement;
    AdImageListModel model;
    model.setItems({{QUrl(QStringLiteral("test:A")), {}}, {QUrl(QStringLiteral("test:B")), {}}});
    AdImageViewer viewer;
    viewer.setModel(&model);
    viewer.setOwnerWindow(&first);
    viewer.setImageLoader(&original);
    viewer.openAt(0);
    viewer.activate(1);
    viewer.setOwnerWindow(&second);
    viewer.setImageLoader(&replacement);
    first.show();
    QCoreApplication::processEvents();
    QVERIFY(!viewer.isVisible());
    QCOMPARE(viewer.currentRow(), 1);
    QCOMPARE(original.calls, 0);
    QCOMPARE(replacement.calls, 0);

    second.show();
    QTRY_VERIFY(viewer.isVisible());
    QCOMPARE(replacement.sources, QList<QUrl>{QUrl(QStringLiteral("test:B"))});
    first.hide();
    viewer.setOwnerWindow(&first);
    QVERIFY(!viewer.isVisible());
    viewer.close();
    first.show();
    QCoreApplication::processEvents();
    QVERIFY(!viewer.isVisible());
    QCOMPARE(replacement.calls, 1);
  }

  void viewerReadsOnlyTheCurrentItemAndItsOpenableNeighbors() {
    class LargeModel final : public QAbstractListModel {
     public:
      int rowCount(const QModelIndex& parent = {}) const override {
        return parent.isValid() ? 0 : 10000;
      }
      QVariant data(const QModelIndex& index, int role) const override {
        rowsRead.insert(index.row());
        if (role == AdImageItemRoles::SourceRole && index.row() != unavailable) {
          return QUrl(QStringLiteral("test:%1").arg(index.row()));
        }
        return {};
      }
      int unavailable = -1;
      mutable QSet<int> rowsRead;
    } model;
    QWidget owner;
    owner.show();
    DeferredLoader loader;
    AdImageViewer viewer;
    viewer.setOwnerWindow(&owner);
    viewer.setImageLoader(&loader);
    viewer.setModel(&model);
    model.rowsRead.clear();
    viewer.openAt(5000);
    QTRY_VERIFY(viewer.isVisible());
    QCOMPARE(model.rowsRead, (QSet<int>{4999, 5000, 5001}));
    QCOMPARE(loader.replies.size(), 1);

    model.unavailable = 5001;
    emit model.dataChanged(model.index(5001), model.index(5001), {AdImageItemRoles::SourceRole});
    QCOMPARE(loader.replies.size(), 1);
    viewer.activate(1);
    QCOMPARE(viewer.currentRow(), 5002);
    QCOMPARE(loader.replies.size(), 2);
    QCOMPARE(loader.abortCalls, 1);
  }

  void closedViewerTracksSelectionWithoutLoadingImages() {
    DeferredLoader loader;
    DeferredLoader replacement;
    QWidget owner;
    QWidget otherOwner;
    owner.show();
    otherOwner.show();
    AdImageListModel model;
    model.setItems({{QUrl(QStringLiteral("test:original")), {}}});
    AdImageViewer viewer;
    viewer.setOwnerWindow(&owner);
    viewer.setImageLoader(&loader);
    viewer.setModel(&model);
    viewer.openAt(0);
    QTRY_VERIFY(viewer.isVisible());
    QCOMPARE(loader.replies.size(), 1);
    QImage pixels(80, 60, QImage::Format_ARGB32_Premultiplied);
    pixels.fill(Qt::green);
    loader.replies[0]->complete(pixels);
    QTRY_VERIFY(loader.replies[0].isNull());
    QVERIFY(!pixels.isDetached());
    viewer.close();
    QVERIFY(pixels.isDetached());

    model.setItems(
        {{QUrl(QStringLiteral("test:first")), {}}, {QUrl(QStringLiteral("test:second")), {}}});
    viewer.setCurrentRow(1);
    viewer.activate(-1);
    viewer.setImageLoader(&replacement);
    viewer.setOwnerWindow(&otherOwner);
    QVERIFY(!viewer.isVisible());
    QCOMPARE(viewer.currentRow(), 1);
    QCOMPARE(loader.replies.size(), 1);
    QCOMPARE(replacement.replies.size(), 0);

    viewer.setVisible(true);
    QTRY_VERIFY(viewer.isVisible());
    QCOMPARE(replacement.replies.size(), 1);
    model.setItems({{QUrl(QStringLiteral("test:updated")), {}}});
    QCOMPARE(viewer.currentRow(), 0);
    QCOMPARE(replacement.replies.size(), 2);
    QCOMPARE(replacement.abortCalls, 1);
    model.setItems({});
    QVERIFY(!viewer.isVisible());
    QCOMPARE(replacement.abortCalls, 2);
  }

  void staleCompletionsAreIgnoredAndRepliesReleased() {
    DeferredLoader loader;
    AdImage image;
    image.setImageLoader(&loader);
    image.setSource(QUrl(QStringLiteral("test:first")));
    image.setSource(QUrl(QStringLiteral("test:second")));
    QCOMPARE(loader.replies.size(), 2);
    QVERIFY(image.loading());

    QImage first(20, 20, QImage::Format_ARGB32_Premultiplied);
    first.fill(Qt::red);
    if (loader.replies[0] != nullptr && !loader.replies[0]->isFinished()) {
      loader.replies[0]->complete(first);
    }
    QVERIFY(image.loading());

    QImage second(40, 30, QImage::Format_ARGB32_Premultiplied);
    second.fill(Qt::green);
    loader.replies[1]->complete(second);
    QTRY_VERIFY(!image.loading());
    QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    QCOMPARE(image.findChildren<AdImageReply*>().size(), 0);
  }
};

QTEST_MAIN(ImageTests)
#include "tst_image.moc"
