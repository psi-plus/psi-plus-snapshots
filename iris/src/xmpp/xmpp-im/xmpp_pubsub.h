/*
 * xmpp_pubsub.h - XEP-0060/XEP-0163 client-side PubSub helpers
 * Copyright (C) 2026 Sergey Ilinykh
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 */

#ifndef XMPP_PUBSUB_H
#define XMPP_PUBSUB_H

#include <iris/iris_export.h>

#include <iris/jid/jid.h>
#include <iris/xmpp-im/xmpp_pubsubevent.h>
#include <iris/xmpp-im/xmpp_pubsubitem.h>
#include <iris/xmpp-im/xmpp_task.h>

#include <QByteArray>
#include <QList>
#include <QMap>
#include <QObject>
#include <QSize>
#include <QStringList>
#include <QUrl>

#include <functional>
#include <memory>

namespace XMPP {

class JT_PushMessage;

using PubSubOptions = QMap<QString, QStringList>;

/** One XEP-0084 rendition already available over HTTP(S). */
struct IRIS_EXPORT AvatarInfo {
    QUrl       url;
    QString    mediaType;
    QByteArray sha1; // 20 raw bytes, not hex
    qint64     bytes = 0;
    QSize      size;

    static AvatarInfo fromData(const QUrl &url, const QString &mediaType, const QByteArray &data, const QSize &size = {});
};

struct AvatarPublication {
    QByteArray        png;  // Optional inline PNG for urn:xmpp:avatar:data
    QSize             size; // Pixel dimensions of the inline PNG, if known
    QList<AvatarInfo> urls; // Already hosted alternatives, including a PNG if there is no inline data
};

class IRIS_EXPORT PubSubItemsTask : public Task {
    Q_OBJECT
public:
    explicit PubSubItemsTask(Task *parent);
    ~PubSubItemsTask() override;

    void get(const Jid &service, const QString &node, const QStringList &itemIds = {}, int maxItems = 0);
    const QList<PubSubItem> &items() const;

protected:
    void onGo() override;
    bool take(const QDomElement &stanza) override;

private:
    class Private;
    std::unique_ptr<Private> d;
};

class IRIS_EXPORT PubSubPublishTask : public Task {
    Q_OBJECT
public:
    explicit PubSubPublishTask(Task *parent);
    ~PubSubPublishTask() override;

    void    publish(const Jid &service, const QString &node, const PubSubItem &item,
                    const PubSubOptions &publishOptions = {});
    QString publishedId() const;

protected:
    void onGo() override;
    bool take(const QDomElement &stanza) override;

private:
    class Private;
    std::unique_ptr<Private> d;
};

class PubSubCreateTask : public Task {
    Q_OBJECT
public:
    explicit PubSubCreateTask(Task *parent);
    ~PubSubCreateTask() override;

    void create(const Jid &service, const QString &node, const PubSubOptions &nodeOptions = {});

protected:
    void onGo() override;
    bool take(const QDomElement &stanza) override;

private:
    class Private;
    std::unique_ptr<Private> d;
};

class PubSubConfigureTask : public Task {
    Q_OBJECT
public:
    explicit PubSubConfigureTask(Task *parent);
    ~PubSubConfigureTask() override;

    void configure(const Jid &service, const QString &node, const PubSubOptions &nodeOptions);

protected:
    void onGo() override;
    bool take(const QDomElement &stanza) override;

private:
    class Private;
    std::unique_ptr<Private> d;
};

/** Retrieves the current owner node configuration data form. */
class PubSubNodeConfigTask : public Task {
    Q_OBJECT
public:
    explicit PubSubNodeConfigTask(Task *parent);
    ~PubSubNodeConfigTask() override;

    void                 get(const Jid &service, const QString &node);
    const PubSubOptions &options() const;

protected:
    void onGo() override;
    bool take(const QDomElement &stanza) override;

private:
    class Private;
    std::unique_ptr<Private> d;
};

class IRIS_EXPORT PubSubRetractTask : public Task {
    Q_OBJECT
public:
    explicit PubSubRetractTask(Task *parent);
    ~PubSubRetractTask() override;

    void retract(const Jid &service, const QString &node, const QString &itemId, bool notify = true);

protected:
    void onGo() override;
    bool take(const QDomElement &stanza) override;

private:
    class Private;
    std::unique_ptr<Private> d;
};

/** Generic PubSub/PEP facade shared by OMEMO and application protocols. */
class IRIS_EXPORT PubSubManager : public QObject {
    Q_OBJECT
public:
    explicit PubSubManager(Client *client);
    ~PubSubManager() override;

    PubSubItemsTask *items(const Jid &service, const QString &node, const QStringList &itemIds = {}, int maxItems = 0);
    PubSubPublishTask    *publish(const Jid &service, const QString &node, const PubSubItem &item,
                                  const PubSubOptions &publishOptions = {});
    /** Publish XEP-0084 data and/or HTTP(S) references. The caller uploads or
     *  verifies the URLs first. URL-only publication sends just metadata.
     *  An empty publication disables the avatar. The returned task is unstarted
     *  and completes after metadata confirmation. The optional predicate
     *  rejects a superseded edit before sending the next IQ. */
    Task *publishAvatar(const AvatarPublication &avatar, const PubSubOptions &options = {},
                        std::function<bool()> current = {});

    PubSubCreateTask     *createNode(const Jid &service, const QString &node, const PubSubOptions &nodeOptions = {});
    PubSubNodeConfigTask *nodeConfig(const Jid &service, const QString &node);
    PubSubConfigureTask  *configureNode(const Jid &service, const QString &node, const PubSubOptions &nodeOptions);
    PubSubRetractTask    *retract(const Jid &service, const QString &node, const QString &itemId, bool notify = true);

signals:
    void eventReceived(const Jid &service, const PubSubEvent &event);
    void itemPublished(const Jid &service, const QString &node, const PubSubItem &item);
    void itemRetracted(const Jid &service, const QString &node, const QString &itemId);
    void nodePurged(const Jid &service, const QString &node);
    void nodeDeleted(const Jid &service, const QString &node);

private:
    friend class Client;
    void setPushMessage(JT_PushMessage *pushMessage);

    class Private;
    std::unique_ptr<Private> d;
};

} // namespace XMPP

#endif // XMPP_PUBSUB_H
