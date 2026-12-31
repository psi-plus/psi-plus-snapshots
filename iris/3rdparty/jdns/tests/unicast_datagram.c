/* Offline unicast transport contract. SPDX-License-Identifier: MIT */
#include "jdns.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <string.h>
#include <stdlib.h>

typedef struct {
    int now, serial, blocked, sends;
    int port, length, pending;
    unsigned long source;
    unsigned char reply[1024];
    int tcp, declined, attempts, cancelled, last_id;
    int query_length;
    unsigned char query[512];
} Network;

static int clock_now(jdns_session_t *s, void *app)
{
    (void)s;
    return ((Network *)app)->now;
}

static int random_number(jdns_session_t *s, void *app)
{
    (void)s;
    return ++((Network *)app)->serial;
}

static void debug_log(jdns_session_t *s, void *app, const char *line)
{
    (void)s; (void)app; (void)line;
}

static int bind_udp(jdns_session_t *s, void *app, const jdns_address_t *addr,
                    int port, const jdns_address_t *group)
{
    (void)s; (void)app; (void)addr;
    assert(!group && !port);
    return 7;
}

static void unbind_udp(jdns_session_t *s, void *app, int handle)
{
    (void)s; (void)app;
    assert(handle == 7);
}

static int receive_udp(jdns_session_t *s, void *app, int handle, jdns_address_t *addr,
                       int *port, unsigned char *buf, int *size)
{
    Network *net = (Network *)app;
    (void)s;
    assert(handle == 7);
    if(!net->pending)
        return 0;
    net->pending = 0;
    assert(*size >= net->length);
    memcpy(buf, net->reply, (size_t)net->length);
    *size = net->length;
    *port = net->port;
    jdns_address_set_ipv4(addr, net->source);
    return 1;
}

static int send_udp(jdns_session_t *s, void *app, int handle, const jdns_address_t *addr,
                    int port, unsigned char *data, int size)
{
    static const unsigned char answer[] = {
        0xc0, 12, 0, 1, 0, 1, 0, 0, 1, 44, 0, 4, 192, 0, 2, 10
    };
    Network *net = (Network *)app;
    (void)s;
    assert(handle == 7 && addr && !addr->isIpv6);
    assert(size > 16 && size + sizeof(answer) <= sizeof(net->reply));
    assert(size <= (int)sizeof(net->query));
    net->query_length = size;
    memcpy(net->query, data, (size_t)size);
    net->source = addr->addr.v4;
    net->port = port;
    memcpy(net->reply, data, (size_t)size);
    net->reply[2] = 0x81;
    net->reply[3] = 0x80;
    net->reply[7] = 1;
    memcpy(net->reply + size, answer, sizeof(answer));
    net->length = size + (int)sizeof(answer);
    if(net->blocked)
        return 0;
    ++net->sends;
    return 1;
}

static int send_tcp(jdns_session_t *s, void *app, int id, const jdns_address_t *addr,
                    int port, const unsigned char *data, int size)
{
    Network *net = (Network *)app;
    (void)s;
    assert(!addr->isIpv6 && addr->addr.v4 == net->source && port == net->port);
    assert(size == net->query_length && !memcmp(data, net->query, (size_t)size));
    ++net->attempts;
    net->last_id = id;
    return !net->declined;
}

static void cancel_tcp(jdns_session_t *s, void *app, int id)
{
    Network *net = (Network *)app;
    (void)s;
    assert(id == net->last_id);
    ++net->cancelled;
}

static void configure(jdns_session_t *s, int first, int second)
{
    jdns_nameserverlist_t *list = jdns_nameserverlist_new();
    jdns_address_t *addr = jdns_address_new();
    if(first) {
        jdns_address_set_ipv4(addr, 0xc0000201);
        jdns_nameserverlist_append(list, addr, 53);
    }
    if(second) {
        jdns_address_set_ipv4(addr, 0xc0000202);
        jdns_nameserverlist_append(list, addr, 53);
    }
    if(!first && !second) {
        jdns_address_set_ipv4(addr, 0xe00000fb);
        jdns_nameserverlist_append(list, addr, 5353);
    }
    assert(jdns_set_nameservers(s, list));
    jdns_nameserverlist_append(list, addr, 853);
    assert(!jdns_set_nameservers(s, list));
    jdns_address_delete(addr);
    jdns_nameserverlist_delete(list);
}

