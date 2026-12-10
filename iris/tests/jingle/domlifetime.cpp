// SPDX-License-Identifier: LGPL-2.1-or-later
#include "jingle-ice-udp.h"
#include <iris/xmpp_xmlcommon.h>

#include <QCoreApplication>
#include <QDebug>
#include <QDomDocument>
#include <iris/jingle-pub.h>
#include <iris/jingle-rtp-description.h>
#include <iris/xmpp_encryption.h>
#include <iris/xmpp_file-sharing.h>
#include <iris/xmpp_message.h>
#include <iris/xmpp_stanza.h>

namespace J = XMPP::Jingle;

static void check(bool value, const char *message)
{
    if (!value)
        qFatal("%s", message);
}

static void churnDom()
{
    for (int i = 0; i < 128; ++i) {
        QDomDocument doc;
        auto         root = doc.createElementNS(QStringLiteral("urn:iris:churn"), QStringLiteral("root"));
        root.setAttribute(QStringLiteral("iteration"), i);
        for (int j = 0; j < 8; ++j)
            root.appendChild(doc.createElement(QStringLiteral("child")));
        doc.appendChild(root);
    }
}

static J::RTP::Description rtpFromTemporaryDocument()
{
    QDomDocument doc;
    check(XMLHelper::parseDocument(
              doc,
              QStringLiteral("<description xmlns='urn:xmpp:jingle:apps:rtp:1' media='audio'>"
                             "<payload-type id='111' name='opus' clockrate='48000' channels='2'/>"
                             "<rtcp-mux/><future xmlns='urn:iris:future' value='kept'/></description>"),
              true),
          "invalid RTP lifetime fixture");
    auto parsed = J::RTP::Description::fromXml(doc.documentElement());
    check(parsed.has_value(), "failed to parse RTP lifetime fixture");
    return std::move(*parsed);
}

static J::ICE::UdpTransportDescription iceUdpFromTemporaryDocument()
{
    QDomDocument doc;
    check(XMLHelper::parseDocument(
              doc,
              QStringLiteral("<transport xmlns='urn:xmpp:jingle:transports:ice-udp:1' pwd='secret' ufrag='frag'>"
                             "<fingerprint xmlns='urn:xmpp:jingle:apps:dtls:0' hash='sha-256' "
                             "setup='actpass'>AA:BB</fingerprint></transport>"),
              true),
          "invalid ICE-UDP lifetime fixture");
    auto parsed = J::ICE::UdpTransportCodec::fromXml(doc.documentElement());
    check(parsed.has_value(), "failed to parse ICE-UDP lifetime fixture");
    return std::move(*parsed);
}

static J::JinglePub publicationFromTemporaryDocument()
{
    QDomDocument doc;
    check(XMLHelper::parseDocument(
              doc,
              QStringLiteral("<jinglepub xmlns='urn:xmpp:jinglepub:1' from='publisher@example.test/device' id='pub'>"
                             "<description xmlns='urn:iris:published:media'/></jinglepub>"),
              true),
          "invalid JinglePub lifetime fixture");
    J::JinglePub publication(doc.documentElement());
    check(publication.isValid(), "failed to parse JinglePub lifetime fixture");
    return publication;
}

static XMPP::Message sharingFromCompletedJob()
{
    QDomDocument doc;
    check(XMLHelper::parseDocument(
              doc,
              QStringLiteral(
                  "<message xmlns='jabber:client' from='alice@example.test/device' type='chat' id='share'>"
                  "<file-sharing xmlns='urn:xmpp:sfs:0'>"
                  "<file xmlns='urn:xmpp:file:metadata:0'><name>sample.png</name>"
                  "<media-type>image/png</media-type><size>5</size>"
                  "<hash xmlns='urn:xmpp:hashes:2' algo='sha-256'>"
                  "XE3H4XMnuwh2xl+tqQ1JGT5Q8a5lsc4KA9GBmMtYD8U=</hash></file>"
                  "<sources><encrypted xmlns='urn:xmpp:esfs:0' cipher='urn:xmpp:ciphers:aes-256-gcm-nopadding:0'>"
                  "<key>AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA=</key>"
                  "<iv>AAAAAAAAAAAAAAAA</iv>"
                  "<sources xmlns='urn:xmpp:sfs:0'>"
                  "<url-data xmlns='http://jabber.org/protocol/url-data' target='https://example.test/file'>"
                  "<http xmlns='urn:iris:future-http'><header name='X-Test'>value</header></http>"
                  "</url-data></sources></encrypted>"
                  "<future xmlns='urn:iris:future-source'><opaque xmlns='urn:iris:opaque'>kept</opaque></future>"
                  "</sources></file-sharing></message>"),
              true),
          "Invalid encrypted file-sharing lifetime fixture");
    XMPP::EncryptionJob job;
    job.complete(doc.documentElement());
    XMPP::Message message;
    check(message.fromStanza(XMPP::Stanza::fromXml(job.stanza())), "Cannot parse completed encryption job");
    const auto sharings = message.fileSharings();
    check(sharings.size() == 1, "Encrypted file sharing lost");
    const auto sources = sharings.first().sources().items();
    check(sources.size() == 2, "Encrypted or unknown source lost");
    const auto transport = sources.first().encrypted().sources().items();
    check(transport.size() == 1, "Encrypted URL source lost");
    // Check isolation before the original job is destroyed: the retained raw
    // elements must be roots of their own documents, not borrowed descendants.
    for (const auto &source : { transport.first(), sources.last() }) {
        const auto raw = source.rawElement();
        check(!raw.isNull() && raw.ownerDocument() != job.stanza().ownerDocument()
                  && raw == raw.ownerDocument().documentElement(),
              "SFS source borrowed the decrypted stanza DOM");
    }
    return message;
}

