/* SPDX-License-Identifier: Apache-2.0 */
#include "qiteanimation.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QImageReader>
#include <QPointer>
#include <QTimer>
#include <QThread>
#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <vector>

namespace {
using SizeKey = std::pair<int, int>;
SizeKey sizeKey(const QSize &size) { return {size.width(), size.height()}; }

// GIF delays are per frame, not FPS. Prevent malformed zero/very-short
// delays from monopolizing the GUI thread.
constexpr int MinimumDelayMs = 20;

qint64 nextDeadline(qint64 previous, int duration, qint64 now)
{
    const int delay = qMax(MinimumDelayMs, duration);
    const qint64 next = previous + delay;
    return next > now ? next : now + delay;
}

struct FrameSource {
    QPointer<QObject> owner;
    std::shared_ptr<ITEAnimationScheduler::AdvanceFrame> advance;
    QMetaObject::Connection destroyed;
    qint64 deadline;
};

struct Animation {
    QString source;
    QByteArray format;
    std::unique_ptr<QImageReader> reader;
    QImage frame;
    struct CachedPixmap { QPixmap frame; int users = 0; };
    std::map<SizeKey, CachedPixmap> pixmaps;
    std::set<ITEAnimationScheduler::Subscription> listeners;
    int frames = 0;
    int index = 0;
    int loops = 0;
    qint64 deadline = -1;

    bool open()
    {
        reader = std::make_unique<QImageReader>(source, format);
        return reader->canRead();
    }

    bool first(qint64 now)
    {
        if (!open() || !reader->supportsAnimation())
            return false;
        frames = reader->imageCount();
        if (frames <= 1)
            return false;
        frame = reader->read();
        if (frame.isNull())
            return false;
        loops = reader->loopCount(); // -1 forever, otherwise repeat count
        deadline = now + qMax(MinimumDelayMs, reader->nextImageDelay());
        return true;
    }

    QPixmap scaled(const SizeKey &size) const
    {
        return QPixmap::fromImage(frame.scaled(QSize(size.first, size.second),
                                              Qt::KeepAspectRatio, Qt::SmoothTransformation));
    }

    bool advance(qint64 now)
    {
        if (index + 1 >= frames) {
            if (loops == 0 || !open()) {
                deadline = -1;
                reader.reset();
                return false;
            }
            if (loops > 0)
                --loops;
            index = 0;
        } else {
            ++index;
        }
        const QImage nextFrame = reader->read();
        if (nextFrame.isNull()) {
            deadline = -1;
            reader.reset();
            return false;
        }
        frame = nextFrame;
        for (auto &item : pixmaps)
            item.second.frame = scaled(item.first);
        // Stay on the monotonic timeline in ordinary conditions. After a
        // long stall, don't execute a burst of obsolete frame decodes.
        deadline = nextDeadline(deadline, reader->nextImageDelay(), now);
        return true;
    }
};

struct Listener {
    QString key;
    SizeKey size;
    QPointer<QObject> owner;
    ITEAnimationScheduler::FrameChanged changed;
    ITEAnimationScheduler::Visible visible;
    QMetaObject::Connection destroyed;
};
}

class ITEAnimationScheduler::Private {
public:
    explicit Private(ITEAnimationScheduler *q) : q(q)
    {
        clock.start();
        timer.setSingleShot(true);
        timer.setTimerType(Qt::PreciseTimer);
        QObject::connect(&timer, &QTimer::timeout, q, [this] { tick(); });
    }

    void arm()
    {
        if (ticking)
            return;
        qint64 next = std::numeric_limits<qint64>::max();
        for (const auto &item : animations)
            if (item.second.deadline >= 0)
                next = qMin(next, item.second.deadline);
        for (const auto &item : sources)
            next = qMin(next, item.second.deadline);
        if (next == std::numeric_limits<qint64>::max()) {
            timer.stop();
            return;
        }
        const auto delay = qBound(qint64(1), next - clock.elapsed(),
                                  qint64(std::numeric_limits<int>::max()));
        timer.start(int(delay));
    }

    void tick()
    {
        ticking = true;
        const qint64 now = clock.elapsed();
        std::vector<QString> due;
        for (const auto &item : animations)
            if (item.second.deadline >= 0 && item.second.deadline <= now)
                due.push_back(item.first);

        std::vector<Subscription> dueSources;
        for (const auto &item : sources)
            if (item.second.deadline <= now)
                dueSources.push_back(item.first);

        for (const auto id : dueSources) {
            auto source = sources.find(id);
            if (source == sources.end())
                continue;
            if (!source->second.owner) {
                q->unsubscribe(id);
                continue;
            }
            // A callback can synchronously replace itself, cancel a peer,
            // or delete its owner. Do not retain references across the call.
            const auto advance = source->second.advance;
            const int duration = (*advance)();
            source = sources.find(id);
            if (source == sources.end())
                continue;
            if (duration < 0)
                q->unsubscribe(id);
            else
                source->second.deadline = nextDeadline(source->second.deadline, duration, clock.elapsed());
        }

        for (const auto &key : due) {
            // Copy identities, not iterators: visibility and frame callbacks
            // can synchronously remove listeners or destroy another view.
            const auto animation = animations.find(key);
            if (animation == animations.end())
                continue;
            const std::vector<Subscription> listeners(animation->second.listeners.begin(),
                                                       animation->second.listeners.end());
            for (const auto id : listeners) {
                const auto it = subscriptions.find(id);
                if (it == subscriptions.end())
                    continue;
                const auto visible = it->second.visible;
                if (!it->second.owner || (visible && !visible()))
                    q->unsubscribe(id);
            }

            const auto it = animations.find(key);
            if (it == animations.end() || !it->second.advance(clock.elapsed()))
                continue;
            for (const auto id : listeners) {
                const auto sub = subscriptions.find(id);
                if (sub == subscriptions.end() || !sub->second.owner)
                    continue;
                const auto changed = sub->second.changed;
                if (changed)
                    changed();
            }
        }
        ticking = false;
        arm();
    }

