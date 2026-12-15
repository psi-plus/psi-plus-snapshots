/*
 * Copyright (C) 2010  Sergey Ilinykh
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this library.  If not, see <https://www.gnu.org/licenses/>.
 *
 */

#include "xmpp_bitsofbinary.h"

#include "xmpp_client.h"
#include "xmpp_hash.h"
#include "xmpp_tasks.h"
#include "xmpp_xmlcommon.h"

#include <QCryptographicHash>
#include <QFile>

using namespace XMPP;

class BoBData::Private : public QSharedData {
public:
    QByteArray data; // file data itself
    QString    type; // mime type. e.g. image/png
    // QString cid;      // content identifier without "cid:"
    Hash         hash;
    unsigned int maxAge = 0; // seconds to live
};

BoBData::BoBData() : d(new Private) { }

BoBData::BoBData(const BoBData &other) : d(other.d) { }

BoBData::BoBData(const QDomElement &e) : d(new Private) { fromXml(e); }

BoBData::~BoBData() { }

BoBData &BoBData::operator=(const BoBData &other)
{
    if (this == &other)
        return *this; // Protect against self-assignment
    d = other.d;
    return *this;
}

bool BoBData::isNull() const { return !d->hash.isValid() || d->data.isNull(); }

bool BoBData::hasValidDigest() const
{
    return !isNull() && Hash::from(d->hash.type(), d->data) == d->hash;
}

Hash BoBData::cidToHash(const QString &cid)
{
    if (!cid.endsWith(QLatin1String("@bob.xmpp.org")))
        return Hash();
    const auto identifier = QStringView { cid }.left(cid.size() - sizeof("@bob.xmpp.org") + 1);
    const auto hash = Hash::from(identifier);
    const auto hex = identifier.mid(identifier.indexOf(QLatin1Char('+')) + 1);
    // QByteArray::fromHex silently ignores non-hex characters; do not
    // normalize invalid content identifiers into valid cache keys.
    if (!hash.isValid() || hex.compare(QString::fromLatin1(hash.toHex()), Qt::CaseInsensitive) != 0)
        return {};
    return hash;
}

QString BoBData::cid() const
{
    if (isNull())
        return QString();
    const QString algo = d->hash.type() == Hash::Sha1 ? QStringLiteral("sha1") : d->hash.stringType();
    return QString("%1+%2@bob.xmpp.org").arg(algo, QString::fromLatin1(d->hash.data().toHex()));
}

void BoBData::setCid(const QString &cid) { d->hash = cidToHash(cid); }

const Hash &BoBData::hash() const { return d->hash; }

void BoBData::setHash(const Hash &hash) { d->hash = hash; }

QByteArray BoBData::data() const { return d->data; }

void BoBData::setData(const QByteArray &data) { d->data = data; }

QString BoBData::type() const { return d->type; }

void BoBData::setType(const QString &type) { d->type = type; }

unsigned int BoBData::maxAge() const { return d->maxAge; }

void BoBData::setMaxAge(unsigned int maxAge) { d->maxAge = maxAge; }

void BoBData::fromXml(const QDomElement &data)
{
    *this = BoBData();
    if (data.localName() != QLatin1String("data") || data.namespaceURI() != QLatin1String("urn:xmpp:bob"))
        return;
    setCid(data.attribute("cid"));
    d->maxAge = data.attribute("max-age").toUInt();
    d->type   = data.attribute("type");
    auto encoded = data.text().toLatin1();
    encoded.replace("\r", "").replace("\n", "").replace("\t", "").replace(" ", "");
    d->data = QByteArray::fromBase64(encoded, QByteArray::AbortOnBase64DecodingErrors);
    if (!hasValidDigest())
        *this = BoBData();
}

QDomElement BoBData::toXml(QDomDocument *doc) const
{
    QDomElement data = doc->createElementNS("urn:xmpp:bob", "data");
    data.setAttribute("cid", cid());
    data.setAttribute("max-age", d->maxAge);
    data.setAttribute("type", d->type);
    data.appendChild(doc->createTextNode(QString::fromLatin1(d->data.toBase64())));
    return data;
}

// ---------------------------------------------------------
// BoBCache
// ---------------------------------------------------------
BoBCache::BoBCache(QObject *parent) : QObject(parent) { }

//------------------------------------------------------------------------------
// BoBManager
//------------------------------------------------------------------------------
BoBManager::BoBManager(Client *client) : QObject(client), _cache(nullptr) { new JT_BoBServer(client->rootTask()); }

void BoBManager::setCache(BoBCache *cache) { _cache = cache; }

BoBData BoBManager::bobData(const QString &cid)
{
    BoBData bd;
    Hash    h = BoBData::cidToHash(cid);
    if (!h.isValid())
        return bd;
    if (_cache) {
        bd = _cache->get(h);
    }
    if (bd.hash() == h && bd.hasValidDigest())
        return bd;
    bd = BoBData();
    auto it = _localFiles.find(h);
    if (it != _localFiles.end()) {
        QPair<QString, QString> fileData = it.value();
        QFile                   file(fileData.first);
        if (file.open(QIODevice::ReadOnly)) {
            bd.setHash(h);
            bd.setData(file.readAll());
            bd.setMaxAge(0);
            bd.setType(fileData.second);
        }
    }
    return bd.hasValidDigest() ? bd : BoBData();
}

BoBData BoBManager::append(const QByteArray &data, const QString &type, unsigned int maxAge)
{
    BoBData b;
    b.setHash(Hash::from(Hash::Sha1, data));
    b.setData(data);
    b.setMaxAge(maxAge);
    b.setType(type);
    if (_cache && !b.isNull()) {
        _cache->put(b);
    }
    return b;
}

XMPP::Hash BoBManager::append(QFile &file, const QString &type)
{
    bool isOpen = file.isOpen();
    if (isOpen || file.open(QIODevice::ReadOnly)) {
        Hash h = Hash::from(Hash::Sha1, &file);
        if (h.isValid()) {
            _localFiles[h] = QPair<QString, QString>(file.fileName(), type);
        }
        if (!isOpen) {
            file.close();
        }
        return h;
    }
    return XMPP::Hash();
}

void BoBManager::append(const BoBData &data)
{
    if (_cache && data.hasValidDigest()) {
        _cache->put(data);
    }
}
