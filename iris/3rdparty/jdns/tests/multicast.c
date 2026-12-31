/*
 * Multicast DNS isolation/regression tests. No sockets or Qt are needed.
 * SPDX-License-Identifier: MIT
 */
#include "jdns.h"
#ifdef NDEBUG
#undef NDEBUG // Test invariants must remain active in CMake Release builds.
#endif
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int now;
    int seed;
    int binds;
    int unbinds;
    int sends;
    int sent_known;
    int truncated_queries;
    int reads;
    int fail_writes;
    int block_write_at;
    int last_destination_port;
    unsigned long last_destination;
    int source_port;
    unsigned long source_ip;
    int ipv6;
    unsigned char last_destination6[16];
    int bind_multicast;
    int received_length;
    unsigned char received[1024];
    unsigned char sent[9000];
    int sent_length;
} FakeNetwork;

static int clock_now(jdns_session_t *s, void *app)
{
    (void)s;
    return ((FakeNetwork *)app)->now;
}
static int random_number(jdns_session_t *s, void *app)
{
    (void)s;
    return ++((FakeNetwork *)app)->seed;
}
static void debug_log(jdns_session_t *s, void *app, const char *line)
{
    (void)s; (void)app; (void)line;
}
static int bind_udp(jdns_session_t *s, void *app, const jdns_address_t *address,
                    int port, const jdns_address_t *multicast)
{
    FakeNetwork *f = (FakeNetwork *)app;
    (void)s; (void)address;
    assert(port == 5353);
    ++f->binds;
    if(multicast)
        ++f->bind_multicast;
    return 7;
}
static void unbind_udp(jdns_session_t *s, void *app, int handle)
{
    (void)s;
    assert(handle == 7);
    ++((FakeNetwork *)app)->unbinds;
}
static int receive_udp(jdns_session_t *s, void *app, int handle,
                       jdns_address_t *address, int *port,
                       unsigned char *buf, int *size)
{
    FakeNetwork *f = (FakeNetwork *)app;
    (void)s;
    assert(handle == 7);
    ++f->reads;
    if(!f->received_length)
        return 0;
    assert(*size >= f->received_length);
    memcpy(buf, f->received, (size_t)f->received_length);
    *size = f->received_length;
    f->received_length = 0;
    if(f->ipv6) {
        static const unsigned char loopback[16] = {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1};
        jdns_address_set_ipv6(address, loopback);
    } else
        jdns_address_set_ipv4(address, f->source_ip ? f->source_ip : 0x7f000001);
    *port = f->source_port ? f->source_port : 5353;
    return 1;
}
static int transmit_udp(jdns_session_t *s, void *app, int handle,
                        const jdns_address_t *address, int port,
                        unsigned char *packet, int size)
{
    FakeNetwork *f = (FakeNetwork *)app;
    (void)s;
    assert(handle == 7 && address != NULL);
    assert(size >= 12 && size <= (int)sizeof(f->sent));
    if(f->block_write_at == f->sends + 1) {
        f->block_write_at = 0;
        return 0;
    }
    if(f->fail_writes) {
        --f->fail_writes;
        return 0;
    }
    memcpy(f->sent, packet, (size_t)size);
    f->sent_length = size;
    f->last_destination_port = port;
    assert(!!address->isIpv6 == f->ipv6);
    if(f->ipv6)
        memcpy(f->last_destination6, address->addr.v6, 16);
    else
        f->last_destination = address->addr.v4;
    if(!(packet[2] & 0x80)) {
        f->sent_known += (packet[6] << 8) | packet[7];
        if(packet[2] & 2)
            ++f->truncated_queries;
    }
    ++f->sends;
    return 1;
}
static jdns_session_t *new_multicast(FakeNetwork *f)
{
    jdns_callbacks_t common = {0};
    jdns_datagram_callbacks_t io = {0};
    jdns_session_t *s;
    jdns_address_t *address, *group;
    common.app = f;
    common.time_now = clock_now;
    common.rand_int = random_number;
    common.debug_line = debug_log;
    s = jdns_session_new(&common);
    assert(s);
    io.transport_bind = bind_udp;
    io.transport_unbind = unbind_udp;
    io.transport_read = receive_udp;
    io.transport_write = transmit_udp;
    address = jdns_address_new();
    if(f->ipv6) {
        static const unsigned char any[16] = {0};
        jdns_address_set_ipv6(address, any);
        group = jdns_address_multicast6_new();
    } else {
        jdns_address_set_ipv4(address, 0);
        group = jdns_address_multicast4_new();
    }
    assert(jdns_init_multicast(s, &io, address, 5353, group));
    jdns_address_delete(group);
    jdns_address_delete(address);
    assert(f->binds == 1 && f->bind_multicast == 1);
    return s;
}
static void pump(jdns_session_t *s, FakeNetwork *f, int count)
{
    int n;
    for(n = 0; n < count; ++n) {
        f->now += 300;
        (void)jdns_step(s);
    }
}
static jdns_rr_t *new_ptr_record(void)
{
    jdns_rr_t *r = jdns_rr_new();
    jdns_rr_set_owner(r, (const unsigned char *)"_demo._tcp.local.");
    jdns_rr_set_PTR(r, (const unsigned char *)"sample._demo._tcp.local.");
    r->ttl = 120;
    assert(jdns_rr_verify(r));
    return r;
}
static jdns_event_t *next_event(jdns_session_t *s)
{
    return jdns_next_event(s);
}
static void publication_lifecycle(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_rr_t *rr = new_ptr_record();
    jdns_event_t *event;
    int first = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
    assert(first >= 0);
    event = next_event(s);
    assert(event && event->type == JDNS_EVENT_PUBLISH &&
           event->id == first && event->status == JDNS_STATUS_SUCCESS);
    jdns_event_delete(event);

    /* A duplicate type+name must be rejected and report a typed error. */
    {
        int duplicate = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
        event = next_event(s);
        assert(event && event->type == JDNS_EVENT_PUBLISH &&
               event->id == duplicate && event->status == JDNS_STATUS_ERROR);
        jdns_event_delete(event);
    }
    pump(s, &f, 20);
    assert(f.sends > 0);
    assert(f.last_destination_port == 5353);
    assert(f.sent_length >= 12);
    jdns_update_publish(s, first, rr);
    jdns_cancel_publish(s, first);
    jdns_rr_delete(rr);
    jdns_session_delete(s);
    assert(f.unbinds == 1);
}
static void reject_wrong_lifecycle(void)
{
    FakeNetwork f = {0};
    jdns_callbacks_t common = {0};
    jdns_session_t *uninitialized;
    jdns_session_t *multicast;
    jdns_datagram_callbacks_t dg = {0};
    jdns_address_t *maddr;
    jdns_rr_t *rr;
    common.app = &f;
    common.time_now = clock_now;
    common.rand_int = random_number;
    common.debug_line = debug_log;
    uninitialized = jdns_session_new(&common);
    assert(uninitialized);
    assert(jdns_query(uninitialized, (const unsigned char *)"example.local.", JDNS_RTYPE_PTR) == -1);
    assert(jdns_step(uninitialized) == 0);
    dg.transport_bind = bind_udp;
    dg.transport_unbind = unbind_udp;
    dg.transport_read = receive_udp;
    dg.transport_write = transmit_udp;
    assert(!jdns_init_multicast(uninitialized, &dg, NULL, 5353, NULL));
    assert(f.binds == 0); // invalid multicast group must not open a socket
    jdns_session_delete(uninitialized);

    multicast = new_multicast(&f);
    maddr = jdns_address_multicast4_new();
    assert(!jdns_init_multicast(multicast, &dg, NULL, 5353, maddr));
    assert(f.binds == 1); // double init must not rebind
    jdns_address_delete(maddr);
    rr = new_ptr_record();
    assert(jdns_publish(multicast, JDNS_PUBLISH_SHARED, rr) >= 0);
    jdns_rr_delete(rr);
    jdns_session_delete(multicast);
    assert(f.unbinds == 1);
}