static jdns_session_t *start(Network *net, int legacy, int *id)
{
    jdns_callbacks_t common = {0};
    jdns_datagram_callbacks_t io = {0};
    jdns_session_t *s;
    common.app = net;
    common.time_now = clock_now;
    common.rand_int = random_number;
    common.debug_line = debug_log;
    io.transport_bind = bind_udp;
    io.transport_unbind = unbind_udp;
    io.transport_read = receive_udp;
    io.transport_write = send_udp;
    s = jdns_session_new(&common);
    assert(s && jdns_init_unicast(s, &io, NULL, 0));
    if(net->tcp) {
        jdns_tcp_callbacks_t tcp = {0};
        tcp.tcp_send = send_tcp;
        assert(!jdns_set_tcp_fallback(s, &tcp));
        tcp.tcp_cancel = cancel_tcp;
        assert(jdns_set_tcp_fallback(s, &tcp));
        assert(jdns_set_tcp_fallback(s, NULL));
        assert(jdns_set_tcp_fallback(s, &tcp));
    }
    configure(s, !legacy, !legacy);
    *id = jdns_query(s, (const unsigned char *)"test.local.", JDNS_RTYPE_A);
    assert(*id >= 0);
    jdns_step(s);
    assert(net->length > 16);
    return s;
}

static void deliver(jdns_session_t *s, Network *net, int expected_id)
{
    jdns_event_t *event;
    net->pending = 1;
    jdns_set_handle_readable(s, 7);
    jdns_step(s);
    assert(!net->pending);
    event = jdns_next_event(s);
    if(expected_id < 0)
        assert(!event);
    else {
        assert(event && event->id == expected_id && event->status == JDNS_STATUS_SUCCESS);
        assert(event->response && event->response->answerCount == 1);
        jdns_event_delete(event);
        assert(!jdns_next_event(s));
    }
}

static void check_matching(void)
{
    Network net = {0};
    int id, i;
    jdns_session_t *s = start(&net, 0, &id);
    const int offsets[] = {1, 2, 2, 13, net.length - 19, net.length - 17};
    const unsigned char changes[] = {1, 0x80, 8, 1, 2, 2};
    assert(net.sends == 1 && net.source == 0xc0000201);
    net.source = 0xc0000202; /* configured but not contacted */
    deliver(s, &net, -1);
    net.source = 0xc0000203;
    deliver(s, &net, -1);
    net.source = 0xc0000201;
    ++net.port;
    deliver(s, &net, -1);
    --net.port;
    for(i = 0; i < (int)sizeof(changes); ++i) {
        net.reply[offsets[i]] ^= changes[i];
        deliver(s, &net, -1);
        net.reply[offsets[i]] ^= changes[i];
    }
    net.reply[13] = 'T';
    deliver(s, &net, id);
    jdns_session_delete(s);
}

static void check_pending_and_removed(void)
{
    Network net = {0};
    int id;
    jdns_session_t *s;
    net.blocked = 1;
    s = start(&net, 0, &id);
    assert(net.sends == 0);
    deliver(s, &net, -1);
    net.blocked = 0;
    jdns_set_handle_writable(s, 7);
    jdns_step(s);
    assert(net.sends == 1);
    configure(s, 0, 1);
    configure(s, 1, 1); /* reinstating an endpoint cannot reinstate a send */
    deliver(s, &net, -1);
    net.now = 1000;
    jdns_step(s);
    assert(net.sends == 2 && net.source == 0xc0000202);
    deliver(s, &net, id);
    jdns_session_delete(s);
}

static void check_truncation_and_long_idle(void)
{
    Network net = {0};
    int id;
    jdns_session_t *s = start(&net, 0, &id);
    net.reply[2] |= 2; /* TC, even though the declared record fits */
    deliver(s, &net, -1);
    deliver(s, &net, -1); /* a repeated error must not fail another server */
    net.now = (int)3000000000u; /* resume after more than INT32_MAX ms */
    jdns_step(s);
    assert(!jdns_next_event(s));
    assert(net.sends == 2 && net.source == 0xc0000202);
    deliver(s, &net, id);
    jdns_session_delete(s);
}

static void check_rejected_names(void)
{
    Network net = {0};
    int id;
    jdns_session_t *s = start(&net, 0, &id);
    int bad = jdns_query(s, (const unsigned char *)"a..b.", JDNS_RTYPE_A);
    int cancelled = jdns_query(s, (const unsigned char *)"ok.", 65536);
    jdns_event_t *event;
    assert(bad > 0 && cancelled > 0 && bad != cancelled);
    jdns_cancel_query(s, cancelled);
    event = jdns_next_event(s);
    assert(event && event->id == bad && event->status == JDNS_STATUS_ERROR);
    jdns_event_delete(event);
    jdns_step(s);
    assert(net.sends == 1 && !jdns_next_event(s));
    deliver(s, &net, id);
    jdns_session_delete(s);
}

