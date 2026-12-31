/*
 * Native asynchronous DNS core contract tests, no Qt or network access.
 * SPDX-License-Identifier: MIT
 */
#include "jdns.h"
#ifdef NDEBUG
#undef NDEBUG // Test invariants must remain active in CMake Release builds.
#endif
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int clock_ms;
    int next_random;
    int sends;
    int cancels;
    int sent_id;
    int cancelled_id;
    int sent_length;
    unsigned char sent[4096];
} Fixture;

static int clock_now(jdns_session_t *session, void *app)
{
    (void)session;
    return ((Fixture *)app)->clock_ms;
}
static int random_number(jdns_session_t *session, void *app)
{
    (void)session;
    return ++((Fixture *)app)->next_random;
}
static void debug_line(jdns_session_t *session, void *app, const char *line)
{
    (void)session;
    (void)app;
    (void)line;
}
static void async_send(jdns_session_t *session, void *app, int id,
                       const unsigned char *data, int size)
{
    Fixture *f = (Fixture *)app;
    (void)session;
    assert(size > 12 && size <= (int)sizeof(f->sent));
    ++f->sends;
    f->sent_id = id;
    f->sent_length = size;
    memcpy(f->sent, data, (size_t)size);
}
static void async_cancel(jdns_session_t *session, void *app, int id)
{
    Fixture *f = (Fixture *)app;
    (void)session;
    ++f->cancels;
    f->cancelled_id = id;
}
static jdns_session_t *new_session(Fixture *f)
{
    jdns_callbacks_t cb;
    jdns_async_callbacks_t async_cb;
    jdns_session_t *s;
    memset(&cb, 0, sizeof(cb));
    memset(&async_cb, 0, sizeof(async_cb));
    cb.app = f;
    cb.time_now = clock_now;
    cb.rand_int = random_number;
    cb.debug_line = debug_line;
    async_cb.send = async_send;
    async_cb.cancel = async_cancel;
    s = jdns_session_new(&cb);
    assert(s && jdns_init_async_unicast(s, &async_cb));
    return s;
}
static void pump(jdns_session_t *s)
{
    int i;
    for(i = 0; i < 3; ++i)
        jdns_step(s);
}
static void put16(unsigned char *out, unsigned short v)
{
    out[0] = (unsigned char)(v >> 8);
    out[1] = (unsigned char)v;
}
static int make_reply(const Fixture *f, unsigned char *out, int capacity,
                      int rcode, int cname)
{
    int len = f->sent_length;
    int target_length = 0;
    const unsigned char target[] = { 5, 'a', 'l', 'i', 'a', 's',
                                     7, 'e', 'x', 'a', 'm', 'p', 'l', 'e',
                                     3, 'o', 'r', 'g', 0 };
    if(cname)
        target_length = (int)sizeof(target);
    assert(len + 16 + target_length <= capacity);
    memcpy(out, f->sent, (size_t)len);
    out[2] = 0x81; out[3] = (unsigned char)(0x80 | rcode);
    put16(out + 6, (unsigned short)(rcode == 0 ? 1 : 0));
    if(rcode)
        return len;

    out[len++] = 0xc0;
    out[len++] = 0x0c;
    put16(out + len, (unsigned short)(cname ? JDNS_RTYPE_CNAME : JDNS_RTYPE_A));
    len += 2;
    put16(out + len, 1); len += 2;
    out[len++] = 0; out[len++] = 0; out[len++] = 0; out[len++] = 60;
    put16(out + len, (unsigned short)(cname ? target_length : 4));
    len += 2;
    if(cname) {
        memcpy(out + len, target, (size_t)target_length);
        len += target_length;
    } else {
        out[len++] = 203;
        out[len++] = 0;
        out[len++] = 113;
        out[len++] = 12;
    }
    return len;
}
static int take_event(jdns_session_t *s, int expected_id, int expected_status)
{
    jdns_event_t *e = jdns_next_event(s);
    if(!e)
        return 0;
    assert(e->type == JDNS_EVENT_RESPONSE);
    assert(e->id == expected_id);
    assert(e->status == expected_status);
    if(expected_status == JDNS_STATUS_SUCCESS)
        assert(e->response && e->response->answerCount >= 1);
    jdns_event_delete(e);
    return 1;
}
static void success_and_cache(void)
{
    Fixture f = {0};
    jdns_session_t *s = new_session(&f);
    unsigned char reply[4096];
    int id = jdns_query(s, (const unsigned char *)"cache.example.org.", JDNS_RTYPE_A);
    int len;
    pump(s);
    assert(f.sends == 1 && f.cancels == 0);
    len = make_reply(&f, reply, sizeof(reply), 0, 0);
    assert(jdns_async_complete(s, f.sent_id, reply, len));
    assert(take_event(s, id, JDNS_STATUS_SUCCESS));
    jdns_cancel_query(s, id);
    assert(f.cancels == 0);
    id = jdns_query(s, (const unsigned char *)"cache.example.org.", JDNS_RTYPE_A);
    pump(s);
    assert(f.sends == 1); /* TTL cache: no new network operation */
    assert(take_event(s, id, JDNS_STATUS_SUCCESS));
    jdns_cancel_query(s, id);
    jdns_session_delete(s);
}
static void duplicate_consumers(void)
{
    Fixture f = {0};
    jdns_session_t *s = new_session(&f);
    int id1 = jdns_query(s, (const unsigned char *)"same.example.org.", JDNS_RTYPE_A);
    int id2 = jdns_query(s, (const unsigned char *)"same.example.org.", JDNS_RTYPE_A);
    assert(id1 != id2);
    pump(s);
    assert(f.sends == 1);
    jdns_cancel_query(s, id1);
    assert(f.cancels == 0);
    jdns_cancel_query(s, id2);
    assert(f.cancels == 1 && f.cancelled_id == f.sent_id);
    assert(!jdns_async_fail(s, f.sent_id, JDNS_STATUS_ERROR));
    jdns_session_delete(s);
}
static void cancellation_before_submit(void)
{
    Fixture f = {0};
    jdns_session_t *s = new_session(&f);
    int id = jdns_query(s, (const unsigned char *)"never.example.org.", JDNS_RTYPE_A);
    jdns_cancel_query(s, id);
    pump(s);
    assert(f.sends == 0 && f.cancels == 0);
    jdns_session_delete(s);
}
static void timeout_and_error(int status)
{
    Fixture f = {0};
    jdns_session_t *s = new_session(&f);
    int id = jdns_query(s, (const unsigned char *)"fail.example.org.", JDNS_RTYPE_A);
    pump(s);
    assert(f.sends == 1);
    assert(jdns_async_fail(s, f.sent_id, status));
    assert(take_event(s, id, status));
    assert(!jdns_async_fail(s, f.sent_id, JDNS_STATUS_ERROR));
    assert(f.sends == 1 && f.cancels == 0);
    jdns_cancel_query(s, id);
    jdns_session_delete(s);
}
static void invalid_answer(int kind)
{
    Fixture f = {0};
    jdns_session_t *s = new_session(&f);
    unsigned char reply[4096];
    int id = jdns_query(s, (const unsigned char *)"bad.example.org.", JDNS_RTYPE_A);
    int len;
    pump(s);
    len = make_reply(&f, reply, sizeof(reply), 0, 0);
    if(kind == 0) reply[1] ^= 0x01; /* wrong transaction ID */
    if(kind == 1) reply[2] &= 0x7f; /* not a DNS response */
    if(kind == 2) len = 9;        /* truncated */
    if(kind == 3) reply[13] ^= 1; /* different QNAME */
    if(kind == 4) reply[f.sent_length - 1] = 3; /* CH class instead of IN */
    if(kind == 5) reply[5] = 2; /* invalid DNS question count */
    if(kind == 6) reply[f.sent_length] = 0x40; /* unsupported extended label */
    if(kind == 7) reply[f.sent_length] = 0x80; /* reserved label */
    if(kind == 8) reply[2] |= 0x08; /* not a standard query response */
    if(kind == 9) reply[11] = 1; /* declared additional record missing */
    if(kind == 10) reply[2] |= 0x02; /* TC with complete first record */
    assert(!jdns_async_complete(s, f.sent_id, reply, len));
    assert(take_event(s, id, JDNS_STATUS_ERROR));
    assert(f.sends == 1 && f.cancels == 0);
    jdns_cancel_query(s, id);
    jdns_session_delete(s);
}
static void nxdomain(void)
{
    Fixture f = {0};
    jdns_session_t *s = new_session(&f);
    unsigned char reply[4096];
    int id = jdns_query(s, (const unsigned char *)"missing.example.org.", JDNS_RTYPE_A);
    int len;
    pump(s);
    len = make_reply(&f, reply, sizeof(reply), 3, 0);
    assert(jdns_async_complete(s, f.sent_id, reply, len));
    assert(take_event(s, id, JDNS_STATUS_NXDOMAIN));
    jdns_cancel_query(s, id);
    jdns_session_delete(s);
}
static void cname_chain(void)
{
    Fixture f = {0};
    jdns_session_t *s = new_session(&f);
    unsigned char reply[4096];
    int id = jdns_query(s, (const unsigned char *)"cname.example.org.", JDNS_RTYPE_A);
    int len;
    pump(s);
    len = make_reply(&f, reply, sizeof(reply), 0, 1);
    assert(jdns_async_complete(s, f.sent_id, reply, len));
    pump(s);
    assert(f.sends == 2); /* CNAME target triggers another wire query */
    len = make_reply(&f, reply, sizeof(reply), 0, 0);
    assert(jdns_async_complete(s, f.sent_id, reply, len));
    assert(take_event(s, id, JDNS_STATUS_SUCCESS));
    jdns_cancel_query(s, id);
    jdns_session_delete(s);
}

