/*
 * Host-side tests for the pure DSH status packet parser.
 * Build: cc -std=c11 -I firmware/hub/components/dsh_status/include \
 *          tests/test_dsh_status_wire.c \
 *          firmware/hub/components/dsh_status/src/dsh_status_wire.c -o tmp/test_dsh_status_wire
 */
#include "dsh_status_wire.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_working_packet(void)
{
    dsh_status_wire_t p;
    memset(&p, 0, sizeof(p));
    assert(dsh_status_wire_parse(
        "{\"t\":\"dsh_status\",\"v\":1,\"working\":true,\"active\":2,\"live\":4,\"seq\":42}", &p));
    assert(p.working == true);
    assert(p.active == 2);
    assert(p.live == 4);
    assert(p.seq == 42);
}

static void test_idle_packet(void)
{
    dsh_status_wire_t p;
    memset(&p, 0, sizeof(p));
    assert(dsh_status_wire_parse(
        "{\"t\":\"dsh_status\",\"v\":1,\"working\":false,\"active\":0,\"live\":3,\"seq\":7}", &p));
    assert(p.working == false);
    assert(p.active == 0);
    assert(p.live == 3);
    assert(p.seq == 7);
}

static void test_whitespace_and_unknown_fields(void)
{
    dsh_status_wire_t p;
    memset(&p, 0, sizeof(p));
    assert(dsh_status_wire_parse(
        " \t{ \"t\" : \"dsh_status\" , \"v\" : 1 , \"extra\":false,"
        " \"working\" : true , \"active\" : 1 , \"live\" : 1 , \"seq\" : 9 }\r\n", &p));
    assert(p.working && p.active == 1 && p.live == 1 && p.seq == 9);
}

static void test_rejects_bad_packets(void)
{
    dsh_status_wire_t p;

    assert(!dsh_status_wire_parse(NULL, &p));
    assert(!dsh_status_wire_parse("", &p));
    assert(!dsh_status_wire_parse("[]", &p));
    assert(!dsh_status_wire_parse("{\"t\":\"dsh_query\",\"v\":1}", &p));
    assert(!dsh_status_wire_parse(
        "{\"t\":\"dsh_status\",\"v\":2,\"working\":false,\"active\":0,\"live\":0}", &p));
    assert(!dsh_status_wire_parse(
        "{\"t\":\"dsh_status\",\"v\":1,\"working\":\"true\",\"active\":1,\"live\":1}", &p));
    assert(!dsh_status_wire_parse(
        "{\"t\":\"dsh_status\",\"v\":1,\"working\":true,\"active\":256,\"live\":1}", &p));
    assert(!dsh_status_wire_parse(
        "{\"t\":\"dsh_status\",\"v\":1,\"working\":true,\"active\":1,\"live\":1,\"seq\":-1}", &p));
    assert(!dsh_status_wire_parse(
        "{\"t\":\"dsh_status\",\"v\":1,\"working\":true,\"active\":1,\"live\":1}junk", &p));
    assert(!dsh_status_wire_parse("{\"t\":\"dsh_status\",\"v\":1}not-json", &p));
}

static void test_working_is_consistent_with_active(void)
{
    dsh_status_wire_t p;
    memset(&p, 0, sizeof(p));
    assert(dsh_status_wire_parse(
        "{\"t\":\"dsh_status\",\"v\":1,\"working\":false,\"active\":1,\"live\":1}", &p));
    assert(p.working == true); /* count wins over contradictory boolean */
    assert(p.seq == 0);        /* seq is optional for forward compatibility */
}

int main(void)
{
    test_working_packet();
    test_idle_packet();
    test_whitespace_and_unknown_fields();
    test_rejects_bad_packets();
    test_working_is_consistent_with_active();
    puts("dsh_status wire tests: OK");
    return 0;
}