static void query_reuse_cancel_and_probe(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int a = jdns_query(s, (const unsigned char *)"_demo._tcp.local.", JDNS_RTYPE_PTR);
    int b = jdns_query(s, (const unsigned char *)"_demo._tcp.local.", JDNS_RTYPE_PTR);
    assert(a != b);
    pump(s, &f, 20);
    assert(f.sends >= 1);
    jdns_cancel_query(s, a);
    /* The second observer is still subscribed. */
    jdns_probe(s);
    pump(s, &f, 20);
    jdns_cancel_query(s, b);
    jdns_session_delete(s);
    assert(f.unbinds == 1);
}
static void shutdown_with_publication(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_rr_t *rr = new_ptr_record();
    int id = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
    jdns_event_t *event;
    pump(s, &f, 5);
    jdns_shutdown(s);
    assert(jdns_query(s, rr->owner, rr->type) == -1);
    assert(jdns_publish(s, JDNS_PUBLISH_SHARED, rr) == -1);
    jdns_step(s);
    // A callback may still retire its handle after goodbyes were sent.
    jdns_update_publish(s, id, rr);
    jdns_cancel_publish(s, id);
    jdns_shutdown(s);
    jdns_step(s);
    event = next_event(s);
    assert(event && event->type == JDNS_EVENT_SHUTDOWN);
    jdns_event_delete(event);
    assert(!next_event(s));
    jdns_rr_delete(rr);
    jdns_session_delete(s);
}

