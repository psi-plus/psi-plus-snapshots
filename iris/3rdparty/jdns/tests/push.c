/* DSO client vectors with simulated monotonic time. SPDX-License-Identifier: MIT */
#include "jdns_push.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <string.h>

static const unsigned char owner[] = "one.test.";
static const unsigned char welcome[] = {
    0,1,0xb0,0, 0,0,0,0,0,0,0,0, 0,1,0,8, 0,0,0x75,0x30, 0,0,0x27,0x10
};
static const unsigned char ack[] = {0,2,0xb0,0, 0,0,0,0,0,0,0,0};
static const unsigned char prefix[] = {0,0,0x30,0, 0,0,0,0,0,0,0,0, 0,65,0,0};

static void expect(jdns_push_event_t *e, jdns_push_kind_t kind)
{
    assert(e && e->kind == kind);
    jdns_push_event_delete(e);
}

static jdns_push_t *session(void)
{
    int wait;
    jdns_push_t *s = jdns_push_new();
    jdns_push_event_t *e = jdns_push_step(s, 0, &wait);
    assert(e && e->wire->size == 24 && e->id == 1 && e->wire->data[2] == 0x30);
    expect(e, JDNS_PUSH_SEND);
    assert(!jdns_push_step(s, 100, &wait) && wait == 29900);
    expect(jdns_push_receive(s, 100, welcome, sizeof(welcome)), JDNS_PUSH_READY);
    return s;
}

static void subscribe(jdns_push_t *s)
{
    jdns_push_event_t *e = jdns_push_subscribe(s, 100, owner, 1, 1);
    assert(e && e->id == 2 && e->wire->size == 30);
    assert(!memcmp(e->wire->data + 12, "\0\100\0\016\003one\004test\0\0\1\0\1", 18));
    expect(e, JDNS_PUSH_SEND);
    assert(!jdns_push_subscribe(s, 101, (const unsigned char *)"ONE.test", 1, 1));
}

static void timers(void)
{
    int wait;
    jdns_push_t *s = jdns_push_new();
    unsigned char message[24];
    expect(jdns_push_step(s, 0, &wait), JDNS_PUSH_SEND);
    expect(jdns_push_step(s, 30000, &wait), JDNS_PUSH_ABORT);
    jdns_push_delete(s);

    s = session();
    memcpy(message, welcome, sizeof(message));
    message[1] = 0;
    message[2] = 0x30;
    message[18] = 3;
    message[19] = 232;
    expect(jdns_push_receive(s, 2100, message, sizeof(message)), JDNS_PUSH_CLOSE);
    jdns_push_delete(s);

    s = session();
    assert(!jdns_push_step(s, 10099, &wait) && wait == 1);
    expect(jdns_push_step(s, 10100, &wait), JDNS_PUSH_SEND);
    memcpy(message, welcome, sizeof(message));
    message[1] = 2;
    memset(message + 20, 255, 4);
    assert(!jdns_push_receive(s, 10200, message, sizeof(message)));
    assert(!jdns_push_step(s, 10200, &wait) && wait == 19900);
    expect(jdns_push_step(s, 30100, &wait), JDNS_PUSH_CLOSE);
    jdns_push_delete(s);

    s = session();
    subscribe(s);
    expect(jdns_push_receive(s, 102, ack, sizeof(ack)), JDNS_PUSH_ACCEPTED);
    message[1] = 0;
    message[2] = 0x30;
    assert(!jdns_push_receive(s, 103, message, sizeof(message)));
    assert(!jdns_push_step(s, 100000, &wait) && wait == -1);
    memset(message + 20, 0, 4);
    expect(jdns_push_receive(s, 100001, message, sizeof(message)), JDNS_PUSH_ABORT);
    jdns_push_delete(s);
}

