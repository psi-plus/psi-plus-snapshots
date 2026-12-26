/* SPDX-License-Identifier: Apache-2.0 */
#include "qiteaudio.h"
#include "qitemedia_p.h"
#include "qitemediaplayer_p.h"
#include "qitevideo.h"
#include "qitevideoframe_p.h"

#include <QAbstractTextDocumentLayout>
#include <QAction>
#include <QBuffer>
#include <QElapsedTimer>
#include <QFile>
#include <QHelpEvent>
#include <QLabel>
#include <QMainWindow>
#include <QMenu>
#include <QMediaPlayer>
#include <QMouseEvent>
#include <QPainter>
#include <QScrollBar>
#include <QSignalSpy>
#include <QSlider>
#include <QSplitter>
#include <QStyleOptionSlider>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QTextTable>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QVideoFrame>
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QVideoFrameFormat>
#endif
#include <limits>
#include <thread>
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QVideoSink>
#else
#include <QVideoProbe>
#include <QVideoSurfaceFormat>
#endif

class TextEdit : public QTextEdit {
public:
    int paints     = 0;
    int paintDepth = 0, maxPaintDepth = 0;
    TextEdit()
    {
        setReadOnly(true);
        setCursorWidth(0);
        resize(640, 480);
    }
    void paintEvent(QPaintEvent *event) override
    {
        ++paints;
        maxPaintDepth = qMax(maxPaintDepth, ++paintDepth);
        QTextEdit::paintEvent(event);
        --paintDepth;
    }
};

class VideoController : public ITEVideoController {
public:
    int    draws = 0;
    QRectF objectRect;
    using ITEVideoController::ITEVideoController;
    void drawITE(QPainter *p, const QRectF &rect, int position, const QTextFormat &format) override
    {
        ++draws;
        objectRect = rect;
        ITEVideoController::drawITE(p, rect, position, format);
    }
};

class PaintCounter : public QObject {
public:
    int  paints = 0;
    bool eventFilter(QObject *, QEvent *event) override
    {
        if (event->type() == QEvent::Paint)
            ++paints;
        return false;
    }
};

class TestMediaSlider : public ITEMediaSlider {
public:
    bool lastReleaseAccepted = false;
    QPoint positionForValue(int value) const
    {
        QStyleOptionSlider option;
        initStyleOption(&option);
        option.sliderPosition = value;
        option.sliderValue    = value;
        return style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, this).center();
    }
    QRect grooveRect() const
    {
        QStyleOptionSlider option;
        initStyleOption(&option);
        return style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderGroove, this);
    }

protected:
    void mouseReleaseEvent(QMouseEvent *event) override
    {
        ITEMediaSlider::mouseReleaseEvent(event);
        lastReleaseAccepted = event->isAccepted();
    }
};

class StateOpener : public ITEMediaOpener {
public:
    ITEMediaState state;
    int           opens = 0;
    QIODevice    *open(QUrl &) override
    {
        ++opens;
        return nullptr;
    }
    void           close(QIODevice *) override { }
    QVariant       metadata(const QUrl &) override { return QVariantMap(); }
    ITEMediaState *mediaState(const QUrl &) override { return &state; }
};

// A real opener-owned stream, unlike StateOpener's URL-only fixture.
class BufferOpener : public ITEMediaOpener {
public:
    int  opens = 0, closes = 0, aborts = 0;
    void abort(QIODevice *stream) override
    {
        QVERIFY(stream && stream->isOpen());
        QCOMPARE(closes, 0);
        ++aborts;
    }
    QPointer<QIODevice> device;
    QIODevice          *open(QUrl &) override
    {
        ++opens;
        auto  buffer = new QBuffer(this);
        QFile file(QStringLiteral(QITE_TEST_VIDEO));
        if (file.open(QIODevice::ReadOnly))
            buffer->setData(file.readAll());
        buffer->open(QIODevice::ReadOnly);
        device = buffer;
        return buffer;
    }
    void close(QIODevice *stream) override
    {
        ++closes;
        delete stream;
    }
    QVariant metadata(const QUrl &) override { return {}; }
};

class AudioController : public ITEAudioController {
public:
    using ITEAudioController::ITEAudioController;
    using ITEAudioController::mouseEvent;
};