static void check_legacy(void)
{
    Network net = {0};
    int id;
    jdns_session_t *s = start(&net, 1, &id);
    assert(net.port == 5353);
    net.source = 0xc0000204;
    net.port = 53;
    deliver(s, &net, -1);
    net.port = 5353;
    deliver(s, &net, id);
    jdns_session_delete(s);
}

static void expect_status(jdns_session_t *s, int id, int status)
{
    jdns_event_t *e = jdns_next_event(s);
    assert(e && e->id == id && e->type == JDNS_EVENT_RESPONSE && e->status == status);
    if(status == JDNS_STATUS_SUCCESS)
        assert(e->response && e->response->answerCount == 1);
    jdns_event_delete(e);
    assert(!jdns_next_event(s));
}

static void deliver_alias(jdns_session_t *s, Network *net)
{
    static const unsigned char cname[] = {
        0xc0, 12, 0, 5, 0, 1, 0, 0, 0, 60, 0, 8,
        5, 'a', 'l', 'i', 'a', 's', 0xc0, 17
    };
    net->source = 0xc0000201;
    memcpy(net->reply + net->query_length, cname, sizeof(cname));
    net->length = net->query_length + (int)sizeof(cname);
    deliver(s, net, -1);
}

static void check_cancel_blocked_udp(int retry)
{
    Network net = {0};
    jdns_session_t *s;
    int id;
    net.tcp = 1;
    net.blocked = !retry;
    s = start(&net, 0, &id);
    if(retry) {
        net.blocked = 1;
        net.now = 810;
        jdns_step(s);
        assert(net.source == 0xc0000202);
    }
    assert(net.sends == retry);
    jdns_cancel_query(s, id);
    assert(jdns_set_tcp_fallback(s, NULL));
    net.blocked = 0;
    jdns_set_handle_writable(s, 7);
    jdns_step(s);
    assert(net.sends == retry && !jdns_next_event(s));
    if(retry) {
        // A reply to the first send may still warm the cache. It must
        // never start a new request for the cancelled consumer.
        deliver_alias(s, &net);
        id = jdns_query(s, (const unsigned char *)"test.local.", JDNS_RTYPE_CNAME);
        jdns_step(s);
        assert(net.sends == 1);
        expect_status(s, id, JDNS_STATUS_SUCCESS);
    }
    jdns_session_delete(s);
}

static void check_alias_during_blocked_retry(void)
{
    Network net = {0};
    int id;
    jdns_session_t *s = start(&net, 0, &id);
    net.blocked = 1;
    net.now = 810;
    jdns_step(s);
    assert(net.source == 0xc0000202 && net.sends == 1);
    deliver_alias(s, &net);
    net.blocked = 0;
    jdns_set_handle_writable(s, 7);
    jdns_step(s);
    // Only the follow-up is still needed once we know the alias.
    assert(net.sends == 2 && !memcmp(net.query + 13, "alias", 5));
    deliver(s, &net, id);
    jdns_session_delete(s);
}

static jdns_session_t *pending_denial(Network *net, int *id, int minimum)
{
    // SOA for local. with a 60 second TTL. The owner and both RDATA
    // names refer to the second label of the test.local. question.
    unsigned char soa[36] = {
        0xc0, 17, 0, 6, 0, 1, 0, 0, 0, 60, 0, 24, 0xc0, 17, 0xc0, 17
    };
    jdns_session_t *s = start(net, 0, id);
    soa[35] = (unsigned char)minimum;
    net->reply[3] = 0x83;
    net->reply[7] = 0;
    net->reply[9] = 1;
    memcpy(net->reply + net->query_length, soa, sizeof(soa));
    net->length = net->query_length + (int)sizeof(soa);
    deliver(s, net, -1);
    net->now = 810;
    jdns_step(s);
    assert(net->sends == 2 && net->source == 0xc0000202 && !jdns_next_event(s));
    return s;
}

static void check_denial_timeout(int minimum, int remove_first)
{
    Network net = {0};
    int id, sends;
    jdns_session_t *s = pending_denial(&net, &id, minimum);
    if(remove_first)
        configure(s, 0, 1);
    while(net.now < 12000) {
        net.now += 1500;
        jdns_step(s);
    }
    expect_status(s, id, remove_first ? JDNS_STATUS_TIMEOUT : JDNS_STATUS_NXDOMAIN);
    sends = net.sends;
    if(!remove_first && minimum * 1000 > net.now) {
        // Time waiting for other servers counts towards the negative TTL.
        net.now = minimum * 1000 - 1;
        id = jdns_query(s, (const unsigned char *)"test.local.", JDNS_RTYPE_AAAA);
        jdns_step(s);
        expect_status(s, id, JDNS_STATUS_NXDOMAIN);
        assert(net.sends == sends);
        ++net.now;
    }
    id = jdns_query(s, (const unsigned char *)"test.local.", JDNS_RTYPE_AAAA);
    jdns_step(s);
    assert(net.sends == sends + 1 && !jdns_next_event(s));
    jdns_cancel_query(s, id);
    jdns_session_delete(s);
}

