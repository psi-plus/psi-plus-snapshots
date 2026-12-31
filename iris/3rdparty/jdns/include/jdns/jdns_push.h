/* RFC 8490 / RFC 8765 client session. SPDX-License-Identifier: MIT */
#ifndef JDNS_PUSH_H
#define JDNS_PUSH_H
#include "jdns.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** One authenticated connection. Times are monotonic milliseconds since
 * connection start. Deliver complete DNS messages without stream prefixes.
 * Serialize calls, send each returned wire message in order and release the
 * event. Use a fresh session and resubscribe after any connection loss. */
typedef struct jdns_push jdns_push_t;

typedef enum {
    JDNS_PUSH_SEND,       /**< Send wire over the same authenticated session. */
    JDNS_PUSH_READY,      /**< Initial Keepalive acknowledged. */
    JDNS_PUSH_ACCEPTED,   /**< Subscription id is now active. */
    JDNS_PUSH_CANCELLED,  /**< Late successful reply to a cancelled subscription. */
    JDNS_PUSH_REJECTED,   /**< Subscription failed. Observe retry_ms. */
    JDNS_PUSH_UPDATE,     /**< Ordered changes, possibly empty after filtering. */
    JDNS_PUSH_CLOSE,      /**< Close gracefully and observe retry_ms. */
    JDNS_PUSH_ABORT       /**< Protocol error or deadline expired. Abort now. */
} jdns_push_kind_t;

typedef enum {
    JDNS_PUSH_ADD, JDNS_PUSH_REMOVE, JDNS_PUSH_REMOVE_SET,
    JDNS_PUSH_REMOVE_CLASS, JDNS_PUSH_REMOVE_NAME
} jdns_push_operation_t;

typedef struct {
    jdns_push_operation_t operation;
    jdns_rr_t *record; /**< Expanded RDATA. Collective removals carry only the selector. */
} jdns_push_change_t;

typedef struct {
    jdns_push_kind_t kind;
    unsigned short id; /**< Local request's DNS message ID. */
    int rcode;
    uint32_t retry_ms;
    jdns_string_t *wire;
    int count;
    jdns_push_change_t *changes;
} jdns_push_event_t;

/** @brief Allocate a session after TLS authentication. Call jdns_push_step immediately. */
JDNS_EXPORT jdns_push_t *jdns_push_new(void);
/** @brief Release all subscription state.
 * @param s Session or NULL. */
JDNS_EXPORT void jdns_push_delete(jdns_push_t *s);
/** @brief Release an event including its records and bytes.
 * @param event Event or NULL. */
JDNS_EXPORT void jdns_push_event_delete(jdns_push_event_t *event);
/** @brief Start DSO, maintain Keepalives and enforce response and idle deadlines.
 * @param s Session.
 * @param now Elapsed milliseconds.
 * @param wait_ms Next wakeup in milliseconds, -1 for none. Recompute after any I/O.
 * @return Owned event or NULL if no action is due. */
JDNS_EXPORT jdns_push_event_t *jdns_push_step(jdns_push_t *s, int64_t now, int *wait_ms);
/** @brief Process a complete incoming message atomically.
 * @param s Session.
 * @param now Elapsed milliseconds.
 * @param data Unframed DNS message.
 * @param size Byte count.
 * @return Owned event or NULL for no action. */
JDNS_EXPORT jdns_push_event_t *jdns_push_receive(jdns_push_t *s, int64_t now, const unsigned char *data, int size);
/** @brief Normalize an escaped DNS name to absolute presentation form.
 * @param name NUL-terminated presentation name.
 * @return Owned jdns_string_t or NULL for invalid input. */
JDNS_EXPORT jdns_string_t *jdns_push_name(const unsigned char *name);
/** @brief Request a unique subscription after READY. Retain the event ID until cancellation.
 * @param s Session.
 * @param now Elapsed milliseconds.
 * @param name DNS presentation name.
 * @param type Record type or ANY.
 * @param qclass Record class or ANY.
 * @return Owned SEND or NULL for a duplicate, invalid or currently blocked request. */
JDNS_EXPORT jdns_push_event_t *jdns_push_subscribe(jdns_push_t *s, int64_t now, const unsigned char *name,
                                                   unsigned short type, unsigned short qclass);
/** @brief Cancel an active or pending subscription.
 * @param s Session.
 * @param now Elapsed milliseconds.
 * @param id SUBSCRIBE message ID.
 * @return Owned SEND or NULL for an unknown or cancelled ID. */
JDNS_EXPORT jdns_push_event_t *jdns_push_unsubscribe(jdns_push_t *s, int64_t now, unsigned short id);
/** @brief Dispute an individual record received via PUSH.
 * @param s Session.
 * @param now Elapsed milliseconds.
 * @param record Record with uncompressed wire RDATA.
 * @return Owned SEND or NULL for invalid input or no matching active subscription. */
JDNS_EXPORT jdns_push_event_t *jdns_push_reconfirm(jdns_push_t *s, int64_t now, const jdns_rr_t *record);
/** @brief Test a PUSH change against one acknowledged subscription.
 * @param s Session.
 * @param id SUBSCRIBE message ID, or zero for any matching active subscription.
 * @param change Change from an UPDATE event.
 * @return Nonzero for a match. */
JDNS_EXPORT int jdns_push_matches(const jdns_push_t *s, unsigned short id, const jdns_push_change_t *change);
#ifdef __cplusplus
}
#endif
#endif