class VideoTest : public QObject {
    Q_OBJECT
    static void moveMouse(QWidget *widget, const QPoint &position)
    {
        // QTest::mouseMove may only warp the cursor on some QPA plugins;
        // Wayland cannot warp it. Deliver the actual mouse event explicitly.
        QMouseEvent event(QEvent::MouseMove, position, widget->mapTo(widget->window(), position),
                          widget->mapToGlobal(position), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(widget, &event);
    }
private slots:
    void asynchronousOpenCanBeCancelledBeforeOpeningADevice()
    {
        BufferOpener opener;
        int          completed = 0;
        QObject      receiver;
        auto cancel = opener.openAsync(QUrl("test:video"), &receiver, [&](QIODevice *, QUrl, QString) { ++completed; });
        cancel();
        QTest::qWait(10);
        QCOMPARE(opener.opens, 0);
        QCOMPARE(completed, 0);
        auto dying = new QObject;
        opener.openAsync(QUrl("test:video"), dying, [&](QIODevice *, QUrl, QString) { ++completed; });
        delete dying;
        QTest::qWait(10);
        QCOMPARE(opener.opens, 0);
        QCOMPARE(completed, 0);
    }

    void embeddedFactoryUsesHostFullscreenAndCancelsPendingPreparation()
    {
        class DelayedOpener : public StateOpener {
        public:
            int               pending = 0, cancelled = 0;
            QPointer<QObject> receiver;
            OpenDone          complete;
            CancelOpen        openAsync(QUrl, QObject *owner, OpenDone done) override
            {
                ++pending;
                receiver = owner;
                complete = std::move(done);
                return [this] { ++cancelled; };
            }
        } opener;
        QWidget host;
        int     fullscreen = 0;
        auto    player = ITEVideoController::createPlayer(QUrl("test:video"), &opener, &host, [&] { ++fullscreen; },
                                                           0, false, false, false);
        QCoreApplication::processEvents();
        QCOMPARE(opener.pending, 0);
        QVERIFY(!player->findChild<QMediaPlayer *>());
        auto* initialPlay = player->findChild<QToolButton *>("qite-video-play");
        QVERIFY(initialPlay);
        initialPlay->click();
        QTRY_COMPARE(opener.pending, 1);
        QVERIFY(!player->findChild<QLabel *>("qite-video-loading")->isHidden());
        auto *fullscreenButton = player->findChild<QToolButton *>("qite-video-fullscreen-button");
        auto *playButton = player->findChild<QToolButton *>("qite-video-play");
        QVERIFY(fullscreenButton);
        QVERIFY(playButton);
        QVERIFY(fullscreenButton->isHidden()); // Host viewer already provides fullscreen.
        QVERIFY(playButton->autoRaise());
        fullscreenButton->click(); // Programmatic host callback remains functional.
        QCOMPARE(fullscreen, 1);
        QVERIFY(player->findChild<QToolButton *>("qite-video-window-button")->isHidden());
        delete player;
        QCOMPARE(opener.cancelled, 1);
        QVERIFY(opener.receiver.isNull());
    }

    void exclusivePlayersCancelOlderPendingPreparationAcrossOpeners()
    {
        class DeferredOpener : public StateOpener {
        public:
            bool exclusivePlayback() const override { return true; }
            int pending = 0, cancelled = 0;
            QPointer<QObject> receiver;
            CancelOpen openAsync(QUrl, QObject *owner, OpenDone) override
            {
                ++pending;
                receiver = owner;
                return [this] { ++cancelled; };
            }
        } first, second;
        QWidget host;
        auto *audio = ITEVideoController::createPlayer(QUrl("test:audio"), &first, &host,
                                                       {}, 0, true, true, false);
        auto *video = ITEVideoController::createPlayer(QUrl("test:video"), &second, &host,
                                                       {}, 0, false, false, false);
        auto *audioPlay = audio->findChild<QToolButton *>("qite-video-play");
        auto *videoPlay = video->findChild<QToolButton *>("qite-video-play");
        QVERIFY(audioPlay && videoPlay);
        audioPlay->click();
        QCOMPARE(first.pending, 1);
        QVERIFY(first.receiver);
        videoPlay->click();
        QCOMPARE(first.cancelled, 1);
        QVERIFY(first.receiver.isNull());
        QVERIFY(audioPlay->isEnabled());
        QVERIFY(!audio->findChild<QMediaPlayer *>());
        QCOMPARE(second.pending, 1);
        QVERIFY(second.receiver);
        audioPlay->click();
        QCOMPARE(second.cancelled, 1);
        QVERIFY(second.receiver.isNull());
        QCOMPARE(first.pending, 2);
        QVERIFY(first.receiver);
    }

    void standalonePlayerSupportsFrameClicksAndReadableTransportIcons()
    {
        StateOpener opener;
        QWidget host;
        auto* widget = ITEVideoController::createPlayer(
            QUrl(QStringLiteral("test:movie")), &opener, &host);
        host.resize(640, 400);
        host.show();
        widget->show();

        auto* video = widget->findChild<ITEVideoFrameWidget*>();
        auto* play = widget->findChild<QToolButton*>(
            QStringLiteral("qite-video-play"));
        auto* popout = widget->findChild<QToolButton*>(
            QStringLiteral("qite-video-window-button"));
        QVERIFY(video && play && popout);
        QVERIFY(!popout->isHidden());

        // The video frame itself toggles the same playback path as Play.
        // No working media backend is needed to test event dispatch.
        QTest::mouseClick(video, Qt::LeftButton);
        QTRY_VERIFY(widget->findChild<QMediaPlayer*>());
        // On hosts without a decoder for this dummy URL, a second click
        // retries the source instead of pausing. Verify event dispatch without
        // asserting backend-specific playback state.
        QTest::mouseClick(video, Qt::LeftButton);
        QVERIFY(widget->findChild<QToolButton*>(
            QStringLiteral("qite-video-play")));

        // Icons are always legible on the black strip, irrespective of the
        // system icon theme. Rendering at 2x must use the physical device
        // resolution, and Disabled must retain the source icon's alpha mask.
        const auto renderIcon = [play](qreal dpr, QIcon::Mode mode) {
            const QSize logical(24, 24);
            QPixmap canvas(qRound(logical.width() * dpr), qRound(logical.height() * dpr));
            canvas.setDevicePixelRatio(dpr);
            canvas.fill(Qt::transparent);
            QPainter painter(&canvas);
            play->icon().paint(&painter, QRect(QPoint(0, 0), logical), Qt::AlignCenter, mode);
            return canvas.toImage();
        };
        const auto hasLightPixel = [](const QImage &image) {
            for (int y = 0; y < image.height(); ++y) {
                for (int x = 0; x < image.width(); ++x) {
                    const QColor pixel = image.pixelColor(x, y);
                    if (pixel.alpha() > 32 && pixel.red() >= 160
                        && pixel.green() >= 160 && pixel.blue() >= 160)
                        return true;
                }
            }
            return false;
        };
        const QImage standard = renderIcon(1.0, QIcon::Normal);
        const QImage retina = renderIcon(2.0, QIcon::Normal);
        const QImage disabled = renderIcon(2.0, QIcon::Disabled);
        QCOMPARE(retina.size(), standard.size() * 2);
        QVERIFY(hasLightPixel(standard));
        QVERIFY(hasLightPixel(retina));
        QVERIFY(hasLightPixel(disabled));
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        // QIcon::pixmap(size, dpr) used a different scaledPixmap size
        // convention until Qt 6.8. Guard both paths against oversized icons.
        const QPixmap requested2x = play->icon().pixmap(QSize(24, 24), 2.0,
                                                        QIcon::Normal, QIcon::Off);
        QVERIFY(!requested2x.isNull());
        QVERIFY(requested2x.width() / requested2x.devicePixelRatio() <= 24.5);
        QVERIFY(requested2x.height() / requested2x.devicePixelRatio() <= 24.5);
#endif
    }

    void videoFrameReportsIntrinsicSize()
    {
        ITEVideoFrameWidget frame;
        QSignalSpy changed(&frame, &ITEVideoFrameWidget::videoSizeChanged);
        QVERIFY(!frame.videoSize().isValid());
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QVideoFrameFormat format(QSize(320, 180), QVideoFrameFormat::Format_BGRA8888);
        frame.videoSink()->setVideoFrame(QVideoFrame(format));
#else
        QVideoSurfaceFormat format(QSize(320, 180), QVideoFrame::Format_RGB32);
        QVERIFY(frame.videoSurface()->start(format));
        QVideoFrame decoded(320 * 180 * 4, QSize(320, 180), 320 * 4,
                            QVideoFrame::Format_RGB32);
        QVERIFY(frame.videoSurface()->present(decoded));
#endif
        QTRY_COMPARE(changed.size(), 1);
        QCOMPARE(frame.videoSize(), QSize(320, 180));
    }

    void audioPresentationHasFallbackArtWithoutDownloading()
    {
        class DeferredOpener : public StateOpener {
        public:
            CancelOpen openAsync(QUrl, QObject *, OpenDone) override { return {}; }
        } opener;
        QWidget host;
        auto *widget = ITEVideoController::createPlayer(
            QUrl(QStringLiteral("test:audio")), &opener, &host, {}, 0, true);
        QVERIFY(widget);
        auto *artwork = widget->findChild<QWidget *>(QStringLiteral("qite-audio-artwork"));
        QVERIFY(artwork);
        QVERIFY(widget->findChild<QWidget *>(QStringLiteral("qite-video-controls")));
        QCOMPARE(widget->objectName(), QStringLiteral("qite-video-player"));
        host.show();
        widget->show();
        QCoreApplication::processEvents();
        // createPlayer() without a host fullscreen handler must retain both
        // embedded player controls. The host-enabled case above hides them.
        auto* popout = widget->findChild<QToolButton*>(QStringLiteral("qite-video-window-button"));
        auto* fullscreen = widget->findChild<QToolButton*>(QStringLiteral("qite-video-fullscreen-button"));
        QVERIFY(popout && !popout->isHidden());
        QVERIFY(fullscreen && !fullscreen->isHidden());
        QVERIFY(artwork->isVisible());
        QPixmap fallback(96, 96);
        fallback.fill(Qt::transparent);
        artwork->render(&fallback);
        QVERIFY(!fallback.toImage().isNull());
        delete widget;
    }

    void compactAudioShowsFallbackOnlyWhenDetached()
    {
        class DeferredOpener : public StateOpener {
        public:
            CancelOpen openAsync(QUrl, QObject *, OpenDone) override { return {}; }
        } opener;
        QWidget host;
        host.resize(480, 220);
        auto* player = ITEVideoController::createPlayer(
            QUrl(QStringLiteral("test:audio")), &opener, &host, {}, 0, true, true);
        QVERIFY(player);
        auto* art = player->findChild<QWidget*>(QStringLiteral("qite-audio-artwork"));
        auto* controls = player->findChild<QWidget*>(QStringLiteral("qite-video-controls"));
        auto* popout = player->findChild<QToolButton*>(QStringLiteral("qite-video-window-button"));
        QVERIFY(art && controls && popout);
        host.show();
        player->show();
        QCoreApplication::processEvents();
        QVERIFY(art->isHidden());
        QVERIFY(!player->property("qite-audio-artwork-visible").toBool());
        QVERIFY(controls->isVisible());

        popout->click();
        QTRY_VERIFY(player->parentWidget() != &host);
        QCOMPARE(player->window()->windowTitle(), ITEVideoController::tr("Audio"));
        QTRY_VERIFY(art->isVisible());
        QVERIFY(player->property("qite-audio-artwork-visible").toBool());
        auto* fullscreen = player->findChild<QToolButton*>(
            QStringLiteral("qite-video-fullscreen-button"));
        QVERIFY(fullscreen);
        fullscreen->click();
        QTRY_VERIFY(player->window()->isFullScreen());
        QCOMPARE(art->parentWidget(), player->window()); // Not the hidden video frame.
        QVERIFY(art->isVisible());
        fullscreen->click();
        QTRY_VERIFY(!player->window()->isFullScreen());
        QCOMPARE(art->parentWidget(), player);
        // Returning to the message hides only fallback art, not the toolbar.
        popout->click();
        QTRY_COMPARE(player->parentWidget(), &host);
        QVERIFY(art->isHidden());
        QVERIFY(!player->property("qite-audio-artwork-visible").toBool());
        QVERIFY(controls->isVisible());
        delete player;
    }

    void toolbarRightSideSlotsAreIndependentOfPlay()
    {
        StateOpener opener;
        QWidget host;
        host.resize(900, 320);
        auto *player = ITEVideoController::createPlayer(QUrl("test:slots"), &opener, &host);
        player->resize(740, 240);
        host.show();
        player->show();
        auto *play = player->findChild<QToolButton *>("qite-video-play");
        auto *window = player->findChild<QToolButton *>("qite-video-window-button");
        auto *fullscreen = player->findChild<QToolButton *>("qite-video-fullscreen-button");
        auto *more = player->findChild<QToolButton *>("qite-video-more-button");
        QVERIFY(play && window && fullscreen && more);
        QTRY_VERIFY(more->isHidden());

        // Play is separate. Two built-ins plus one added action should all
        // remain visible on the right, without an overflow button.
        using Visibility = ITEVideoController::ControlVisibility;
        auto *firstAction = new QAction(tr("First extra"), player);
        firstAction->setToolTip(firstAction->text());
        auto *first = ITEVideoController::addPlayerAction(
            player, "qite-test-extra-first", firstAction, "qite-video-window-button", Visibility::Automatic);
        QVERIFY(first);
        QTRY_VERIFY(!first->isHidden());
        QVERIFY(!window->isHidden());
        QVERIFY(!fullscreen->isHidden());
        QVERIFY(!play->isHidden());
        QTRY_VERIFY(more->isHidden());

        // Four right-side actions require exactly two direct actions plus
        // overflow; the Play button does not consume a right-side slot.
        auto *secondAction = new QAction(tr("Second extra"), player);
        secondAction->setToolTip(secondAction->text());
        auto *second = ITEVideoController::addPlayerAction(
            player, "qite-test-extra-second", secondAction, "qite-test-extra-first", Visibility::Automatic);
        QVERIFY(second);
        QTRY_VERIFY(second->isHidden());
        QTRY_VERIFY(first->isHidden());
        QTRY_VERIFY(!more->isHidden());
        QVERIFY(!play->isHidden());
        QVERIFY(!window->isHidden());
        QVERIFY(!fullscreen->isHidden());

        // Developer-pinned actions take precedence over Automatic controls.
        QVERIFY(ITEVideoController::setPlayerActionVisibility(
            player, "qite-test-extra-first", Visibility::AlwaysVisible));
        QTRY_VERIFY(!first->isHidden());
        QTRY_VERIFY(window->isHidden());
        QVERIFY(!fullscreen->isHidden());
        QVERIFY(!play->isHidden());
        QVERIFY(!more->isHidden());
        delete player;
    }

    void toolbarActionsOverflowWithDeveloperPolicies()
    {
        StateOpener opener;
        QWidget host;
        host.resize(900, 320);
        auto *player = ITEVideoController::createPlayer(QUrl("test:menu"), &opener, &host);
        player->resize(740, 240);
        host.show();
        player->show();
        auto *more = player->findChild<QToolButton *>("qite-video-more-button");
        auto *window = player->findChild<QToolButton *>("qite-video-window-button");
        auto *fullscreen = player->findChild<QToolButton *>("qite-video-fullscreen-button");
        QVERIFY(more && window && fullscreen);
        QCOMPARE(more->text(), QStringLiteral("⋮"));
        QVERIFY(more->styleSheet().contains(QStringLiteral("QToolButton::menu-indicator")));
        QTRY_VERIFY(more->isHidden());

        auto *link = new QAction(tr("Copy link"), player);
        link->setToolTip(tr("Copy link"));
        QSignalSpy triggered(link, &QAction::triggered);
        using Visibility = ITEVideoController::ControlVisibility;
        auto *copy = ITEVideoController::addPlayerAction(player, "qite-test-copy-link", link,
                    "qite-video-window-button", Visibility::Overflow);
        QVERIFY(copy);
        QVERIFY(!ITEVideoController::addPlayerAction(player, "qite-test-copy-link", link));
        QTRY_VERIFY(copy->isHidden());
        QTRY_VERIFY(!more->isHidden());
        QVERIFY(!window->isHidden());
        QVERIFY(!fullscreen->isHidden());
        QVERIFY(more->menu());
        more->menu()->popup(more->mapToGlobal(QPoint(0, 0)));
        QCoreApplication::processEvents();
        const auto actions = more->menu()->actions();
        QCOMPARE(actions.size(), 1); // Actions only, no user customization submenu.
        QCOMPARE(actions.first()->text(), link->toolTip());
        actions.first()->trigger();
        QCOMPARE(triggered.size(), 1);
        more->menu()->hide();

        // Three direct actions on the right are fine when nothing is hidden.
        QVERIFY(ITEVideoController::setPlayerActionVisibility(
            player, "qite-test-copy-link", Visibility::AlwaysVisible));
        QTRY_VERIFY(!copy->isHidden());
        QVERIFY(!window->isHidden());
        QVERIFY(!fullscreen->isHidden());
        QTRY_VERIFY(more->isHidden());
        QVERIFY(!ITEVideoController::setPlayerActionVisibility(player, "missing", Visibility::Automatic));

        // Width can still force Automatic actions into overflow; they return
        // when the strip grows, independently of the three-action cap.
        QVERIFY(ITEVideoController::setPlayerActionVisibility(
            player, "qite-test-copy-link", Visibility::Automatic));
        player->resize(190, 240);
        QTRY_VERIFY(copy->isHidden());
        QTRY_VERIFY(!more->isHidden());
        QVERIFY(!fullscreen->isHidden());
        player->resize(740, 240);
        QTRY_VERIFY(!copy->isHidden());
        QTRY_VERIFY(!window->isHidden());
        QTRY_VERIFY(more->isHidden());
        QVERIFY(ITEVideoController::setPlayerActionVisibility(
            player, "qite-test-copy-link", Visibility::Overflow));
        QTRY_VERIFY(copy->isHidden());
        QTRY_VERIFY(!more->isHidden());
        delete player;
    }

    void failedPreparationCanBeRetried()
    {
        class FailingOpener : public StateOpener {
        public:
            int        attempts = 0;
            CancelOpen openAsync(QUrl url, QObject *owner, OpenDone done) override
            {
                ++attempts;
                QTimer::singleShot(0, owner, [url, done] { done(nullptr, url, QStringLiteral("Temporary failure")); });
                return {};
            }
        } opener;
        QWidget host;
        auto    player = ITEVideoController::createPlayer(QUrl("test:video"), &opener, &host);
        auto    play   = player->findChild<QToolButton *>("qite-video-play");
        QTRY_COMPARE(opener.attempts, 1);
        QTRY_VERIFY(play->isEnabled());
        play->click();
        QTRY_COMPARE(opener.attempts, 2);
    }

    void openerDeletionStopsDecoderBeforeItsDevice()
    {
        auto                   opener = new BufferOpener;
        QObject                owner;
        auto                   player = new ITEMediaPlayer(&owner);
        QPointer<QMediaPlayer> decoder(player);
        QUrl                   url    = QUrl::fromLocalFile(QStringLiteral(QITE_TEST_VIDEO));
        auto                   stream = opener->open(url);
        player->setInput(opener, stream);
        bool decoderWasStopped = false;
        connect(stream, &QObject::destroyed, &owner, [&] { decoderWasStopped = decoder.isNull(); });
        delete opener;
        QVERIFY(decoder.isNull());
        QVERIFY(decoderWasStopped);
    }

    void initTestCase() { qRegisterMetaType<QVideoFrame>(); }

    void mediaTransferIndicatorReportsLiveBytesAndState()
    {
        StateOpener opener;
        QWidget host;
        host.resize(520, 280);
        auto *player = ITEVideoController::createPlayer(QUrl("test:media"), &opener, &host);
        auto *indicator = player->findChild<QWidget *>(QStringLiteral("qite-video-transfer-indicator"));
        QVERIFY(indicator);
        host.show();
        player->show();
        QVERIFY(indicator->isHidden()); // No size was supplied by the host.

        QSignalSpy changed(&opener.state, &ITEMediaState::changed);
        using Status = ITEMediaState::TransferStatus;
        opener.state.setTransfer(1024 * 1024, 4 * 1024 * 1024, Status::Transferring);
        QCOMPARE(changed.size(), 1);
        QCOMPARE(opener.state.totalBytes(), quint64(4 * 1024 * 1024));
        QCOMPARE(opener.state.availableBytes(), quint64(1024 * 1024));
        QVERIFY(!indicator->isHidden());
        QVERIFY(indicator->toolTip().contains(QStringLiteral("25%")));
        QVERIFY(indicator->toolTip().contains(QStringLiteral("Downloading")));
        QVERIFY(indicator->accessibleName().contains(QStringLiteral("25%")));
        const QImage active = indicator->grab().toImage();
        QVERIFY(!active.isNull());

        opener.state.setTransfer(1024 * 1024, 4 * 1024 * 1024, Status::Transferring);
        QCOMPARE(changed.size(), 1); // No redundant paints or tooltip updates.
        opener.state.setTransfer(2 * 1024 * 1024, 4 * 1024 * 1024, Status::Transferring);
        QCOMPARE(changed.size(), 2);
        QVERIFY(indicator->toolTip().contains(QStringLiteral("50%")));
        QHelpEvent help(QEvent::ToolTip, indicator->rect().center(),
                        indicator->mapToGlobal(indicator->rect().center()));
        help.ignore();
        QApplication::sendEvent(indicator, &help);
        QVERIFY(help.isAccepted());

        opener.state.setTransfer(2 * 1024 * 1024, 4 * 1024 * 1024, Status::Paused);
        QVERIFY(indicator->toolTip().contains(QStringLiteral("paused")));
        opener.state.setTransfer(2 * 1024 * 1024, 4 * 1024 * 1024, Status::Failed,
                                 QStringLiteral("Connection lost"));
        QVERIFY(indicator->toolTip().contains(QStringLiteral("Connection lost")));
        opener.state.setTransfer(4 * 1024 * 1024, 4 * 1024 * 1024, Status::Complete);
        QVERIFY(indicator->toolTip().contains(QStringLiteral("offline")));
        QVERIFY(!indicator->toolTip().contains(QStringLiteral("100%")));
        QVERIFY(!indicator->toolTip().contains(QLatin1Char('/')));
        QCOMPARE(indicator->toolTip().count(QStringLiteral("MiB")), 1); // Total size is not repeated.
        QCOMPARE(indicator->toolTip().count(QLatin1Char('\n')), 0);
        opener.state.setTransfer(8 * 1024 * 1024, 4 * 1024 * 1024, Status::Complete);
        QCOMPARE(opener.state.availableBytes(), opener.state.totalBytes()); // Clamp an invalid provider report.
        delete player;
    }

    void mediaStateAndLayers()
    {
        ITEMediaState state;
        QSignalSpy    changed(&state, &ITEMediaState::changed);
        state.setCachedRanges({ { .5, .7 },
                                { .1, .3 },
                                { .2, .5 },
                                { -1, .1 },
                                { .8, 2 },
                                { .9, .8 },
                                { std::numeric_limits<qreal>::quiet_NaN(), .5 } });
        QCOMPARE(state.cachedRanges(), (ITEMediaState::Ranges { { 0, .7 }, { .8, 1 } }));
        QCOMPARE(changed.count(), 1);
        state.setCachedRanges({ { 0, .7 }, { .8, 1 } });
        QCOMPARE(changed.count(), 1);
        state.setCachedRanges({ { 0, .5 }, { .8, 1 } }); // Eviction must shrink, not union forever.
        state.setDownload(true, 5);
        QCOMPARE(state.downloadProgress(), qreal(1));
        state.setDownload(false);
        QImage image(100, 12, QImage::Format_RGB32);
        image.fill(Qt::black);
        {
            QPainter painter(&image);
            itePaintMediaProgress(&painter, image.rect(), &state, .25, Qt::white);
        }
        QCOMPARE(image.pixelColor(10, 6), QColor(Qt::white)); // Playback stays visible.
        QVERIFY(image.pixelColor(10, 1).blue() > 80);         // Cache remains visible around it.
        QCOMPARE(image.pixelColor(60, 6), QColor(Qt::black)); // Real gap in availability.
        QVERIFY(image.pixelColor(90, 6).blue() > 80);
        image.fill(Qt::black);
        {
            QPainter painter(&image);
            itePaintMediaProgress(&painter, image.rect(), &state, .25, Qt::white, true);
        }
        QCOMPARE(image.pixelColor(90, 6), QColor(Qt::white));
        // Download/save progress alone is not proof of cached/verified bytes.
        state.setCachedRanges({});
        state.setDownload(true, .9);
        image.fill(Qt::black);
        {
            QPainter painter(&image);
            itePaintMediaProgress(&painter, image.rect(), &state, 0, Qt::white);
        }
        QCOMPARE(image.pixelColor(50, 6), QColor(Qt::black));
        state.setDownload(false, -1, "network error");
        QVERIFY(iteMediaDownloadText(&state).contains("network error"));
    }

    void mediaSliderPaintsOneAlignedTrackWithDistinctCachedColor()
    {
        TestMediaSlider slider;
        slider.resize(420, 36);
        slider.setRange(0, 10000);
        slider.setValue(5000);
        QPalette palette = slider.palette();
        palette.setColor(QPalette::Highlight, QColor(20, 190, 240));
        palette.setColor(QPalette::Mid, QColor(45, 45, 45));
        slider.setPalette(palette);

        ITEMediaState state;
        slider.setMediaState(&state);
        slider.show();
        QTRY_VERIFY(slider.isVisible());
        const QImage empty = slider.grab().toImage();

        // A known contiguous cached prefix starts at the same logical zero as
        // playback. No native groove should paint a second colored prefix.
        state.setCachedRanges({ { 0, .95 } });
        const QImage painted = slider.grab().toImage();
        const QRect groove = slider.grooveRect();
        const int origin = slider.positionForValue(0).x();
        const int finish = slider.positionForValue(10000).x();
        const int width = finish - origin;
        QVERIFY(width > 20);
        QVERIFY(groove.height() >= 2);
        const int y = groove.center().y();

        const QColor played = painted.pixelColor(origin + width / 4, y);
        const QColor cached = painted.pixelColor(origin + width * 3 / 4, y);
        QVERIFY2(played.green() > cached.green() + 15, "Playback and cache must have distinct colors");
        QVERIFY(qAbs(cached.red() - cached.blue()) < 25); // Neutral cache, not another blue stripe.

        const int leftOfTrack = origin - 2;
        if (leftOfTrack >= 0)
            QCOMPARE(painted.pixelColor(leftOfTrack, y), empty.pixelColor(leftOfTrack, y));
        if (groove.top() > 0)
            QCOMPARE(painted.pixelColor(origin + width / 4, groove.top() - 1),
                     empty.pixelColor(origin + width / 4, groove.top() - 1));
    }

    void inlinePlayerTransfersWithoutRecreatingDecoder()
    {
        TextEdit edit;
        InteractiveText text(&edit);
        VideoController controller(&text);
        controller.insert(QUrl::fromLocalFile(QStringLiteral(QITE_TEST_VIDEO)));
        edit.show();
        QTRY_VERIFY(edit.findChild<QWidget *>(QStringLiteral("qite-video-player")));
        auto *widget = edit.findChild<QWidget *>(QStringLiteral("qite-video-player"));
        auto *play = widget->findChild<QToolButton *>(QStringLiteral("qite-video-play"));
        auto *popup = widget->findChild<QToolButton *>(QStringLiteral("qite-video-window-button"));
        auto *full = widget->findChild<QToolButton *>(QStringLiteral("qite-video-fullscreen-button"));
        QVERIFY(play && popup && full);
        play->click();
        auto *decoder = widget->findChild<QMediaPlayer *>();
        QVERIFY(decoder);
        QWidget host;
        host.resize(720, 420);
        host.show();
        QCoreApplication::processEvents();
        std::function<bool()> restore;
        QPointer<QWidget> borrowed;
        int transfers = 0;
        controller.setPlayerTransferHandler(
            [&](const QUrl &, QWidget *player, std::function<bool()> callback, bool fullscreen) {
                if (fullscreen || player != widget)
                    return false;
                borrowed = player;
                restore = std::move(callback);
                ++transfers;
                player->setParent(&host);
                player->show();
                return true;
            });
        popup->click();
        QCOMPARE(transfers, 1);
        QVERIFY(borrowed);
        QCOMPARE(borrowed->parentWidget(), &host);
        QCOMPARE(borrowed->findChild<QMediaPlayer *>(), decoder);
        QVERIFY(full->isHidden());
        QVERIFY(popup->isHidden());
        QVERIFY(restore);
        QVERIFY(restore());
        QTRY_COMPARE(borrowed->parentWidget(), edit.viewport());
        QCOMPARE(borrowed->findChild<QMediaPlayer *>(), decoder);
        QVERIFY(!full->isHidden());
        QVERIFY(!popup->isHidden());
        auto *durationLabel = widget->findChild<QLabel *>(QStringLiteral("qite-video-duration"));
        QVERIFY(durationLabel);
        QVERIFY(!durationLabel->text().contains(QStringLiteral(" / "))); // Current time is on the seek slider.
        // Without a host handler, qite's own fullscreen must still reparent
        // the same decoder rather than recreate it.
        controller.setPlayerTransferHandler({});
        QPointer<QMediaPlayer> liveDecoder(decoder);
        full->click();
        QTRY_VERIFY(widget->window()->isFullScreen());
        QCOMPARE(widget->findChild<QMediaPlayer *>(), liveDecoder.data());
        QTest::keyClick(widget->window(), Qt::Key_Escape);
        QTRY_VERIFY(!widget->window()->isFullScreen());
        QCOMPARE(widget->findChild<QMediaPlayer *>(), liveDecoder.data());
    }

    void videoSliderClickSeeksToAbsolutePosition()
    {
        TestMediaSlider slider;
        slider.setRange(0, 10000);
        slider.setPageStep(25); // A normal QSlider moves only one page per groove click.
        slider.resize(520, 35);
        slider.show();
        QTRY_VERIFY(slider.isVisible());

        const auto clickAt = [&slider](int percent) {
            // Stay clear of the handle and use the center of the groove.
            QTest::mouseClick(&slider, Qt::LeftButton, Qt::NoModifier, slider.positionForValue(percent * 100));
            QVERIFY2(slider.lastReleaseAccepted,
                     "A direct seek must consume mouse release, not propagate click-to-pause to the video player");
            QVERIFY2(qAbs(slider.value() - percent * 100) <= 100,
                     qPrintable(QStringLiteral("clicked %1% but slider value is %2").arg(percent).arg(slider.value())));
        };
        clickAt(80);
        clickAt(20);
        clickAt(95);
        // 95% of a two-hour video must be about 114 minutes, not 5 seconds
        // nearer to the previous position.
        const qint64 duration = 120LL * 60 * 1000;
        QVERIFY(qAbs(duration * slider.value() / slider.maximum() - duration * 95 / 100) <= 72000);

        // Normal handle clicks still enter Qt's drag mode.
        slider.setValue(5000); // Handle is centered across desktop styles.
        QSignalSpy pressed(&slider, &QSlider::sliderPressed);
        QTest::mousePress(&slider, Qt::LeftButton, Qt::NoModifier, slider.rect().center());
        QCOMPARE(pressed.count(), 1);
        QVERIFY(slider.isSliderDown());
        QTest::mouseRelease(&slider, Qt::LeftButton);
        QVERIFY(!slider.isSliderDown());
    }

    void videoDownloadAndCache()
    {
        TextEdit        edit;
        InteractiveText text(&edit);
        VideoController video(&text);
        StateOpener     opener;
        const QUrl      url("test:video");
        video.insert(url, &opener);
        edit.show();
        QTRY_VERIFY(edit.findChild<ITEVideoFrameWidget *>());
        auto *controls = edit.findChild<QWidget *>("qite-video-controls");
        QVERIFY(controls);
        QVERIFY(controls->styleSheet().contains(QStringLiteral("background: transparent")));
        auto *standaloneFullscreen = controls->findChild<QToolButton *>("qite-video-fullscreen-button");
        auto *standalonePlay = controls->findChild<QToolButton *>("qite-video-play");
        QVERIFY(standaloneFullscreen && !standaloneFullscreen->isHidden());
        QVERIFY(standalonePlay && standalonePlay->autoRaise());
        QVERIFY(!edit.findChild<QToolButton *>("qite-video-download"));
        edit.clear();
        video.insert(url, &opener, QSize(320, 220), true);
        QTRY_VERIFY(edit.findChild<QToolButton *>("qite-video-download"));
        QTest::qWait(30);
        auto       download = edit.findChild<QToolButton *>("qite-video-download");
        QSignalSpy requested(&video, &ITEVideoController::downloadRequested);
        QSignalSpy changed(edit.document(), &QTextDocument::contentsChanged);
        QSignalSpy resized(edit.document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged);
        edit.paints = video.draws = 0;
        opener.state.setCachedRanges({ { 0, .1 }, { .8, 1 } });
        opener.state.setDownload(true, .2);
        QTest::qWait(30);
        QVERIFY(!download->isEnabled());
        QCOMPARE(changed.count(), 0);
        QCOMPARE(resized.count(), 0);
        QCOMPARE(edit.paints, 0);
        QCOMPARE(video.draws, 0);
        download->click();
        QCOMPARE(requested.count(), 0);
        opener.state.setDownload(false);
        download->click();
        QCOMPARE(requested.count(), 1);
        QCOMPARE(requested.first().first().toUrl(), url);
        QCOMPARE(opener.opens, 0); // Saving does not start playback.
        edit.findChild<QToolButton *>("qite-video-fullscreen-button")->click();
        QTRY_VERIFY(download->window()->isFullScreen());
        QPointer<QWidget> fullscreen = download->window();
        download->click();
        QCOMPARE(requested.count(), 2);
        QCOMPARE(opener.opens, 0);
        edit.clear();
        QTest::qWait(20);
        opener.state.setCachedRanges({}); // Detached player still observes the shared state.
        fullscreen->close();
        QTRY_VERIFY(fullscreen.isNull());
        opener.state.setCachedRanges({ { 0, .5 } }); // Closed player disconnects safely.
    }

    void audioDownloadAndCache()
    {
        TextEdit        edit;
        InteractiveText text(&edit);
        AudioController audio(&text, &edit);
        StateOpener     opener;
        const QUrl      url("test:audio");
        const auto      normal  = audio.makeFormat(url, &opener);
        const auto      enabled = audio.makeFormat(url, &opener, true);
        const auto      small   = audio.intrinsicSize(edit.document(), 0, normal);
        const auto      large   = audio.intrinsicSize(edit.document(), 0, enabled);
        QVERIFY(large.width() > small.width());
        QCOMPARE(large.height(), small.height());
        text.insert(InteractiveTextFormat(enabled));
        QSignalSpy metadata(edit.document(), &QTextDocument::contentsChanged);
        edit.show();
        QTRY_VERIFY(metadata.count() > 0); // Wait for the existing asynchronous metadata update.
        QTest::qWait(20);
        QSignalSpy changed(edit.document(), &QTextDocument::contentsChanged);
        opener.state.setCachedRanges({ { .2, .5 } });
        QTest::qWait(20);
        QCOMPARE(changed.count(), 0);
        QSignalSpy requested(&audio, &ITEAudioController::downloadRequested);
        auto       selected = text.findElement(InteractiveTextFormat::id(enabled));
        QVERIFY(!selected.isNull());
        InteractiveTextElementController::Event click { nullptr, InteractiveTextElementController::EventType::Click,
                                                        QPoint(int(large.width() - large.height() / 2),
                                                               int(large.height() / 2)) };
        audio.mouseEvent(click, {}, selected);
        QCOMPARE(requested.count(), 1);
        QCOMPARE(requested.first().first().toUrl(), url);
        opener.state.setDownload(true, .4);
        audio.mouseEvent(click, {}, selected);
        QCOMPARE(requested.count(), 1);
        QCOMPARE(opener.opens, 0);
        QVERIFY(edit.findChildren<QMediaPlayer *>().isEmpty());
        edit.clear();
        opener.state.setCachedRanges({});
    }

    void queuedFrames()
    {
        // Exercise producer-to-GUI delivery while the GUI is busy, then destroy
        // the receiver with another delivery pending.
        auto output = new ITEVideoFrameWidget;
        output->resize(160, 90);
        output->show();
        std::thread producer([output] {
            for (int i = 0; i < 240; ++i) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
                QVideoFrame frame(QVideoFrameFormat(QSize(160, 90), QVideoFrameFormat::Format_BGRX8888));
                frame.map(QVideoFrame::WriteOnly);
                memset(frame.bits(0), i, size_t(frame.mappedBytes(0)));
                frame.unmap();
                emit output->videoSink()->videoFrameChanged(frame);
#else
                QVideoFrame frame(160 * 90 * 4, QSize(160, 90), 160 * 4, QVideoFrame::Format_RGB32);
                frame.map(QAbstractVideoBuffer::WriteOnly);
                memset(frame.bits(), i, size_t(frame.mappedBytes()));
                frame.unmap();
                emit output->videoSurface()->frameReady(frame, QSize(160, 90), false, {});
#endif
            }
        });
        producer.join();
        QTRY_COMPARE(output->grab().toImage().pixelColor(QPoint(80, 45)), QColor(239, 239, 239));
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        emit output->videoSink()->videoFrameChanged(QVideoFrame());
#else
        emit output->videoSurface()->frameReady(QVideoFrame(), {}, false, {});
#endif
        delete output;
        QCoreApplication::processEvents();
    }

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
    void surfaceViewport()
    {
        ITEVideoFrameWidget output;
        output.resize(80, 80);
        QVideoSurfaceFormat format(QSize(4, 2), QVideoFrame::Format_RGB32);
        format.setViewport(QRect(1, 0, 2, 2));
        format.setScanLineDirection(QVideoSurfaceFormat::BottomToTop);
        QVERIFY(output.videoSurface()->start(format));
        QImage image(4, 2, QImage::Format_RGB32);
        image.fill(Qt::red); // Cropped pixels must not be displayed.
        image.setPixelColor(1, 0, Qt::green);
        image.setPixelColor(2, 0, Qt::green);
        image.setPixelColor(1, 1, Qt::cyan);
        image.setPixelColor(2, 1, Qt::cyan);
        output.videoSurface()->present(QVideoFrame(image));
        output.show();
        // Sample away from the interpolated boundary between the two rows.
        QTRY_COMPARE(output.grab().toImage().pixelColor(20, 10), QColor(Qt::cyan));
        QCOMPARE(output.grab().toImage().pixelColor(20, 70), QColor(Qt::green));
    }
#endif