static void malformed_multicast_and_shutdown(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_event_t *event = NULL;
    /* Malformed datagram must be ignored, not delivered as an answer. */
    f.received[0] = 0x42;
    f.received_length = 1;
    jdns_set_handle_readable(s, 7);
    pump(s, &f, 1);
    assert(f.reads >= 1);
    assert(next_event(s) == NULL);
    jdns_shutdown(s);
    pump(s, &f, 20);
    while((event = next_event(s)) != NULL) {
        int shutdown = event->type == JDNS_EVENT_SHUTDOWN;
        jdns_event_delete(event);
        if(shutdown)
            break;
    }
    assert(event != NULL);
    jdns_session_delete(s);
    assert(f.unbinds == 1);
}
static void put16(unsigned char *dst, unsigned int number)
{
    dst[0] = (unsigned char)(number >> 8);
    dst[1] = (unsigned char)number;
}
static int append_dns_name(unsigned char *packet, int offset, const char *domain)
{
    const char *p = domain;
    while(*p) {
        const char *dot = strchr(p, '.');
        size_t length = dot ? (size_t)(dot - p) : strlen(p);
        assert(length > 0 && length < 64);
        assert(offset + (int)length + 1 < 1024);
        packet[offset++] = (unsigned char)length;
        memcpy(packet + offset, p, length);
        offset += (int)length;
        if(!dot)
            break;
        p = dot + 1;
    }
    packet[offset++] = 0;
    return offset;
}
static int make_ptr_response(unsigned char *packet, int ttl)
{
    int at, rdata_at;
    memset(packet, 0, 1024);
    packet[2] = 0x84; // DNS QR + AA, per RFC 6762
    packet[7] = 1;    // one answer, zero questions
    at = 12;
    at = append_dns_name(packet, at, "_demo._tcp.local.");
    put16(packet + at, JDNS_RTYPE_PTR); at += 2;
    put16(packet + at, 1); at += 2;
    put16(packet + at, (unsigned int)ttl >> 16); at += 2;
    put16(packet + at, (unsigned int)ttl); at += 2;
    rdata_at = at;
    at += 2;
    {
        int start = at;
        at = append_dns_name(packet, at, "sample._demo._tcp.local.");
        put16(packet + rdata_at, (unsigned int)(at - start));
    }
    return at;
}
static void received_ptr_and_goodbye(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int q = jdns_query(s, (const unsigned char *)"_demo._tcp.local.", JDNS_RTYPE_PTR);
    jdns_event_t *e;
    assert(q >= 0);
    pump(s, &f, 3);
    /* A complete first RR must not leak into the cache when another
       declared record is missing. A subsequent complete reply still works. */
    f.received_length = make_ptr_response(f.received, 120);
    f.received[7] = 2;
    jdns_set_handle_readable(s, 7);
    pump(s, &f, 1);
    assert(next_event(s) == NULL);
    f.received_length = make_ptr_response(f.received, 120);
    jdns_set_handle_readable(s, 7);
    pump(s, &f, 1);
    e = next_event(s);
    assert(e && e->type == JDNS_EVENT_RESPONSE && e->id == q &&
           e->status == JDNS_STATUS_SUCCESS);
    assert(e->response && e->response->answerCount == 1);
    assert(e->response->answerRecords[0]->type == JDNS_RTYPE_PTR);
    assert(e->response->answerRecords[0]->ttl == 120);
    jdns_event_delete(e);

    /* A second subscriber receives the current cached record. */
    {
        int next = jdns_query(s, (const unsigned char *)"_demo._tcp.local.", JDNS_RTYPE_PTR);
        assert(next != q);
        e = next_event(s);
        assert(e && e->id == next && e->status == JDNS_STATUS_SUCCESS);
        jdns_event_delete(e);
        jdns_cancel_query(s, next);
    }
    f.received_length = make_ptr_response(f.received, 0); // goodbye
    jdns_set_handle_readable(s, 7);
    pump(s, &f, 1);
    assert(next_event(s) == NULL);
    f.now += 999;
    (void)jdns_step(s);
    assert(next_event(s) == NULL);
    ++f.now;
    (void)jdns_step(s);
    e = next_event(s);
    assert(e && e->type == JDNS_EVENT_RESPONSE && e->id == q);
    /* RFC 6762 goodbye = record deletion; keep it distinct from RFC 8765
     * RRset deletion (TTL 0xFFFFFFFE). */
    assert(e->response && e->response->answerCount == 1);
    assert(e->response->answerRecords[0]->ttl == 0);
    jdns_event_delete(e);
    jdns_cancel_query(s, q);
    jdns_session_delete(s);
    assert(f.unbinds == 1);
}

static const unsigned char service[] = "_demo._tcp.local.";

