/*
 * Copyright (C) 2010  Tobias Markmann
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

#include "xmpp/sasl/scramsha1response.h"

#include "xmpp/jid/jid.h"

#include <QByteArray>
#include <QRegularExpression>
#include <QString>
#include <QTextStream>
#include <QtCrypto>
#include <QtDebug>

namespace XMPP {
namespace {
constexpr int digestSize = 20;

QCA::SecureArray HMAC_SHA_1(const QCA::SecureArray &key, const QCA::SecureArray &str)
{
    // QCA's MAC constructor already initializes the provider context.
    if (!QCA::isSupported("hmac(sha1)"))
        return {};
    QCA::MessageAuthenticationCode mac("hmac(sha1)", QCA::SymmetricKey(key));
    return mac.process(str);
}
}

bool SCRAMSHA1Response::isSupported()
{
    return QCA::isSupported("sha1,hmac(sha1),pbkdf2(sha1)");
}

SCRAMSHA1Response::SCRAMSHA1Response(const QByteArray &server_first_message, const QByteArray &password_in,
                                     const QByteArray &client_first_message, const QString &salted_password_base64)
{
    QString pass_in = QString::fromUtf8(password_in);
    QString pass_out;

    QRegularExpression pattern("r=(.*),s=(.+),i=(\\d+)");
    auto               match = pattern.match(QString(server_first_message));
    if (!match.hasMatch()) {
        qWarning("SASL/SCRAM-SHA-1: Failed to match pattern for server-first-message.");
        return;
    }
    if (!isSupported()) {
        qWarning("SASL/SCRAM-SHA-1: Required QCA algorithms are unavailable.");
        return;
    }

    QString clientservernonce = match.captured(1);
    QString salt              = match.captured(2);
    QString icount            = match.captured(3);

    bool iterationsValid = false;
    const unsigned int iterations = icount.toUInt(&iterationsValid);
    if (!iterationsValid || !iterations)
        return;

    // SaltedPassword  := Hi(Normalize(password), salt, i)
    if (salted_password_base64.size() > 0)
        salted_password_
            = QCA::SymmetricKey(QCA::SecureArray(QCA::Base64().stringToArray(salted_password_base64.toUtf8())));
    if (salted_password_.size() == 0) {
        if (!StringPrepCache::saslprep(pass_in, 1023, pass_out))
            return;
        QCA::PBKDF2 hi("sha1");
        if (!hi.context())
            return;
        salted_password_ = hi.makeKey(QCA::SecureArray(pass_out.toUtf8()),
                                      QCA::InitializationVector(QCA::Base64().stringToArray(salt)),
                                      digestSize, iterations);
    }
    if (salted_password_.size() != digestSize)
        return;

    // ClientKey       := HMAC(SaltedPassword, "Client Key")
    const auto client_key = HMAC_SHA_1(salted_password_, QByteArray("Client Key"));
    if (client_key.size() != digestSize)
        return;

    // StoredKey       := H(ClientKey)
    QCA::Hash shaHash("sha1");
    if (!shaHash.context())
        return;
    const QCA::SecureArray stored_key = shaHash.process(client_key);
    if (stored_key.size() != digestSize)
        return;

    // assemble client-final-message-without-proof

    QString gs2_header;
    {
        QRegularExpression pattern("(.+)n=.+");
        gs2_header = pattern.match(QString(client_first_message)).captured(1);
    }

    QString     client_final_message;
    QTextStream final_message_stream(&client_final_message);
    final_message_stream << "c=" << QCA::Base64().arrayToString((gs2_header.toUtf8()));
    final_message_stream << ",r=" << clientservernonce;

    // AuthMessage     := client-first-message-bare + "," + server-first-message + "," +
    // client-final-message-without-proof
    QRegularExpression extract_cfmb_pattern("(n=.+)");
    match    = extract_cfmb_pattern.match(QString(client_first_message));
    if (!match.hasMatch())
        return;

    QString client_first_message_bare = match.captured(1);

    QCA::SecureArray auth_message = QCA::SecureArray(client_first_message_bare.toUtf8());
    auth_message += QCA::SecureArray(",") + QCA::SecureArray(server_first_message);
    auth_message += QCA::SecureArray(",") + QCA::SecureArray(client_final_message.toUtf8());

    // ClientSignature := HMAC(StoredKey, AuthMessage)
    QCA::SecureArray client_signature = HMAC_SHA_1(stored_key, auth_message);
    if (client_signature.size() != digestSize)
        return;

    // ClientProof     := ClientKey XOR ClientSignature
    QCA::SecureArray client_proof(digestSize);
    if (client_proof.size() != digestSize)
        return;
    for (int i = 0; i < client_proof.size(); ++i) {
        client_proof[i] = client_key[i] ^ client_signature[i];
    }

    // ServerKey       := HMAC(SaltedPassword, "Server Key")
    QCA::SecureArray server_key = HMAC_SHA_1(salted_password_, QByteArray("Server Key"));
    if (server_key.size() != digestSize)
        return;

    // ServerSignature := HMAC(ServerKey, AuthMessage)
    server_signature_ = HMAC_SHA_1(server_key, auth_message);
    if (server_signature_.size() != digestSize)
        return;

    final_message_stream << ",p=" << QCA::Base64().arrayToString(client_proof);
    value_ = client_final_message.toUtf8();
    isValid_ = true;
}

const QString SCRAMSHA1Response::getSaltedPassword() { return QCA::Base64().arrayToString(salted_password_); }
} // namespace XMPP