    void fullscreen()
    {
        TextEdit        edit;
        InteractiveText text(&edit);
        VideoController video(&text);
        video.insert(QUrl::fromLocalFile(QStringLiteral(QITE_TEST_VIDEO)));
        edit.insertPlainText("\n" + QString("chat\n").repeated(100));
        edit.moveCursor(QTextCursor::Start);
        edit.show();
        QTRY_VERIFY(edit.findChild<ITEVideoFrameWidget *>());
        auto frame = edit.findChild<ITEVideoFrameWidget *>();
        QCOMPARE(frame->cursor().shape(), Qt::PointingHandCursor); // Click toggles playback.
        auto inlinePlayer = frame->parentWidget();
        auto button       = inlinePlayer->findChild<QToolButton *>(QStringLiteral("qite-video-fullscreen-button"));
        auto controls     = inlinePlayer->findChild<QWidget *>(QStringLiteral("qite-video-controls"));
        QVERIFY(button);
        QSignalSpy changed(edit.document(), &QTextDocument::contentsChanged);
        auto       fullscreenWindow = []() -> QWidget       *{
            for (auto widget : QApplication::topLevelWidgets())
                if (widget->objectName() == QLatin1String("qite-video-fullscreen") && widget->isVisible())
                    return widget;
            return nullptr;
        };
        button->click();
        QTRY_VERIFY(fullscreenWindow());
        QPointer<QWidget> full = fullscreenWindow();
        QVERIFY(full->isFullScreen());
        QVERIFY(QTest::qWaitForWindowExposed(full));
        QCOMPARE(frame->window(), full.data());
        QTRY_COMPARE(frame->geometry(), full->rect());
        QVERIFY(full->rect().contains(controls->geometry()));
        QVERIFY(controls->isVisible());
        QVERIFY(!edit.viewport()->testAttribute(Qt::WA_NativeWindow));
        moveMouse(frame, QPoint(10, 10));
        // Wayland may send delayed enter/move events after configuring the
        // fullscreen window; each correctly restarts the two-second idle timer.
        QTRY_VERIFY_WITH_TIMEOUT(controls->isHidden(), 8000);
        moveMouse(frame, QPoint(30, 30));
        QTRY_VERIFY(controls->isVisible());
        QCOMPARE(frame->cursor().shape(), Qt::ArrowCursor);
        // Exit must work even while the controls are hidden.
        QTRY_VERIFY_WITH_TIMEOUT(controls->isHidden(), 8000);
        QTest::keyClick(full, Qt::Key_Escape);
        QTRY_VERIFY(full.isNull());
        QCOMPARE(frame->parentWidget(), inlinePlayer);
        QVERIFY(controls->isVisible());
        QCOMPARE(changed.count(), 0);
        QVERIFY(!edit.viewport()->testAttribute(Qt::WA_NativeWindow));
        button->click();
        QTRY_VERIFY(fullscreenWindow());
        full = fullscreenWindow();
        button->click();
        QTRY_VERIFY(full.isNull());
        button->click();
        QTRY_VERIFY(fullscreenWindow());
        full = fullscreenWindow();
        full->close();
        QTRY_VERIFY(full.isNull());
        button->click();
        QTRY_VERIFY(fullscreenWindow());
        full = fullscreenWindow();
        full->showNormal(); // Native/window-manager exit restores inline too.
        QTRY_VERIFY(full.isNull());
        QTest::mouseDClick(frame, Qt::LeftButton);
        QTRY_VERIFY(fullscreenWindow());
        full = fullscreenWindow();
        QTest::mouseDClick(frame, Qt::LeftButton);
        QTRY_VERIFY(full.isNull());
        button->click();
        QTRY_VERIFY(fullscreenWindow());
        full = fullscreenWindow();
        edit.clear();     // Pruning the chat must NOT close an undocked player.
        QTest::qWait(30); // Let the document's queued synchronization orphan the player.
        QTRY_VERIFY(!full.isNull());
        QVERIFY(full->isFullScreen());
        QCOMPARE(frame->window(), full.data());
        QVERIFY(edit.findChildren<ITEVideoFrameWidget *>().isEmpty());
        QTest::keyClick(full, Qt::Key_Escape);
        QTRY_VERIFY(full && !full->isFullScreen()); // No inline anchor: keep a normal window.
        QCOMPARE(full->objectName(), QStringLiteral("qite-video-window"));
        full->close();
        QTRY_VERIFY(full.isNull());
    }