static void retry_and_cancel(void)
{
    unsigned char reject[] = {0,2,0xb0,2, 0,0,0,0,0,0,0,0, 0,2,0,4, 0,0,4,0};
    jdns_push_t *s = session();
    jdns_push_event_t *e;
    subscribe(s);
    expect(jdns_push_receive(s, 102, ack, sizeof(ack)), JDNS_PUSH_ACCEPTED);
    e = jdns_push_receive(s, 103, reject, sizeof(reject));
    assert(e && e->retry_ms == 1024 && e->rcode == 2);
    expect(e, JDNS_PUSH_REJECTED);
    assert(!jdns_push_subscribe(s, 1126, owner, 1, 1));
    expect(jdns_push_subscribe(s, 1127, owner, 1, 1), JDNS_PUSH_SEND);
    reject[1] = 0;
    reject[2] = 0x30;
    memset(reject + 16, 255, 4);
    e = jdns_push_receive(s, 1128, reject, sizeof(reject));
    assert(e && e->retry_ms == UINT32_MAX);
    expect(e, JDNS_PUSH_CLOSE);
    jdns_push_delete(s);

    s = session();
    subscribe(s);
    e = jdns_push_unsubscribe(s, 102, 2);
    assert(e && e->wire->size == 18 && !memcmp(e->wire->data + 12, "\0\102\0\2\0\2", 6));
    expect(e, JDNS_PUSH_SEND);
    expect(jdns_push_receive(s, 103, ack, sizeof(ack)), JDNS_PUSH_CANCELLED);
    assert(!jdns_push_unsubscribe(s, 104, 2));
    expect(jdns_push_receive(s, 105, ack, sizeof(ack)), JDNS_PUSH_ABORT);
    jdns_push_delete(s);
}

static void changes(void)
{
    static const unsigned char body[] = {
        3,'o','n','e',4,'t','e','s','t',0, 0,1,0,1, 0,0,0,0, 0,4,1,2,3,4,
        192,16, 0,5,0,1, 0,0,0,1, 0,2,192,20,
        192,16, 0,1,0,1, 255,255,255,255, 0,4,1,2,3,4,
        192,16, 0,1,0,1, 255,255,255,254, 0,0,
        192,16, 0,255,0,1, 255,255,255,254, 0,0,
        192,16, 0,99,0,255, 255,255,255,254, 0,0,
        192,16, 0,1,0,1, 128,0,0,0, 0,0,
        192,16, 0,28,0,1, 0,0,0,0, 0,16, 0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,1
    };
    unsigned char p[16 + sizeof(body)];
    jdns_push_t *s = session();
    jdns_push_event_t *e, *r;
    int i;
    subscribe(s);
    expect(jdns_push_receive(s, 102, ack, sizeof(ack)), JDNS_PUSH_ACCEPTED);
    memcpy(p, prefix, 16);
    p[15] = sizeof(body);
    memcpy(p + 16, body, sizeof(body));
    e = jdns_push_receive(s, 103, p, sizeof(p));
    assert(e && e->kind == JDNS_PUSH_UPDATE && e->count == 6);
    assert(e->changes[0].operation == JDNS_PUSH_ADD && e->changes[0].record->ttl == 0);
    assert(e->changes[1].record->rdlength == 6 && !memcmp(e->changes[1].record->rdata, "\004test\0", 6));
    for(i = 1; i < 6; ++i)
        assert((int)e->changes[i].operation == i - 1);
    r = jdns_push_reconfirm(s, 104, e->changes[1].record);
    assert(r && r->wire->size == 36 && r->wire->data[13] == 67);
    expect(r, JDNS_PUSH_SEND);
    jdns_push_event_delete(e);
    expect(jdns_push_unsubscribe(s, 105, 2), JDNS_PUSH_SEND);
    e = jdns_push_receive(s, 106, p, sizeof(p));
    assert(e && e->count == 0);
    expect(e, JDNS_PUSH_UPDATE);
    jdns_push_delete(s);
}

