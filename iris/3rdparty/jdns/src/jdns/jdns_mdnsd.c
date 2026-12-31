/*
 * Copyright (C) 2005       Jeremie Miller
 * Copyright (C) 2005,2006  Justin Karneges
 *
 * Permission is hereby granted, free of charge, to any person obtaining a
 * copy of this software and associated documentation files (the
 * "Software"), to deal in the Software without restriction, including
 * without limitation the rights to use, copy, modify, merge, publish,
 * distribute, sublicense, and/or sell copies of the Software, and to
 * permit persons to whom the Software is furnished to do so, subject to
 * the following conditions:
 *
 * The above copyright notice and this permission notice shall be included
 * in all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS
 * OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
 * IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
 * CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
 * TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
 * SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
 */

#include "jdns_mdnsd.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define QTYPE_A     JDNS_RTYPE_A
#define QTYPE_AAAA  JDNS_RTYPE_AAAA
#define QTYPE_MX    JDNS_RTYPE_MX
#define QTYPE_SRV   JDNS_RTYPE_SRV
#define QTYPE_CNAME JDNS_RTYPE_CNAME
#define QTYPE_PTR   JDNS_RTYPE_PTR
#define QTYPE_TXT   JDNS_RTYPE_TXT
#define QTYPE_HINFO JDNS_RTYPE_HINFO
#define QTYPE_NS    JDNS_RTYPE_NS
#define QTYPE_ANY   JDNS_RTYPE_ANY

// size of query/publish hashes
#define SPRIME 108
// size of cache hash
#define LPRIME 1009
// Do not let an idle session sleep through a wrap of the application's clock.
#define MAX_SLEEP_MS 86400000
#define MAX_RETRY_MS 3600000

// maximum number of items to cache.  if an attacker on the LAN advertises
//   a million services, we don't want to crash our program trying to collect
//   them all.  any dns records received beyond this max are ignored.  this
//   means the attacker would succeed in DoS'ing the multicast dns network,
//   but he wouldn't succeed in running our program out of memory.
#define MAX_CACHE 16384

struct query
{
    char *name;
    int type;
    uint64_t nexttry;  // exponential discovery, separate from cache maintenance
    uint64_t deadline; // earliest discovery/refresh, or zero if invalidated
    uint64_t not_before;
    unsigned int retry_ms;
    int sending;
    int (*answer)(mdnsda, void *);
    void *arg;
    struct query *next, *list;
};

// Limit queued unicast datagrams if the transport is temporarily blocked.
#define MAX_UNICAST 64

struct unicast
{
    int id;
    jdns_address_t *to;
    unsigned short int port;
    jdns_list_t *questions; // legacy replies only
    mdnsdr *records;
    size_t count, start, end; // unicast mDNS responses may span packets
    struct unicast *next;
};

// RFC 6762 section 7.2. Keep only the matching local publications and
// their reply modes. No packet data or peer-supplied record list survives.
#define MAX_DEFERRED 64
#define MAX_DEFERRED_PER_SOURCE 4

struct deferred_record
{
    mdnsdr record; // borrowed until the publication changes or is withdrawn
    int reply;
};

struct deferred
{
    jdns_address_t *source;
    uint64_t due;
    int accepting;
    size_t count;
    struct deferred_record *records;
    struct deferred *next;
};

struct cached
{
    struct mdnsda_struct rr;
    uint64_t received, expires, refresh;
    unsigned int stage;
    int unique;
    struct cached *next, *known_next;
};

struct mdnsdr_struct
{
    struct mdnsda_struct rr;
    uint64_t multicast_ms, probe_due, announce_due;
    // Per-datagram scratch space, separate from the publication queues.
    struct mdnsdr_struct *matched;
    int reply;
    char unique; // 0 shared, 1 pending, 2..4 probing, 5 established
    int announcements;
    void (*pubresult)(int, char *, int, void *);
    void *arg;
    struct mdnsdr_struct *next, *list;
};

struct mdnsd_struct
{
    char shutdown;
    uint64_t next_expiry;
    uint64_t cache_revision;
    struct cached *known; // pending Known-Answer list, borrowed from cache
    struct cached *continuation; // restore this cursor if the write blocks
    struct mytimeval now, sleep, pause;
    uint64_t conflicts[15], probe_not_before;
    unsigned int next_conflict;
    int class, frame;
    struct cached *cache[LPRIME];
    int cache_count;
    struct mdnsdr_struct *published[SPRIME], *probing, *a_now, *a_pause, *a_publish;
    struct unicast *uanswers;
    int unicast_count;
    struct deferred *deferred;
    struct query *queries[SPRIME], *qlist;
    uint64_t (*cb_time_now)(struct mdnsd_struct *dp, void *arg);
    int (*cb_rand_int)(struct mdnsd_struct *dp, void *arg);
    void *cb_arg;
    int port;
};