static void complete_second_alias(jdns_session_t *s, const Fixture *request)
{
    unsigned char reply[4096];
    int len = make_reply(request, reply, sizeof(reply), 0, 1);
    memcpy(reply + request->sent_length + 13, "final", 5);
    assert(jdns_async_complete(s, request->sent_id, reply, len));
}

static void direct_query_during_cname(int cancel_parent)
{
    Fixture f = {0}, child;
    jdns_session_t *s = new_session(&f);
    unsigned char reply[4096];
    int parent = jdns_query(s, (const unsigned char *)"src.example.org.", JDNS_RTYPE_A);
    int direct, len;
    pump(s);
    len = make_reply(&f, reply, sizeof(reply), 0, 1);
    assert(jdns_async_complete(s, f.sent_id, reply, len));
    pump(s);
    assert(f.sends == 2);
    child = f;

    // A direct request for the target has its own lifetime. The internal
    // follow-up can be cancelled or replaced by another link in the chain.
    direct = jdns_query(s, (const unsigned char *)"alias.example.org.", JDNS_RTYPE_A);
    pump(s);
    assert(f.sends == 3 && f.sent_id != child.sent_id);
    if(cancel_parent)
    {
        jdns_cancel_query(s, parent);
        assert(f.cancels == 1 && f.cancelled_id == child.sent_id);
        assert(!jdns_async_fail(s, child.sent_id, JDNS_STATUS_TIMEOUT));
        len = make_reply(&f, reply, sizeof(reply), 0, 0);
        assert(jdns_async_complete(s, f.sent_id, reply, len));
    }
    else
    {
        // Both requests receive alias -> final. Complete the internal
        // chain first, then resolve the direct request via the cached A.
        Fixture pending = f;
        complete_second_alias(s, &child);
        pump(s);
        assert(f.sends == 4 && !jdns_next_event(s));
        len = make_reply(&f, reply, sizeof(reply), 0, 0);
        assert(jdns_async_complete(s, f.sent_id, reply, len));
        assert(take_event(s, parent, JDNS_STATUS_SUCCESS));
        complete_second_alias(s, &pending);
        pump(s);
        assert(f.sends == 4);
    }
    assert(take_event(s, direct, JDNS_STATUS_SUCCESS));
    assert(!jdns_next_event(s));
    jdns_session_delete(s);
    assert(f.cancels == cancel_parent);
}