    void separateWindowOutlivesChatMessage()
    {
        TextEdit        edit;
        InteractiveText text(&edit);
        VideoController video(&text);
        StateOpener     opener;
        video.insert(QUrl(QStringLiteral("test:video")), &opener);
        edit.insertPlainText("\n" + QString("chat\n").repeated(150));
        edit.moveCursor(QTextCursor::Start);
        edit.show();
        QTRY_VERIFY(edit.findChild<ITEVideoFrameWidget *>());
        auto frame        = edit.findChild<ITEVideoFrameWidget *>();
        auto inlinePlayer = frame->parentWidget();
        auto detach       = inlinePlayer->findChild<QToolButton *>(QStringLiteral("qite-video-window-button"));
        QVERIFY(detach);
        QCOMPARE(detach->toolTip(), QStringLiteral("Open in separate window"));

        auto play = inlinePlayer->findChild<QToolButton *>(QStringLiteral("qite-video-play"));
        QVERIFY(play);
        play->click();
        QPointer<QMediaPlayer> media = inlinePlayer->findChild<QMediaPlayer *>();
        QVERIFY(media);
        QTRY_COMPARE(opener.opens, 1);

        detach->click();
        auto              popup  = frame->window();
        QPointer<QWidget> window = popup;
        QVERIFY(popup != &edit);
        QCOMPARE(popup->objectName(), QStringLiteral("qite-video-window"));
        QVERIFY(popup->isVisible());
        QVERIFY(!popup->isFullScreen());
        QCOMPARE(popup->windowTitle(), ITEVideoController::tr("Video"));
        QCOMPARE(popup->findChild<QMediaPlayer *>(), media.data());
        QTRY_COMPARE(opener.opens, 1);

        // Scrolling the original message away must not hide or pause the window.
        edit.verticalScrollBar()->setValue(edit.verticalScrollBar()->maximum());
        QCoreApplication::processEvents();
        QVERIFY(window && window->isVisible());
        QCOMPARE(media->parent(), static_cast<QObject *>(inlinePlayer)); // The decoder stays with its VideoPlayer.
        QTRY_COMPARE(opener.opens, 1);

        // The pop-out control toggles back to inline when its message survives.
        detach->click();
        QTRY_VERIFY(window.isNull());
        QCOMPARE(frame->parentWidget(), inlinePlayer);
        QCOMPARE(inlinePlayer->parentWidget(), edit.viewport());
        QCOMPARE(inlinePlayer->findChild<QMediaPlayer *>(), media.data());

        // Pop out once more, then delete the entire chat log.
        edit.verticalScrollBar()->setValue(0);
        QTRY_VERIFY(inlinePlayer->isVisible());
        detach->click();
        popup  = frame->window();
        window = popup;
        QVERIFY(popup != &edit);
        edit.clear();
        QTRY_VERIFY(window && window->isVisible());
        QTRY_VERIFY(!detach->isEnabled()); // In-memory message anchor has been removed.
        QCOMPARE(frame->window(), window.data());
        QCOMPARE(window->findChild<QMediaPlayer *>(), media.data());
        QTRY_COMPARE(opener.opens, 1);
        QVERIFY(edit.findChildren<ITEVideoFrameWidget *>().isEmpty());

        window->close();
        QTRY_VERIFY(window.isNull());
        QVERIFY(media.isNull()); // Window deletion releases decoder and stream.
    }