static void cache_ptr(jdns_session_t *s, FakeNetwork *f, int ttl, int flush, char first)
{
    int type_at;
    f->received_length = make_ptr_response(f->received, ttl);
    type_at = append_dns_name(f->received, 12, (const char *)service);
    if(flush)
        put16(f->received + type_at + 2, 0x8001);
    f->received[type_at + 11] = (unsigned char)first;
    jdns_set_handle_readable(s, 7);
    (void)jdns_step(s);
}

static int expect_ptr(jdns_session_t *s, int ttl, char first)
{
    jdns_event_t *e = next_event(s);
    int id;
    jdns_rr_t *rr;
    assert(e && e->type == JDNS_EVENT_RESPONSE && e->status == JDNS_STATUS_SUCCESS);
    assert(e->response && e->response->answerCount == 1);
    rr = e->response->answerRecords[0];
    assert(rr->type == JDNS_RTYPE_PTR && rr->ttl == ttl && rr->data.name[0] == first);
    assert(!strcmp((const char *)rr->data.name + 1, "ample._demo._tcp.local."));
    id = e->id;
    jdns_event_delete(e);
    return id;
}

static void reject_nameservers_during_subscription(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_nameserverlist_t *empty = jdns_nameserverlist_new();
    int id = jdns_query(s, service, JDNS_RTYPE_PTR);
    assert(!jdns_set_nameservers(s, empty));
    assert(!next_event(s));
    cache_ptr(s, &f, 120, 0, 's');
    assert(expect_ptr(s, 120, 's') == id);
    jdns_cancel_query(s, id);
    jdns_nameserverlist_delete(empty);
    jdns_session_delete(s);
}

static void overlapping_subscriptions(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int exact = jdns_query(s, service, JDNS_RTYPE_PTR);
    int any = jdns_query(s, (const unsigned char *)"_DEMO._tcp.local.", JDNS_RTYPE_ANY);
    int a, b, late;

    cache_ptr(s, &f, 3, 0, 's');
    a = expect_ptr(s, 3, 's');
    b = expect_ptr(s, 3, 's');
    assert((a == exact && b == any) || (b == exact && a == any));
    assert(next_event(s) == NULL);
    jdns_cancel_query(s, exact);
    f.now = 1001;
    late = jdns_query(s, service, JDNS_RTYPE_ANY);
    assert(expect_ptr(s, 2, 's') == late);
    f.now = 2999;
    (void)jdns_step(s);
    assert(next_event(s) == NULL);

    // Joining after expiry but before the next step must replay neither a
    // stale record nor a deletion of a record the new observer never saw.
    f.now = 3000;
    exact = jdns_query(s, service, JDNS_RTYPE_PTR);
    a = expect_ptr(s, 0, 's');
    b = expect_ptr(s, 0, 's');
    assert((a == late && b == any) || (b == late && a == any));
    assert(next_event(s) == NULL);
    jdns_cancel_query(s, any);
    jdns_cancel_query(s, late);
    cache_ptr(s, &f, 1, 0, 's');
    assert(expect_ptr(s, 1, 's') == exact);
    f.now += 1000;
    (void)jdns_step(s);
    assert(expect_ptr(s, 0, 's') == exact);
    assert(next_event(s) == NULL);
    jdns_session_delete(s);
}

static void receive_nick(jdns_session_t *s, FakeNetwork *f, const char *nick, unsigned ttl)
{
    int at;
    size_t len = strlen(nick);
    assert(len <= 255);
    memset(f->received, 0, sizeof(f->received));
    f->received[2] = 0x84;
    f->received[7] = 1;
    at = append_dns_name(f->received, 12, (const char *)service);
    put16(f->received + at, JDNS_RTYPE_TXT);
    put16(f->received + at + 2, 0x8001);
    put16(f->received + at + 6, ttl);
    put16(f->received + at + 8, (unsigned)len + 1);
    f->received[at + 10] = (unsigned char)len;
    memcpy(f->received + at + 11, nick, len);
    f->received_length = at + 11 + (int)len;
    jdns_set_handle_readable(s, 7);
    jdns_step(s);
}

static void expect_nick(jdns_session_t *s, int id, const char *nick, int ttl)
{
    jdns_event_t *e = next_event(s);
    const jdns_rr_t *rr;
    assert(e && e->type == JDNS_EVENT_RESPONSE && e->id == id && e->status == JDNS_STATUS_SUCCESS);
    assert(e->response && e->response->answerCount == 1);
    rr = e->response->answerRecords[0];
    assert(rr->type == JDNS_RTYPE_TXT && rr->ttl == ttl && rr->data.texts->count == 1);
    assert(!strcmp((const char *)rr->data.texts->item[0]->data, nick));
    jdns_event_delete(e);
}

