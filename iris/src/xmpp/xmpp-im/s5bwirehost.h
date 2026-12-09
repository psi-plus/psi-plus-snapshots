// SPDX-License-Identifier: LGPL-2.1-or-later
#pragma once

#include <QHostAddress>

namespace XMPP {
// IPv6 zone identifiers are local interface identifiers, not wire addresses.
// Preserve the original address for local socket operations.
inline QString s5bWireHost(const QString &host)
{
    const auto scope = host.indexOf(QLatin1Char('%'));
    if (scope < 0)
        return host;
    const QHostAddress address(host);
    if (address.protocol() != QAbstractSocket::IPv6Protocol || address.scopeId().isEmpty())
        return host;
    return host.left(scope);
}
} // namespace XMPP
