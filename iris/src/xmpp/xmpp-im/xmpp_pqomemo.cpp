// SPDX-License-Identifier: LGPL-2.1-or-later
#include "xmpp_pqomemo.h"
#include "../xmpp-core/parser.h"
#include "xmpp_client.h"
#include "xmpp_xmlcommon.h"
#include "xmpp_pqomemo_payload_p.h"
#include "xmpp_pubsub.h"
#include "xmpp_sce.h"
#include <QCryptographicHash>
#include <QDataStream>
#include <QDateTime>
#include <QIODevice>
#include <QPointer>
#include <QRandomGenerator>
#include <QScopedValueRollback>
#include <QSet>
#include <QTimer>
#include <algorithm>
#include <bit>
#include <openssl/rand.h>
#include <pqomemo.h>
#include <vector>

namespace XMPP {
namespace {
    using Method             = PqOmemoEncryption;
    using Sce                = StanzaContentEncryption;
    using Error              = EncryptionJob::Error;
    using Bytes              = QByteArray;
    const QString ns         = QStringLiteral("urn:monocles:omemo-pq:1");
    const QString clientNs   = QStringLiteral("jabber:client");
    constexpr int MaxDevices = 128;
    struct Release {
        void operator()(pq_result *r) const { pq_free(r); }
    };
    using Result = std::unique_ptr<pq_result, Release>;
    Bytes field(const Result &r, int i)
    {
        const auto v = pq_field(r.get(), i);
        return v.len ? Bytes(reinterpret_cast<const char *>(v.data), int(v.len)) : Bytes();
    }
    pq_bytes view(const Bytes &b) { return { reinterpret_cast<const uint8_t *>(b.constData()), size_t(b.size()) }; }
    pq_bytes view(Bytes &&) = delete;
    quint32  integer(const QString &s)
    {
        bool ok = false;
        auto n  = s.toUInt(&ok);
        return ok && QString::number(n) == s ? n : 0;
    }
    bool        device(quint32 n) { return n && n <= 0x7fffffff; }
    QDomElement child(const QDomElement &e, const QString &name, const QString &space = ns)
    {
        QDomElement result;
        for (auto x = e.firstChildElement(); !x.isNull(); x = x.nextSiblingElement()) {
            if (x.namespaceURI() != space || x.localName() != name)
                continue;
            if (!result.isNull())
                return {};
            result = x;
        }
        return result;
    }
    QDomElement add(QDomElement parent, const QString &tag, const Bytes &data = {})
    {
        auto doc = parent.ownerDocument();
        auto e   = doc.createElementNS(ns, tag);
        if (!data.isEmpty())
            e.appendChild(doc.createTextNode(QString::fromLatin1(data.toBase64())));
        parent.appendChild(e);
        return e;
    }
    Bytes decode(QString value, int limit, bool exact = true)
    {
        if (value.size() > 2 * limit + 256)
            return {};
        value.remove(' ').remove('\n').remove('\r').remove('\t');
        auto b = value.toLatin1();
        auto d = Bytes::fromBase64(b);
        if (d.size() > limit || (exact && d.size() != limit) || d.toBase64() != b)
            return {};
        return d;
    }
    Bytes data(const QDomElement &e, int limit, bool exact = true)
    {
        return e.firstChildElement().isNull() ? decode(e.text(), limit, exact) : Bytes();
    }
    Bytes ecKey(const QDomElement &e)
    {
        auto b = data(e, 32);
        return b.isEmpty() ? Bytes() : Bytes(1, 5) + b;
    }
    Bytes pqKey(const QDomElement &e)
    {
        if (e.attribute("type", "ML-DSA-87") != "ML-DSA-87")
            return {};
        return data(e, 2592);
    }
    Bytes fp(const Bytes &ec, const Bytes &pq)
    {
        if (ec.size() != 33 || ec[0] != char(5) || pq.size() != 2592)
            return {};
        return QCryptographicHash::hash(Bytes("monocles:omemo2:ik:v2") + PqPayload::number(33) + ec
                                            + PqPayload::number(2592) + pq,
                                        QCryptographicHash::Sha3_512);
    }
    struct Key {
        quint32 id = 0;
        Bytes   secret, pub, sig;
        pq_key  ref() const { return { id, view(pub), view(sig) }; }
    };
    QDataStream &operator<<(QDataStream &s, const Key &k) { return s << k.id << k.secret << k.pub << k.sig; }
    QDataStream &operator>>(QDataStream &s, Key &k) { return s >> k.id >> k.secret >> k.pub >> k.sig; }
    struct Bundle {
        Bytes              ec, pq;
        Key                spk, kem;
        QList<Key>         oneTime;
        QMap<quint32, Key> pre;
        pq_identity        publicKeys() const { return { view(ec), view(pq) }; }
        pq_manifest        manifest(std::vector<pq_key> &refs) const
        {
            for (const auto &k : oneTime)
                refs.push_back(k.ref());
            return { spk.ref(), kem.ref(), refs.data(), refs.size() };
        }
        bool parse(const QDomElement &e)
        {
            if (e.namespaceURI() != ns || e.localName() != "bundle")
                return false;
            ec           = ecKey(child(e, "ik"));
            pq           = pqKey(child(e, "pq-ik"));
            const auto a = child(e, "spk"), b = child(e, "kem-spk");
            spk = { integer(a.attribute("id")), {}, ecKey(a), data(child(e, "spks"), 64) };
            kem = { integer(b.attribute("id")), {}, data(b, 1569), data(child(e, "kem-spks"), 64) };
            if (ec.isEmpty() || pq.isEmpty() || !spk.id || !kem.id || spk.pub.isEmpty() || kem.pub.isEmpty())
                return false;
            for (auto k = child(e, "prekeys").firstChildElement(); !k.isNull(); k = k.nextSiblingElement()) {
                if (k.namespaceURI() != ns || k.localName() != "pk")
                    continue;
                auto n  = integer(k.attribute("id"));
                auto pk = ecKey(k);
                if (!n || pre.contains(n) || pk.isEmpty() || pre.size() >= 4096)
                    return false;
                pre.insert(n, Key { n, {}, pk, {} });
            }
            for (auto k = child(e, "kem-prekeys").firstChildElement(); !k.isNull(); k = k.nextSiblingElement()) {
                if (k.namespaceURI() != ns || k.localName() != "kem-pk")
                    continue;
                auto n = integer(k.attribute("id"));
                if (!n || oneTime.size() >= 4096)
                    return false;
                oneTime.append(Key { n, {}, data(k, 1569), decode(k.attribute("sig"), 64) });
            }
            return !pre.isEmpty();
        }
    };
    struct Peer {
        Bytes ec, pq, session;
        Bytes fingerprint() const { return fp(ec, pq); }
    };
    QDataStream &operator<<(QDataStream &s, const Peer &p) { return s << p.ec << p.pq << p.session; }
    QDataStream &operator>>(QDataStream &s, Peer &p) { return s >> p.ec >> p.pq >> p.session; }
    struct State : Bundle {
        QString                            owner;
        quint32                            id = 0, lastId = 0;
        Bytes                              ecSecret, pqSecret;
        QMap<QString, QMap<quint32, Peer>> peers;
        QSet<Bytes>                        used;
        qint64                             rotated = 0;
        QMap<quint32, Key>                 retired;
        pq_identity                        secrets() const { return { view(ecSecret), view(pqSecret) }; }
        bool                               generate(Key &k, int kind)
        {
            if (lastId >= 0x7fffffff)
                return false;
            Result r(pq_generate_key(view(ecSecret), kind, ++lastId));
            if (!r)
                return false;
            k = { lastId, field(r, 0), field(r, 1), field(r, 2) };
            return true;
        }
        bool replenish()
        {
            const auto now = QDateTime::currentSecsSinceEpoch();
            if (!rotated || now - rotated >= 30 * 86400) {
                for (auto it = used.begin(); it != used.end();) {
                    if (!it->startsWith(PqPayload::number(kem.id) + PqPayload::number(spk.id)))
                        it = used.erase(it);
                    else
                        ++it;
                }
                retired.clear();
                if (rotated) {
                    retired.insert(spk.id, spk);
                    retired.insert(kem.id, kem);
                }
                if (!generate(spk, PQ_SIGNED_EC) || !generate(kem, PQ_MLKEM))
                    return false;
                rotated = now;
            }
            while (pre.size() < 100) {
                Key k;
                if (!generate(k, PQ_EC))
                    return false;
                pre.insert(k.id, k);
            }
            while (oneTime.size() < 32) {
                Key k;
                if (!generate(k, PQ_MLKEM))
                    return false;
                oneTime.append(k);
            }
            return true;
        }
        Bytes save() const
        {
            Bytes       out;
            QDataStream s(&out, QIODevice::WriteOnly);
            s.setVersion(QDataStream::Qt_5_15);
            s << quint32(1) << owner << id << lastId << ecSecret << pqSecret << ec << pq << spk << kem << pre << oneTime
              << peers << used << rotated << retired;
            return s.status() == QDataStream::Ok ? out : Bytes();
        }
        bool load(const Bytes &raw)
        {
            QDataStream s(raw);
            s.setVersion(QDataStream::Qt_5_15);
            quint32 version = 0;
            s >> version;
            if (version != 1)
                return false;
            s >> owner >> id >> lastId >> ecSecret >> pqSecret >> ec >> pq >> spk >> kem >> pre >> oneTime >> peers
                >> used >> rotated >> retired;
            return s.status() == QDataStream::Ok && s.atEnd() && device(id) && !fp(ec, pq).isEmpty()
                && !ecSecret.isEmpty() && !pqSecret.isEmpty() && spk.id && kem.id && lastId >= kem.id;
        }
    };
    // Own the address strings for as long as the FFI borrows them.
    struct Context {
        Bytes      local, remote;
        pq_context value;
        Context(const State &s, const QString &jid, quint32 id, const Peer &peer) :
            local(s.owner.toUtf8()), remote(jid.toUtf8()), value { { view(local), s.id, s.id },
                                                                   { view(remote), id, 0 },
                                                                   view(s.ecSecret),
                                                                   { view(peer.ec), view(peer.pq) },
                                                                   view(peer.session) }
        {
        }
    };
    struct Wrapped {
        Bytes   jid, wire;
        quint32 rid;
        bool    kex;
    };
    std::vector<pq_entry> exchanges(const QList<Wrapped> &keys)
    {
        std::vector<pq_entry> result;
        for (const auto &k : keys)
            if (k.kex)
                result.push_back({ { view(k.jid), k.rid, k.rid }, view(k.wire) });
        return result;
    }
    void signatures(QDomElement e, const State &s, const Result &sig)
    {
        add(e, "pq-ik", s.pq).setAttribute("type", "ML-DSA-87");
        add(e, "ik-sig", field(sig, 0));
        add(e, "pq-sig", field(sig, 1));
    }
}
class PqOmemoEncryption::Private {
public:
    State                                   state;
    EncryptionTrustStorage                 &trust;
    Commit                                  commit;
    bool                                    busy = false;
    QHash<QString, QPointer<EncryptionJob>> refreshing;
    QSet<QString>                           stale;
    QPointer<EncryptionJob>                 publishing;
    Private(const Jid &owner, EncryptionTrustStorage &t, Commit c) : trust(t), commit(std::move(c))
    {
        state.owner = owner.bare();
    }
    bool trusted(const QString &owner, const Peer &peer) const
    {
        auto level = trust.trustLevel(ns, Jid(owner), peer.fingerprint());
        return level == EncryptionTrustLevel::Authenticated || level == EncryptionTrustLevel::ManuallyTrusted;
    }
    bool store(State &next)
    {
        auto raw = next.save();
        if (raw.isEmpty() || !commit || !commit(raw))
            return false;
        state = std::move(next);
        return true;
    }
};
PqOmemoEncryption::PqOmemoEncryption(const Jid &owner, EncryptionTrustStorage &trust, Commit commit, QObject *parent) :
    EncryptionMethod(parent), d(std::make_unique<Private>(owner, trust, std::move(commit)))
{
}
PqOmemoEncryption::~PqOmemoEncryption() = default;
bool PqOmemoEncryption::setup(const Bytes &snapshot)
{
    if (d->state.id || d->busy || d->state.owner.isEmpty() || pq_abi_version() != 1)
        return false;
    QScopedValueRollback<bool> guard(d->busy, true);
    State                      s;
    if (!snapshot.isEmpty()) {
        if (!s.load(snapshot) || s.owner != d->state.owner)
            return false;
    } else {
        s.owner = d->state.owner;
        s.id    = QRandomGenerator::system()->bounded(1, 0x7fffffff);
        Result r(pq_generate_identity());
        if (!r)
            return false;
        s.ecSecret = field(r, 0);
        s.pqSecret = field(r, 1);
        s.ec       = field(r, 2);
        s.pq       = field(r, 3);
    }
    if (!s.replenish() || !d->store(s))
        return false;
    emit featuresChanged();
    return true;
}
quint32 PqOmemoEncryption::deviceId() const { return d->state.id; }
Bytes   PqOmemoEncryption::fingerprint() const { return fp(d->state.ec, d->state.pq); }
Bytes   PqOmemoEncryption::fingerprint(const QDomElement &e)
{
    if (e.namespaceURI() != ns || e.localName() != "bundle")
        return {};
    return fp(ecKey(child(e, "ik")), pqKey(child(e, "pq-ik")));
}
QString                        PqOmemoEncryption::namespaceUri() { return ns; }
QString                        PqOmemoEncryption::devicesNode() { return ns + ":devices"; }
QString                        PqOmemoEncryption::bundlesNode() { return ns + ":bundles"; }
QString                        PqOmemoEncryption::id() const { return ns; }
QString                        PqOmemoEncryption::name() const { return QStringLiteral("PQ-OMEMO"); }
EncryptionMethod::Capabilities PqOmemoEncryption::capabilities() const { return XmppStanza | FullContent; }
Features                       PqOmemoEncryption::features() const
{
    Features f;
    if (deviceId()) {
        f.addFeature(ns);
        f.addFeature(devicesNode() + "+notify");
    }
    return f;
}
bool PqOmemoEncryption::canDecrypt(const QDomElement &e) const { return !child(e, "encrypted").isNull(); }
EncryptionMethod::Availability PqOmemoEncryption::availability(const Jid &peer) const
{
    if (!deviceId() || d->stale.contains(peer.bare()))
        return Availability::Unavailable;
    auto it = d->state.peers.constFind(peer.bare());
    if (it == d->state.peers.cend())
        return Availability::Unknown;
    if (it->isEmpty())
        return Availability::Unavailable;
    for (const auto &p : *it)
        if (!d->trusted(peer.bare(), p))
            return Availability::Unavailable;
    return Availability::Available;
}
QDomElement PqOmemoEncryption::bundle() const
{
    const auto &s = d->state;
    if (!s.id)
        return {};
    std::vector<pq_key> refs;
    Result              sig(pq_sign_bundle(s.secrets(), s.manifest(refs)));
    if (!sig)
        return {};
    QDomDocument doc;
    auto         e = doc.createElementNS(ns, "bundle");
    doc.appendChild(e);
    e.setAttribute("rev", "4");
    add(e, "ik", s.ec.mid(1));
    add(e, "spk", s.spk.pub.mid(1)).setAttribute("id", s.spk.id);
    add(e, "spks", s.spk.sig);
    auto pre = add(e, "prekeys");
    for (const auto &k : s.pre)
        add(pre, "pk", k.pub.mid(1)).setAttribute("id", k.id);
    add(e, "kem-spk", s.kem.pub).setAttribute("id", s.kem.id);
    add(e, "kem-spks", s.kem.sig);
    auto kem = add(e, "kem-prekeys");
    for (const auto &k : s.oneTime) {
        auto x = add(kem, "kem-pk", k.pub);
        x.setAttribute("id", k.id);
        x.setAttribute("sig", QString::fromLatin1(k.sig.toBase64()));
    }
    signatures(e, s, sig);
    return e;
}
bool PqOmemoEncryption::setBundles(const Jid &owner, const QMap<quint32, QDomElement> &bundles)
{
    return applyBundles(owner, bundles) == Error::None;
}
EncryptionJob::Error PqOmemoEncryption::applyBundles(const Jid &owner, const QMap<quint32, QDomElement> &bundles)
{
    if (!deviceId() || !owner.isValid() || d->busy || bundles.size() > MaxDevices)
        return Error::InvalidInput;
    QScopedValueRollback<bool> guard(d->busy, true);
    auto                       s   = d->state;
    auto                       jid = owner.bare();
    d->stale.insert(jid);
    QMap<quint32, Peer> peers;
    for (auto it = bundles.cbegin(); it != bundles.cend(); ++it) {
        const auto id = it.key();
        if (!device(id))
            return Error::ProtocolError;
        if (jid == s.owner && id == s.id) {
            if (fingerprint(it.value()) != fingerprint())
                return Error::ProtocolError;
            continue;
        }
        Bundle b;
        if (!b.parse(it.value()))
            return Error::ProtocolError;
        Peer p { b.ec, b.pq, {} };
        if (!d->trusted(jid, p))
            return Error::UntrustedIdentity;
        const auto          old = s.peers.value(jid).value(id);
        auto                ec = data(child(it.value(), "ik-sig"), 64), pq = data(child(it.value(), "pq-sig"), 4627);
        std::vector<pq_key> refs;
        const auto          keys = b.pre.keys();
        auto                pk   = b.pre.value(keys.at(QRandomGenerator::system()->bounded(int(keys.size()))));
        Context             ctx(s, jid, id, p);
        Result              r(pq_start(ctx.value, b.manifest(refs), view(ec), view(pq), pk.ref()));
        if (!r)
            return Error::AuthenticationFailed;
        p.session = old.ec == p.ec && old.pq == p.pq ? old.session : field(r, 0);
        peers.insert(id, p);
    }
    s.peers.insert(jid, peers);
    if (!d->store(s))
        return Error::StorageError;
    d->stale.remove(jid);
    return Error::None;
}

namespace {
    Sce::Profile profile()
    {
        Sce::Profile p;
        p.affixes              = Sce::RandomPadding | Sce::Time | Sce::From | Sce::To;
        p.maximumRandomPadding = 0;
        return p;
    }
    Bytes padded(Sce::Prepared &p)
    {
        const auto space = Sce::namespaceUri();
        auto       pad   = child(p.envelope(), "rpad", space);
        auto       time  = child(p.envelope(), "time", space);
        time.setAttribute("stamp", QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
        // Measure with a single character, so Qt cannot serialize rpad as a self-closing tag.
        while (!pad.firstChild().isNull())
            pad.removeChild(pad.firstChild());
        auto text = p.envelopeDocument.createTextNode("x");
        pad.appendChild(text);
        auto n = p.envelopeBytes().size();
        if (n <= 0 || n > 8 * 1024 * 1024)
            return {};
        unsigned e      = std::bit_width(unsigned(n)) - 1;
        unsigned mask   = (1u << (e - std::bit_width(e))) - 1;
        int      target = (((unsigned(n) + mask) & ~mask) + 255) & ~255u;
        int      length = target - int(n) + 1;
        Bytes    random((length + 1) / 2, 0);
        if (RAND_bytes(PqPayload::bytes(random), random.size()) != 1)
            return {};
        text.setData(QString::fromLatin1(random.toHex().left(length)));
        auto result = p.envelopeBytes();
        return result.size() == target ? result : Bytes();
    }
    bool fresh(const QDomElement &xml, const QDomElement &env, const EncryptionContext &ctx, const QString &owner)
    {
        const auto now       = QDateTime::currentDateTimeUtc();
        auto       reference = now;
        const auto stamp
            = XMLHelper::parseXmppDateTime(child(env, "time", Sce::namespaceUri()).attribute("stamp"));
        if (!stamp.isValid())
            return false;
        auto delay = child(xml, "delay", "urn:xmpp:delay");
        if (!delay.isNull() && delay.attribute("from") == Jid(owner).domain())
            reference = XMLHelper::parseXmppDateTime(delay.attribute("stamp"));
        if (ctx.isArchiveReplay() && ctx.options.contains("archiveTimestamp"))
            reference = ctx.options.value("archiveTimestamp").toDateTime();
        constexpr int window = 7 * 86400;
        return reference.isValid() && now.secsTo(stamp) <= window && qAbs(reference.secsTo(stamp)) <= window;
    }
    bool readKeys(const QDomElement &header, QList<Wrapped> &keys)
    {
        int blocks = 0;
        for (auto block = header.firstChildElement(); !block.isNull(); block = block.nextSiblingElement()) {
            if (block.namespaceURI() != ns || block.localName() != "keys")
                continue;
            Jid jid(block.attribute("jid"));
            if (!jid.isValid() || ++blocks > 2)
                return false;
            int count = 0;
            for (auto k = block.firstChildElement(); !k.isNull(); k = k.nextSiblingElement()) {
                if (k.namespaceURI() != ns || k.localName() != "key")
                    continue;
                auto id   = integer(k.attribute("rid"));
                auto flag = k.attribute("kex", "false");
                if (!device(id) || ++count > MaxDevices
                    || (flag != "true" && flag != "false" && flag != "0" && flag != "1"))
                    return false;
                auto wire = data(k, 65536, false);
                if (wire.isEmpty())
                    return false;
                keys.append({ jid.bare().toUtf8(), wire, id, flag == "true" || flag == "1" });
            }
        }
        return !keys.isEmpty();
    }
    struct Selection {
        quint32 ec = 0, spk = 0, kem = 0;
        Bytes   base;
        bool    read(const Wrapped &k)
        {
            Result info(pq_prekey_info(view(k.wire)));
            if (!info)
                return false;
            auto id = [&](int i) {
                auto b = field(info, i);
                return b.size() == 4 ? qFromBigEndian<quint32>(b.constData()) : 0u;
            };
            ec   = id(0);
            spk  = id(1);
            kem  = id(2);
            base = field(info, 3);
            return ec && spk && kem && base.size() == 33;
        }
        Result unwrap(const State &s, const Context &ctx, const Wrapped &k, pq_auth auth) const
        {
            auto ecKey = s.pre.value(ec), signedKey = spk == s.spk.id ? s.spk : s.retired.value(spk);
            auto kemKey = kem == s.kem.id ? s.kem : s.retired.value(kem);
            for (const auto &key : s.oneTime)
                if (key.id == kem)
                    kemKey = key;
            return Result(pq_decrypt(ctx.value, 3, view(k.wire), auth,
                                     { view(ecKey.secret), view(signedKey.secret), view(kemKey.secret) }));
        }
        bool consume(State &s) const
        {
            // A repeated handshake on an established session consumes no further keys.
            if (!s.pre.remove(ec))
                return true;
            auto it = std::find_if(s.oneTime.begin(), s.oneTime.end(), [&](const Key &key) { return key.id == kem; });
            if (it != s.oneTime.end())
                s.oneTime.erase(it);
            else {
                const auto token = PqPayload::number(kem) + PqPayload::number(spk) + base;
                if (s.used.contains(token))
                    return false;
                s.used.insert(token);
            }
            return s.replenish();
        }
    };
    struct MessageKey {
        Bytes value;
        ~MessageKey() { OPENSSL_cleanse(value.data(), value.size()); }
    };
}
class PqOmemoSession final : public EncryptedSession {
    QPointer<Method> method;
    EncryptionJob   *process(const QDomElement &xml, const EncryptionContext &ctx, bool sending)
    {
        auto job = new EncryptionJob(this);
        if (!method || !method->deviceId() || method->d->busy) {
            job->fail(Error::NoSession, "PQ-OMEMO is unavailable");
            return job;
        }
        auto &d   = *method->d;
        auto  run = [&]() -> Error {
            QScopedValueRollback<bool> guard(d.busy, true);
            const auto                 type = xml.attribute("type", "normal");
            if (xml.tagName() != "message" || (type != "chat" && type != "normal") || ctx.recipients.size() > 1)
                return Error::Unsupported;
            auto s    = d.state;
            auto from = sending ? s.owner : Jid(xml.attribute("from")).bare();
            auto to   = Jid(xml.attribute("to")).bare();
            if (!sending && to.isEmpty() && !xml.hasAttribute("to"))
                to = s.owner;
            if (from.isEmpty() || to.isEmpty() || (from != s.owner && to != s.owner))
                return Error::InvalidInput;
            if (sending && !ctx.recipients.isEmpty() && ctx.recipients.first().bare() != to)
                return Error::InvalidInput;
            auto root = xml.cloneNode(true).toElement();
            // SCE binds bare JIDs. Keep the server-provided resources for application routing.
            if (sending && !xml.hasAttribute("from"))
                root.setAttribute("from", from);
            if (sending && Jid(root.attribute("from")).bare() != s.owner)
                return Error::InvalidInput;
            if (!root.hasAttribute("to"))
                root.setAttribute("to", to);
            EncryptionMetadata meta;
            meta.methodId                 = ns;
            meta.sender                   = Jid(from);
            meta.fullContentAuthenticated = true;
            MessageKey   mk;
            QDomDocument result;
            if (sending) {
                if (d.stale.contains(to) || d.stale.contains(s.owner))
                    return Error::NoSession;
                if (s.peers.value(to).isEmpty())
                    return Error::NoRecipients;
                auto prepared = Sce::prepare(root, profile());
                if (!prepared)
                    return Error::InvalidInput;
                auto plain = padded(*prepared);
                if (plain.isEmpty())
                    return Error::InvalidInput;
                mk.value.resize(32);
                if (RAND_bytes(PqPayload::bytes(mk.value), 32) != 1)
                    return Error::CryptoError;
                auto aad     = PqPayload::binding(from.toUtf8(), to.toUtf8(), s.id);
                auto payload = PqPayload::crypt(true, mk.value, aad, plain, {});
                auto commit  = PqPayload::commitment(mk.value, aad);
                if (payload.isEmpty() || commit.isEmpty())
                    return Error::CryptoError;
                result     = prepared->outerDocument;
                auto outer = result.documentElement();
                if (!xml.hasAttribute("from"))
                    outer.removeAttribute("from");
                auto encrypted = add(outer, "encrypted"), header = add(encrypted, "header");
                header.setAttribute("sid", s.id);
                QList<Wrapped> wrapped;
                QStringList    owners { to };
                if (to != from && !s.peers.value(from).isEmpty())
                    owners.append(from);
                for (const auto &owner : owners) {
                    auto block = add(header, "keys");
                    block.setAttribute("jid", owner);
                    auto &peers = s.peers[owner];
                    for (auto it = peers.begin(); it != peers.end(); ++it) {
                        if (!d.trusted(owner, *it))
                            return Error::UntrustedIdentity;
                        Context address(s, owner, it.key(), *it);
                        Result  sent(pq_encrypt(address.value, view(mk.value)));
                        if (!sent)
                            return Error::CryptoError;
                        it->session = field(sent, 0);
                        auto wire   = field(sent, 1);
                        bool kex    = field(sent, 2) == Bytes(1, 3);
                        auto key    = add(block, "key", wire);
                        key.setAttribute("rid", it.key());
                        if (kex)
                            key.setAttribute("kex", "true");
                        wrapped.append({ owner.toUtf8(), wire, it.key(), kex });
                    }
                }
                auto entries = exchanges(wrapped);
                if (!entries.empty()) {
                    auto   sender = from.toUtf8();
                    Result sig(
                        pq_sign_header(s.secrets(), { view(sender), s.id, s.id }, entries.data(), entries.size()));
                    if (!sig)
                        return Error::CryptoError;
                    signatures(add(header, "pq-auth"), s, sig);
                }
                add(encrypted, "payload", payload);
                add(encrypted, "commit", commit);
                auto eme = result.createElementNS("urn:xmpp:eme:0", "encryption");
                eme.setAttribute("name", method->name());
                eme.setAttribute("namespace", ns);
                outer.appendChild(eme);
                auto body = result.createElementNS(clientNs, "body");
                body.appendChild(result.createTextNode("This message is encrypted with PQ-OMEMO."));
                outer.appendChild(body);
                meta.senderDeviceId = s.id;
                meta.senderKey      = method->fingerprint();
            } else {
                const auto encrypted = child(xml, "encrypted"), header = child(encrypted, "header");
                const auto sid = integer(header.attribute("sid"));
                if (!device(sid) || !s.peers.value(from).contains(sid))
                    return Error::NoSession;
                auto &peer = s.peers[from][sid];
                if (!d.trusted(from, peer))
                    return Error::UntrustedIdentity;
                auto payload = data(child(encrypted, "payload"), 16 * 1024 * 1024, false),
                     commit  = data(child(encrypted, "commit"), 64);
                QList<Wrapped> keys;
                if (payload.isEmpty() || commit.isEmpty() || !readKeys(header, keys))
                    return Error::InvalidInput;
                auto      entries = exchanges(keys);
                auto      auth    = child(header, "pq-auth");
                auto      ecSig = data(child(auth, "ik-sig"), 64), pqSig = data(child(auth, "pq-sig"), 4627);
                Context   address(s, from, sid, peer);
                int       attempts = 0;
                Result    opened;
                Selection selected;
                for (const auto &k : std::as_const(keys)) {
                    if (k.rid != s.id || k.jid != address.local)
                        continue;
                    if (++attempts > 8)
                        break;
                    selected = {};
                    if (k.kex) {
                        if (pqKey(child(auth, "pq-ik")) != peer.pq || !selected.read(k))
                            continue;
                        opened = selected.unwrap(s, address, k,
                                                  { entries.data(), entries.size(), view(ecSig), view(pqSig) });
                    } else
                        opened.reset(pq_decrypt(address.value, 2, view(k.wire), {}, {}));
                    if (opened)
                        break;
                }
                if (!opened)
                    return Error::AuthenticationFailed;
                mk.value   = field(opened, 1);
                auto aad   = PqPayload::binding(from.toUtf8(), to.toUtf8(), sid);
                auto plain = PqPayload::crypt(false, mk.value, aad, payload, commit);
                if (plain.isEmpty())
                    return Error::AuthenticationFailed;
                auto env      = Parser::parseDocument(plain).documentElement();
                auto restored = Sce::restore(root, env, profile());
                if (!restored || !fresh(xml, env, ctx, s.owner))
                    return Error::AuthenticationFailed;
                peer.session = field(opened, 0);
                if (selected.ec) {
                    const bool consumed = s.pre.contains(selected.ec);
                    if (!selected.consume(s))
                        return Error::CryptoError;
                    if (consumed)
                        meta.details.insert("bundleChanged", true);
                }
                result              = *restored;
                meta.protocolOnly   = child(env, "content", Sce::namespaceUri()).firstChildElement().isNull();
                meta.senderDeviceId = sid;
                meta.senderKey      = peer.fingerprint();
            }
            if (!d.store(s))
                return Error::StorageError;
            job->complete(result.documentElement(), meta);
            return Error::None;
        };
        auto err = run();
        if (err != Error::None)
            job->fail(err, "PQ-OMEMO stanza rejected");
        return job;
    }

public:
    PqOmemoSession(Method *m, const EncryptionContext &ctx) : EncryptedSession(ns, ctx), method(m) { }
    EncryptionJob *doEncrypt(const QDomElement &xml, const EncryptionContext &ctx) override
    {
        return process(xml, ctx, true);
    }
    EncryptionJob *doDecrypt(const QDomElement &xml, const EncryptionContext &ctx) override
    {
        return process(xml, ctx, false);
    }
};
EncryptedSession *PqOmemoEncryption::startSession(Capabilities caps, const EncryptionContext &context)
{
    if (!caps.testFlag(XmppStanza) || (caps & capabilities()) != caps)
        return nullptr;
    return new PqOmemoSession(this, context);
}

namespace {
    template <class T, class F> void request(T *task, EncryptionJob *job, F done)
    {
        auto completed = std::make_shared<bool>(false);
        QObject::connect(task, &Task::finished, job, [task, job, done, completed]() {
            *completed = true;
            if (!job->isFinished())
                done(task);
        });
        QObject::connect(task, &QObject::destroyed, job, [job, completed]() {
            if (!*completed && !job->isFinished())
                job->fail(Error::Cancelled, "PEP task cancelled");
        });
        task->go(true);
    }
    bool parseList(PubSubItemsTask *task, QDomElement &list, QSet<quint32> &ids)
    {
        if (!task->success() || task->items().size() != 1 || task->items().first().id() != "current")
            return false;
        list = task->items().first().payload();
        if (list.localName() != "devices" || list.namespaceURI() != ns)
            return false;
        for (auto e = list.firstChildElement(); !e.isNull(); e = e.nextSiblingElement()) {
            if (e.localName() != "device" || e.namespaceURI() != ns)
                continue;
            auto id = integer(e.attribute("id"));
            if (!device(id) || ids.contains(id) || ids.size() >= MaxDevices)
                return false;
            ids.insert(id);
        }
        return true;
    }
}
EncryptionJob *PqOmemoEncryption::publish(Client *client)
{
    auto job = new EncryptionJob(this);
    if (!client || !deviceId() || client->jid().bare() != d->state.owner || d->busy || d->publishing) {
        job->fail(Error::InvalidInput, "Invalid local device");
        return job;
    }
    d->publishing = job;
    connect(job, &EncryptionJob::finished, this, [this]() { d->publishing.clear(); });
    if (QDateTime::currentSecsSinceEpoch() - d->state.rotated >= 30 * 86400) {
        QScopedValueRollback<bool> guard(d->busy, true);
        auto                       next = d->state;
        if (!next.replenish() || !d->store(next)) {
            job->fail(Error::StorageError, "PQ prekey rotation failed");
            return job;
        }
    }
    auto payload = bundle();
    if (payload.isNull()) {
        job->fail(Error::CryptoError, "Unable to sign PQ bundle");
        return job;
    }
    const auto    owner   = d->state.owner;
    auto          manager = QPointer<PubSubManager>(client->pubSubManager());
    PubSubOptions opts { { "pubsub#access_model", { "open" } }, { "pubsub#max_items", { "max" } } };
    request(manager->publish(owner, bundlesNode(), PubSubItem(QString::number(deviceId()), payload), opts), job,
            [this, owner, job, manager](PubSubPublishTask *published) {
                if (!published->success() || !manager) {
                    job->fail(Error::NetworkError, published->statusString());
                    return;
                }
                request(manager->items(owner, devicesNode(), {}, 1), job,
                        [this, owner, job, manager](PubSubItemsTask *read) {
                            QDomElement   list;
                            QSet<quint32> ids;
                            if (!read->success() && read->error().condition == Stanza::Error::ErrorCond::ItemNotFound) {
                                QDomDocument doc;
                                list = doc.createElementNS(ns, "devices");
                                doc.appendChild(list);
                            } else if (!parseList(read, list, ids)) {
                                job->fail(Error::NetworkError, "Cannot safely merge PQ device list");
                                return;
                            }
                            if (ids.contains(deviceId())) {
                                job->complete(list);
                                return;
                            }
                            if (!manager || ids.size() >= MaxDevices) {
                                job->fail(Error::ProtocolError, "Cannot add PQ device");
                                return;
                            }
                            add(list, "device").setAttribute("id", deviceId());
                            request(manager->publish(owner, devicesNode(), PubSubItem("current", list),
                                                     { { "pubsub#access_model", { "open" } } }),
                                    job, [job, list](PubSubPublishTask *write) {
                                        if (write->success())
                                            job->complete(list);
                                        else
                                            job->fail(Error::NetworkError, write->statusString());
                                    });
                        });
            });
    return job;
}
EncryptionJob *PqOmemoEncryption::refresh(Client *client, const Jid &owner)
{
    auto job = new EncryptionJob(this);
    if (!client || !deviceId() || client->jid().bare() != d->state.owner || !owner.isValid()) {
        job->fail(Error::InvalidInput, "Invalid PQ device request");
        return job;
    }
    const auto jid = owner.bare();
    if (d->refreshing.value(jid)) {
        job->fail(Error::Cancelled, "Refresh already in progress");
        return job;
    }
    d->refreshing.insert(jid, job);
    d->stale.insert(jid);
    connect(job, &EncryptionJob::finished, this, [this, jid]() { d->refreshing.remove(jid); });
    auto manager = QPointer<PubSubManager>(client->pubSubManager());
    request(manager->items(owner.bare(), devicesNode(), {}, 1), job,
            [this, job, owner, manager](PubSubItemsTask *read) {
                QDomElement   list;
                QSet<quint32> ids;
                if (!manager || !parseList(read, list, ids)) {
                    job->fail(Error::NetworkError, "Failed to read PQ devices");
                    return;
                }
                if (owner.bare() == d->state.owner)
                    ids.remove(deviceId());
                if (ids.isEmpty()) {
                    if (setBundles(owner, {}))
                        job->complete(list);
                    else
                        job->fail(Error::StorageError, "Snapshot rejected");
                    return;
                }
                QStringList items;
                for (auto id : ids)
                    items << QString::number(id);
                request(manager->items(owner.bare(), bundlesNode(), items), job,
                        [this, job, ids, list, owner](PubSubItemsTask *task) {
                            if (!task->success()) {
                                job->fail(Error::NetworkError, task->statusString());
                                return;
                            }
                            QMap<quint32, QDomElement> bundles;
                            QVariantMap                prints;
                            for (const auto &item : task->items()) {
                                auto n = integer(item.id());
                                if (!ids.contains(n) || bundles.contains(n) || fingerprint(item.payload()).isEmpty()) {
                                    job->fail(Error::ProtocolError, "Invalid PQ bundle item");
                                    return;
                                }
                                bundles.insert(n, item.payload());
                                prints.insert(item.id(), fingerprint(item.payload()));
                            }
                            if (bundles.size() != ids.size()) {
                                job->fail(Error::ProtocolError, "Incomplete PQ bundle set");
                                return;
                            }
                            EncryptionMetadata meta;
                            meta.methodId = ns;
                            meta.details.insert("fingerprints", prints);
                            if (auto error = applyBundles(owner, bundles); error != Error::None) {
                                job->fail(error, "PQ bundle set not accepted", meta);
                                return;
                            }
                            job->complete(list, meta);
                        });
            });
    return job;
}
} // namespace XMPP