static void reconnect_during_cache_flush(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int first, second, late;
    // Iris subscribes to TXT after learning the service instance from PTR.
    // A fast update and goodbye can leave the original TXT in the cache.
    receive_nick(s, &f, "nick=Bob", 120);
    f.now = 200;
    receive_nick(s, &f, "nick=Robert", 120);
    f.now = 300;
    receive_nick(s, &f, "nick=Robert", 0);
    f.now = 2200;
    receive_nick(s, &f, "nick=Bob again", 120);
    first = jdns_query(s, service, JDNS_RTYPE_TXT);
    expect_nick(s, first, "nick=Bob again", 120);
    assert(!next_event(s));

    // An observer joining during withdrawal sees no stale TXT, even
    // when it shares a query and a clock tick with an existing observer.
    f.now += 1000;
    jdns_step(s);
    assert(!next_event(s)); // no removal for the hidden old value
    receive_nick(s, &f, "nick=Bob again", 0);
    second = jdns_query(s, service, JDNS_RTYPE_TXT);
    receive_nick(s, &f, "nick=Bob again", 0);
    assert(!next_event(s));
    f.now += 100;
    receive_nick(s, &f, "nick=Bob again", 120);
    expect_nick(s, second, "nick=Bob again", 120);
    assert(!next_event(s)); // the first subscriber saw no interruption

    receive_nick(s, &f, "nick=Bob again", 0);
    late = jdns_query(s, service, JDNS_RTYPE_ANY);
    jdns_cancel_query(s, first);
    f.now += 1000;
    jdns_step(s);
    expect_nick(s, second, "nick=Bob again", 0);
    assert(!next_event(s));
    jdns_cancel_query(s, late);
    jdns_probe(s);
    receive_nick(s, &f, "nick=Reset", 120);
    expect_nick(s, second, "nick=Reset", 120);
    receive_nick(s, &f, "nick=Reset", 0);
    f.now += 1000;
    jdns_step(s);
    expect_nick(s, second, "nick=Reset", 0);
    assert(!next_event(s));
    jdns_session_delete(s);
}

static void cache_flush_burst_and_rescue(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int q = jdns_query(s, service, JDNS_RTYPE_PTR);
    cache_ptr(s, &f, 120, 1, 'a');
    assert(expect_ptr(s, 120, 'a') == q);
    f.now = 1000;
    cache_ptr(s, &f, 120, 1, 'b');
    assert(expect_ptr(s, 120, 'b') == q);
    f.now = 2000;
    cache_ptr(s, &f, 120, 1, 'c');
    assert(expect_ptr(s, 120, 'c') == q);
    // Only 'a' was more than one second old, and only at t = 2000.
    f.now = 2999;
    (void)jdns_step(s);
    assert(next_event(s) == NULL);
    ++f.now;
    (void)jdns_step(s);
    assert(expect_ptr(s, 0, 'a') == q);
    assert(next_event(s) == NULL);

    // A goodbye with the flush bit withdraws only its exact RDATA.
    cache_ptr(s, &f, 0, 1, 'c');
    f.now += 999;
    cache_ptr(s, &f, 120, 1, 'c'); // rescue; 'b' is now old
    f.now += 999;
    (void)jdns_step(s);
    assert(next_event(s) == NULL);
    ++f.now;
    (void)jdns_step(s);
    assert(expect_ptr(s, 0, 'b') == q);
    assert(next_event(s) == NULL);
    f.now += 500;
    cache_ptr(s, &f, 0, 0, 'c');
    f.now += 900;
    cache_ptr(s, &f, 0, 0, 'c'); // repeating cannot extend the grace period
    f.now += 100;
    (void)jdns_step(s);
    assert(expect_ptr(s, 0, 'c') == q);
    assert(next_event(s) == NULL);
    jdns_session_delete(s);
}

static void multicast_clock_boundary(uint32_t start)
{
    FakeNetwork f = {0};
    jdns_session_t *s;
    int q, second;

    f.now = (int)start;
    s = new_multicast(&f);
    q = jdns_query(s, service, JDNS_RTYPE_PTR);
    cache_ptr(s, &f, 2, 1, 's');
    assert(expect_ptr(s, 2, 's') == q);
    f.now = (int)(start + 500u);
    cache_ptr(s, &f, 2, 1, 's'); // duplicate
    f.now = (int)(start + 900u);
    cache_ptr(s, &f, 0, 1, 's');
    f.now = (int)(start + 1000u);
    cache_ptr(s, &f, 2, 1, 's'); // rescue across the boundary
    assert(f.sends == 0 && next_event(s) == NULL);

    f.now = (int)(start + 2001u);
    second = jdns_query(s, service, JDNS_RTYPE_PTR);
    assert(expect_ptr(s, 1, 's') == second);
    jdns_cancel_query(s, second);
    f.now = (int)(start + 2999u);
    (void)jdns_step(s);
    assert(next_event(s) == NULL);
    f.now = (int)(start + 3000u);
    (void)jdns_step(s);
    assert(expect_ptr(s, 0, 's') == q);
    assert(next_event(s) == NULL);
    jdns_session_delete(s);
}