static void shutdown_cancels(void)
{
    Fixture f = {0};
    jdns_session_t *s = new_session(&f);
    (void)jdns_query(s, (const unsigned char *)"shutdown.example.org.", JDNS_RTYPE_A);
    pump(s);
    assert(f.sends == 1);
    jdns_session_delete(s);
    assert(f.cancels == 1);
}
static void shared_query_delivers_to_all_consumers(void)
{
    Fixture f = {0};
    jdns_session_t *s = new_session(&f);
    unsigned char reply[4096];
    int a = jdns_query(s, (const unsigned char *)"shared.example.org.", JDNS_RTYPE_A);
    int b = jdns_query(s, (const unsigned char *)"shared.example.org.", JDNS_RTYPE_A);
    int len;
    pump(s);
    assert(f.sends == 1 && a != b);
    len = make_reply(&f, reply, sizeof(reply), 0, 0);
    assert(jdns_async_complete(s, f.sent_id, reply, len));
    assert(take_event(s, a, JDNS_STATUS_SUCCESS));
    assert(take_event(s, b, JDNS_STATUS_SUCCESS));
    jdns_cancel_query(s, a);
    jdns_cancel_query(s, b);
    jdns_session_delete(s);
}

static void clock_boundary(uint32_t start)
{
    const unsigned char name[] = "clock.example.";
    Fixture f = {0};
    unsigned char reply[4096];
    int id, len;
    jdns_session_t *s = new_session(&f);
    f.clock_ms = (int)start;
    id = jdns_query(s, name, JDNS_RTYPE_A);
    pump(s);
    assert(f.sends == 1);
    len = make_reply(&f, reply, sizeof(reply), 0, 0);
    assert(jdns_async_complete(s, f.sent_id, reply, len));
    assert(take_event(s, id, JDNS_STATUS_SUCCESS));
    f.clock_ms = (int)(start + 30000u);
    id = jdns_query(s, name, JDNS_RTYPE_A);
    assert(jdns_step(s) & JDNS_STEP_TIMER);
    assert(jdns_next_timer(s) >= 30000 && jdns_next_timer(s) <= 30002);
    assert(take_event(s, id, JDNS_STATUS_SUCCESS));
    assert(f.sends == 1);
    f.clock_ms = (int)(start + 60000u);
    id = jdns_query(s, name, JDNS_RTYPE_A);
    pump(s);
    assert(f.sends == 2 && !jdns_next_event(s));
    jdns_cancel_query(s, id);
    jdns_session_delete(s);
}