    void detachedWindowSurvivesControllerDestruction()
    {
        StateOpener            opener;
        QPointer<QWidget>      detached;
        QPointer<QMediaPlayer> media;
        QPointer<QToolButton>  download;
        {
            TextEdit        edit;
            InteractiveText text(&edit);
            {
                VideoController video(&text);
                video.insert(QUrl(QStringLiteral("test:video")), &opener, QSize(320, 220), true);
                edit.show();
                QTRY_VERIFY(edit.findChild<ITEVideoFrameWidget *>());
                auto widget = edit.findChild<ITEVideoFrameWidget *>()->parentWidget();
                auto play   = widget->findChild<QToolButton *>(QStringLiteral("qite-video-play"));
                QVERIFY(play);
                play->click();
                media    = widget->findChild<QMediaPlayer *>();
                download = widget->findChild<QToolButton *>(QStringLiteral("qite-video-download"));
                QVERIFY(download && download->isEnabled());
                QVERIFY(media);
                auto detach = widget->findChild<QToolButton *>(QStringLiteral("qite-video-window-button"));
                QVERIFY(detach);
                detach->click();
                detached = widget->window();
                QVERIFY(detached && detached->isVisible());
            } // The controller no longer owns the detached player.
            QVERIFY(detached && detached->isVisible());
            QVERIFY(download && !download->isEnabled());
            opener.state.setCachedRanges({ { 0, 1 } });
            QVERIFY(!download->isEnabled());
        } // Even destroying QTextEdit leaves the top-level video window.
        QVERIFY(detached && detached->isVisible());
        QVERIFY(media);
        detached->close();
        QTRY_VERIFY(detached.isNull());
        QVERIFY(media.isNull());
    }