static void multicast_long_lifetime(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int i, second;
    int q = jdns_query(s, service, JDNS_RTYPE_PTR);
    // A legal DNS lifetime can span more than a full 32-bit tick cycle.
    cache_ptr(s, &f, 5000000, 1, 's');
    assert(expect_ptr(s, 5000000, 's') == q);
    for(i = 1; i <= 4; ++i) {
        f.now = (int)((uint32_t)i * 1000000000u);
        (void)jdns_step(s);
        assert(next_event(s) == NULL);
    }
    f.now = (int)(uint32_t)UINT64_C(4500000000);
    second = jdns_query(s, service, JDNS_RTYPE_PTR);
    assert(expect_ptr(s, 500000, 's') == second);
    jdns_cancel_query(s, second);
    f.now = (int)(uint32_t)UINT64_C(5000000000);
    (void)jdns_step(s);
    assert(expect_ptr(s, 0, 's') == q);
    assert(next_event(s) == NULL);
    jdns_session_delete(s);
}

static void refresh_and_expiry_deadlines(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int q = jdns_query(s, service, JDNS_RTYPE_PTR);
    int i;
    f.now = 13;
    cache_ptr(s, &f, 100, 1, 's');
    assert(expect_ptr(s, 100, 's') == q);
    for(i = 0; i < 4; ++i) {
        int earliest = 13 + 80000 + 5000 * i;
        int wake = f.now + jdns_next_timer(s);
        assert(wake >= earliest && wake <= earliest + 2002);
        f.now = earliest - 1;
        (void)jdns_step(s);
        assert(f.sends == i);
        f.now = earliest + 2000;
        (void)jdns_step(s);
        assert(f.sends == i + 1 && f.sent[5] == 1 && f.sent[7] == 0);
        assert(next_event(s) == NULL);
    }
    f.now = 100012;
    (void)jdns_step(s);
    assert(next_event(s) == NULL);
    ++f.now;
    (void)jdns_step(s);
    assert(expect_ptr(s, 0, 's') == q);
    jdns_session_delete(s);
}

static void refresh_resets_absolute_expiry(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int q = jdns_query(s, service, JDNS_RTYPE_PTR);
    cache_ptr(s, &f, 100, 1, 's');
    assert(expect_ptr(s, 100, 's') == q);
    f.now = 97500;
    (void)jdns_step(s);
    assert(f.sends == 1); // one refresh even after missing three deadlines
    cache_ptr(s, &f, 100, 1, 's');
    f.now = 100000;
    (void)jdns_step(s);
    assert(next_event(s) == NULL && f.sends == 1);
    f.now = 179500;
    (void)jdns_step(s);
    assert(f.sends == 2);
    jdns_cancel_query(s, q);
    f.now = 194500;
    (void)jdns_step(s);
    assert(f.sends == 2); // no unsolicited maintenance
    f.now = 197500;
    (void)jdns_step(s);
    q = jdns_query(s, service, JDNS_RTYPE_ANY);
    assert(q >= 0 && next_event(s) == NULL);
    jdns_session_delete(s);
}

static void discovery_retry_and_timer_selection(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int q = jdns_query(s, service, JDNS_RTYPE_PTR);
    int i, interval = 1000;
    assert(q >= 0);
    (void)jdns_step(s);
    assert(jdns_next_timer(s) >= 20 && jdns_next_timer(s) <= 122);
    f.now = 19;
    (void)jdns_step(s);
    assert(f.sends == 0);
    f.now = 120;
    (void)jdns_step(s);
    assert(f.sends == 1);
    for(i = 0; i < 15; ++i) {
        f.now += interval - 1;
        (void)jdns_step(s);
        assert(f.sends == i + 1);
        ++f.now;
        (void)jdns_step(s);
        assert(f.sends == i + 2);
        interval = interval < 1800000 ? interval * 2 : 3600000;
    }
    jdns_session_delete(s);

    // A later publication retry must not mask an earlier query timer.
    memset(&f, 0, sizeof(f));
    s = new_multicast(&f);
    {
        jdns_rr_t *rr = new_ptr_record();
        assert(jdns_publish(s, JDNS_PUBLISH_SHARED, rr) >= 0);
        jdns_rr_delete(rr);
    }
    (void)jdns_step(s);
    assert(jdns_query(s, (const unsigned char *)"demo.local.", JDNS_RTYPE_A) >= 0);
    (void)jdns_step(s);
    assert(jdns_next_timer(s) >= 20 && jdns_next_timer(s) <= 122);
    jdns_session_delete(s);
}