static void ttl_expiration_reissues_query(void)
{
    Fixture f = {0};
    jdns_session_t *s = new_session(&f);
    unsigned char reply[4096];
    int id = jdns_query(s, (const unsigned char *)"ttl.example.org.", JDNS_RTYPE_A);
    int len;
    pump(s);
    len = make_reply(&f, reply, sizeof(reply), 0, 0);
    assert(jdns_async_complete(s, f.sent_id, reply, len));
    assert(take_event(s, id, JDNS_STATUS_SUCCESS));
    jdns_cancel_query(s, id);
    f.clock_ms = 61000; /* record TTL was 60 seconds */
    pump(s);
    id = jdns_query(s, (const unsigned char *)"ttl.example.org.", JDNS_RTYPE_A);
    pump(s);
    assert(f.sends == 2);
    jdns_cancel_query(s, id);
    assert(f.cancels == 1);
    jdns_session_delete(s);
}

static void expect_answer(jdns_session_t *s, int id, int count, int ttl)
{
    jdns_event_t *e = jdns_next_event(s);
    assert(e && e->type == JDNS_EVENT_RESPONSE && e->id == id);
    assert(e->status == JDNS_STATUS_SUCCESS && e->response && e->response->answerCount == count);
    for(int k = 0; k < count; ++k)
        assert(e->response->answerRecords[k]->ttl == ttl);
    jdns_event_delete(e);
    jdns_cancel_query(s, id);
}

static void cache_remaining_ttl(int ttl)
{
    const unsigned char *name = (const unsigned char *)"age.example.org.";
    Fixture f = {0};
    jdns_session_t *s = new_session(&f);
    unsigned char reply[4096];
    int id = jdns_query(s, name, JDNS_RTYPE_A);
    int len;
    pump(s);
    len = make_reply(&f, reply, sizeof(reply), 0, 0);
    reply[f.sent_length + 9] = (unsigned char)ttl;
    assert(jdns_async_complete(s, f.sent_id, reply, len));
    expect_answer(s, id, 1, ttl);
    if(ttl)
    {
        for(int k = 1; k <= 2; ++k)
        {
            f.clock_ms = k * 10000;
            id = jdns_query(s, name, JDNS_RTYPE_A);
            pump(s);
            assert(f.sends == 1);
            expect_answer(s, id, 1, ttl - k * 10);
        }
    }
    f.clock_ms = ttl * 1000;
    id = jdns_query(s, name, JDNS_RTYPE_A);
    pump(s);
    assert(f.sends == 2 && !jdns_next_event(s));
    jdns_cancel_query(s, id);
    jdns_session_delete(s);
}