    void separateWindowCanToggleFullscreenWithoutReopening()
    {
        TextEdit        edit;
        InteractiveText text(&edit);
        VideoController video(&text);
        StateOpener     opener;
        video.insert(QUrl(QStringLiteral("test:video")), &opener);
        edit.show();
        QTRY_VERIFY(edit.findChild<ITEVideoFrameWidget *>());
        auto widget = edit.findChild<ITEVideoFrameWidget *>()->parentWidget();
        widget->findChild<QToolButton *>(QStringLiteral("qite-video-play"))->click();
        auto media = widget->findChild<QMediaPlayer *>();
        QVERIFY(media);
        auto detach     = widget->findChild<QToolButton *>(QStringLiteral("qite-video-window-button"));
        auto fullscreen = widget->findChild<QToolButton *>(QStringLiteral("qite-video-fullscreen-button"));
        QVERIFY(detach);
        QVERIFY(fullscreen);
        detach->click();
        QPointer<QWidget> window = widget->window();
        QVERIFY(window && window->isVisible());
        fullscreen->click();
        QTRY_VERIFY(window->isFullScreen());
        QCOMPARE(window->objectName(), QStringLiteral("qite-video-fullscreen"));
        QCOMPARE(window->findChild<QMediaPlayer *>(), media);
        fullscreen->click();
        QTRY_VERIFY(!window->isFullScreen());
        QCOMPARE(window->objectName(), QStringLiteral("qite-video-window"));
        QCOMPARE(window->findChild<QMediaPlayer *>(), media);
        QTRY_COMPARE(opener.opens, 1);
        window->close();
        QTRY_VERIFY(window.isNull());
        QCOMPARE(widget->parentWidget(), edit.viewport());
    }

    void detachedPlaybackContinuesAfterPruning()
    {
        if (!qEnvironmentVariableIntValue("QITE_TEST_PLAYBACK"))
            QSKIP("Enable QITE_TEST_PLAYBACK with a working WebM decoder");

        TextEdit        edit;
        InteractiveText text(&edit);
        VideoController video(&text);
        video.insert(QUrl::fromLocalFile(QStringLiteral(QITE_TEST_VIDEO)));
        edit.show();
        QTRY_VERIFY(edit.findChild<ITEVideoFrameWidget *>());
        auto widget = edit.findChild<ITEVideoFrameWidget *>()->parentWidget();
        auto play   = widget->findChild<QToolButton *>(QStringLiteral("qite-video-play"));
        auto popout = widget->findChild<QToolButton *>(QStringLiteral("qite-video-window-button"));
        QVERIFY(play);
        QVERIFY(popout);
        play->click();
        QPointer<QMediaPlayer> player = widget->findChild<QMediaPlayer *>();
        QVERIFY(player);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 200, 10000);
        popout->click();
        QPointer<QWidget> window = widget->window();
        QVERIFY(window && window->isVisible());
        edit.clear();
        QTRY_VERIFY(window && window->isVisible());
        const qint64 previous = player->position();
        QTRY_VERIFY_WITH_TIMEOUT(player && player->position() > previous + 200, 5000);
        window->close();
        QTRY_VERIFY(window.isNull());
        QVERIFY(player.isNull());
    }

    void detachedStreamSurvivesChatAndClosesOnce()
    {
        BufferOpener           opener;
        QPointer<QWidget>      detached;
        QPointer<QMediaPlayer> media;
        {
            TextEdit        edit;
            InteractiveText text(&edit);
            VideoController video(&text);
            video.insert(QUrl::fromLocalFile(QStringLiteral(QITE_TEST_VIDEO)), &opener);
            edit.show();
            QTRY_VERIFY(edit.findChild<ITEVideoFrameWidget *>());
            auto widget = edit.findChild<ITEVideoFrameWidget *>()->parentWidget();
            widget->findChild<QToolButton *>(QStringLiteral("qite-video-play"))->click();
            media = widget->findChild<QMediaPlayer *>();
            widget->findChild<QToolButton *>(QStringLiteral("qite-video-window-button"))->click();
            detached = widget->window();
            QTRY_COMPARE(opener.opens, 1);
            QVERIFY(opener.device);
        }
        QVERIFY(detached && media && opener.device);
        QCOMPARE(opener.closes, 0);
        detached->close();
        QTRY_VERIFY(detached.isNull());
        QVERIFY(media.isNull());
        QVERIFY(opener.device.isNull());
        QCOMPARE(opener.closes, 1);
        QCOMPARE(opener.aborts, 1); // Interrupt while the device is still alive, then close after decoder teardown.
    }

    void openerCanDieBeforeDetachedWindow()
    {
        auto                   opener = new BufferOpener;
        QPointer<QWidget>      detached;
        QPointer<QWidget>      widget;
        QPointer<QMediaPlayer> media;
        QPointer<QIODevice>    device;
        {
            TextEdit        edit;
            InteractiveText text(&edit);
            VideoController video(&text);
            video.insert(QUrl::fromLocalFile(QStringLiteral(QITE_TEST_VIDEO)), opener);
            edit.show();
            QTRY_VERIFY(edit.findChild<ITEVideoFrameWidget *>());
            widget = edit.findChild<ITEVideoFrameWidget *>()->parentWidget();
            widget->findChild<QToolButton *>(QStringLiteral("qite-video-play"))->click();
            widget->findChild<QToolButton *>(QStringLiteral("qite-video-window-button"))->click();
            detached = widget->window();
            media    = widget->findChild<QMediaPlayer *>();
            QTRY_COMPARE(opener->opens, 1);
            device   = opener->device;
        }
        delete opener; // PsiAccount deletes its FileSharingDeviceOpener after closing chats.
        QVERIFY(detached && widget);
        QVERIFY(media.isNull());
        QVERIFY(device.isNull());
        QVERIFY(!widget->findChild<QToolButton *>(QStringLiteral("qite-video-play"))->isEnabled());
        detached->close();
        QTRY_VERIFY(detached.isNull());
    }

    void openerCanDieBeforePlayerMaterialization()
    {
        TextEdit        edit;
        InteractiveText text(&edit);
        VideoController video(&text);
        {
            BufferOpener opener;
            video.insert(QUrl::fromLocalFile(QStringLiteral(QITE_TEST_VIDEO)), &opener);
        }
        edit.show();
        QTRY_VERIFY(edit.findChild<ITEVideoFrameWidget *>());
        auto widget = edit.findChild<ITEVideoFrameWidget *>()->parentWidget();
        auto play   = widget->findChild<QToolButton *>(QStringLiteral("qite-video-play"));
        QVERIFY(play && !play->isEnabled());
        play->click();
        QVERIFY(!widget->findChild<QMediaPlayer *>());
    }

    void resizeStress()
    {
        class Window : public QMainWindow {
        public:
            QSplitter *splitter = nullptr;
            void       resizeEvent(QResizeEvent *event) override
            {
                QMainWindow::resizeEvent(event);
                if (splitter && isVisible()) {
                    const auto sizes = splitter->sizes();
                    if (sizes.size() == 2)
                        splitter->setSizes({ 211, sizes[1] + sizes[0] - 211 });
                }
            }
        } window;
        window.splitter = new QSplitter(&window);
        window.setCentralWidget(window.splitter);
        window.splitter->addWidget(new QLabel("Roster"));
        auto host = new QWidget;
        window.splitter->addWidget(host);
        for (int i = 0; i < 5; ++i) {
            auto layout = new QVBoxLayout(host);
            auto child  = new QFrame;
            child->setFrameStyle(QFrame::StyledPanel);
            layout->addWidget(child);
            host = child;
        }
        auto layout = new QVBoxLayout(host);
        auto edit   = new TextEdit;
        layout->addWidget(edit);
        InteractiveText text(edit);
        VideoController video(&text);
        video.insert(QUrl::fromLocalFile(QStringLiteral(QITE_TEST_VIDEO)));
        edit->insertPlainText("\n" + QString("chat\n").repeated(200));
        edit->moveCursor(QTextCursor::Start);
        window.resize(900, 600);
        window.show();
        QTRY_VERIFY(edit->findChild<ITEVideoFrameWidget *>());
        if (qEnvironmentVariableIntValue("QITE_TEST_PLAYBACK")) {
            edit->findChild<QToolButton *>(QStringLiteral("qite-video-play"))->click();
            const auto player = edit->findChild<QMediaPlayer *>();
            QVERIFY(player);
            QTRY_VERIFY_WITH_TIMEOUT(player->position() > 0, 10000);
        }
        for (int i = 0; i < 100; ++i) {
            window.resize(750 + i * 13 % 400, 450 + i * 19 % 250);
            QTest::qWait(3);
        }
        // A native video window promotes the entire QTextEdit ancestor chain
        // to native windows, allowing Wayland exposes during resize/layout.
        QVERIFY(!edit->viewport()->testAttribute(Qt::WA_NativeWindow));
        QCOMPARE(edit->maxPaintDepth, 1);
    }

    void placement_data()
    {
        QTest::addColumn<int>("mode");
        QTest::newRow("left") << 0;
        QTest::newRow("center") << 1;
        QTest::newRow("rtl") << 2;
        QTest::newRow("table") << 3;
        QTest::newRow("mixed-rtl") << 4;
    }

    void placement()
    {
        QFETCH(int, mode);
        TextEdit        edit;
        InteractiveText text(&edit);
        VideoController video(&text);
        if (mode == 1)
            edit.setStyleSheet(QStringLiteral("QTextEdit { background: #f5f6f8; font-size: 14px; }"));
        if (mode == 3) {
            auto cursor = edit.textCursor();
            auto table  = cursor.insertTable(2, 2);
            edit.setTextCursor(table->cellAt(1, 1).firstCursorPosition());
        }
        QTextBlockFormat block;
        if (mode == 1)
            block.setAlignment(Qt::AlignHCenter);
        if (mode == 2 || mode == 4)
            block.setLayoutDirection(Qt::RightToLeft);
        edit.textCursor().setBlockFormat(block);
        if (mode == 4)
            edit.insertPlainText(QStringLiteral("\u05d0\u05d1\u05d2 abc "));
        video.insert(QUrl::fromLocalFile(QStringLiteral(QITE_TEST_VIDEO)));
        if (mode == 4)
            edit.insertPlainText(QStringLiteral(" \u05d0\u05d1\u05d2 def"));
        edit.show();
        QTRY_VERIFY(edit.findChild<ITEVideoFrameWidget *>());
        auto widget = edit.findChild<ITEVideoFrameWidget *>()->parentWidget();
        // Compare with the rect actually supplied by QTextDocument's renderer,
        // rather than duplicating the geometry calculation in the assertion.
        const QPoint scroll(edit.horizontalScrollBar()->value(), edit.verticalScrollBar()->value());
        QCOMPARE(widget->geometry(), video.objectRect.toRect().translated(-scroll));
        auto time = widget->findChild<QLabel *>();
        QVERIFY(time);
        QCOMPARE(time->palette().color(time->foregroundRole()), QColor(Qt::white));
    }

    void openerLifetime()
    {
        if (!qEnvironmentVariableIntValue("QITE_TEST_PLAYBACK"))
            QSKIP("Enable QITE_TEST_PLAYBACK to test with a WebM/VP8 multimedia backend");
        class Opener : public ITEMediaOpener {
        public:
            int        opened = 0, closed = 0;
            QIODevice *open(QUrl &url) override
            {
                ++opened;
                QFile file(QStringLiteral(QITE_TEST_VIDEO));
                if (!file.open(QIODevice::ReadOnly))
                    return nullptr;
                auto buffer = new QBuffer;
                buffer->setData(file.readAll());
                buffer->open(QIODevice::ReadOnly);
                url = QUrl::fromLocalFile(QStringLiteral(QITE_TEST_VIDEO));
                return buffer;
            }
            void close(QIODevice *device) override
            {
                ++closed;
                delete device;
            }
            QVariant metadata(const QUrl &) override { return {}; }
        } opener;
        TextEdit        edit;
        InteractiveText text(&edit);
        VideoController video(&text);
        video.insert(QUrl(QStringLiteral("share:test")), &opener);
        edit.show();
        QTRY_VERIFY(edit.findChild<QToolButton *>());
        QCOMPARE(opener.opened, 0);
        edit.findChild<QToolButton *>()->click();
        QTRY_COMPARE(opener.opened, 1);
        auto player = edit.findChild<QMediaPlayer *>();
        QVERIFY(player);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 0, 10000);
        auto fullscreenButton = edit.findChild<QToolButton *>(QStringLiteral("qite-video-fullscreen-button"));
        fullscreenButton->click();
        QVERIFY(fullscreenButton->window()->isFullScreen());
        QCOMPARE(fullscreenButton->window()->findChild<QMediaPlayer *>(), player);
        QCOMPARE(opener.opened, 1);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QCOMPARE(player->playbackState(), QMediaPlayer::PlayingState);
