/* SPDX-License-Identifier: Apache-2.0 */
#include <QtTest>
#include <QFile>
#include <QImageReader>
#include <QTemporaryDir>
#include "qiteanimation.h"

class AnimationTest final : public QObject {
    Q_OBJECT
private slots:
    void callerOwnedFrames()
    {
        auto &scheduler = ITEAnimationScheduler::instance();
        QObject owner;
        int calls = 0;
        const auto id = scheduler.subscribeFrames(&owner, 10, [&] {
            return ++calls == 2 ? -1 : 25;
        });
        QVERIFY(id);
        QVERIFY(scheduler.pixmap(id).isNull());
        QCOMPARE(scheduler.cachedPixmapCount(), 0);
        QTRY_COMPARE(calls, 2);
        QCOMPARE(scheduler.subscriptionCount(), 0);

        auto *transient = new QObject;
        int cancelled = 0;
        const auto transientId = scheduler.subscribeFrames(transient, 20, [&] { return ++cancelled; });
        QVERIFY(transientId);
        delete transient;
        QCOMPARE(scheduler.subscriptionCount(), 0);
        ITEAnimationScheduler::Subscription self = 0;
        self = scheduler.subscribeFrames(&owner, 20, [&] {
            scheduler.unsubscribe(self);
            return 20;
        });
        QVERIFY(self);
        QTRY_COMPARE(scheduler.activeAnimationCount(), 0);
        QCOMPARE(cancelled, 0);
    }

    void independentDeadlines()
    {
        if (!QImageReader::supportedImageFormats().contains("gif"))
            QSKIP("GIF plugin unavailable");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto data = QByteArray::fromBase64(
            "R0lGODlhEAAQAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQAHgAAACwAAAAAEAAQAAAIHQABCBxIsKDBgwgTKlzIsKHDhxAjSpxIsaLFgQEBACH5BAEeAAEALAAAAAAQABAAgQCAAAAAAAAAAAAAAAgdAAEIHEiwoMGDCBMqXMiwocOHECNKnEixosWBAQEAOw==");
        const auto makeFile = [&dir, &data](const QString &name, int firstDelay, int secondDelay) {
            auto bytes = data;
            const auto gce = QByteArray::fromHex("21f904");
            const int first = bytes.indexOf(gce);
            const int second = bytes.indexOf(gce, first + gce.size());
            if (first < 0 || second < 0)
                return QString();
            bytes[first + 4] = char(firstDelay & 0xff);
            bytes[first + 5] = char(firstDelay >> 8);
            bytes[second + 4] = char(secondDelay & 0xff);
            bytes[second + 5] = char(secondDelay >> 8);
            QFile file(dir.filePath(name));
            if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size())
                return QString();
            return file.fileName();
        };
        // GIF delay units are centiseconds. The first animation must
        // advance twice before the second animation's first deadline.
        const auto fast = makeFile(QStringLiteral("fast.gif"), 10, 20);
        const auto slow = makeFile(QStringLiteral("slow.gif"), 150, 150);
        QVERIFY(!fast.isEmpty() && !slow.isEmpty());
        auto &scheduler = ITEAnimationScheduler::instance();
        QObject owner;
        int fastFrames = 0, slowFrames = 0;
        const auto a = scheduler.subscribe(fast, "gif", QSize(16, 16), &owner,
                                           [&] { ++fastFrames; });
        const auto b = scheduler.subscribe(slow, "gif", QSize(16, 16), &owner,
                                           [&] { ++slowFrames; });
        QVERIFY(a && b);
        QCOMPARE(scheduler.activeAnimationCount(), 2);
        QTRY_VERIFY(fastFrames >= 2);
        QCOMPARE(slowFrames, 0);
        QTRY_VERIFY(slowFrames > 0);
        QVERIFY(fastFrames > slowFrames);
        scheduler.unsubscribe(a);
        scheduler.unsubscribe(b);
        QCOMPARE(scheduler.cachedPixmapCount(), 0);
    }

    void sharedFramesAndLifetime()
    {
        if (!QImageReader::supportedImageFormats().contains("gif"))
            QSKIP("GIF plugin unavailable");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QFile file(dir.filePath(QStringLiteral("test.gif")));
        const auto bytes = QByteArray::fromBase64(
            "R0lGODlhEAAQAIEAAP8AAAAAAAAAAAAAACH/C05FVFNDQVBFMi4wAwEAAAAh+QQAHgAAACwAAAAAEAAQAAAIHQABCBxIsKDBgwgTKlzIsKHDhxAjSpxIsaLFgQEBACH5BAEeAAEALAAAAAAQABAAgQCAAAAAAAAAAAAAAAgdAAEIHEiwoMGDCBMqXMiwocOHECNKnEixosWBAQEAOw==");
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), qint64(bytes.size()));
        file.close();
        auto &scheduler = ITEAnimationScheduler::instance();
        QObject first, second, third;
        int firstFrames = 0, secondFrames = 0, thirdFrames = 0;
        bool visible = true;
        const auto a = scheduler.subscribe(file.fileName(), "gif", QSize(16, 16), &first,
                                           [&] { ++firstFrames; });
        const auto b = scheduler.subscribe(file.fileName(), "gif", QSize(16, 16), &second,
                                           [&] { ++secondFrames; });
        const auto c = scheduler.subscribe(file.fileName(), "gif", QSize(8, 8), &third,
                                           [&] { ++thirdFrames; }, [&] { return visible; });
        QVERIFY(a && b && c);
        QCOMPARE(scheduler.activeAnimationCount(), 1);
        QCOMPARE(scheduler.cachedPixmapCount(), 2);
        QCOMPARE(scheduler.subscriptionCount(), 3);
        QCOMPARE(scheduler.pixmap(a).cacheKey(), scheduler.pixmap(b).cacheKey());
        QCOMPARE(scheduler.pixmap(a).toImage().pixelColor(0, 0), QColor(Qt::red));
        QTRY_VERIFY(firstFrames > 0);
        QCOMPARE(firstFrames, secondFrames);
        QCOMPARE(firstFrames, thirdFrames);
        QCOMPARE(scheduler.pixmap(a).cacheKey(), scheduler.pixmap(b).cacheKey());
        QVERIFY(scheduler.pixmap(a).toImage().pixelColor(0, 0).green() > 0);

        visible = false;
        QTRY_COMPARE(scheduler.subscriptionCount(), 2);
        QCOMPARE(scheduler.cachedPixmapCount(), 1);
        QVERIFY(scheduler.pixmap(c).isNull());
        scheduler.unsubscribe(a);
        QCOMPARE(scheduler.cachedPixmapCount(), 1);
        scheduler.unsubscribe(b);
        QCOMPARE(scheduler.activeAnimationCount(), 0);
        QCOMPARE(scheduler.cachedPixmapCount(), 0);
        QCOMPARE(scheduler.subscriptionCount(), 0);

        auto *owner = new QObject;
        const auto temporary = scheduler.subscribe(file.fileName(), "gif", QSize(16, 16),
                                                    owner, [] {});
        QVERIFY(temporary);
        delete owner;
        QCOMPARE(scheduler.activeAnimationCount(), 0);
        QCOMPARE(scheduler.cachedPixmapCount(), 0);
    }
};
QTEST_MAIN(AnimationTest)
#include "animation.moc"