static void known_answers_are_reencoded(void)
{
    FakeNetwork f = {0};
    FakeNetwork peer = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_session_t *other = new_multicast(&peer);
    int rr_at, rdlen_at, ptr_at, q, n;
    unsigned char *p = f.received;

    // Place a different name before the owner so the incoming compressed
    // PTR target cannot be copied verbatim into our outgoing query.
    p[2] = 0x84;
    p[5] = p[7] = 1;
    n = append_dns_name(p, 12, "extra.local.");
    put16(p + n, JDNS_RTYPE_PTR);
    put16(p + n + 2, 1);
    rr_at = n + 4;
    n = append_dns_name(p, rr_at, (const char *)service);
    put16(p + n, JDNS_RTYPE_PTR);
    put16(p + n + 2, 1);
    put16(p + n + 6, 120);
    rdlen_at = n + 8;
    ptr_at = append_dns_name(p, rdlen_at + 2, "sample.") - 1;
    put16(p + ptr_at, 0xc000 | rr_at);
    put16(p + rdlen_at, (unsigned int)(ptr_at - rdlen_at));
    f.received_length = ptr_at + 2;
    jdns_set_handle_readable(s, 7);
    (void)jdns_step(s);
    q = jdns_query(s, service, JDNS_RTYPE_ANY);
    assert(expect_ptr(s, 120, 's') == q);
    assert(jdns_query(s, service, JDNS_RTYPE_PTR) >= 0);
    f.now = 120;
    (void)jdns_step(s);
    assert(f.sends == 1 && f.sent[5] == 1 && f.sent[7] == 1);
    // Decode the outbound Known-Answer through an independent session.
    assert(f.sent_length <= (int)sizeof(peer.received));
    memcpy(peer.received, f.sent, (size_t)f.sent_length);
    peer.received[2] = 0x84;
    peer.received_length = f.sent_length;
    q = jdns_query(other, service, JDNS_RTYPE_PTR);
    jdns_set_handle_readable(other, 7);
    (void)jdns_step(other);
    assert(expect_ptr(other, 119, 's') == q);
    f.now = 60001;
    (void)jdns_step(s);
    assert(f.sends == 2 && f.sent[7] == 0); // under half the original TTL
    jdns_session_delete(other);
    jdns_session_delete(s);
}

static void known_answers_span_datagrams(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int i;
    for(i = 0; i < 24; ++i)
        cache_ptr(s, &f, 120, 0, (char)('a' + i));
    assert(jdns_query(s, service, JDNS_RTYPE_PTR) >= 0);
    f.now = 120;
    (void)jdns_step(s);
    assert(f.sends >= 2 && f.truncated_queries == f.sends - 1);
    assert(f.sent[5] == 0 && f.sent_known == 24);
    jdns_session_delete(s);
}

static void blocked_discovery(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int q;
    cache_ptr(s, &f, 4, 0, 's');
    q = jdns_query(s, service, JDNS_RTYPE_PTR);
    assert(expect_ptr(s, 4, 's') == q);
    f.fail_writes = 1;
    f.now = 120;
    jdns_step(s);
    assert(!f.sends && !f.fail_writes);

    f.now = 5000;
    jdns_step(s);
    assert(expect_ptr(s, 0, 's') == q);
    jdns_set_handle_writable(s, 7);
    jdns_step(s);
    assert(f.sends == 1 && f.sent[5] == 1 && !f.sent_known);
    f.now += 999;
    jdns_step(s);
    assert(f.sends == 1);
    ++f.now;
    jdns_step(s);
    assert(f.sends == 2);
    jdns_session_delete(s);
}

static void blocked_known_continuation(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int i;
    for(i = 0; i < 24; ++i)
        cache_ptr(s, &f, 120, 0, (char)('a' + i));
    assert(jdns_query(s, service, JDNS_RTYPE_PTR) >= 0);
    f.block_write_at = 2;
    f.now = 120;
    jdns_step(s);
    assert(f.sends == 1 && f.truncated_queries == 1 && f.sent_known < 24);
    f.now += 5;
    jdns_set_handle_writable(s, 7);
    jdns_step(s);
    assert(f.sends >= 2 && f.truncated_queries == f.sends - 1);
    assert(f.sent[5] == 0 && f.sent_known == 24);
    jdns_session_delete(s);
}