static uint64_t _tv_ms(struct mytimeval tv)
{
    // Addition to tv_usec in the responder can carry into the next second.
    return tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static void mygettimeofday(mdnsd d, struct mytimeval *tv)
{
    uint64_t msec = d->cb_time_now(d, d->cb_arg);
    tv->tv_sec = msec / 1000;
    tv->tv_usec = (msec % 1000) * 1000;
}

static uint64_t earlier(uint64_t a, uint64_t b)
{
    return a < b ? a : b;
}

void query_free(struct query *q)
{
    jdns_free(q->name);
    jdns_free(q);
}

void mdnsda_content_free(struct mdnsda_struct *rr)
{
    if(rr->name)
        jdns_free(rr->name);
    if(rr->rdata)
        jdns_free(rr->rdata);
    if(rr->rdname)
        jdns_free(rr->rdname);
}

static int _namehash_nocase(const char *s)
{
    const unsigned char *name = (const unsigned char *)s;
    unsigned long h = 0;

    while (*name)
    {
        unsigned long g;
        h = (h << 4) + (unsigned long)jdns_ascii_lower(*name++);
        if ((g = (h & 0xF0000000UL))!=0)
            h ^= (g >> 24);
        h &= ~g;
    }

    return (int)h;
}

// basic linked list and hash primitives
struct query *_q_next(mdnsd d, struct query *q, char *host, int type)
{
    if(q == 0) q = d->queries[_namehash_nocase(host) % SPRIME];
    else q = q->next;
    for(;q != 0; q = q->next)
        if(q->type == type && jdns_domain_cmp((unsigned char *)q->name, (unsigned char *)host))
            return q;
    return 0;
}
struct cached *_c_next(mdnsd d, struct cached *c, char *host, int type)
{
    if(c == 0) c = d->cache[_namehash_nocase(host) % LPRIME];
    else c = c->next;
    for(;c != 0; c = c->next)
        if((type == c->rr.type || type == QTYPE_ANY) && jdns_domain_cmp(c->rr.name, (unsigned char *)host))
            return c;
    return 0;
}
mdnsdr _r_next(mdnsd d, mdnsdr r, char *host, int type)
{
    if(r == 0) r = d->published[_namehash_nocase(host) % SPRIME];
    else r = r->next;
    for(;r != 0; r = r->next)
        if((type == QTYPE_ANY || type == r->rr.type) && jdns_domain_cmp(r->rr.name, (unsigned char *)host))
            return r;
    return 0;
}

int _a_match(const jdns_rr_t *r, mdnsda a)
{
    if(r->type != a->type || !jdns_domain_cmp(r->owner, a->name))
        return 0;
    if(a->rdname && (r->type == QTYPE_SRV || r->type == QTYPE_MX))
        return jdns_domain_cmp(r->data.server->name, a->rdname)
            && r->data.server->priority == a->srv.priority
            && (r->type == QTYPE_MX || (r->data.server->port == a->srv.port
                                       && r->data.server->weight == a->srv.weight));
    if(a->rdname && (r->type == QTYPE_PTR || r->type == QTYPE_NS || r->type == QTYPE_CNAME))
        return jdns_domain_cmp(r->data.name, a->rdname);
    return r->rdlength == a->rdlen
        && (!r->rdlength || (a->rdata && !memcmp(r->rdata, a->rdata, r->rdlength)));
}

// make sure not already on the list, then insert
void _r_push(mdnsdr *list, mdnsdr r)
{
    mdnsdr cur;
    for(cur = *list; cur != 0; cur = cur->list)
        if(cur == r) return;
    r->list = *list;
    *list = r;
}

/* Keep one retry budget per link. A burst of 15 conflicts within ten
 * seconds triggers the additional five-second delay in RFC 6762 §8.1. */
static void note_conflict(mdnsd d)
{
    uint64_t now = _tv_ms(d->now);
    d->conflicts[d->next_conflict] = now + 10000;
    d->next_conflict = (d->next_conflict + 1) % 15;
    if(d->conflicts[d->next_conflict] > now)
        d->probe_not_before = now + 5000;
}

static void restart_probes(mdnsd d, unsigned char *name, uint64_t due)
{
    mdnsdr r;
    if(due < d->probe_not_before)
        due = d->probe_not_before;
    for(r = _r_next(d, NULL, (char *)name, QTYPE_ANY); r; r = _r_next(d, r, (char *)name, QTYPE_ANY))
        if(r->unique && r->unique < 5 && r->probe_due > due)
            due = r->probe_due;
    for(r = _r_next(d, NULL, (char *)name, QTYPE_ANY); r; r = _r_next(d, r, (char *)name, QTYPE_ANY))
    {
        if(r->unique && r->unique < 5)
        {
            r->unique = 1;
            r->probe_due = due;
        }
    }
}

static void _r_unlink(mdnsdr *list, mdnsdr r)
{
    while(*list && *list != r)
        list = &(*list)->list;
    if(*list)
        *list = r->list;
}

static void _r_unschedule(mdnsd d, mdnsdr r)
{
    // A publication has one intrusive list link. Remove it from its old
    // queue before moving it, including when it is not the queue head.
    _r_unlink(&d->probing, r);
    _r_unlink(&d->a_now, r);
    _r_unlink(&d->a_pause, r);
    _r_unlink(&d->a_publish, r);
    r->list = 0;
}

static void _deferred_remove(struct deferred **link)
{
    struct deferred *pending = *link;
    *link = pending->next;
    jdns_address_delete(pending->source);
    jdns_free(pending->records);
    jdns_free(pending);
}

static void _deferred_forget(mdnsd d, mdnsdr r)
{
    struct deferred **link = &d->deferred;
    while(*link)
    {
        struct deferred *pending = *link;
        size_t i;
        for(i = 0; i < pending->count; ++i)
            if(pending->records[i].record == r)
            {
                pending->records[i] = pending->records[--pending->count];
                break;
            }
        if(!pending->count)
            _deferred_remove(link);
        else
            link = &pending->next;
    }
}

void _r_publish(mdnsd d, mdnsdr r)
{
    _deferred_forget(d, r);
    if(r->unique && r->unique < 5)
    {
        // A changed proposal restarts the entire tentative owner group.
        mygettimeofday(d, &d->now);
        restart_probes(d, r->rr.name, _tv_ms(d->now) + (unsigned)d->cb_rand_int(d, d->cb_arg) % 251);
        return;
    }
    _r_unschedule(d, r);
    r->announcements = 0;
    r->announce_due = _tv_ms(d->now);
    _r_push(&d->a_publish,r);
}

// send r out asap
static void _r_send(mdnsd d, mdnsdr r, int delayed)
{
    // removing record
    if(r->rr.ttl == 0)
    {
        _r_unschedule(d, r);
        _r_push(&d->a_now, r);
        return;
    }

    if(r->announcements < 2)
    { // A probe defense can be due before the second announcement.
        r->announce_due = _tv_ms(d->now);
        return;
    }
    if(r->unique || delayed)
    { // A multipacket query has already waited its full 400-500 ms.
        _r_unschedule(d, r);
        _r_push(&d->a_now,r);
        return;
    }
    // Keep the original 20-120 ms deadline when aggregating more answers.
    if(!d->a_pause)
    {
        d->pause = d->now;
        d->pause.tv_usec += (((unsigned)d->cb_rand_int(d, d->cb_arg) % 101) + 20) * 1000;
    }
    _r_unschedule(d, r);
    _r_push(&d->a_pause,r);
}

static void mdnsd_unicast_done(mdnsd d)
{
    struct unicast *u = d->uanswers;
    d->uanswers = u->next;
    --d->unicast_count;
    jdns_list_delete(u->questions);
    jdns_address_delete(u->to);
    jdns_free(u->records);
    jdns_free(u);
}

static void _q_done(mdnsd d, struct query *q)
{
    struct query *cur;
    int i = _namehash_nocase(q->name) % SPRIME;
    d->known = 0;
    if(d->qlist == q) d->qlist = q->list;
    else {
        for(cur=d->qlist;cur->list != q;cur = cur->list);
        cur->list = q->list;
    }
    if(d->queries[i] == q) d->queries[i] = q->next;
    else {
        for(cur=d->queries[i];cur->next != q;cur = cur->next);
        cur->next = q->next;
    }
    query_free(q);
}

void _r_done(mdnsd d, mdnsdr r)
{ // buh-bye, remove from hash and free
    mdnsdr cur = 0;
    struct unicast *u;
    int i = _namehash_nocase((char *)r->rr.name) % SPRIME;
    _deferred_forget(d, r);
    _r_unschedule(d, r);
    for(u = d->uanswers; u; u = u->next)
    {
        size_t n;
        for(n = 0; n < u->count; ++n)
            if(u->records[n] == r)
                u->records[n] = NULL;
    }
    if(d->published[i] == r) d->published[i] = r->next;
    else {
        for(cur=d->published[i];cur && cur->next != r;cur = cur->next);
        if(cur) cur->next = r->next;
    }
    mdnsda_content_free(&r->rr);
    jdns_free(r);
}

// Exact and ANY subscriptions may coexist. Never keep a subscriber pointer
// in the cache: cancelling either query must not detach the other.
static void _q_changed(mdnsd d, struct cached *c, int notify)
{
    struct query *q = d->queries[_namehash_nocase((char *)c->rr.name) % SPRIME];
    while(q)
    {
        struct query *next = q->next;
        if((q->type == c->rr.type || q->type == QTYPE_ANY)
           && jdns_domain_cmp((unsigned char *)q->name, c->rr.name))
        {
            q->deadline = 0;
            if(notify && q->answer(&c->rr, q->arg) == -1)
                _q_done(d, q);
        }
        q = next;
    }
}

void _conflict(mdnsd d, mdnsdr r)
{
    r->pubresult(0, (char *)r->rr.name,r->rr.type,r->arg);
    mdnsd_done(d,r);
}

void _published(mdnsd d, mdnsdr r)
{
    (void)d;
    r->pubresult(1, (char *)r->rr.name,r->rr.type,r->arg);
}

// At most one full sweep when an actual expiry deadline is reached. A
// positive refresh may leave an earlier wake-up, never a late expiry.
void mdnsd_expire(mdnsd d)
{
    int i;
    uint64_t now;
    mygettimeofday(d, &d->now);
    now = _tv_ms(d->now);
    if(now < d->next_expiry || d->shutdown)
        return;

    d->next_expiry = UINT64_MAX;
    for(i = 0; i < LPRIME; ++i)
    {
        struct cached **link = &d->cache[i];
        while(*link)
        {
            struct cached *c = *link;
            if(c->expires <= now)
            {
                *link = c->next;
                --d->cache_count;
                d->known = 0;
                c->rr.ttl = c->rr.real_ttl = 0;
                _q_changed(d, c, 1);
                mdnsda_content_free(&c->rr);
                jdns_free(c);
            }
            else
            {
                d->next_expiry = earlier(d->next_expiry, c->expires);
                link = &c->next;
            }
        }
    }
}

// RFC 6762 section 5.2. Use the original receipt time for every retry so
// scheduler delays do not shift expiry. A stage represents 80/85/90/95%.
static void _c_schedule(mdnsd d, struct cached *c)
{
    if(c->stage < 4)
    {
        unsigned int jitter = (unsigned int)d->cb_rand_int(d, d->cb_arg) % 21;
        c->refresh = c->received + (uint64_t)c->rr.ttl * (800 + 50 * c->stage + jitter);
    }
    else
        c->refresh = UINT64_MAX;
}

uint64_t mdnsd_cache_revision(mdnsd d)
{
    return d->cache_revision;
}

// RFC 6762 sections 10.1 and 10.2. Neither repeated withdrawals nor a
// cache-flush burst should extend an already shorter lifetime.
static void _c_retire(mdnsd d, struct cached *c)
{
    c->expires = earlier(c->expires, _tv_ms(d->now) + 1000);
    if(!c->rr.retired_at)
        c->rr.retired_at = ++d->cache_revision;
    c->refresh = UINT64_MAX;
    d->next_expiry = earlier(d->next_expiry, c->expires);
    _q_changed(d, c, 0);
}

static void _c_refresh(mdnsd d, struct cached *c, const jdns_rr_t *r, int notify)
{
    c->rr.ttl = c->rr.real_ttl = r->ttl;
    c->received = _tv_ms(d->now);
    c->expires = c->received + (uint64_t)r->ttl * 1000;
    c->unique = (r->qclass & 0x8000) != 0;
    c->stage = 0;
    _c_schedule(d, c);
    d->next_expiry = earlier(d->next_expiry, c->expires);
    // Keep the cutoff for the duration of a rescue notification.
    _q_changed(d, c, notify || c->rr.retired_at);
    c->rr.retired_at = 0;
}

static void _cache(mdnsd d, const jdns_rr_t *r)
{
    struct cached *c = 0, *same = 0;
    int i = _namehash_nocase((char *)r->owner) % LPRIME;
    uint64_t now = _tv_ms(d->now);

    while((c = _c_next(d, c, (char *)r->owner, r->type)))
    {
        if(_a_match(r, &c->rr))
            same = c;
        else if(r->ttl > 0 && (r->qclass & 0x8000) && c->received + 1000 < now)
            _c_retire(d, c);
    }

    if(r->ttl <= 0)
    {
        if(same)
            _c_retire(d, same);
        return;
    }

    if(same)
    {
        _c_refresh(d, same, r, 0);
        return;
    }

    if(d->cache_count >= MAX_CACHE)
        return;

    c = (struct cached *)jdns_alloc(sizeof(struct cached));
    memset(c, 0, sizeof(struct cached));
    c->rr.name = (unsigned char *)jdns_strdup((char *)r->owner);
    c->rr.type = r->type;
    c->rr.rdlen = r->rdlength;
    c->rr.rdata = jdns_copy_array(r->rdata, r->rdlength);
    switch(r->type)
    {
    case QTYPE_A:
        c->rr.ip = r->data.address->addr.v4;
        break;
    case QTYPE_NS:
    case QTYPE_CNAME:
    case QTYPE_PTR:
        c->rr.rdname = (unsigned char *)jdns_strdup((const char *)r->data.name);
        break;
    case QTYPE_MX:
    case QTYPE_SRV:
        c->rr.rdname = (unsigned char *)jdns_strdup((const char *)r->data.server->name);
        c->rr.srv.port = r->data.server->port;
        c->rr.srv.weight = r->data.server->weight;
        c->rr.srv.priority = r->data.server->priority;
        break;
    }
    c->next = d->cache[i];
    d->cache[i] = c;
    ++d->cache_count;
    _c_refresh(d, c, r, 1);
}

/*
void _a_copy(struct message *m, mdnsda a)
{ // copy the data bits only
    if(a->rdata) { message_rdata_raw(m, a->rdata, a->rdlen); return; }
    if(a->ip) message_rdata_long(m, a->ip);
    if(a->type == QTYPE_SRV) message_rdata_srv(m, a->srv.priority, a->srv.weight, a->srv.port, a->rdname);
    else if(a->rdname) message_rdata_name(m, a->rdname);
}
*/

void _a_copyq(jdns_list_t *dest, unsigned char *name, unsigned short type, unsigned short class)
{
    jdns_packet_question_t *q = jdns_packet_question_new();
    q->qname = jdns_string_new();
    jdns_string_set_cstr(q->qname, (char *)name);
    q->qtype = type;
    q->qclass = class;
    jdns_list_insert(dest, q, -1);
    jdns_packet_question_delete(q);
}

static jdns_packet_resource_t *publication_resource(unsigned char *name, unsigned short type,
    unsigned short class, unsigned long ttl, mdnsda a)
{
    jdns_packet_resource_t *r = jdns_packet_resource_new();
    r->qname = jdns_string_new();
    jdns_string_set_cstr(r->qname, (char *)name);
    r->qtype = type;
    r->qclass = class;
    r->ttl = ttl;
    if(a->rdata)
        jdns_packet_resource_add_bytes(r, a->rdata, a->rdlen);
    else if(a->ip)
    {
        unsigned long int ip;
        ip = htonl(a->ip);
        jdns_packet_resource_add_bytes(r, (unsigned char *)&ip, 4);
    }
    else if(a->type == QTYPE_SRV || a->type == QTYPE_MX)
    {
        unsigned short priority, weight, port;
        jdns_string_t *name;
        priority = htons(a->srv.priority);
        weight = htons(a->srv.weight);
        port = htons(a->srv.port);
        name = jdns_string_new();
        jdns_string_set_cstr(name, (const char *)a->rdname);
        jdns_packet_resource_add_bytes(r, (unsigned char *)&priority, 2);
        if(a->type == QTYPE_SRV)
        {
            jdns_packet_resource_add_bytes(r, (unsigned char *)&weight, 2);
            jdns_packet_resource_add_bytes(r, (unsigned char *)&port, 2);
        }
        jdns_packet_resource_add_name(r, name);
        jdns_string_delete(name);
    }
    else if(a->rdname)
    {
        jdns_string_t *name;
        name = jdns_string_new();
        jdns_string_set_cstr(name, (const char *)a->rdname);
        jdns_packet_resource_add_name(r, name);
        jdns_string_delete(name);
    }
    return r;
}

void _a_copy(jdns_list_t *dest, unsigned char *name, unsigned short type, unsigned short class, unsigned long int ttl, mdnsda a)
{
    jdns_packet_resource_t *r = publication_resource(name, type, class, ttl, a);
    jdns_list_insert(dest, r, -1);
    jdns_packet_resource_delete(r);
}

// Use uncompressed lengths to budget a burst without serializing each
// growing prefix. Presentation escapes can only make this estimate larger.
static int answer_size(mdnsda a)
{
    int size = (int)strlen((const char *)a->name) + 1 + 10;
    if(a->rdname)
    {
        size += (int)strlen((const char *)a->rdname) + 1;
        if(a->type == QTYPE_SRV) size += 6;
        if(a->type == QTYPE_MX) size += 2;
    }
    else
        size += a->ip ? 4 : a->rdlen;
    return size;
}

// RFC 6762 sections 8.3, 10.2 and 17. Keep large single records intact and
// send them alone. Otherwise emit a consecutive burst, with no TC bit.
static int answer_fits(const jdns_packet_t *m, mdnsda a, int *budget)
{
    int size = answer_size(a);
    if(size > *budget && m->answerRecords->count)
    {
        *budget = 0;
        return 0;
    }
    *budget -= size;
    return 1;
}

static int multicast_answers(mdnsd d, jdns_packet_t *m, mdnsdr list, int announcing, int *budget)
{
    mdnsdr r;
    int count = 0;
    for(r = list; r && *budget > 0; r = r->list)
    {
        unsigned short class;
        if(announcing && r->announce_due > _tv_ms(d->now))
            continue;
        if(!answer_fits(m, &r->rr, budget))
            break;
        class = r->unique ? d->class | 0x8000 : d->class;
        _a_copy(m->answerRecords, r->rr.name, r->rr.type, class, r->rr.ttl, &r->rr);
        ++count;
    }
    return count;
}

static void finish_multicast(mdnsd d, mdnsdr *link, int announcing, uint64_t sent, int *remaining)
{
    // Consume only the prefix that fit, in the same order as multicast_answers.
    // d->now is the construction time, even if the write crossed a deadline.
    while(*link && *remaining)
    {
        mdnsdr r = *link;
        if(announcing && r->announce_due > _tv_ms(d->now))
        {
            link = &r->list;
            continue;
        }
        --*remaining;
        if(announcing && r->announcements < 2)
        {
            // RFC 6762 sections 6 and 8.3: send two announcements a second
            // apart. An intervening probe defense has a 250 ms exemption,
            // but cannot substitute for the second regular announcement.
            if(!r->announcements || sent - r->multicast_ms >= 1000)
                ++r->announcements;
            if(r->announcements < 2)
            {
                r->multicast_ms = sent;
                r->announce_due = sent + 1000;
                link = &r->list;
                continue;
            }
        }
        *link = r->list;
        r->list = NULL;
        r->multicast_ms = sent;
        if(!r->rr.ttl)
            _r_done(d, r);
    }
}

mdnsd mdnsd_new(int qclass, int frame, int port, uint64_t (*time_now)(mdnsd d, void *arg), int (*rand_int)(mdnsd d, void *arg), void *arg)
{
    //int i;
    mdnsd d;
    d = (mdnsd)jdns_alloc(sizeof(struct mdnsd_struct));
    memset(d, 0, sizeof(struct mdnsd_struct));
    d->cb_time_now = time_now;
    d->cb_rand_int = rand_int;
    d->cb_arg = arg;
    mygettimeofday(d, &d->now);
    d->next_expiry = UINT64_MAX;
    d->class = qclass;
    d->frame = frame;
    d->cache_count = 0;
    d->port = port;
    return d;
}

void mdnsd_shutdown(mdnsd d)
{ // shutting down, zero out ttl and push out all records
    int i;
    mdnsdr cur,next;
    while(d->deferred)
        _deferred_remove(&d->deferred);
    d->a_now = d->a_pause = d->a_publish = d->probing = 0;
    for(i=0;i<SPRIME;i++)
        for(cur = d->published[i]; cur != 0;)
        {
            next = cur->next;
            cur->rr.ttl = 0;
            cur->list = d->a_now;
            d->a_now = cur;
            cur = next;
        }
    d->shutdown = 1;
}

void mdnsd_flush(mdnsd d)
{
    // set all querys to 0 tries
    // free whole cache
    // set all mdnsdr to probing
    // reset all answer lists

    (void)d;
}

void mdnsd_free(mdnsd d)
{
    int i;

    while(d->deferred)
        _deferred_remove(&d->deferred);

    // loop through all hashes, free everything
    // free answers if any

    for(i = 0; i < LPRIME; ++i)
    {
        while(d->cache[i])
        {
            struct cached *cur = d->cache[i];
            d->cache[i] = cur->next;
            mdnsda_content_free(&cur->rr);
            jdns_free(cur);
        }
    }

    for(i = 0; i < SPRIME; ++i)
    {
        while(d->published[i])
        {
            struct mdnsdr_struct *cur = d->published[i];
            d->published[i] = cur->next;
            mdnsda_content_free(&cur->rr);
            jdns_free(cur);
        }
    }

    while(d->uanswers)
        mdnsd_unicast_done(d);

    for(i = 0; i < SPRIME; ++i)
    {
        while(d->queries[i])
        {
            struct query *cur = d->queries[i];
            d->queries[i] = cur->next;
            query_free(cur);
        }
    }

    jdns_free(d);
}

/* RFC 6762 section 8.2.1 compares sorted sets. TTL and cache-flush are
 * irrelevant. The expanded RDATA is compared as unsigned octets, including
 * the original spelling of any names inside it. */
struct proposal
{
    unsigned short rrclass, type;
    jdns_string_t *data;
};

static int compare_proposal(const void *left, const void *right)
{
    const struct proposal *a = (const struct proposal *)left;
    const struct proposal *b = (const struct proposal *)right;
    int cmp, length;
    if(a->rrclass != b->rrclass)
        return (int)a->rrclass - b->rrclass;
    if(a->type != b->type)
        return (int)a->type - b->type;
    length = a->data->size < b->data->size ? a->data->size : b->data->size;
    cmp = memcmp(a->data->data, b->data->data, (size_t)length);
    return cmp ? cmp : a->data->size - b->data->size;
}

static int next_proposal(const struct proposal *list, int count, int index)
{
    int next = index + 1;
    while(next < count && !compare_proposal(list + index, list + next))
        ++next;
    return next;
}

static int loses_tiebreak(mdnsd d, const jdns_packet_t *m, const jdns_packet_question_t *q)
{
    char *name = (char *)q->qname->data;
    int local_count = 0, remote_count = 0, i, j, lost = 0;
    struct proposal *local, *remote;
    mdnsdr r;

    for(r = _r_next(d, NULL, name, q->qtype); r; r = _r_next(d, r, name, q->qtype))
        if(r->unique > 1 && r->unique < 5)
            ++local_count;
    if(!local_count)
        return 0;

    local = (struct proposal *)jdns_alloc(sizeof(*local) * local_count);
    remote = (struct proposal *)jdns_alloc(sizeof(*remote) * m->authorityRecords->count);
    local_count = 0;
    for(i = 0; i < m->authorityRecords->count; ++i)
    {
        const jdns_packet_resource_t *rr = m->authorityRecords->item[i];
        struct proposal *item;
        if((q->qtype != QTYPE_ANY && q->qtype != rr->qtype) ||
           ((q->qclass & 0x7fff) != 255 && (rr->qclass & 0x7fff) != d->class) ||
           !jdns_domain_cmp(q->qname->data, rr->qname->data))
            continue;
        item = &remote[remote_count++];
        item->rrclass = rr->qclass & 0x7fff;
        item->type = rr->qtype;
        item->data = jdns_packet_resource_data(rr, m);
        if(!item->data)
            goto done;
    }
    if(!remote_count)
        goto done;
    for(r = _r_next(d, NULL, name, q->qtype); r; r = _r_next(d, r, name, q->qtype))
    {
        struct proposal *item;
        jdns_packet_resource_t *rr;
        if(r->unique <= 1 || r->unique >= 5)
            continue;
        item = &local[local_count++];
        rr = publication_resource(r->rr.name, r->rr.type, d->class, r->rr.ttl, &r->rr);
        item->rrclass = rr->qclass;
        item->type = rr->qtype;
        item->data = jdns_packet_resource_data(rr, NULL);
        jdns_packet_resource_delete(rr);
        if(!item->data)
            goto done;
    }

    qsort(local, local_count, sizeof(*local), compare_proposal);
    qsort(remote, remote_count, sizeof(*remote), compare_proposal);
    for(i = j = 0; i < local_count && j < remote_count;
        i = next_proposal(local, local_count, i), j = next_proposal(remote, remote_count, j))
    {
        int cmp = compare_proposal(local + i, remote + j);
        if(cmp)
        {
            lost = cmp < 0;
            goto done;
        }
    }
    lost = j < remote_count;
done:
    for(i = 0; i < local_count; ++i)
        jdns_string_delete(local[i].data);
    for(i = 0; i < remote_count; ++i)
        jdns_string_delete(remote[i].data);
    jdns_free(local);
    jdns_free(remote);
    return lost;
}

static void simultaneous_probes(mdnsd d, const jdns_packet_t *m)
{
    int i;
    for(i = 0; i < m->questions->count; ++i)
    {
        const jdns_packet_question_t *q = m->questions->item[i];
        int rrclass = q->qclass & 0x7fff;
        if((rrclass == d->class || rrclass == 255) && loses_tiebreak(d, m, q))
        {
            // A stale probe can appear to win. Wait one second and try
            // again. Only a conflicting response ends the publication.
            note_conflict(d);
            restart_probes(d, q->qname->data, _tv_ms(d->now) + 1000);
        }
    }
}

static void check_response_conflict(mdnsd d, const jdns_rr_t *an)
{
    mdnsdr r, next, established = NULL;
    int probing = 0;
    if(!an->ttl)
        return;
    for(r = _r_next(d, NULL, (char *)an->owner, QTYPE_ANY); r;
        r = _r_next(d, r, (char *)an->owner, QTYPE_ANY))
    {
        if(!r->rr.ttl)
            continue;
        if(_a_match(an, &r->rr))
            return;
        if(r->unique > 1 && r->unique < 5)
            probing = 1;
        else if(r->unique == 5 && r->rr.type == an->type)
            established = r;
    }

    // A proposal for ANY claims the name across all types. Ignore answers
    // before our first probe, including while waiting after a lost tie.
    if(probing)
    {
        note_conflict(d);
        for(r = _r_next(d, NULL, (char *)an->owner, QTYPE_ANY); r; r = next)
        {
            next = _r_next(d, r, (char *)an->owner, QTYPE_ANY);
            if(r->unique > 1 && r->unique < 5)
                _conflict(d, r);
        }
    }

    // RFC 6762 section 9: an isolated conflict can be a delayed response.
    // An established record becomes tentative again. Only a conflicting
    // response during the new probe window ends the operation.
    if(established)
    {
        r = established;
        _r_unschedule(d, r);
        r->unique = 1;
        _r_push(&d->probing, r);
        _r_publish(d, r);
        r->pubresult(MDNSD_REPROBING, (char *)r->rr.name, r->rr.type, r->arg);
    }
}

enum { REPLY_QM = 1, REPLY_QU = 2, REPLY_PROBE = 4 };

static int _known_answer(const jdns_response_t *resp, mdnsdr r)
{
    int i;
    // Round up for odd lifetimes (RFC 6762 section 7.1).
    unsigned long half = r->rr.ttl / 2 + r->rr.ttl % 2;
    for(i = 0; i < resp->answerCount; ++i)
    {
        const jdns_rr_t *an = resp->answerRecords[i];
        if(an->ttl > 0 && (unsigned long)an->ttl >= half && _a_match(an, &r->rr))
            return 1;
    }
    return 0;
}

// A null request denotes an mDNS reply whose suppression window is over.
// Legacy requests retain their original question section and transaction ID.
static void _send_answers(mdnsd d, const jdns_packet_t *m, const jdns_address_t *addr,
                          unsigned short port, mdnsdr matched, size_t count)
{
    struct unicast *u = NULL;
    int legacy = m && port != d->port;
    while(matched)
    {
        mdnsdr r = matched;
        int reply = r->reply;
        uint64_t elapsed = _tv_ms(d->now) - r->multicast_ms;
        int multicast = reply & REPLY_QM;
        int unicast = reply & REPLY_QU;
        matched = r->matched;
        r->matched = NULL;
        r->reply = 0;

        // A normal QU can refresh all peers when the last multicast was
        // at least a quarter TTL ago. A QU probe always needs a direct reply.
        if(!legacy && !(reply & REPLY_PROBE) &&
           (!r->announcements || elapsed >= (uint64_t)r->rr.ttl * 250))
            multicast = 1;
        if(multicast && (reply & REPLY_PROBE) && r->announcements && elapsed < 250)
        {
            // A QM probe still needs a defense at the earliest allowed time.
            _r_unschedule(d, r);
            r->announce_due = r->multicast_ms + 250;
            _r_push(&d->a_publish, r);
        }
        else if(multicast && (!r->announcements || (reply & REPLY_PROBE) || elapsed >= 1000))
        {
            _r_send(d, r, !m);
            if(!(reply & REPLY_PROBE))
                unicast = 0;
        }
        if(!unicast || (!u && d->unicast_count >= MAX_UNICAST))
            continue;
        if(!u)
        {
            u = alloc_type(struct unicast);
            u->id = legacy ? m->id : 0;
            u->to = jdns_address_copy(addr);
            u->port = port;
            u->questions = legacy ? jdns_list_copy(m->questions) : NULL;
            u->records = (mdnsdr *)jdns_alloc(count * sizeof(mdnsdr));
            u->count = u->start = u->end = 0;
            u->next = d->uanswers;
            d->uanswers = u;
            ++d->unicast_count;
        }
        u->records[u->count++] = r;
    }
}

static uint64_t _deferred_deadline(mdnsd d)
{
    return _tv_ms(d->now) + 400 + (unsigned int)d->cb_rand_int(d, d->cb_arg) % 101;
}

static void _defer_answers(mdnsd d, const jdns_address_t *addr, mdnsdr matched, size_t count)
{
    int total = 0, from_source = 0;
    struct deferred *item, *pending = NULL;

    // The source address is the only correlation key (RFC 6762 section
    // 15.2). A new question starts a separate list, even at the same IP.
    for(item = d->deferred; item; item = item->next)
    {
        ++total;
        if(jdns_address_cmp(item->source, addr))
        {
            ++from_source;
            item->accepting = 0;
        }
    }
    if(!count)
        return;
    // If the bounded queue is full, leave this query for its normal retry.
    if(total < MAX_DEFERRED && from_source < MAX_DEFERRED_PER_SOURCE)
    {
        pending = alloc_type(struct deferred);
        pending->source = jdns_address_copy(addr);
        pending->due = _deferred_deadline(d);
        pending->accepting = 1;
        pending->records = jdns_alloc(count * sizeof(struct deferred_record));
        pending->count = 0;
        pending->next = d->deferred;
        d->deferred = pending;
    }
    while(matched)
    {
        mdnsdr r = matched;
        matched = r->matched;
        if(pending)
        {
            struct deferred_record *slot = &pending->records[pending->count++];
            slot->record = r;
            slot->reply = r->reply;
        }
        r->matched = NULL;
        r->reply = 0;
    }
}

static void _continue_answers(mdnsd d, const jdns_address_t *addr,
                              const jdns_response_t *resp, int more)
{
    struct deferred **link;
    for(link = &d->deferred; *link; link = &(*link)->next)
    {
        struct deferred *pending = *link;
        size_t i;
        if(!pending->accepting || !jdns_address_cmp(pending->source, addr)
           || pending->due <= _tv_ms(d->now))
            continue;
        for(i = pending->count; i > 0; --i)
            if(_known_answer(resp, pending->records[i - 1].record))
                pending->records[i - 1] = pending->records[--pending->count];
        if(!pending->count)
            _deferred_remove(link);
        // A final packet does not extend the deadline. Keep accepting
        // reordered fragments within the original suppression window.
        else if(more)
        {
            uint64_t due = _deferred_deadline(d);
            if(due > pending->due)
                pending->due = due;
        }
        return;
    }
}

static void _send_deferred(mdnsd d)
{
    struct deferred **link = &d->deferred;
    while(*link)
    {
        struct deferred *pending = *link;
        size_t i;
        mdnsdr matched = NULL;
        if(pending->due > _tv_ms(d->now))
        {
            link = &pending->next;
            continue;
        }
        for(i = 0; i < pending->count; ++i)
        {
            mdnsdr r = pending->records[i].record;
            if(!r->rr.ttl)
                continue;
            r->matched = matched;
            matched = r;
            r->reply = pending->records[i].reply;
        }
        _send_answers(d, NULL, pending->source, d->port, matched, pending->count);
        _deferred_remove(link);
    }
}

static void _answer_questions(mdnsd d, const jdns_packet_t *m, const jdns_response_t *resp,
                              const jdns_address_t *addr, unsigned short port)
{
    mdnsdr matched = NULL;
    size_t count = 0;
    int i, legacy = port != d->port;

    // A name can occur more than once (including overlapping ANY and typed
    // questions). Decide once per record, after considering the whole packet.
    for(i = 0; i < m->questions->count; ++i)
    {
        const jdns_packet_question_t *q = (jdns_packet_question_t *)m->questions->item[i];
        int class = q->qclass & 0x7fff;
        char *name = (char *)q->qname->data;
        mdnsdr r, next;
        if(class != d->class && class != 255)
            continue;

        for(r = _r_next(d, NULL, name, q->qtype); r; r = next)
        {
            int j, probe = 0;
            next = _r_next(d, r, name, q->qtype);
            if(!r->rr.ttl)
                continue;
            if(!legacy)
            {
                for(j = 0; j < resp->authorityCount; ++j)
                {
                    const jdns_rr_t *ns = resp->authorityRecords[j];
                    if(!jdns_domain_cmp(ns->owner, r->rr.name))
                        continue;
                    probe = 1;
                    break;
                }
            }
            if(r->unique && r->unique < 5)
                continue; // tentative data must never be returned, even to legacy clients
            if(!r->reply)
            {
                if(!legacy && _known_answer(resp, r))
                    continue;
                r->matched = matched;
                matched = r;
                ++count;
            }
            r->reply |= (legacy || (q->qclass & 0x8000)) ? REPLY_QU : REPLY_QM;
            if(probe)
                r->reply |= REPLY_PROBE;
        }
    }

    if(!legacy && m->opts.tc && !m->nscount)
        _defer_answers(d, addr, matched, count);
    else
        _send_answers(d, m, addr, port, matched, count);
}

void mdnsd_in(mdnsd d, const jdns_packet_t *m, const jdns_response_t *resp, const jdns_address_t *addr, unsigned short int port)
{
    int i;
    if(d->shutdown) return;

    mdnsd_expire(d);

    if(m->opts.qr == 0)
    {
        if(!m->qdcount)
        {
            if(port == d->port && !m->nscount && resp->answerCount)
                _continue_answers(d, addr, resp, m->opts.tc);
            return;
        }
        if(d->probing && port == d->port && m->authorityRecords->count)
            simultaneous_probes(d, m);
        _answer_questions(d, m, resp, addr, port);
        return;
    }

    for(i=0;i<resp->answerCount;i++)
    { // process each answer, check for a conflict, and cache
        jdns_rr_t *an = resp->answerRecords[i];
        check_response_conflict(d, an);
        _cache(d,an);
    }

    // Conflicts may appear in any resource record section of a response.
    for(i = 0; i < resp->authorityCount; ++i)
        check_response_conflict(d, resp->authorityRecords[i]);
    for(i=0;i<resp->additionalCount;i++)
    {
        jdns_rr_t *an = resp->additionalRecords[i];
        check_response_conflict(d, an);
        _cache(d,an);
    }
}

// Discovery and cache refresh have independent schedules. Only rescan
// records when a matching answer changed or we actually asked the question.
static uint64_t _q_deadline(mdnsd d, struct query *q)
{
    struct cached *c = 0;
    uint64_t refresh = UINT64_MAX;
    int unique = 0;

    if(q->deadline)
        return q->deadline;

    while((c = _c_next(d, c, q->name, q->type)))
    {
        if(c->unique && q->type != QTYPE_ANY)
            unique = 1;
        refresh = earlier(refresh, c->refresh);
    }

    if(unique)
        q->nexttry = UINT64_MAX;
    else if(q->nexttry == UINT64_MAX)
    {
        unsigned int delay = 20 + (unsigned int)d->cb_rand_int(d, d->cb_arg) % 101;
        q->nexttry = _tv_ms(d->now) + delay;
        q->retry_ms = 1000;
    }

    q->deadline = earlier(q->nexttry, refresh);
    if(q->deadline < q->not_before)
        q->deadline = q->not_before;
    return q->deadline;
}

// The Known-Answer TTL is the remaining lifetime, rounded down. Exclude
// answers with less than half their original TTL (RFC 6762 section 7.1).
static unsigned long _c_known_ttl(struct cached *c, uint64_t now)
{
    unsigned long ttl;
    if(c->rr.retired_at || c->expires <= now)
        return 0;
    ttl = (unsigned long)((c->expires - now) / 1000);
    return ttl >= (c->rr.ttl + 1) / 2 ? ttl : 0;
}

static void _q_known(mdnsd d, jdns_packet_t *m, int budget)
{
    while(d->known)
    {
        struct cached *c = d->known;
        struct mdnsda_struct rr = c->rr;
        unsigned long ttl = _c_known_ttl(c, _tv_ms(d->now));
        int size = answer_size(&rr);
        if(rr.rdname)
        {
            // Compression offsets in the received RDATA belong to a different
            // packet. Re-encode embedded names using the outgoing dictionary.
            rr.rdata = 0;
        }

        if(ttl && size <= d->frame - 12)
        {
            if(size > budget)
            {
                // Section 7.2: continue the list in a questionless query.
                m->opts.tc = 1;
                return;
            }
            _a_copy(m->answerRecords, rr.name, rr.type, (unsigned short)d->class, ttl, &rr);
            budget -= size;
        }
        d->known = c->known_next;
    }
}

static int _q_out(mdnsd d, jdns_packet_t *m)
{
    struct query *q;
    uint64_t now = _tv_ms(d->now);
    int budget = d->frame - 12;
    d->continuation = d->known;
    if(d->known)
    {
        _q_known(d, m, budget);
        if(!m->answerRecords->count)
            d->continuation = NULL;
        return m->answerRecords->count;
    }

    // Budget uncompressed wire lengths. Questions that did not fit are
    // still due on the next call and do not advance their retry timers.
    for(q = d->qlist; q; q = q->list)
    {
        q->sending = 0;
        if(_q_deadline(d, q) <= now)
        {
            // Escaped presentation names can be longer than the 255-byte
            // wire maximum. Never defer such a name forever on an empty frame.
            size_t length = strlen(q->name);
            int size = (length < 255 ? (int)length + 1 : 255) + 4;
            if(size <= budget)
            {
                q->sending = 1;
                budget -= size;
            }
        }
    }

    for(q = d->qlist; q; q = q->list)
    {
        struct cached *c = 0;
        struct query *any;
        if(!q->sending)
            continue;

        // A single ANY question already covers the matching exact type.
        any = _q_next(d, 0, q->name, QTYPE_ANY);
        if(any && any != q && any->sending)
            continue;

        _a_copyq(m->questions, (unsigned char *)q->name, (unsigned short)q->type, (unsigned short)d->class);
        while((c = _c_next(d, c, q->name, q->type)))
            if(_c_known_ttl(c, now))
            {
                c->known_next = d->known;
                d->known = c;
            }
    }
    _q_known(d, m, budget);
    return m->questions->count;
}

static void mdnsd_query_result(mdnsd d, const jdns_packet_t *m, int sent)
{
    struct query *q;
    uint64_t now;
    if(!sent)
        d->known = d->continuation;
    d->continuation = NULL;
    if(!sent || !m->questions->count)
        return;

    // Discovery backoff and refresh windows start at the actual send time.
    // An ANY question also advances each exact subscription it covered.
    mygettimeofday(d, &d->now);
    now = _tv_ms(d->now);
    for(q = d->qlist; q; q = q->list)
    {
        struct cached *c = 0;
        if(!q->sending)
            continue;
        if(q->nexttry <= now)
        {
            q->nexttry = now + q->retry_ms;
            q->retry_ms = q->retry_ms * 2 < MAX_RETRY_MS ? q->retry_ms * 2 : MAX_RETRY_MS;
        }
        q->not_before = now + 1000;
        q->deadline = 0;
        while((c = _c_next(d, c, q->name, q->type)))
        {
            if(c->refresh <= now)
            {
                // Skip missed refresh windows rather than sending a burst
                // when an application resumes after a long pause.
                do {
                    ++c->stage;
                    _c_schedule(d, c);
                } while(c->refresh <= now);
                _q_changed(d, c, 0);
            }
        }
    }
}

static int probe_out(mdnsd d, jdns_packet_t *m)
{
    mdnsdr r, next;
    uint64_t now = _tv_ms(d->now);
    for(r = d->probing; r; r = next)
    {
        next = r->list;
        if(r->probe_due > now)
            continue;
        if(r->unique == 4)
        {
            // The last response window closed 250 ms after probe three.
            r->unique = 5;
            _r_publish(d, r);
            _published(d, r);
            continue;
        }

        // One question and every proposed RR for this owner in the same
        // packet. Another owner's retry delay must not affect this name.
        // Ask for a fast unicast defense first. Repeat with QM because
        // another socket sharing port 5353 can receive the unicast reply
        // instead of this one (RFC 6762 sections 5.4, 8.1 and 15.1).
        _a_copyq(m->questions, r->rr.name, QTYPE_ANY,
                 (unsigned short)(d->class | (r->unique == 1 ? 0x8000 : 0)));
        for(next = _r_next(d, NULL, (char *)r->rr.name, QTYPE_ANY); next;
            next = _r_next(d, next, (char *)r->rr.name, QTYPE_ANY))
        {
            if(next->unique && next->unique < 5)
                _a_copy(m->authorityRecords, next->rr.name, next->rr.type, d->class, next->rr.ttl, &next->rr);
        }
        return 1;
    }
    return 0;
}

static void mdnsd_probe_result(mdnsd d, const jdns_packet_t *m, int sent)
{
    const jdns_packet_question_t *q = m->questions->item[0];
    char *name = (char *)q->qname->data;
    mdnsdr r, next;
    mygettimeofday(d, &d->now);
    for(r = _r_next(d, NULL, name, QTYPE_ANY); r; r = next)
    {
        next = _r_next(d, r, name, QTYPE_ANY);
        if(!r->unique || r->unique >= 5)
            continue;
        if(sent)
        {
            ++r->unique;
            r->probe_due = _tv_ms(d->now) + 250;
        }
        else
        {
            // A group that cannot be encoded cannot establish ownership.
            r->pubresult(-1, (char *)r->rr.name, r->rr.type, r->arg);
            mdnsd_done(d, r);
        }
    }
}

void mdnsd_out_result(mdnsd d, const jdns_packet_t *packet, int unicast, int result)
{
    // Failed serialization drops that work to avoid retrying a packet that
    // cannot be encoded. Blocked writes retain it without advancing clocks.
    if(!packet->opts.qr && !packet->authorityRecords->count)
        mdnsd_query_result(d, packet, result != MDNSD_WRITE_BLOCKED);
    else if(result == MDNSD_WRITE_BLOCKED)
        return;
    else if(unicast)
    {
        struct unicast *u = d->uanswers;
        u->start = u->end;
        if(u->start == u->count)
            mdnsd_unicast_done(d);
    }
    else if(!packet->opts.qr)
        mdnsd_probe_result(d, packet, result == MDNSD_WRITE_SENT);
    else
    {
        int remaining = packet->answerRecords->count;
        uint64_t sent = d->cb_time_now(d, d->cb_arg);
        finish_multicast(d, &d->a_now, 0, sent, &remaining);
        finish_multicast(d, &d->a_publish, 1, sent, &remaining);
        if(_tv_ms(d->pause) <= _tv_ms(d->now))
            finish_multicast(d, &d->a_pause, 0, sent, &remaining);
    }
}

int mdnsd_out(mdnsd d, jdns_packet_t **_m, jdns_address_t **addr, unsigned short int *port)
{
    mdnsdr r;
    int ret = 0;
    int budget = d->frame - 12;
    jdns_packet_t *m;

    mdnsd_expire(d);
    _send_deferred(d);
    m = jdns_packet_new();

    // defaults, multicast
    *port = 0; //htons(5353);
    *addr = 0;
    // *ip = 0; //inet_addr("224.0.0.251");
    m->opts.qr = 1;
    m->opts.aa = 1;

    while(d->uanswers)
    {
        struct unicast *u = d->uanswers;
        size_t i;
        for(i = u->start; i < u->count; ++i)
        {
            unsigned short class = d->class;
            unsigned long ttl;
            r = u->records[i];
            if(!r || !r->rr.ttl || (r->unique && r->unique < 5))
                continue; // withdrawn or contested since the request
            if(!u->questions && !answer_fits(m, &r->rr, &budget))
                break;
            ttl = r->rr.ttl;
            if(u->questions)
            {
                if(ttl > 10)
                    ttl = 10;
            }
            else if(r->unique)
                class |= 0x8000;
            _a_copy(m->answerRecords, r->rr.name, r->rr.type, class, ttl, &r->rr);
            ++ret;
        }
        if(ret)
        {
            // Keep the publication references queued until the write
            // succeeds. A blocked response can lose a single member.
            u->end = i;
            *port = u->port;
            *addr = jdns_address_copy(u->to);
            if(u->questions)
            {
                m->id = u->id;
                jdns_list_delete(m->questions);
                m->questions = jdns_list_copy(u->questions);
            }
            goto end;
        }
        mdnsd_unicast_done(d);
    }

    ret += multicast_answers(d, m, d->a_now, 0, &budget);
    ret += multicast_answers(d, m, d->a_publish, 1, &budget);
    if(_tv_ms(d->pause) <= _tv_ms(d->now))
        ret += multicast_answers(d, m, d->a_pause, 0, &budget);
    if(ret || d->shutdown)
        goto end;

    m->opts.qr = 0;
    m->opts.aa = 0;

    if(d->probing)
    {
        if(probe_out(d, m))
        {
            ret = 1;
            goto end;
        }
        // Closing the final probe window can make an announcement due now.
        ret = multicast_answers(d, m, d->a_publish, 1, &budget);
        if(ret)
        {
            m->opts.qr = m->opts.aa = 1;
            goto end;
        }
    }

    ret = _q_out(d, m);

end:
    if(ret)
        *_m = m;
    else
        jdns_packet_delete(m);

    return ret;
}

struct mytimeval *mdnsd_sleep(mdnsd d, int writable)
{
    struct query *q;
    mdnsdr r;
    uint64_t now, wake, delay;

    // Expiry must proceed even if a blocked writer prevented mdnsd_out().
    mdnsd_expire(d);
    now = _tv_ms(d->now);
    wake = earlier(now + MAX_SLEEP_MS, d->next_expiry);
    // A writable notification resumes the sender. While blocked, only
    // cache expiry can make progress without I/O.
    if(writable)
    {
        struct deferred *pending;
        for(pending = d->deferred; pending; pending = pending->next)
            wake = earlier(wake, pending->due);
        if(d->uanswers || d->a_now || d->known) wake = now;
        if(d->a_pause) wake = earlier(wake, _tv_ms(d->pause));
        for(r = d->probing; r; r = r->list)
            wake = earlier(wake, r->probe_due);
        for(r = d->a_publish; r; r = r->list)
            wake = earlier(wake, r->announce_due);
        for(q = d->qlist; q; q = q->list)
            wake = earlier(wake, _q_deadline(d, q));
    }

    delay = wake > now ? wake - now : 0;
    d->sleep.tv_sec = delay / 1000;
    d->sleep.tv_usec = (delay % 1000) * 1000;
    return &d->sleep;
}

void mdnsd_query(mdnsd d, char *host, int type, int (*answer)(mdnsda a, void *arg), void *arg)
{
    struct query *q;
    int i = _namehash_nocase(host) % SPRIME;
    if(!(q = _q_next(d,0,host,type)))
    {
        mdnsda a = 0;
        if(!answer) return;
        q = (struct query *)jdns_alloc(sizeof(struct query));
        memset(q, 0, sizeof(struct query));
        q->name = jdns_strdup(host);
        q->type = type;
        q->next = d->queries[i];
        q->list = d->qlist;
        d->qlist = d->queries[i] = q;
        q->answer = answer;
        q->arg = arg;
        q->nexttry = UINT64_MAX;
        while((a = mdnsd_list(d, host, type, a)))
        {
            if(answer(a, arg) == -1)
            {
                _q_done(d, q);
                return;
            }
        }
        _q_deadline(d, q);
        return;
    }
    if(!answer)
    { // no answer means we don't care anymore
        _q_done(d,q);
        return;
    }
    q->answer = answer;
    q->arg = arg;
}

mdnsda mdnsd_list(mdnsd d, char *host, int type, mdnsda last)
{
    struct cached *c = (struct cached *)last;
    uint64_t now;
    if(!last)
        mygettimeofday(d, &d->now);
    now = _tv_ms(d->now);
    while((c = _c_next(d, c, host, type)))
    {
        if(c->expires > now && !c->rr.retired_at)
        {
            // Round up so a live entry never looks like a goodbye.
            c->rr.real_ttl = (unsigned long)((c->expires - now + 999) / 1000);
            return &c->rr;
        }
    }
    return 0;
}

mdnsdr mdnsd_shared(mdnsd d, char *host, int type, long int ttl)
{
    int i = _namehash_nocase(host) % SPRIME;
    mdnsdr r;
    r = (mdnsdr)jdns_alloc(sizeof(struct mdnsdr_struct));
    memset(r, 0, sizeof(struct mdnsdr_struct));
    r->rr.name = (unsigned char *)jdns_strdup(host);
    r->rr.type = type;
    r->rr.ttl = ttl;
    r->next = d->published[i];
    d->published[i] = r;
    return r;
}

mdnsdr mdnsd_unique(mdnsd d, char *host, int type, long int ttl, void (*pubresult)(int result, char *host, int type, void *arg), void *arg)
{
    mdnsdr r;
    r = mdnsd_shared(d,host,type,ttl);
    r->pubresult = pubresult;
    r->arg = arg;
    r->unique = 1;
    _r_push(&d->probing,r);
    return r;
}

void mdnsd_done(mdnsd d, mdnsdr r)
{
    if(r->unique && r->unique < 5)
    {
        _r_done(d,r);
        return;
    }
    r->rr.ttl = 0;
    _r_send(d, r, 0);
}

void mdnsd_set_raw(mdnsd d, mdnsdr r, char *data, int len)
{
    jdns_free(r->rr.rdname);
    r->rr.rdname = NULL;
    jdns_free(r->rr.rdata);
    r->rr.rdata = jdns_copy_array((unsigned char*)data, len);
    r->rr.rdlen = len;
    _r_publish(d,r);
}

void mdnsd_set_ttl(mdnsdr r, unsigned long ttl)
{
    r->rr.ttl = ttl;
}

void mdnsd_set_host(mdnsd d, mdnsdr r, char *name)
{
    jdns_free(r->rr.rdata);
    r->rr.rdata = NULL;
    r->rr.rdlen = 0;
    jdns_free(r->rr.rdname);
    r->rr.rdname = (unsigned char *)jdns_strdup(name);
    _r_publish(d,r);
}

void mdnsd_set_ip(mdnsd d, mdnsdr r, unsigned long int ip)
{
    r->rr.ip = ip;
    _r_publish(d,r);
}

void mdnsd_set_srv(mdnsd d, mdnsdr r, int priority, int weight, int port, char *name)
{
    r->rr.srv.priority = priority;
    r->rr.srv.weight = weight;
    r->rr.srv.port = port;
    mdnsd_set_host(d,r,name);
}