    ITEAnimationScheduler *q;
    QElapsedTimer clock;
    QTimer timer;
    std::map<QString, Animation> animations;
    std::map<Subscription, Listener> subscriptions;
    std::map<Subscription, FrameSource> sources;
    Subscription nextId = 0;
    bool ticking = false;
};

ITEAnimationScheduler &ITEAnimationScheduler::instance()
{
    auto *app = QCoreApplication::instance();
    Q_ASSERT(app && QThread::currentThread() == app->thread());
    static QPointer<ITEAnimationScheduler> service;
    if (!service)
        service = new ITEAnimationScheduler(app);
    return *service;
}

ITEAnimationScheduler::ITEAnimationScheduler(QObject *parent)
    : QObject(parent), d(std::make_unique<Private>(this))
{
}

ITEAnimationScheduler::~ITEAnimationScheduler() = default;

ITEAnimationScheduler::Subscription ITEAnimationScheduler::subscribe(
    const QString &source, const QByteArray &format, const QSize &size,
    QObject *owner, FrameChanged changed, Visible visible)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (!owner || !size.isValid() || size.isEmpty() || format.isEmpty()
        || source.contains(QStringLiteral("://"))
        || (!source.startsWith(QStringLiteral(":/")) && !QFileInfo(source).isAbsolute()))
        return 0;

    const QFileInfo info(source);
    // Include file identity to avoid mixing an updated cached asset with an
    // earlier version that is still displayed.
    const QString key = source + QLatin1Char('\n') + QString::fromLatin1(format)
        + QLatin1Char('\n') + QString::number(info.size())
        + QLatin1Char('\n') + QString::number(info.lastModified().toMSecsSinceEpoch());
    auto it = d->animations.find(key);
    if (it == d->animations.end()) {
        Animation animation;
        animation.source = source;
        animation.format = format;
        if (!animation.first(d->clock.elapsed()))
            return 0;
        it = d->animations.emplace(key, std::move(animation)).first;
    }
    const auto output = sizeKey(size);
    auto &cached = it->second.pixmaps[output];
    if (cached.users++ == 0)
        cached.frame = it->second.scaled(output);

    const Subscription id = ++d->nextId;
    it->second.listeners.insert(id);
    Listener listener{key, output, owner, std::move(changed), std::move(visible), {}};
    listener.destroyed = connect(owner, &QObject::destroyed, this, [this, id] { unsubscribe(id); });
    d->subscriptions.emplace(id, std::move(listener));
    d->arm();
    return id;
}

ITEAnimationScheduler::Subscription ITEAnimationScheduler::subscribeFrames(
    QObject *owner, int firstDelayMs, AdvanceFrame advance)
{
    Q_ASSERT(QThread::currentThread() == thread());
    if (!owner || owner->thread() != thread() || !advance || firstDelayMs < 0)
        return 0;
    const Subscription id = ++d->nextId;
    const auto destroyed = connect(owner, &QObject::destroyed, this, [this, id] { unsubscribe(id); });
    d->sources.emplace(id, FrameSource{owner, std::make_shared<AdvanceFrame>(std::move(advance)), destroyed,
                                       d->clock.elapsed() + qMax(MinimumDelayMs, firstDelayMs)});
    d->arm();
    return id;
}

void ITEAnimationScheduler::unsubscribe(Subscription id)
{
    Q_ASSERT(QThread::currentThread() == thread());
    const auto source = d->sources.find(id);
    if (source != d->sources.end()) {
        disconnect(source->second.destroyed);
        d->sources.erase(source);
        d->arm();
        return;
    }
    const auto found = d->subscriptions.find(id);
    if (found == d->subscriptions.end())
        return;
    const auto key = found->second.key;
    const auto size = found->second.size;
    disconnect(found->second.destroyed);
    d->subscriptions.erase(found);

    const auto animation = d->animations.find(key);
    if (animation != d->animations.end()) {
        auto &entry = animation->second;
        entry.listeners.erase(id);
        if (entry.listeners.empty()) {
            d->animations.erase(animation);
        } else {
            const auto cached = entry.pixmaps.find(size);
            if (cached != entry.pixmaps.end() && --cached->second.users == 0)
                entry.pixmaps.erase(cached);
        }
    }
    d->arm();
}

QPixmap ITEAnimationScheduler::pixmap(Subscription id) const
{
    const auto it = d->subscriptions.find(id);
    if (it == d->subscriptions.end())
        return {};
    return d->animations.at(it->second.key).pixmaps.at(it->second.size).frame;
}

int ITEAnimationScheduler::activeAnimationCount() const { return int(d->animations.size() + d->sources.size()); }
int ITEAnimationScheduler::subscriptionCount() const { return int(d->subscriptions.size() + d->sources.size()); }
int ITEAnimationScheduler::cachedPixmapCount() const
{
    int count = 0;
    for (const auto &item : d->animations)
        count += int(item.second.pixmaps.size());
    return count;
}