static void full_cache_recovers_after_expiry(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    int i, q;
    // MAX_CACHE distinct owners, with no active queries and no events.
    for(i = 0; i < 16384; ++i) {
        int digit, value = i;
        f.received_length = make_ptr_response(f.received, 1);
        for(digit = 0; digit < 5; ++digit) {
            f.received[13 + digit] = (unsigned char)('0' + value % 10);
            value /= 10;
        }
        jdns_set_handle_readable(s, 7);
        (void)jdns_step(s);
    }
    q = jdns_query(s, service, JDNS_RTYPE_PTR);
    cache_ptr(s, &f, 120, 0, 's');
    assert(next_event(s) == NULL);
    f.now = 1000;
    cache_ptr(s, &f, 120, 0, 's');
    assert(expect_ptr(s, 120, 's') == q);
    jdns_session_delete(s);
}

static void temporary_output_backpressure(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_rr_t *rr = new_ptr_record();
    jdns_event_t *event;
    int id = jdns_publish(s, JDNS_PUBLISH_SHARED, rr);
    event = next_event(s);
    assert(event && event->status == JDNS_STATUS_SUCCESS);
    jdns_event_delete(event);
    f.fail_writes = 1;
    pump(s, &f, 12);
    /* A writable notification must allow queued sends to resume. */
    jdns_set_handle_writable(s, 7);
    pump(s, &f, 20);
    assert(f.sends > 0);
    jdns_cancel_publish(s, id);
    jdns_rr_delete(rr);
    jdns_session_delete(s);
}

static void unique_update_ignores_old_goodbye(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_rr_t *rr = new_ptr_record();
    int id = jdns_publish(s, JDNS_PUBLISH_UNIQUE, rr);
    jdns_event_t *event;
    pump(s, &f, 20);
    event = next_event(s);
    assert(event && event->type == JDNS_EVENT_PUBLISH && event->id == id
           && event->status == JDNS_STATUS_SUCCESS);
    jdns_event_delete(event);

    jdns_rr_set_PTR(rr, (const unsigned char *)"updated._demo._tcp.local.");
    jdns_update_publish(s, id, rr);
    /* An old cached goodbye is not competing ownership of the new value. */
    f.received_length = make_ptr_response(f.received, 0);
    jdns_set_handle_readable(s, 7);
    pump(s, &f, 20);
    while((event = next_event(s)) != NULL) {
        assert(event->status == JDNS_STATUS_SUCCESS);
        jdns_event_delete(event);
    }
    jdns_cancel_publish(s, id);
    jdns_rr_delete(rr);
    jdns_session_delete(s);
}

static void cancelling_non_head_publication_unlinks_all_queues(void)
{
    FakeNetwork f = {0};
    jdns_session_t *s = new_multicast(&f);
    jdns_rr_t *first = new_ptr_record();
    jdns_rr_t *second = jdns_rr_copy(first);
    jdns_event_t *event;
    int a, b;
    jdns_rr_set_PTR(second, (const unsigned char *)"second._demo._tcp.local.");
    a = jdns_publish(s, JDNS_PUBLISH_SHARED, first);
    b = jdns_publish(s, JDNS_PUBLISH_SHARED, second);
    assert(a != b);
    while((event = next_event(s)) != NULL) {
        assert(event->status == JDNS_STATUS_SUCCESS);
        jdns_event_delete(event);
    }
    // Both are still queued for announcements, with 'first' not at the head.
    jdns_cancel_publish(s, a);
    pump(s, &f, 5);
    assert(f.sends > 0);
    jdns_cancel_publish(s, b);
    pump(s, &f, 5);
    jdns_shutdown(s);
    pump(s, &f, 5);
    jdns_rr_delete(first);
    jdns_rr_delete(second);
    jdns_session_delete(s);
}

#include "multicast_protocol.inc"
#include "multicast_known.inc"
#include "multicast_tiebreak.inc"

int main(void)
{
    protocol_tests();
    multipacket_known_answers();
    tiebreak_tests();
    reject_wrong_lifecycle();
    publication_lifecycle();
    received_ptr_and_goodbye();
    reject_nameservers_during_subscription();
    overlapping_subscriptions();
    cache_flush_burst_and_rescue();
    reconnect_during_cache_flush();
    multicast_clock_boundary(0);
    multicast_clock_boundary(INT32_MAX - 999u);
    multicast_clock_boundary(UINT32_MAX - 999u);
    multicast_long_lifetime();
    refresh_and_expiry_deadlines();
    refresh_resets_absolute_expiry();
    discovery_retry_and_timer_selection();
    known_answers_are_reencoded();
    known_answers_span_datagrams();
    blocked_discovery();
    blocked_known_continuation();
    full_cache_recovers_after_expiry();
    query_reuse_cancel_and_probe();
    malformed_multicast_and_shutdown();
    shutdown_with_publication();
    temporary_output_backpressure();
    unique_update_ignores_old_goodbye();
    cancelling_non_head_publication_unlinks_all_queues();
    puts("mDNS isolation regression tests passed");
    return 0;
}