// The first label is "neg". The SOA owner and both RDATA names use
// compression pointers to the "example.org." part of the question.
static int append_soa(unsigned char *reply, int len, int ttl, int minimum)
{
    unsigned char *rr = reply + len;
    put16(reply + 8, 1);
    memset(rr, 0, 36);
    put16(rr, 0xc010);
    put16(rr + 2, 6);
    put16(rr + 4, 1);
    put16(rr + 8, (unsigned short)ttl);
    put16(rr + 10, 24);
    put16(rr + 12, 0xc010);
    put16(rr + 14, 0xc010);
    put16(rr + 34, (unsigned short)minimum);
    return len + 36;
}

static void supplementary_sections(void)
{
    Fixture f = {0};
    jdns_session_t *s = new_session(&f);
    unsigned char reply[4096];
    jdns_event_t *event;
    int id = jdns_query(s, (const unsigned char *)"neg.example.org.", JDNS_RTYPE_A);
    int len;
    pump(s);
    len = make_reply(&f, reply, sizeof(reply), 0, 0);
    len = append_soa(reply, len, 120, 60);
    put16(reply + 10, 1);
    memcpy(reply + len, reply + f.sent_length, 16);
    put16(reply + len, 0xc010); /* example.org. */
    assert(jdns_async_complete(s, f.sent_id, reply, len + 16));
    event = jdns_next_event(s);
    assert(event && event->id == id && event->status == JDNS_STATUS_SUCCESS);
    assert(event->response && event->response->answerCount == 1);
    assert(event->response->authorityCount == 1 && event->response->additionalCount == 1);
    jdns_event_delete(event);
    id = jdns_query(s, (const unsigned char *)"example.org.", JDNS_RTYPE_A);
    pump(s);
    assert(f.sends == 2 && !jdns_next_event(s));
    jdns_cancel_query(s, id);
    jdns_session_delete(s);
}

static void expect_negative(jdns_session_t *s, int id, int rcode)
{
    if(rcode == 3)
    {
        assert(take_event(s, id, JDNS_STATUS_NXDOMAIN));
        jdns_cancel_query(s, id);
    }
    else
        expect_answer(s, id, 0, 0);
}

static void negative_cache(int rcode, int soa_ttl, int minimum, int expires)
{
    const unsigned char *name = (const unsigned char *)"neg.example.org.";
    Fixture f = {0};
    jdns_session_t *s = new_session(&f);
    unsigned char reply[4096];
    int type = rcode == 3 ? JDNS_RTYPE_A : JDNS_RTYPE_CNAME;
    int id = jdns_query(s, name, type);
    int len;
    pump(s);
    len = make_reply(&f, reply, sizeof(reply), 3, 0);
    reply[3] = (unsigned char)(0x80 | rcode);
    if(soa_ttl >= 0)
        len = append_soa(reply, len, soa_ttl, minimum);
    assert(jdns_async_complete(s, f.sent_id, reply, len));
    expect_negative(s, id, rcode);

    if(expires)
    {
        // NXDOMAIN applies across types. NODATA for CNAME must not answer A.
        f.clock_ms = expires * 1000 - 1;
        id = jdns_query(s, name, rcode == 3 ? JDNS_RTYPE_AAAA : type);
        pump(s);
        assert(f.sends == 1);
        expect_negative(s, id, rcode);
        if(!rcode)
        {
            id = jdns_query(s, name, JDNS_RTYPE_A);
            pump(s);
            assert(f.sends == 2 && !jdns_next_event(s));
            jdns_cancel_query(s, id);
        }
    }
    f.clock_ms = expires * 1000;
    int previous_sends = f.sends;
    id = jdns_query(s, name, type);
    pump(s);
    assert(f.sends == previous_sends + 1 && !jdns_next_event(s));
    jdns_cancel_query(s, id);
    jdns_session_delete(s);
}

