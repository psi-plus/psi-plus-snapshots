// SPDX-License-Identifier: LGPL-2.1-or-later
#include "xmpp_rtt.h"

namespace XMPP::Rtt {
bool validText(const std::u32string &text)
{
    return text.size() <= MaxText && std::all_of(text.begin(), text.end(), [](char32_t c) {
               // XML 1.0 Char production, including supplementary Unicode planes.
               return c == 9 || c == 10 || c == 13 || (c >= 0x20 && c <= 0xd7ff) || (c >= 0xe000 && c <= 0xfffd)
                   || (c >= 0x10000 && c <= 0x10ffff);
           });
}

Result Receiver::receive(const Packet &packet)
{
    if (packet.event == Event::Unknown)
        return Result::Ignored;
    if (packet.sequence > MaxSequence || packet.actions.size() > MaxActions)
        return reject();
    if (packet.event == Event::Init || packet.event == Event::Cancel) {
        if (!packet.actions.empty())
            return reject();
        if (packet.event == Event::Cancel)
            finish();
        return Result::Applied;
    }
    const bool start = packet.event == Event::New || packet.event == Event::Reset;
    if (!start && (!synchronized_ || sequence_ == MaxSequence || packet.sequence != sequence_ + 1)) {
        synchronized_ = false;
        return Result::OutOfSync;
    }
    auto candidate = start ? std::u32string() : text_;
    for (const auto &action : packet.actions) {
        const auto length   = static_cast<std::int64_t>(candidate.size());
        const auto position = std::clamp(action.position.value_or(length), std::int64_t(0), length);
        const auto count    = std::max(std::int64_t(0), action.count);
        switch (action.kind) {
        case Kind::Insert:
            if (!validText(action.text) || action.text.size() > MaxText - candidate.size())
                return reject();
            candidate.insert(static_cast<std::size_t>(position), action.text);
            break;
        case Kind::Erase: {
            const auto removed = std::min(position, count);
            candidate.erase(static_cast<std::size_t>(position - removed), static_cast<std::size_t>(removed));
            break;
        }
        case Kind::Wait:
            // Validation is immediate; PlaybackReceiver owns presentation
            // deadlines separately from the sender's sequence state.
            break;
        }
    }
    text_         = std::move(candidate);
    sequence_     = packet.sequence;
    synchronized_ = true;
    return Result::Applied;
}

Result PlaybackReceiver::receive(const Packet &packet, std::int64_t nowMs)
{
    advance(nowMs);
    const auto result = logical_.receive(packet);
    if (result == Result::Ignored)
        return result;
    if (result != Result::Applied) {
        pending_.clear(); // Freeze the visible draft until a new baseline.
        due_ = nowMs;
        return result;
    }
    if (packet.event == Event::Cancel) {
        finish();
        return result;
    }
    if (packet.event == Event::Init)
        return result;
    if (packet.event == Event::New || packet.event == Event::Reset) {
        pending_.clear();
        visible_.clear();
        due_ = nowMs;
    }
    // XEP-0301 4.6.3.3 allows shortening waits to prevent congestion lag.
    // Bound both queued actions and playback to one transmission interval.
    // Coalescing on overflow preserves the validated result without keeping
    // an attacker-controlled number of pending packets or text snapshots.
    std::size_t queuedText = 0;
    for (const auto &item : pending_)
        queuedText += item.action.text.size();
    for (const auto &action : packet.actions)
        queuedText += action.text.size();
    if (pending_.size() + packet.actions.size() > MaxActions || queuedText > MaxText * 2) {
        pending_.clear();
        visible_ = logical_.text();
        due_     = nowMs;
        return result;
    }
    due_ = std::max(due_, nowMs);
    for (const auto &action : packet.actions) {
        if (action.kind == Kind::Wait) {
            const auto room = std::max(std::int64_t(0), SendInterval - (due_ - nowMs));
            due_ += std::clamp(action.count, std::int64_t(0), room);
        } else {
            pending_.push_back({ due_, action });
        }
    }
    advance(nowMs);
    return result;
}

bool PlaybackReceiver::advance(std::int64_t nowMs)
{
    bool changed = false;
    while (!pending_.empty() && pending_.front().due <= nowMs) {
        const auto &action   = pending_.front().action;
        const auto  length   = static_cast<std::int64_t>(visible_.size());
        const auto  position = std::clamp(action.position.value_or(length), std::int64_t(0), length);
        if (action.kind == Kind::Insert)
            visible_.insert(static_cast<std::size_t>(position), action.text);
        else {
            const auto removed = std::min(position, std::max(std::int64_t(0), action.count));
            visible_.erase(static_cast<std::size_t>(position - removed), static_cast<std::size_t>(removed));
        }
        pending_.pop_front();
        changed = true;
    }
    return changed;
}

std::optional<Packet> Sender::update(const std::u32string &draft, std::int64_t nowMs)
{
    if (!allowed_ || !validText(draft) || (!active_ && draft.empty()))
        return {};
    if (active_ && (draft == sent_ || nowMs - lastSent_ < SendInterval))
        return {};
    Packet packet;
    packet.sequence = sequence_;
    // The XEP does not define edit-counter rollover. Start a fresh baseline
    // at the 31-bit boundary instead of asking the peer to assume wrapping.
    const bool refresh = active_ && (sequence_ == 0 || nowMs - lastRefresh_ >= RefreshInterval);
    packet.event       = !active_ ? Event::New : (refresh ? Event::Reset : Event::Edit);
    if (!active_ || refresh) {
        if (!draft.empty())
            packet.actions.push_back({ Kind::Insert, draft, {}, 1 });
        lastRefresh_ = nowMs;
    } else {
        // Replace only the changed span. UCS-4 indexing handles emoji,
        // combining characters, paste, selection replacement and IME commits.
        std::size_t prefix = 0, suffix = 0;
        while (prefix < sent_.size() && prefix < draft.size() && sent_[prefix] == draft[prefix])
            ++prefix;
        while (suffix < sent_.size() - prefix && suffix < draft.size() - prefix
               && sent_[sent_.size() - 1 - suffix] == draft[draft.size() - 1 - suffix])
            ++suffix;
        const auto removed = sent_.size() - prefix - suffix;
        if (removed)
            packet.actions.push_back(
                { Kind::Erase, {}, static_cast<std::int64_t>(prefix + removed), static_cast<std::int64_t>(removed) });
        const auto inserted = draft.substr(prefix, draft.size() - prefix - suffix);
        if (!inserted.empty())
            packet.actions.push_back({ Kind::Insert, inserted, static_cast<std::int64_t>(prefix), 1 });
    }
    sent_     = draft;
    active_   = true;
    lastSent_ = nowMs;
    sequence_ = (sequence_ + 1) & MaxSequence;
    return packet;
}

}