static void checkSharingLifetime()
{
    using namespace XMPP::StatelessFileSharing;
    auto message = sharingFromCompletedJob();
    churnDom();
    const auto sharing = message.fileSharings().first();
    const auto sources = sharing.sources().items();
    auto url = sources.first().encrypted().sources().items().first();
    const auto opaque = sources.last();
    check(url.type() == Source::Type::UrlData && url.url() == QUrl(QStringLiteral("https://example.test/file")),
          "URL source lost after encryption job destruction");
    check(opaque.type() == Source::Type::Other, "Unknown source lost after encryption job destruction");
    check(url.fromXml(url.rawElement()), "Reparsing a source's own DOM invalidated the input");
    QDomDocument out;
    out.appendChild(sharing.toXml(&out));
    const auto urls = out.elementsByTagNameNS(URL_DATA_NS, QStringLiteral("url-data"));
    const auto unknown = out.elementsByTagNameNS(QStringLiteral("urn:iris:opaque"), QStringLiteral("opaque"));
    check(urls.size() == 1 && urls.at(0).toElement().firstChildElement().firstChildElement().text()
                  == QLatin1String("value"),
          "HTTP extension lost during reserialization");
    check(unknown.size() == 1 && unknown.at(0).toElement().text() == QLatin1String("kept"),
          "Opaque source extension lost during reserialization");
    // Metadata text tags inherit the file namespace on the wire. Qt's
    // freshly constructed DOM does not populate their localName() until
    // namespace-aware XML parsing, as happens on a receiving client.
    QDomDocument received;
    check(XMLHelper::parseDocument(received, QString::fromUtf8(out.toByteArray()), true),
          "Cannot parse serialized SFS wire XML");
    FileSharing roundtrip(received.documentElement());
    check(roundtrip.isValid(), "SFS wire roundtrip lost required file metadata");
    check(roundtrip.file().mediaType() == QLatin1String("image/png"),
          "SFS wire roundtrip lost original file MIME");
    check(roundtrip.file().name() == QLatin1String("sample.png") && roundtrip.file().size() == 5,
          "SFS wire roundtrip lost original file name or size");
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);

    auto rtp = rtpFromTemporaryDocument();
    churnDom();
    QDomDocument rtpOut;
    auto         rtpXml = rtp.toXml(rtpOut);
    check(!rtpXml.isNull() && !rtpXml.firstChildElement(QStringLiteral("future")).isNull(),
          "RTP opaque extension depended on source QDomDocument lifetime");

    auto ice = iceUdpFromTemporaryDocument();
    churnDom();
    QDomDocument iceOut;
    auto         iceXml = J::ICE::UdpTransportCodec::toXml(iceOut, ice);
    check(!iceXml.isNull() && !iceXml.firstChildElement(QStringLiteral("fingerprint")).isNull(),
          "ICE-UDP extension depended on source QDomDocument lifetime");

    auto publication = publicationFromTemporaryDocument();
    churnDom();
    QDomDocument publicationOut;
    auto         publicationXml = publication.toXml(&publicationOut);
    check(!publicationXml.isNull() && !publicationXml.firstChildElement(QStringLiteral("description")).isNull(),
          "JinglePub description depended on source QDomDocument lifetime");

    J::JinglePub generated;
    generated.setFrom(XMPP::Jid(QStringLiteral("publisher@example.test/device")));
    generated.setId(QStringLiteral("generated"));
    generated.addDescription(QStringLiteral("urn:iris:generated:media"));
    churnDom();
    QDomDocument generatedOut;
    check(!generated.toXml(&generatedOut).isNull(), "JinglePub generated description depended on a local QDomDocument");

    auto detached = publication;
    detached.addDescription(QStringLiteral("urn:iris:copy"));
    churnDom();
    QDomDocument originalOut;
    QDomDocument detachedOut;
    const auto   originalXml = publication.toXml(&originalOut);
    const auto   detachedXml = detached.toXml(&detachedOut);
    check(!originalXml.isNull() && !detachedXml.isNull()
              && originalXml.elementsByTagName(QStringLiteral("description")).size() == 1
              && detachedXml.elementsByTagName(QStringLiteral("description")).size() == 2,
          "JinglePub copy-on-write broke description DOM ownership");

    checkSharingLifetime();
    qInfo("Jingle and SFS DOM lifetime regressions passed");
}
