// SPDX-License-Identifier: LGPL-2.1-or-later
#ifndef XMPP_RTT_XML_P_H
#define XMPP_RTT_XML_P_H

#include "xmpp_rtt.h"
#include <QDomDocument>

namespace XMPP::Rtt {
bool                  validOutgoingPacket(const Packet &packet);
QDomElement           toXml(QDomDocument &document, const Packet &packet);
std::optional<Packet> fromXml(const QDomElement &root);
}
#endif