static void invalid_soa(int unrelated)
{
    const unsigned char *name = (const unsigned char *)"neg.example.org.";
    Fixture f = {0};
    jdns_session_t *s = new_session(&f);
    unsigned char reply[4096];
    int id = jdns_query(s, name, JDNS_RTYPE_A);
    int len;
    pump(s);
    len = make_reply(&f, reply, sizeof(reply), 3, 0);
    len = append_soa(reply, len, 60, 60);
    if(unrelated)
    {
        // Change the SOA owner to "x." and leave both RDATA pointers intact.
        memmove(reply + f.sent_length + 3, reply + f.sent_length + 2, 34);
        reply[f.sent_length] = 1;
        reply[f.sent_length + 1] = 'x';
        reply[f.sent_length + 2] = 0;
        ++len;
    }
    else
    {
        put16(reply + f.sent_length + 10, 23); // incomplete MINIMUM field
        --len;
    }
    assert(jdns_async_complete(s, f.sent_id, reply, len));
    expect_negative(s, id, 3);
    id = jdns_query(s, name, JDNS_RTYPE_A);
    pump(s);
    assert(f.sends == 2 && !jdns_next_event(s));
    jdns_cancel_query(s, id);
    jdns_session_delete(s);
}

static void cname_in_packet(int additional)
{
    const unsigned char *name = (const unsigned char *)"src.example.org.";
    Fixture f = {0};
    jdns_session_t *s = new_session(&f);
    unsigned char reply[4096];
    int id = jdns_query(s, name, JDNS_RTYPE_A);
    int len;
    pump(s);
    len = make_reply(&f, reply, sizeof(reply), 0, 1);
    put16(reply + (additional ? 10 : 6), additional ? 1 : 2);
    // A for the CNAME target, with TTL zero in the answer section.
    put16(reply + len, (unsigned short)(0xc000 | (f.sent_length + 12)));
    put16(reply + len + 2, JDNS_RTYPE_A);
    put16(reply + len + 4, 1);
    memset(reply + len + 6, 0, 4);
    reply[len + 9] = additional ? 60 : 0;
    put16(reply + len + 10, 4);
    memset(reply + len + 12, 1, 4);
    assert(jdns_async_complete(s, f.sent_id, reply, len + 16));
    pump(s);
    if(!additional)
    {
        assert(f.sends == 1);
        expect_answer(s, id, 1, 0);
        id = jdns_query(s, name, JDNS_RTYPE_A);
        pump(s);
    }
    // A zero-TTL answer can be used once. An additional cannot be used
    // to satisfy the target query even once.
    assert(f.sends == 2 && !jdns_next_event(s));
    len = make_reply(&f, reply, sizeof(reply), 3, 0);
    assert(jdns_async_complete(s, f.sent_id, reply, len));
    expect_negative(s, id, 3);
    jdns_session_delete(s);
}

static void cname_nxdomain_in_packet(void)
{
    const unsigned char *name = (const unsigned char *)"neg.example.org.";
    Fixture f = {0};
    jdns_session_t *s = new_session(&f);
    unsigned char reply[4096];
    int id = jdns_query(s, name, JDNS_RTYPE_A);
    int len;
    pump(s);
    len = make_reply(&f, reply, sizeof(reply), 0, 1);
    reply[3] = 0x83;
    len = append_soa(reply, len, 10, 20);
    assert(jdns_async_complete(s, f.sent_id, reply, len));
    expect_negative(s, id, 3);

    // The alias exists. Only its target is nonexistent.
    id = jdns_query(s, name, JDNS_RTYPE_CNAME);
    pump(s);
    expect_answer(s, id, 1, 60);
    id = jdns_query(s, (const unsigned char *)"alias.example.org.", JDNS_RTYPE_AAAA);
    pump(s);
    expect_negative(s, id, 3);
    id = jdns_query(s, name, JDNS_RTYPE_A);
    pump(s);
    expect_negative(s, id, 3);
    assert(f.sends == 1);

    f.clock_ms = 10000;
    id = jdns_query(s, name, JDNS_RTYPE_A);
    pump(s);
    assert(f.sends == 2 && memcmp(f.sent + 13, "alias", 5) == 0);
    jdns_cancel_query(s, id);
    jdns_session_delete(s);
}

