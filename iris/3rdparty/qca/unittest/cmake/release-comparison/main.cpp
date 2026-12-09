// Use only APIs present in the reference release. The same executable
// must work against the candidate library without recompilation.
#include <QtCrypto>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstring>

namespace {
void require(bool ok)
{
    if (!ok)
        qFatal("Release comparison: unexpected result");
}

template<typename F>
void measure(const char *provider, const char *operation, int size, int count, F call)
{
    require(call());
    std::array<double, 3> elapsed{};
    for (auto &ns : elapsed) {
        QElapsedTimer timer;
        timer.start();
        for (int i = 0; i < count; ++i)
            require(call());
        ns = double(timer.nsecsElapsed()) / count;
    }
    std::sort(elapsed.begin(), elapsed.end());
    std::printf("%s,%s,%d,%.2f\n", provider, operation, size, elapsed[1]);
}

class Sink : public QCA::AbstractLogDevice
{
public:
    Sink() : AbstractLogDevice(QStringLiteral("comparison")) {}
    void logTextMessage(const QString &, QCA::Logger::Severity) override { ++count; }
    int count = 0;
};

void loggerComparison()
{
    auto *logger = QCA::logger();
    logger->setLevel(QCA::Logger::Debug);
    // level() is inline in the reference header: this checks its actual
    // member offset in the replacement library, not just exported symbols.
    require(logger->level() == QCA::Logger::Debug);
    logger->setLevel(QCA::Logger::Error);
    require(logger->level() == QCA::Logger::Error);
    const QString message = QStringLiteral("benchmark");
    Sink a, b;
    auto dispatch = [&] {
        logger->logTextMessage(message, QCA::Logger::Error);
        return true;
    };
    measure("core", "logger", 0, 100000, dispatch);
    logger->registerLogDevice(&a);
    require(logger->currentLogDevices().size() == 1);
    measure("core", "logger", 1, 100000, dispatch);
    logger->registerLogDevice(&b);
    require(logger->currentLogDevices().size() == 2);
    measure("core", "logger", 2, 100000, dispatch);
    require(a.count == 600002 && b.count == 300001);
    logger->unregisterLogDevice(a.name());
    require(logger->currentLogDevices().isEmpty());
}

void cryptoComparison(const char *name)
{
    const QString provider = QString::fromLatin1(name);
    require(QCA::isSupported("random", provider));
    QCA::Random rng(provider);
    require(rng.provider() && rng.provider()->name() == provider);
    for (int size : {1, 16, 32, 256, 4096, 65536}) {
        measure(name, "rng", size, qBound(128, 4194304 / size, 50000),
                [&] { return rng.nextBytes(size).size() == size; });
    }
    const QCA::SymmetricKey key(QByteArray(32, 'k'));
    const QCA::InitializationVector salt(QByteArray(16, 's'));
    const QCA::InitializationVector info(QByteArray("info"));
    for (int size : {32, 4096, 65536}) {
        const QCA::SecureArray input(size, 'x');
        const int count = qBound(128, 4194304 / size, 20000);
        if (QCA::isSupported("sha256", provider)) {
            QCA::Hash hash(QStringLiteral("sha256"), provider);
            measure(name, "sha256", size, count, [&] {
                hash.clear();
                hash.update(input);
                return hash.final().size() == 32;
            });
        }
        if (QCA::isSupported("hmac(sha256)", provider)) {
            QCA::MessageAuthenticationCode mac(QStringLiteral("hmac(sha256)"), key, provider);
            measure(name, "hmac-sha256", size, count, [&] {
                mac.clear();
                mac.update(input);
                return mac.final().size() == 32;
            });
        }
    }
    if (QCA::isSupported("pbkdf2(sha256)", provider)) {
        QCA::PBKDF2 kdf(QStringLiteral("sha256"), provider);
        measure(name, "pbkdf2-sha256", 1000, 100,
                [&] { return kdf.makeKey(key, salt, 32, 1000).size() == 32; });
    }
    if (QCA::isSupported("hkdf(sha256)", provider)) {
        QCA::HKDF kdf(QStringLiteral("sha256"), provider);
        measure(name, "hkdf-sha256", 32, 2000,
                [&] { return kdf.makeKey(key, salt, info, 32).size() == 32; });
    }
}
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCA::Initializer init;
    if (argc == 2 && std::strcmp(argv[1], "--layout") == 0) {
        std::printf("Logger %zu %zu\n", sizeof(QCA::Logger), alignof(QCA::Logger));
        return 0;
    }
    std::puts("provider,operation,size,ns_per_request");
    loggerComparison();
    for (const char *provider : {"default", "qca-ossl", "qca-botan"})
        cryptoComparison(provider);
    return 0;
}