static void check_denial_overridden(void)
{
    Network net = {0};
    int id;
    jdns_session_t *s = pending_denial(&net, &id, 20);
    deliver(s, &net, id);
    id = jdns_query(s, (const unsigned char *)"test.local.", JDNS_RTYPE_A);
    jdns_step(s);
    expect_status(s, id, JDNS_STATUS_SUCCESS);
    assert(net.sends == 2);
    jdns_session_delete(s);
}

static void truncated(jdns_session_t *s, Network *net)
{
    net->reply[2] |= 2;
    deliver(s, net, -1);
    net->reply[2] &= (unsigned char)~2;
}

static void check_tcp_success(void)
{
    Network net = {0};
    jdns_session_t *s;
    int id, second, first;
    net.tcp = 1;
    s = start(&net, 0, &id);
    assert(!jdns_set_tcp_fallback(s, NULL));

    ++net.port;
    truncated(s, &net);
    --net.port;
    net.reply[13] ^= 1;
    truncated(s, &net);
    net.reply[13] ^= 1;
    first = net.length;
    net.length = net.query_length - 1;
    truncated(s, &net);
    assert(!net.attempts);
    // The question must fit, even if the answer itself was cut short.
    net.length = first - 2;
    truncated(s, &net);
    net.length = first;
    assert(net.attempts == 1);
    truncated(s, &net);
    assert(net.attempts == 1);
    second = jdns_query(s, (const unsigned char *)"TEST.local.", JDNS_RTYPE_A);
    jdns_cancel_query(s, id);
    net.now = 3000;
    jdns_step(s);
    assert(net.sends == 1 && !net.cancelled && !jdns_next_event(s));
    assert(!jdns_async_complete(s, net.last_id + 1, net.reply, net.length));
    assert(jdns_async_complete(s, net.last_id, net.reply, net.length));
    assert(!jdns_async_complete(s, net.last_id, net.reply, net.length));
    expect_status(s, second, JDNS_STATUS_SUCCESS);
    id = jdns_query(s, (const unsigned char *)"test.local.", JDNS_RTYPE_A);
    jdns_step(s);
    expect_status(s, id, JDNS_STATUS_SUCCESS);
    assert(net.sends == 1 && net.attempts == 1 && !net.cancelled);
    jdns_session_delete(s);
}

static void check_tcp_retry(int kind)
{
    Network net = {0};
    int id, attempt;
    jdns_session_t *s;
    net.tcp = 1;
    s = start(&net, 0, &id);
    truncated(s, &net);
    attempt = net.last_id;
    if(kind == 0)
        assert(jdns_async_fail(s, attempt, JDNS_STATUS_ERROR));
    if(kind == 1)
        configure(s, 0, 1);
    if(kind == 2)
        net.now = 5000;
    if(kind == 3) {
        net.reply[2] |= 2; // no recursion on TCP TC
        assert(!jdns_async_complete(s, attempt, net.reply, net.length));
    }
    if(kind == 4) {
        net.reply[0] ^= 1;
        assert(!jdns_async_complete(s, attempt, net.reply, net.length));
    }
    jdns_step(s);
    assert(net.cancelled == (kind == 1 || kind == 2));
    assert(net.sends == 2 && net.source == 0xc0000202 && !jdns_next_event(s));
    truncated(s, &net);
    assert(net.attempts == 2 && net.last_id != attempt);
    assert(!jdns_async_fail(s, attempt, JDNS_STATUS_ERROR));
    assert(!jdns_async_complete(s, attempt, net.reply, net.length));
    assert(jdns_async_complete(s, net.last_id, net.reply, net.length));
    expect_status(s, id, JDNS_STATUS_SUCCESS);
    jdns_session_delete(s);
}

