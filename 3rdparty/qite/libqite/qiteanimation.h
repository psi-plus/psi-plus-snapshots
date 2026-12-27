/* SPDX-License-Identifier: Apache-2.0 */
#ifndef QITEANIMATION_H
#define QITEANIMATION_H

#include <QObject>
#include <QPixmap>
#include <QSize>
#include <functional>
#include <memory>

// GUI-thread service for all QITE animated images. A subscription owns no
// decoder or timer. Equal sources share a decoder, and equal output sizes
// share the current implicitly-shared pixmap. The last subscriber releases
// both; no decoded-frame history is kept.
class ITEAnimationScheduler final : public QObject {
public:
    using Subscription = quint64;
    using FrameChanged = std::function<void()>;
    using Visible = std::function<bool()>;

    static ITEAnimationScheduler &instance();
    ~ITEAnimationScheduler() override;

    // Source must be a trusted local file or resource, and format the
    // detected animation format. The caller must be on the GUI thread.
    // Returns zero on failure. The first frame is available synchronously;
    // subsequent notifications are delivered only for due frames.
    Subscription subscribe(const QString &source, const QByteArray &format, const QSize &size,
                           QObject *owner, FrameChanged changed, Visible visible = {});
    // Drive frames owned by the caller on the same clock as decoded images.
    // The callback advances one frame and returns its duration in milliseconds
    // (negative to finish). It may unsubscribe or destroy its owner. No pixmap
    // is stored for these subscriptions. All calls run on the GUI thread.
    using AdvanceFrame = std::function<int()>;
    Subscription subscribeFrames(QObject *owner, int firstDelayMs, AdvanceFrame advance);
    void unsubscribe(Subscription id);
    QPixmap pixmap(Subscription id) const;

    // Also useful for deterministic diagnostics and regression tests.
    int activeAnimationCount() const;
    int cachedPixmapCount() const;
    int subscriptionCount() const;

private:
    explicit ITEAnimationScheduler(QObject *parent);
    class Private;
    std::unique_ptr<Private> d;
};

#endif // QITEANIMATION_H