static void complete_rrset(int malformed)
{
    const unsigned char *name = (const unsigned char *)"multi.example.org.";
    Fixture f = {0};
    jdns_session_t *s = new_session(&f);
    unsigned char reply[4096];
    int id = jdns_query(s, name, JDNS_RTYPE_A);
    int len;
    pump(s);
    len = make_reply(&f, reply, sizeof(reply), 0, 0);
    put16(reply + 6, 2);
    memcpy(reply + len, reply + f.sent_length, 16);
    reply[len + 9] = 10;
    reply[len + 15] = 13;
    if(malformed)
        put16(reply + len + 10, 3);
    assert(jdns_async_complete(s, f.sent_id, reply, len + (malformed ? 15 : 16)));
    if(malformed)
    {
        assert(take_event(s, id, JDNS_STATUS_ERROR));
        jdns_cancel_query(s, id);
    }
    else
    {
        expect_answer(s, id, 2, 10);
        f.clock_ms = 1000;
        id = jdns_query(s, name, JDNS_RTYPE_A);
        pump(s);
        expect_answer(s, id, 2, 9);
        f.clock_ms = 10000;
    }
    id = jdns_query(s, name, JDNS_RTYPE_A);
    pump(s);
    assert(f.sends == 2 && !jdns_next_event(s));
    jdns_cancel_query(s, id);
    jdns_session_delete(s);
}

static void cname_child_failure_propagates(void)
{
    Fixture f = {0};
    jdns_session_t *s = new_session(&f);
    unsigned char reply[4096];
    int id = jdns_query(s, (const unsigned char *)"cnerr.example.org.", JDNS_RTYPE_A);
    int len;
    pump(s);
    len = make_reply(&f, reply, sizeof(reply), 0, 1);
    assert(jdns_async_complete(s, f.sent_id, reply, len));
    pump(s);
    assert(f.sends == 2);
    assert(jdns_async_fail(s, f.sent_id, JDNS_STATUS_TIMEOUT));
    assert(take_event(s, id, JDNS_STATUS_TIMEOUT));
    jdns_cancel_query(s, id);
    jdns_session_delete(s);
}

static void no_nameserver_configuration_or_duplicate_completion(void)
{
    Fixture f = {0};
    jdns_session_t *s = new_session(&f);
    jdns_nameserverlist_t *nameservers = jdns_nameserverlist_new();
    unsigned char reply[4096];
    int id, len;
    assert(!jdns_set_nameservers(s, nameservers));
    jdns_nameserverlist_delete(nameservers);
    id = jdns_query(s, (const unsigned char *)"once.example.org.", JDNS_RTYPE_A);
    pump(s);
    len = make_reply(&f, reply, sizeof(reply), 0, 0);
    assert(jdns_async_complete(s, f.sent_id, reply, len));
    assert(!jdns_async_complete(s, f.sent_id, reply, len));
    assert(take_event(s, id, JDNS_STATUS_SUCCESS));
    jdns_cancel_query(s, id);
    jdns_session_delete(s);
}

static void incomplete_callbacks_fail_without_network_io(void)
{
    Fixture f = {0};
    jdns_callbacks_t callbacks;
    jdns_async_callbacks_t async_cb;
    jdns_datagram_callbacks_t dg;
    jdns_session_t *s;
    memset(&callbacks, 0, sizeof(callbacks));
    memset(&async_cb, 0, sizeof(async_cb));
    memset(&dg, 0, sizeof(dg));
    assert(!jdns_session_new(NULL));
    assert(!jdns_session_new(&callbacks));
    callbacks.app = &f;
    callbacks.time_now = clock_now;
    callbacks.rand_int = random_number;
    callbacks.debug_line = debug_line;
    s = jdns_session_new(&callbacks);
    assert(s);
    assert(!jdns_init_async_unicast(s, NULL));
    assert(!jdns_init_async_unicast(s, &async_cb));
    assert(!jdns_init_unicast(s, &dg, NULL, 0));
    assert(!jdns_init_multicast(s, &dg, NULL, 5353, NULL));
    async_cb.send = async_send;
    async_cb.cancel = async_cancel;
    assert(jdns_init_async_unicast(s, &async_cb));
    assert(!jdns_init_async_unicast(s, &async_cb));
    {
        jdns_rr_t *rr = jdns_rr_new();
        jdns_rr_set_owner(rr, (const unsigned char *)"record.local.");
        jdns_rr_set_PTR(rr, (const unsigned char *)"target.local.");
        rr->ttl = 120;
        assert(jdns_publish(s, JDNS_PUBLISH_SHARED, rr) == -1);
        jdns_update_publish(s, 0, rr);  // must not access mDNS state
        jdns_cancel_publish(s, 0);
        jdns_rr_delete(rr);
    }
    assert(f.sends == 0 && f.cancels == 0);
    jdns_session_delete(s);
}

