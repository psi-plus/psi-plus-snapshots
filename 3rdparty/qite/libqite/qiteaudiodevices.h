// SPDX-License-Identifier: Apache-2.0
#ifndef QITEAUDIODEVICES_H
#define QITEAUDIODEVICES_H

#include <QtGlobal>

class QMediaPlayer;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
class QAudioInput;
#else
class QAudioRecorder;
#endif

// Optional application hooks. Install on the GUI thread before creating players
// or recorders. Existing sessions keep their devices when preferences change.
struct ITEAudioDevices {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    using Input = QAudioInput;
#else
    using Input = QAudioRecorder;
#endif
    void (*configureInput)(Input *) = nullptr;
    void (*configureOutput)(QMediaPlayer *) = nullptr;

    static ITEAudioDevices &instance()
    {
        static ITEAudioDevices devices;
        return devices;
    }
};

#endif
