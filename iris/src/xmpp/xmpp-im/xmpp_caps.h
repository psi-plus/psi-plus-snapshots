/*
 * Copyright (C) 2016  Remko Troncon, Sergey Ilinykh
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this library.  If not, see <https://www.gnu.org/licenses/>.
 *
 */

#ifndef XMPP_CAPS_H
#define XMPP_CAPS_H

#include <iris/xmpp-im/xmpp_discoitem.h>
#include <iris/xmpp-im/xmpp_features.h>
#include <iris/xmpp-im/xmpp_status.h>

#include <QHash>
#include <QPointer>
#include <QSet>
#include <functional>

namespace XMPP {
// Keep the complete verification tuple in hashed containers without allocating
// a concatenated QString for each lookup.
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
inline size_t qHash(const CapsSpec &spec, size_t seed = 0)
#else
inline uint qHash(const CapsSpec &spec, uint seed = 0)
#endif
{
    seed = ::qHash(spec.node(), seed);
    seed = ::qHash(spec.version(), seed);
    return ::qHash(spec.hashAlgorithm() ? int(*spec.hashAlgorithm()) : -1, seed);
}

class CapsInfo {
public:
    inline CapsInfo() { }
    inline CapsInfo(const XMPP::DiscoItem &disco, const QDateTime &lastSeen = QDateTime()) :
        _lastSeen(lastSeen.isNull() ? QDateTime::currentDateTime() : lastSeen), _disco(disco)
    {
    }
    inline bool                   isValid() const { return _lastSeen.isValid(); }
    inline const QDateTime       &lastSeen() const { return _lastSeen; }
    inline void                   touch() { _lastSeen = QDateTime::currentDateTimeUtc(); }
    inline const XMPP::DiscoItem &disco() const { return _disco; }
    QDomElement                   toXml(QDomDocument *doc) const;
    static CapsInfo               fromXml(const QDomElement &ci);

private:
    QDateTime       _lastSeen;
    XMPP::DiscoItem _disco;
};

class CapsRegistry : public QObject {
    Q_OBJECT

public:
    CapsRegistry(QObject *parent = nullptr);

    static CapsRegistry *instance();
    static void          setInstance(CapsRegistry *instance);

    void      registerCaps(const CapsSpec &, const XMPP::DiscoItem &item);
    bool      isRegistered(const QString &) const;
    DiscoItem disco(const QString &) const;
    bool      isRegistered(const CapsSpec &) const;
    DiscoItem disco(const CapsSpec &) const;
    Features  features(const CapsSpec &) const;
    void      touch(const CapsSpec &);

signals:
    void registered(const XMPP::CapsSpec &);

public slots:
    void load();
    void save();

protected:
    virtual void       saveData(const QByteArray &data); // reimplmenet these two functions
    virtual QByteArray loadData();                       // to have permanent cache

private:
    const CapsInfo *find(const CapsSpec &) const;
    const CapsInfo *find(const QString &node) const;
    static CapsRegistry *instance_;
    QHash<CapsSpec, CapsInfo> capsInfo_;
};

class CapsManager : public QObject {
    Q_OBJECT

public:
    CapsManager(Client *client);
    ~CapsManager();

    bool isEnabled();
    void setEnabled(bool);

    void updateCaps(const Jid &jid, const CapsSpec &caps);
    // Record an announcement without initiating network discovery.
    void observeCaps(const Jid &jid, const CapsSpec &caps);
    // Explicit demand; false if cached, unavailable, disabled or in flight.
    bool requestCaps(const Jid &jid);
    enum class Resolution { Ready, Unavailable, Failed, Timeout, Changed };
    // Start or join verified discovery. Cached and unavailable results are
    // synchronous. The deadline and context bound only this caller's wait.
    void resolveCaps(const Jid &jid, QObject *context, std::function<void(Resolution)> done, int timeoutMs = 5000);
    void disableCaps(const Jid &jid);
    bool capsEnabled(const Jid &jid) const;

    XMPP::DiscoItem disco(const Jid &jid) const;
    void            updateDisco(const Jid &jid, const XMPP::DiscoItem &item);

    XMPP::Features features(const Jid &jid) const;
    QString        clientName(const Jid &jid) const;
    QString        clientVersion(const Jid &jid) const;
    QString        osVersion(const Jid &jid) const;
    CapsSpec       capsSpec(const Jid &jid) const;

signals:
    void enabledChanged();
    /**
     * This signal is emitted when the feature list of a given JID have changed.
     */
    void capsChanged(const Jid &jid);

    // One completion per shared disco lookup, including errors and invalid
    // replies. Consumers must recheck the current JID and verified features.
    void capsRequestFinished(const XMPP::CapsSpec &spec);

protected slots:
    void discoFinished();
    void capsRegistered(const CapsSpec &);

private:
    QSet<CapsSpec>                pendingSpecs_;
    Client                       *client_;
    bool                          isEnabled_;
    QMap<QString, CapsSpec>       capsSpecs_;
    QHash<CapsSpec, QList<QString>> capsJids_;
};
} // namespace XMPP

#endif // XMPP_CAPS_H
