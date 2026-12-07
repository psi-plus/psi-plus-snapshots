// SPDX-License-Identifier: LGPL-2.1-or-later
#ifndef XMPP_RTT_H
#define XMPP_RTT_H

#include <algorithm>
#include <cstdint>
#include <deque>
#include <iris/iris_export.h>
#include <optional>
#include <string>
#include <vector>

class QString;

// Transport-independent XEP-0301 state. Strings contain Unicode code points,
// never UTF-16 indices. Keep one Receiver per full JID (and thread, if used).
namespace XMPP::Rtt {
constexpr std::uint32_t MaxSequence     = 0x7fffffff;
constexpr std::size_t   MaxText         = 16384; // Local resource limit, not a protocol limit.
constexpr std::size_t   MaxActions      = 4096;
constexpr std::int64_t  SendInterval    = 700;
constexpr std::int64_t  RefreshInterval = 10000;

enum class Event { New, Reset, Edit, Init, Cancel, Unknown };
enum class Kind { Insert, Erase, Wait };
struct Action {
    Kind                        kind = Kind::Insert;
    std::u32string              text;
    std::optional<std::int64_t> position;
    std::int64_t                count = 1;
};
struct Packet {
    Event               event    = Event::Edit;
    std::uint32_t       sequence = 0;
    std::vector<Action> actions;
    std::u32string      id; // Optional XEP-0301 message id, independent of any XML document.
};
enum class Result { Applied, Ignored, OutOfSync, Rejected };

IRIS_EXPORT bool validText(const std::u32string &text);

class IRIS_EXPORT Receiver {
public:
    Result receive(const Packet &packet);

    void finish()
    {
        text_.clear();
        synchronized_ = false;
    }
    const std::u32string &text() const { return text_; }
    bool                  synchronized() const { return synchronized_; }

private:
    Result reject()
    {
        synchronized_ = false;
        return Result::Rejected;
    }
    std::u32string text_;
    std::uint32_t  sequence_     = 0;
    bool           synchronized_ = false;
};

// Validate the complete packet before exposing any of its actions. The logical
// receiver runs ahead of presentation, so sequence checks never depend on a UI
// timer. A monotonic millisecond clock is supplied by the host (and tests).
class IRIS_EXPORT PlaybackReceiver {
public:
    Result receive(const Packet &packet, std::int64_t nowMs);

    bool advance(std::int64_t nowMs);
    void finish()
    {
        logical_.finish();
        visible_.clear();
        pending_.clear();
        due_ = 0;
    }
    const std::u32string &text() const { return visible_; }
    bool                  synchronized() const { return logical_.synchronized(); }

private:
    struct Scheduled {
        std::int64_t due;
        Action       action;
    };
    Receiver              logical_;
    std::u32string        visible_;
    std::deque<Scheduled> pending_;
    std::int64_t          due_ = 0;
};

class IRIS_EXPORT Sender {
public:
    explicit Sender(std::uint32_t initialSequence = 0) : sequence_(initialSequence & MaxSequence) { }

    // The application decides consent, capabilities and transport policy.
    void setEnabled(bool allowed)
    {
        if (allowed != allowed_)
            finish();
        allowed_ = allowed;
    }

    std::optional<Packet> update(const std::u32string &draft, std::int64_t nowMs);

    // Call after delivering the ordinary <body/>, cancel, disconnect or peer change.
    void finish()
    {
        sent_.clear();
        active_ = false;
    }

private:
    std::u32string sent_;
    std::uint32_t  sequence_ = 0;
    std::int64_t   lastSent_ = 0, lastRefresh_ = 0;
    bool           active_ = false, allowed_ = false;
};
IRIS_EXPORT std::u32string codePoints(const QString &text);
IRIS_EXPORT QString        qString(const std::u32string &text);

} // namespace XMPP::Rtt
#endif