static void check_udp_during_tcp(int failure)
{
    Network net = {0};
    int id;
    jdns_session_t *s;
    net.tcp = 1;
    s = start(&net, 0, &id);
    net.now = 810;
    jdns_step(s);
    assert(net.sends == 2 && net.source == 0xc0000202);

    // The first server's TC arrives after we have contacted the second.
    net.source = 0xc0000201;
    truncated(s, &net);
    net.source = 0xc0000202;
    truncated(s, &net);
    assert(net.attempts == 1 && !net.cancelled);
    if(failure) {
        // An error at the second server cannot retire the first stream.
        int full_length = net.length;
        net.reply[3] = 0x82;
        net.reply[7] = 0;
        net.length = net.query_length;
        deliver(s, &net, -1);
        assert(!net.cancelled);
        net.reply[3] = 0x80;
        net.reply[7] = 1;
        net.length = full_length;
        assert(jdns_async_complete(s, net.last_id, net.reply, net.length));
        expect_status(s, id, JDNS_STATUS_SUCCESS);
    }
    else {
        deliver(s, &net, id);
        assert(net.cancelled == 1);
        assert(!jdns_async_complete(s, net.last_id, net.reply, net.length));
    }
    assert(!jdns_next_event(s));
    jdns_session_delete(s);
}

static void check_tcp_retirement(int kind)
{
    Network net = {0};
    int id;
    jdns_session_t *s;
    net.tcp = 1;
    s = start(&net, 0, &id);
    configure(s, 1, 0);
    truncated(s, &net);
    assert(net.attempts == 1);
    if(kind == 0) {
        net.now = 4999;
        jdns_step(s);
        assert(!jdns_next_event(s) && net.cancelled == 0);
        ++net.now;
        jdns_step(s);
        expect_status(s, id, JDNS_STATUS_TIMEOUT);
    }
    if(kind == 1)
        jdns_cancel_query(s, id);
    if(kind == 2)
        jdns_shutdown(s);
    if(kind == 4) {
        // The stream callback can run before a delayed timer notification.
        net.now = 5001;
        assert(!jdns_async_complete(s, net.last_id, net.reply, net.length));
        expect_status(s, id, JDNS_STATUS_TIMEOUT);
    }
    if(kind != 3) {
        assert(!jdns_async_complete(s, net.last_id, net.reply, net.length));
        assert(!jdns_async_fail(s, net.last_id, JDNS_STATUS_TIMEOUT));
        assert(!jdns_next_event(s));
    }
    jdns_session_delete(s);
    assert(net.cancelled == (kind == 4 ? 0 : 1));
}

static void check_tcp_declined_or_legacy(int legacy)
{
    Network net = {0};
    jdns_session_t *s;
    int id;
    net.tcp = net.declined = 1;
    s = start(&net, legacy, &id);
    if(!legacy)
        configure(s, 1, 0);
    else
        net.source = 0xc0000203;
    net.reply[2] |= 2;
    net.pending = 1;
    jdns_set_handle_readable(s, 7);
    jdns_step(s);
    expect_status(s, id, JDNS_STATUS_ERROR);
    assert(net.attempts == !legacy && net.cancelled == 0);
    jdns_session_delete(s);
}

static void check_large_tcp_response(void)
{
    Network net = {0};
    int id, extra;
    unsigned char *reply = (unsigned char *)calloc(65535, 1);
    jdns_session_t *s;
    net.tcp = 1;
    s = start(&net, 0, &id);
    truncated(s, &net);
    // A valid 65535-byte DNS frame with one large opaque additional RR.
    assert(reply);
    memcpy(reply, net.reply, (size_t)net.length);
    reply[11] = 1;
    reply[net.length + 2] = 99;
    reply[net.length + 4] = 1;
    extra = 65535 - net.length - 11;
    reply[net.length + 9] = (unsigned char)(extra >> 8);
    reply[net.length + 10] = (unsigned char)extra;
    assert(jdns_async_complete(s, net.last_id, reply, 65535));
    expect_status(s, id, JDNS_STATUS_SUCCESS);
    free(reply);
    jdns_session_delete(s);
}

int main(void)
{
    int kind;
    check_denial_timeout(20, 0);
    check_denial_timeout(5, 0);
    check_denial_timeout(20, 1);
    check_denial_overridden();
    check_tcp_success();
    check_udp_during_tcp(0);
    check_udp_during_tcp(1);
    for(kind = 0; kind < 5; ++kind)
        check_tcp_retry(kind);
    for(kind = 0; kind < 5; ++kind)
        check_tcp_retirement(kind);
    check_tcp_declined_or_legacy(0);
    check_tcp_declined_or_legacy(1);
    check_large_tcp_response();
    check_matching();
    check_pending_and_removed();
    check_cancel_blocked_udp(0);
    check_cancel_blocked_udp(1);
    check_alias_during_blocked_retry();
    check_legacy();
    check_truncation_and_long_idle();
    check_rejected_names();
    return 0;
}
