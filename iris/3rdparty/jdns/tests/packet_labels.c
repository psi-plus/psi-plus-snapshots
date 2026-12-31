/* SPDX-License-Identifier: MIT */
#include "jdns_p.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <string.h>

static void check_label(unsigned char prefix, int valid)
{
    unsigned char data[] = {
        0, 1, 1, 0, 0, 2, 0, 0, 0, 0, 0, 0,
        3, 'f', 'o', 'o', 3, 'c', 'o', 'm', 0, 0, 1, 0, 1,
        0, 12, 0, 1, 0, 1
    };
    jdns_packet_t *packet = NULL;
    data[25] = prefix;
    assert(jdns_packet_import(&packet, data, sizeof(data)));
    assert(packet->fully_parsed == valid);
    assert(packet->qdcount == 2);
    assert(packet->questions->count == 1 + valid);
    if(valid) {
        const jdns_packet_question_t *q = packet->questions->item[1];
        assert(q->qname->size == 8 && !memcmp(q->qname->data, "foo.com.", 8));
    }
    jdns_packet_delete(packet);

    packet = NULL;
    assert(jdns_packet_import_complete(&packet, data, sizeof(data)) == valid);
    jdns_packet_delete(packet);
}

static void check_query_names(void)
{
    unsigned char escaped[300];
    int i;
    jdns_string_t *name;
    assert(jdns_domain_cmp((const unsigned char *)"Host.I.", (const unsigned char *)"hOST.i."));
    assert(!jdns_domain_cmp((const unsigned char *)"\xc4.", (const unsigned char *)"\xe4."));
    assert(!jdns_domain_cmp((const unsigned char *)"a.", (const unsigned char *)"a.b."));
    name = jdns_packet_query_name((const unsigned char *)"\\065\\.b\\.");
    assert(name && !strcmp((const char *)name->data, "A\\.b\\.."));
    jdns_string_delete(name);
    for(i = 0; i < 63; ++i)
        memcpy(escaped + 4 * i, "\\001", 4);
    strcpy((char *)escaped + 252, ".example.");
    name = jdns_packet_query_name(escaped);
    assert(name && !strcmp((const char *)name->data, (const char *)escaped));
    jdns_string_delete(name);
    memset(escaped, 'x', sizeof(escaped));
    escaped[63] = escaped[127] = escaped[191] = '.';
    escaped[253] = 0;
    name = jdns_packet_query_name(escaped);
    assert(name && name->size == 254);
    jdns_string_delete(name);
    escaped[253] = 'x';
    escaped[254] = 0;
    assert(!jdns_packet_query_name(escaped));
    assert(!jdns_packet_query_name((const unsigned char *)"a..b."));
}

int main(void)
{
    check_query_names();
    check_label(0x40, 0);
    check_label(0x80, 0);
    check_label(0xc0, 1);
    return 0;
}