static void system_configuration(void)
{
    // Reading DNS configuration requires neither Qt nor DNS network traffic.
    // Repeated snapshots also exercise resolver-state cleanup under sanitizers.
    for(int i = 0; i < 32; ++i)
    {
        jdns_dnsparams_t *params = jdns_system_dnsparams();
        assert(params && params->nameservers && params->domains && params->hosts);
        for(int j = 0; j < params->nameservers->count; ++j)
        {
            const jdns_nameserver_t *server = params->nameservers->item[j];
            assert(server && server->address && server->address->c_str[0]);
            assert(server->port == JDNS_UNICAST_PORT);
        }
        jdns_dnsparams_delete(params);
    }
}

static void numeric_addresses(void)
{
    jdns_address_t *a = jdns_address_new();
    jdns_address_t *copy;
    assert(jdns_address_set_cstr(a, "192.0.2.1"));
    assert(!a->isIpv6 && a->addr.v4 == 0xc0000201UL);
    assert(jdns_address_set_cstr(a, "2001:db8::1"));
    assert(a->isIpv6 && a->addr.v6[0] == 0x20 && a->addr.v6[15] == 1);
    copy = jdns_address_copy(a);
    assert(!jdns_address_set_cstr(a, "not-an-address"));
    assert(!jdns_address_set_cstr(a, "192.0.2.1.invalid"));
    assert(!jdns_address_set_cstr(a, "2001:db8::1.invalid"));
    assert(jdns_address_cmp(a, copy));
    assert(jdns_address_set_cstr(a, "::ffff:192.0.2.1"));
    assert(a->isIpv6 && a->addr.v6[10] == 255 && a->addr.v6[12] == 192);
    assert(jdns_address_set_cstr(a, "127.0.0.1"));
    assert(!a->isIpv6 && a->addr.v4 == 0x7f000001UL);
    jdns_address_delete(copy);
    jdns_address_delete(a);
}

int main(void)
{
    numeric_addresses();
    system_configuration();
    incomplete_callbacks_fail_without_network_io();
    success_and_cache();
    shared_query_delivers_to_all_consumers();
    supplementary_sections();
    clock_boundary(INT32_MAX - 1000u);
    clock_boundary(UINT32_MAX - 1000u);
    ttl_expiration_reissues_query();
    cache_remaining_ttl(60);
    cache_remaining_ttl(0);
    negative_cache(3, 30, 10, 10);
    negative_cache(3, 10, 30, 10);
    negative_cache(3, -1, 0, 0);
    negative_cache(3, 60, 0, 0);
    negative_cache(0, 20, 40, 20);
    negative_cache(0, -1, 0, 0);
    negative_cache(0, 0, 60, 0);
    invalid_soa(0);
    invalid_soa(1);
    cname_in_packet(0);
    cname_in_packet(1);
    cname_nxdomain_in_packet();
    complete_rrset(0);
    complete_rrset(1);
    cname_child_failure_propagates();
    no_nameserver_configuration_or_duplicate_completion();
    duplicate_consumers();
    cancellation_before_submit();
    timeout_and_error(JDNS_STATUS_ERROR);
    timeout_and_error(JDNS_STATUS_TIMEOUT);
    invalid_answer(0);
    invalid_answer(1);
    invalid_answer(2);
    invalid_answer(3);
    invalid_answer(4);
    invalid_answer(5);
    invalid_answer(6);
    invalid_answer(7);
    invalid_answer(8);
    invalid_answer(9);
    invalid_answer(10);
    nxdomain();
    cname_chain();
    direct_query_during_cname(0);
    direct_query_during_cname(1);
    shutdown_cancels();
    puts("native async-unicast core tests passed");
    return 0;
}
