/*
 * Copyright (C) 2007 Brad Hards <bradh@frogmouth.net>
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
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA
 * 02110-1301  USA
 *
 */

#include "qca_support.h"

#include <QPointer>
#include <algorithm>
#include <vector>

namespace QCA {

AbstractLogDevice::AbstractLogDevice(const QString &name, QObject *parent)
    : QObject(parent)
    , m_name(name)
{
}

AbstractLogDevice::~AbstractLogDevice()
{
}

QString AbstractLogDevice::name() const
{
    return m_name;
}

void AbstractLogDevice::logTextMessage(const QString &message, Logger::Severity severity)
{
    Q_UNUSED(message);
    Q_UNUSED(severity);
}

void AbstractLogDevice::logBinaryMessage(const QByteArray &blob, Logger::Severity severity)
{
    Q_UNUSED(blob);
    Q_UNUSED(severity);
}

class Logger::Private
{
public:
    std::vector<QPointer<AbstractLogDevice>> devices;
    unsigned dispatchDepth = 0;
    bool dirty = false;

    void compact()
    {
        if (!dispatchDepth && dirty) {
            devices.erase(std::remove_if(devices.begin(), devices.end(),
                                         [](const auto &device) { return device.isNull(); }),
                          devices.end());
            dirty = false;
        }
    }

    template<typename Deliver>
    void dispatch(Deliver deliver)
    {
        if (devices.empty())
            return;

        ++dispatchDepth;
        struct Guard
        {
            Private &state;
            ~Guard()
            {
                --state.dispatchDepth;
                state.compact();
            }
        } guard{*this};

        // Callbacks may append devices (reallocating the vector) or clear
        // entries, but compaction waits for the outermost dispatch.
        const auto count = devices.size();
        for (decltype(devices.size()) i = 0; i < count; ++i) {
            if (auto *device = devices[i].data())
                deliver(device);
            else
                dirty = true;
        }
    }
};

Logger::Logger()
    : m_storage{new Private}
    , m_logLevel(Logger::Notice)
{
}

Logger::~Logger()
{
    for (const auto &device : m_storage.d->devices) {
        if (device)
            disconnect(device.data(), &QObject::destroyed, this, nullptr);
    }
    delete m_storage.d;
}

QStringList Logger::currentLogDevices() const
{
    QStringList names;
    for (const auto &device : m_storage.d->devices) {
        if (device)
            names.append(device->name());
    }
    return names;
}

void Logger::registerLogDevice(AbstractLogDevice *logger)
{
    if (!logger)
        return;
    auto &state = *m_storage.d;
    for (const auto &device : state.devices) {
        if (device.data() == logger)
            return;
        if (device.isNull())
            state.dirty = true;
    }
    state.compact();
    state.devices.emplace_back(logger);

    // Weak references have already been cleared when destroyed is emitted.
    // No callback can invalidate the dispatch indices by removing entries.
    connect(logger, &QObject::destroyed, this, [this] {
        m_storage.d->dirty = true;
        m_storage.d->compact();
    }, Qt::DirectConnection);
}

void Logger::unregisterLogDevice(const QString &loggerName)
{
    auto &state = *m_storage.d;
    for (auto &device : state.devices) {
        if (device && device->name() == loggerName) {
            disconnect(device.data(), &QObject::destroyed, this, nullptr);
            device.clear();
            state.dirty = true;
        } else if (device.isNull()) {
            state.dirty = true;
        }
    }
    state.compact();
}

void Logger::setLevel(Severity level)
{
    m_logLevel = level;
}

void Logger::logTextMessage(const QString &message, Severity severity)
{
    if (severity <= level())
        m_storage.d->dispatch([&](AbstractLogDevice *device) { device->logTextMessage(message, severity); });
}

void Logger::logBinaryMessage(const QByteArray &blob, Severity severity)
{
    if (severity <= level())
        m_storage.d->dispatch([&](AbstractLogDevice *device) { device->logBinaryMessage(blob, severity); });
}

}
