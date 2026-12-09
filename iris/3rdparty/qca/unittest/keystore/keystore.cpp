/**
 * Copyright (C)  2006  Brad Hards <bradh@frogmouth.net>
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 *
 * 1. Redistributions of source code must retain the above copyright
 *   notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *   notice, this list of conditions and the following disclaimer in the
 *   documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
 * IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
 * OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 * IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
 * INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
 * NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
 * DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
 * THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
 * (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
 * THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include <QTest>
#include <QtCrypto>
#include <qcaprovider.h>

#ifdef QT_STATICPLUGIN
#include "import_plugins.h"
#endif

class KeyStore : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void nullKeystore();
    void softstoreDiscovery();
};

void KeyStore::nullKeystore()
{
    QCA::Initializer init;
    QCA::KeyStoreManager manager;
    if (QCA::isSupported("keystore")) {
        QCA::KeyStore nullStore(QStringLiteral("null store"), &manager);
        QVERIFY(nullStore.isValid());

        QVERIFY(nullStore.entryList().isEmpty());

        QCOMPARE(nullStore.type(), QCA::KeyStore::User);

        QCOMPARE(nullStore.id(), QStringLiteral("null store"));
        QCOMPARE(nullStore.holdsTrustedCertificates(), false);
        QCOMPARE(nullStore.holdsIdentities(), false);
        QCOMPARE(nullStore.holdsPGPPublicKeys(), false);
    }
}

void KeyStore::softstoreDiscovery()
{
#ifndef QCA_TEST_SOFTSTORE
    QSKIP("The softstore provider was not built");
#else
    const auto name = QStringLiteral("qca-softstore");
    // Each cycle has a new Global and ProviderManager. Enumerate before
    // requesting the logger or initializing the keystore provider.
    for (int cycle = 0; cycle < 2; ++cycle) {
        QCA::Initializer init;
        const auto features = QCA::supportedFeatures();
        QVERIFY(features.contains(QStringLiteral("keystorelist")));

        QCA::Provider *softstore = nullptr;
        for (auto *provider : QCA::providers()) {
            if (provider->name() == name) {
                softstore = provider;
                break;
            }
        }
        QVERIFY2(softstore, "The built softstore provider was not discovered");
        const auto ownFeatures = softstore->features();
        QVERIFY(ownFeatures.contains(QStringLiteral("keystorelist")));
        QVERIFY(!softstore->defaultConfig().isEmpty());
        QCOMPARE(QCA::supportedFeatures(), features);
        QCOMPARE(QCA::findProvider(name), softstore);
        QCA::unloadAllPlugins();
    }
#endif
}

QTEST_MAIN(KeyStore)

#include "keystore.moc"