#else
        QCOMPARE(player->state(), QMediaPlayer::PlayingState);
#endif
        fullscreenButton->click();
        QCOMPARE(opener.opened, 1);
        edit.clear();
        QTRY_COMPARE(opener.closed, 1);
        QVERIFY(edit.findChildren<QMediaPlayer *>().isEmpty());
    }

    void resumeExpiredStream()
    {
        if (!qEnvironmentVariableIntValue("QITE_TEST_PLAYBACK"))
            QSKIP("Enable QITE_TEST_PLAYBACK to test with a WebM/VP8 multimedia backend");
        class Opener : public BufferOpener {
        public:
            bool expired = false;
            int retries = 0;
#if QT_VERSION < QT_VERSION_CHECK(6, 5, 0)
            // Psi uses URL inputs with GStreamer and seekable devices with
            // FFmpeg. Resolve the test URL locally instead of running a proxy.
            QIODevice *open(QUrl &url) override
            {
                ++opens;
                url = QUrl::fromLocalFile(QStringLiteral(QITE_TEST_VIDEO));
                return nullptr;
            }
#endif
            void abort(QIODevice *stream) override
            {
                QCOMPARE(stream, device.data());
                ++aborts;
            }
            bool reopenOnResume(const QUrl &, QIODevice *stream, qint64) override
            {
                return expired && stream == device.data();
            }
            void retry(const QUrl &) override { ++retries; }
        } opener;
        TextEdit        edit;
        InteractiveText text(&edit);
        VideoController video(&text);
        video.insert(QUrl(QStringLiteral("share:resource")), &opener);
        edit.show();
        QTRY_VERIFY(edit.findChild<QToolButton *>(QStringLiteral("qite-video-play")));
        auto button = edit.findChild<QToolButton *>(QStringLiteral("qite-video-play"));
        button->click();
        QPointer<QMediaPlayer> first = edit.findChild<QMediaPlayer *>();
        QVERIFY(first);
        QTRY_VERIFY(first->isSeekable() && first->position() > 100);
        button->click();
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QTRY_COMPARE(first->playbackState(), QMediaPlayer::PausedState);
#else
        QTRY_COMPARE(first->state(), QMediaPlayer::PausedState);
#endif
        const auto position = first->position();
        button->click();
        QTRY_VERIFY(first && first->position() > position);
        QCOMPARE(opener.opens, 1);
        button->click();
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QTRY_COMPARE(first->playbackState(), QMediaPlayer::PausedState);
#else
        QTRY_COMPARE(first->state(), QMediaPlayer::PausedState);
#endif
        first->setPosition(first->duration() / 2);
        QTRY_VERIFY(qAbs(first->position() - first->duration() / 2) < 100);
        const auto resumeAt = first->position();
        opener.expired = true;
        button->click();
        QVERIFY(first.isNull());
        QTRY_COMPARE(opener.opens, 2);
#if QT_VERSION >= QT_VERSION_CHECK(6, 5, 0)
        QCOMPARE(opener.aborts, 1);
        QCOMPARE(opener.closes, 1);
#endif
        QCOMPARE(opener.retries, 0);
        auto second = edit.findChild<QMediaPlayer *>();
        QVERIFY(second);
        QTRY_VERIFY(second->isSeekable() && second->position() > 0);
        // The backend can briefly report its preroll clock before the seek
        // takes effect. Normal playback from zero must not pass this check.
        QElapsedTimer elapsed;
        elapsed.start();
        QTRY_VERIFY(second->position() > resumeAt + 100);
        const qint64 elapsedMs = elapsed.elapsed();
        second->pause();
        edit.clear();
        QTRY_VERIFY(edit.findChildren<QMediaPlayer *>().isEmpty());
        QVERIFY2(elapsedMs < resumeAt - 200,
                 qPrintable(QStringLiteral("No seek to %1 ms, elapsed %2 ms").arg(resumeAt).arg(elapsedMs)));
    }

    void replayLooksUpCompletedLocalFile()
    {
        if (!qEnvironmentVariableIntValue("QITE_TEST_PLAYBACK"))
            QSKIP("Enable QITE_TEST_PLAYBACK to test with a WebM/VP8 multimedia backend");
        class Opener : public ITEMediaOpener {
        public:
            int        opened = 0, closed = 0;
            QIODevice *open(QUrl &url) override
            {
                ++opened;
                url = QUrl::fromLocalFile(QStringLiteral(QITE_TEST_VIDEO));
                if (opened > 1)
                    return nullptr;
                QFile file(QStringLiteral(QITE_TEST_VIDEO));
                if (!file.open(QIODevice::ReadOnly))
                    return nullptr;
                auto buffer = new QBuffer;
                buffer->setData(file.readAll());
                buffer->open(QIODevice::ReadOnly);
                return buffer;
            }
            void close(QIODevice *device) override
            {
                ++closed;
                delete device;
            }
            QVariant metadata(const QUrl &) override { return {}; }
        } opener;
        TextEdit        edit;
        InteractiveText text(&edit);
        VideoController video(&text);
        video.insert(QUrl(QStringLiteral("share:resource")), &opener);
        edit.show();
        QTRY_VERIFY(edit.findChild<QToolButton *>(QStringLiteral("qite-video-play")));
        auto button = edit.findChild<QToolButton *>(QStringLiteral("qite-video-play"));
        button->click();
        auto player = edit.findChild<QMediaPlayer *>();
        QVERIFY(player);
        QTRY_COMPARE_WITH_TIMEOUT(player->mediaStatus(), QMediaPlayer::EndOfMedia, 10000);
        button->click();
        QTRY_COMPARE(opener.opened, 2);
        QCOMPARE(opener.closed, 1);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QVERIFY(edit.findChild<QMediaPlayer *>()->sourceDevice() == nullptr);
        QVERIFY(edit.findChild<QMediaPlayer *>()->source().isLocalFile());
#endif
    }

    void sourceFailureRequiresExplicitRetry()
    {
        if (!qEnvironmentVariableIntValue("QITE_TEST_PLAYBACK"))
            QSKIP("Enable QITE_TEST_PLAYBACK to test with a WebM/VP8 multimedia backend");
        class Opener : public StateOpener {
        public:
            int        retried = 0;
            QIODevice *open(QUrl &url) override
            {
                ++opens;
                url = QUrl::fromLocalFile(QStringLiteral(QITE_TEST_VIDEO));
                return nullptr;
            }
            void retry(const QUrl &) override
            {
                ++retried;
                state.setSourceError({});
            }
        } opener;
        TextEdit        edit;
        InteractiveText text(&edit);
        VideoController video(&text);
        video.insert(QUrl(QStringLiteral("share:resource")), &opener);
        edit.show();
        QTRY_VERIFY(edit.findChild<QToolButton *>(QStringLiteral("qite-video-play")));
        auto button = edit.findChild<QToolButton *>(QStringLiteral("qite-video-play"));
        button->click();
        auto player = edit.findChild<QMediaPlayer *>();
        QVERIFY(player);
        QTRY_VERIFY_WITH_TIMEOUT(player->position() > 0, 10000);
        opener.state.setSourceError(QStringLiteral("Checksum mismatch"));
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QTRY_COMPARE(player->playbackState(), QMediaPlayer::StoppedState);
#else
        QTRY_COMPARE(player->state(), QMediaPlayer::StoppedState);
#endif
        QTest::qWait(30);
        QTRY_COMPARE(opener.opens, 1);
        QCOMPARE(opener.retried, 0);
        QVERIFY(button->toolTip().contains(QStringLiteral("Checksum mismatch")));
        button->click();
        QCOMPARE(opener.retried, 1);
        QTRY_COMPARE(opener.opens, 2);
    }

    void frameIsolation()
    {
        TextEdit        edit;
        InteractiveText text(&edit);
        VideoController video(&text);
        edit.insertPlainText("Text above\n");
        video.insert(QUrl::fromLocalFile(QStringLiteral(QITE_TEST_VIDEO)));
        edit.insertPlainText("\nText below\n" + QString("Some chat text\n").repeated(2000));
        edit.moveCursor(QTextCursor::Start);
        edit.show();
        QTRY_VERIFY(edit.findChild<ITEVideoFrameWidget *>());
        auto output = edit.findChild<ITEVideoFrameWidget *>();
#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
        QVERIFY(output->videoSurface()->start(QVideoSurfaceFormat(QSize(160, 90), QVideoFrame::Format_RGB32)));
#endif
        QTest::qWait(100);
        QSignalSpy changed(edit.document(), &QTextDocument::contentsChanged);
        QSignalSpy layout(edit.document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged);
        auto       makeFrame = [](int value) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            QVideoFrame frame(QVideoFrameFormat(QSize(160, 90), QVideoFrameFormat::Format_BGRX8888));
            if (frame.map(QVideoFrame::WriteOnly)) {
                memset(frame.bits(0), value, size_t(frame.mappedBytes(0)));
#else
            QVideoFrame frame(160 * 90 * 4, QSize(160, 90), 160 * 4, QVideoFrame::Format_RGB32);
            if (frame.map(QAbstractVideoBuffer::WriteOnly)) {
                memset(frame.bits(), value, size_t(frame.mappedBytes()));
#endif
                frame.unmap();
            }
            return frame;
        };
        auto submit = [output](const QVideoFrame &frame) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            output->videoSink()->setVideoFrame(frame);
#else
            output->videoSurface()->present(frame);
#endif
        };
        submit(makeFrame(0));
        QTest::qWait(100); // Allow one-time output initialization/exposure.
        PaintCounter painted;
        output->installEventFilter(&painted);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QSignalSpy frames(output->videoSink(), &QVideoSink::videoFrameChanged);
