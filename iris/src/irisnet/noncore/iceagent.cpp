#include "iceagent.h"

#include <QCoreApplication>
#include <QDebug>
#include <QtCrypto>

namespace XMPP {

struct Foundation {
    IceComponent::CandidateType type;
    const QHostAddress          baseAddr;
    const QHostAddress          stunServAddr;
    QAbstractSocket::SocketType stunRequestProto;

    bool operator==(const Foundation &f) const
    {
        return type == f.type && baseAddr == f.baseAddr && stunServAddr == f.stunServAddr
            && stunRequestProto == f.stunRequestProto;
    };
};

#if QT_VERSION < QT_VERSION_CHECK(6, 0, 0)
inline uint qHash(const Foundation &f, uint seed = 0)
#else
inline size_t qHash(const Foundation &f, size_t seed = 0)
#endif
{
    auto tmp = uint(f.stunRequestProto) & (uint(f.type) << 8);
    return qHash(f.baseAddr, seed) ^ qHash(f.stunServAddr, seed) ^ tmp;
}

struct IceAgent::Private {
    QHash<Foundation, QString> foundations;
};

IceAgent *IceAgent::instance()
{
    static auto i = new IceAgent(QCoreApplication::instance());
    return i;
}

IceAgent::~IceAgent() { }

QString IceAgent::foundation(IceComponent::CandidateType type, const QHostAddress baseAddr,
                             const QHostAddress &stunServAddr, QAbstractSocket::SocketType stunRequestProto)
{
    Foundation f { type, baseAddr, stunServAddr, stunRequestProto };
    QString    ret = d->foundations.value(f);
    if (ret.isEmpty()) {
        // Foundations group equivalent candidates; RFC 8445 does not
        // require them to be random or secret.
        ret = QString::number(d->foundations.size() + 1);
        d->foundations.insert(f, ret);
    }
    return ret;
}

QString IceAgent::randomCredential(int len)
{
    if (len <= 0)
        return {};
    const auto bytes = QCA::Random::randomArray(len);
    if (bytes.size() != len) {
        qWarning("ICE: random source failed to generate %d credential bytes", len);
        return {};
    }

    // RFC 8445 ice-char permits the complete 64-character alphabet.
    // Six bits per character, without modulo bias or scalar RNG failures.
    static constexpr char alphabet[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789+/";
    QString out;
    out.reserve(len);
    for (int n = 0; n < len; ++n)
        out += QLatin1Char(alphabet[static_cast<unsigned char>(bytes[n]) & 63]);
    return out;
}

IceAgent::IceAgent(QObject *parent) : QObject(parent), d(new Private) { }

} // namespace XMPP