static void framing(void)
{
    unsigned char p[16383] = {0};
    jdns_push_t *s = session();
    jdns_push_event_t *e;
    memcpy(p, prefix, 16);
    p[1] = 1;
    p[13] = 99;
    p[17] = 3; /* Padding on unknown request. */
    e = jdns_push_receive(s, 101, p, 20);
    assert(e && e->wire->size == 16 && e->wire->data[3] == 11 && e->wire->data[13] == 3);
    expect(e, JDNS_PUSH_SEND);
    p[1] = 0;
    expect(jdns_push_receive(s, 102, p, 16), JDNS_PUSH_ABORT);
    jdns_push_delete(s);
    s = session();
    memcpy(p, prefix, 16);
    p[15] = 11;
    p[17] = 0;
    p[18] = 99;
    p[20] = 1;
    p[28] = 3;
    p[29] = 0x3f;
    p[30] = 0xdf;
    expect(jdns_push_receive(s, 101, p, 16382), JDNS_PUSH_UPDATE);
    p[30]++;
    expect(jdns_push_receive(s, 102, p, 16383), JDNS_PUSH_ABORT);
    jdns_push_delete(s);
    s = session();
    expect(jdns_push_receive(s, 101, prefix, sizeof(prefix)), JDNS_PUSH_ABORT);
    jdns_push_delete(s);
    s = session();
    p[16] = 192;
    p[17] = 16;
    expect(jdns_push_receive(s, 101, p, 27), JDNS_PUSH_ABORT);
    jdns_push_delete(s);
}

static void deadlines_and_cancelled_retry(void)
{
    int wait;
    jdns_push_t *s = jdns_push_new();
    jdns_push_event_t *e;
    unsigned char denied[] = {0,2,0xb0,11, 0,0,0,0,0,0,0,0, 0,2,0,4, 0,0,5,0};
    expect(jdns_push_step(s, 0, &wait), JDNS_PUSH_SEND);
    expect(jdns_push_receive(s, 30001, welcome, sizeof(welcome)), JDNS_PUSH_ABORT);
    jdns_push_delete(s);

    s = session();
    subscribe(s);
    expect(jdns_push_receive(s, 102, ack, sizeof(ack)), JDNS_PUSH_ACCEPTED);
    expect(jdns_push_step(s, 10102, &wait), JDNS_PUSH_SEND);
    assert(!jdns_push_step(s, 10103, &wait) && wait == 9999);
    expect(jdns_push_step(s, 20102, &wait), JDNS_PUSH_ABORT);
    jdns_push_delete(s);

    s = session();
    subscribe(s);
    expect(jdns_push_unsubscribe(s, 102, 2), JDNS_PUSH_SEND);
    e = jdns_push_receive(s, 103, denied, sizeof(denied));
    assert(e && e->retry_ms == 1280 && e->rcode == 11);
    expect(e, JDNS_PUSH_REJECTED);
    assert(!jdns_push_subscribe(s, 104, owner, 1, 1));
    jdns_push_delete(s);
}

static void opaque_and_malformed(void)
{
    static const unsigned char rr[] = {
        3,'o','n','e',4,'t','e','s','t',0, 0,1,255,0, 0,0,0,0, 0,5, 1,2,3,4,5
    };
    unsigned char p[16 + sizeof(rr) + 1];
    jdns_push_event_t *e;
    jdns_push_t *s = session();
    expect(jdns_push_subscribe(s, 101, owner, 1, 255), JDNS_PUSH_SEND);
    expect(jdns_push_receive(s, 102, ack, sizeof(ack)), JDNS_PUSH_ACCEPTED);
    memcpy(p, prefix, sizeof(prefix));
    p[15] = sizeof(rr);
    memcpy(p + 16, rr, sizeof(rr));
    e = jdns_push_receive(s, 103, p, sizeof(p) - 1);
    assert(e && e->count == 1 && !e->changes[0].record->haveKnown);
    assert(e->changes[0].record->rdlength == 5);
    expect(e, JDNS_PUSH_UPDATE);
    p[15]++;
    p[sizeof(p) - 1] = 0;
    expect(jdns_push_receive(s, 104, p, sizeof(p)), JDNS_PUSH_ABORT);
    jdns_push_delete(s);

    s = session();
    subscribe(s);
    expect(jdns_push_receive(s, 102, ack, sizeof(ack)), JDNS_PUSH_ACCEPTED);
    p[15]--;
    memset(p + 30, 255, 4);
    p[33] = 254;
    expect(jdns_push_receive(s, 103, p, sizeof(p) - 1), JDNS_PUSH_ABORT);
    jdns_push_delete(s);
}

int main(void)
{
    deadlines_and_cancelled_retry();
    opaque_and_malformed();
    timers();
    retry_and_cancel();
    changes();
    framing();
    return 0;
}