#else
        QSignalSpy frames(output->videoSurface(), &ITEVideoSurface::frameReady);
#endif
        edit.paints = video.draws = 0;
        for (int i = 0; i < 120; ++i) {
            // Distinct frames: repeatedly setting the same QVideoFrame may be
            // elided by the sink and would not exercise the repaint path.
            submit(makeFrame(i + 1));
            QTest::qWait(2);
        }
        QCOMPARE(frames.count(), 120);
        QVERIFY(painted.paints > 0);
        const auto image = output->grab().toImage();
        QCOMPARE(image.pixelColor(image.rect().center()), QColor(120, 120, 120));
        QCOMPARE(changed.count(), 0);
        QCOMPARE(layout.count(), 0);
        QCOMPARE(video.draws, 0);
        QCOMPARE(edit.paints, 0);
    }

    void geometryAndRemoval()
    {
        TextEdit        edit;
        InteractiveText text(&edit);
        VideoController video(&text);
        edit.insertPlainText("Above\n");
        video.insert(QUrl::fromLocalFile(QStringLiteral(QITE_TEST_VIDEO)));
        edit.insertPlainText("\n" + QString("chat\n").repeated(200));
        edit.moveCursor(QTextCursor::Start);
        edit.show();
        QTRY_VERIFY(edit.findChild<ITEVideoFrameWidget *>());
        QPointer<QWidget> widget(edit.findChild<ITEVideoFrameWidget *>()->parentWidget());
        auto              cursor = text.findElement(1);
        QVERIFY(!cursor.isNull());
        QCOMPARE(widget->geometry(), text.elementRect(cursor));
        const auto initial = widget->geometry();
        edit.verticalScrollBar()->setValue(50);
        QTRY_COMPARE(widget->geometry(), initial.translated(0, -50));
        QVERIFY(widget->isVisible()); // Partially clipped by the viewport.
        QCOMPARE(widget->parentWidget(), edit.viewport());
        edit.verticalScrollBar()->setValue(500);
        QTRY_VERIFY(!widget->isVisible());
        edit.verticalScrollBar()->setValue(0);
        QTRY_VERIFY(widget->isVisible());
        QTextCursor top(edit.document());
        top.insertText("Inserted above\n");
        QTRY_VERIFY(widget->y() > initial.y());
        cursor = text.findElement(1);
        QTRY_COMPARE(widget->geometry(), text.elementRect(cursor));
        edit.resize(500, 500);
        QTRY_COMPARE(widget->geometry(), text.elementRect(cursor));
        cursor.removeSelectedText();
        QTRY_VERIFY(widget.isNull());
        QVERIFY(edit.findChildren<QMediaPlayer *>().isEmpty());
    }

    void delayedHttpPlayback()
    {
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        if (!qEnvironmentVariableIntValue("QITE_TEST_PLAYBACK"))
            QSKIP("Enable QITE_TEST_PLAYBACK to test with a WebM/VP8 multimedia backend");
        QFile file(QStringLiteral(QITE_TEST_VIDEO));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto bytes = file.readAll();
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost));
        connect(&server, &QTcpServer::newConnection, this, [&] {
            auto socket = server.nextPendingConnection();
            connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            connect(socket, &QTcpSocket::readyRead, socket, [socket, bytes] {
                const auto request = socket->property("request").toByteArray() + socket->readAll();
                socket->setProperty("request", request);
                if (!request.contains("\r\n\r\n") || socket->property("responded").toBool())
                    return;
                socket->setProperty("responded", true);
                // Longer than Qt/FFmpeg's default 20-second socket timeout.
                // Model an opener proxy waiting for its first upstream chunk.
                QTimer::singleShot(22000, socket, [socket, bytes] {
                    socket->write("HTTP/1.1 200 OK\r\nContent-Type: video/webm\r\nContent-Length: "
                                  + QByteArray::number(bytes.size()) + "\r\nConnection: close\r\n\r\n" + bytes);
                    socket->disconnectFromHost();
                });
            });
        });
        StateOpener     opener;
        TextEdit        edit;
        InteractiveText text(&edit);
        VideoController video(&text);
        video.insert(QUrl(QStringLiteral("http://127.0.0.1:%1/video.webm").arg(server.serverPort())), &opener);
        edit.show();
        QTRY_VERIFY(edit.findChild<QToolButton *>(QStringLiteral("qite-video-play")));
        edit.findChild<QToolButton *>(QStringLiteral("qite-video-play"))->click();
        auto player = edit.findChild<QMediaPlayer *>();
        QVERIFY(player);
        QSignalSpy frames(player->videoSink(), &QVideoSink::videoFrameChanged);
        QTRY_VERIFY_WITH_TIMEOUT(frames.count() > 0 || player->error() != QMediaPlayer::NoError, 30000);
        QCOMPARE(player->error(), QMediaPlayer::NoError);
        QVERIFY(frames.count() > 0);
#else
        QSKIP("Configurable FFmpeg network timeout requires Qt 6.10");
#endif
    }

    void decoderPlayback()
    {
        if (!qEnvironmentVariableIntValue("QITE_TEST_PLAYBACK"))
            QSKIP("Enable QITE_TEST_PLAYBACK to test with a WebM/VP8 multimedia backend");
        TextEdit        edit;
        InteractiveText text(&edit);
        VideoController video(&text);
        video.insert(QUrl::fromLocalFile(QStringLiteral(QITE_TEST_VIDEO)));
        edit.insertPlainText("\n" + QString("chat\n").repeated(2000));
        edit.moveCursor(QTextCursor::Start);
        edit.show();
        QTRY_VERIFY(edit.findChild<QToolButton *>());
        QVERIFY(edit.findChildren<QMediaPlayer *>().isEmpty()); // No eager download/decoder.
        edit.findChild<QToolButton *>()->click();
        auto player = edit.findChild<QMediaPlayer *>();
        QVERIFY(player);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QSignalSpy frames(edit.findChild<ITEVideoFrameWidget *>()->videoSink(), &QVideoSink::videoFrameChanged);
#else
        QVideoProbe probe;
        QVERIFY(probe.setSource(player));
        QSignalSpy frames(&probe, &QVideoProbe::videoFrameProbed);
#endif
        QTRY_VERIFY_WITH_TIMEOUT(frames.count() >= 5, 10000);
        QSignalSpy changed(edit.document(), &QTextDocument::contentsChanged);
        edit.paints = video.draws = 0;
        const int count           = frames.count();
        QTRY_VERIFY_WITH_TIMEOUT(frames.count() >= count + 10, 5000);
        QCOMPARE(changed.count(), 0);
        QCOMPARE(video.draws, 0);
        QCOMPARE(edit.paints, 0);
        auto button = edit.findChild<QToolButton *>();
        button->click(); // Pause before seeking, so the target stays stable.
        QCOMPARE(edit.findChild<QMediaPlayer *>(), player);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QTRY_COMPARE(player->playbackState(), QMediaPlayer::PausedState);
#else
        QTRY_COMPARE(player->state(), QMediaPlayer::PausedState);
#endif
        auto slider = edit.findChild<QSlider *>();
        QTRY_VERIFY(slider->isEnabled());
        slider->setValue(5000); // Also exercises keyboard/page-step seek handling.
        QTRY_VERIFY(qAbs(player->position() - player->duration() / 2) < 100);
        QTest::mouseClick(slider, Qt::LeftButton, Qt::NoModifier,
                          QPoint(slider->width() * 3 / 4, slider->height() / 2));
        QTRY_VERIFY(qAbs(player->position() - player->duration() * 3 / 4) < 130);
        button->click();
        edit.hide();
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QTRY_COMPARE(player->playbackState(), QMediaPlayer::PausedState);
#else
        QTRY_COMPARE(player->state(), QMediaPlayer::PausedState);
#endif
        edit.show();
        button->click();
        edit.verticalScrollBar()->setValue(500);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QTRY_COMPARE(player->playbackState(), QMediaPlayer::PausedState);
#else
        QTRY_COMPARE(player->state(), QMediaPlayer::PausedState);
#endif
        edit.clear();
        QTRY_VERIFY(edit.findChildren<QMediaPlayer *>().isEmpty());
    }
};
QTEST_MAIN(VideoTest)
#include "video.moc"
