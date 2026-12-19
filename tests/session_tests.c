/* Hosted actual-code checks of sessiond's session table and protocol.
 * No kernel session or seat is involved; this is not guest evidence. */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "../apps/session/session.h"

static void protocol(void)
{
    static const char *good[] = {"OKSESS1 CREATE tty=console\n", "OKSESS1 LIST\n", "OKSESS1 ACTIVATE id=1\n",
                                 "OKSESS1 TERMINATE id=4294967295\n", "OKSESS1 CREATED id=7\n", "OKSESS1 OK\n",
                                 "OKSESS1 ERROR code=no-seat-client\n"};
    static const char *bad[] = {"OKSESS1 CREATE tty=\n", "OKSESS1 CREATE tty=a/b\n", "OKSESS1 CREATE tty=../x\n",
                                "OKSESS1 CREATE tty=0123456789abcdef\n", "OKSESS1 LIST \n", "OKSESS1 LISTX\n",
                                "OKSESS1 ACTIVATE id=0\n", "OKSESS1 ACTIVATE id=01\n", "OKSESS1 ACTIVATE id=4294967296\n",
                                "OKSESS1 ACTIVATE\n", "OKSESS1 ERROR code=Bad\n", "OKSESS2 LIST\n", "OKSESS1 LIST",
                                "OKSESS1 CREATE tty=a\tb\n"};
    struct ss_message m;
    char out[SS_LINE + 1];
    for (unsigned i = 0; i < sizeof(good) / sizeof(good[0]); ++i) {
        assert(!ss_parse(good[i], strlen(good[i]), &m));
        size_t size = ss_encode(&m, out, sizeof(out));
        assert(size == strlen(good[i]) && !memcmp(out, good[i], size));
    }
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) assert(ss_parse(bad[i], strlen(bad[i]), &m) < 0);
}

static void table(void)
{
    struct ss_table t;
    ss_init(&t);
    struct ss_session *a = ss_create(&t, 1000, 1000, 50, 50, "pts0");
    assert(a && a->id == 1);
    assert(!ss_create(&t, 1000, 1000, 51, 50, "pts1") && errno == EEXIST); /* one record per kernel session */
    assert(!ss_create(&t, 1000, 1000, 0, 52, "pts1") && errno == EINVAL);
    assert(!ss_create(&t, 1000, 1000, 52, 52, "bad/tty") && errno == EINVAL);
    struct ss_session *b = ss_create(&t, 1000, 1000, 60, 60, "pts1");
    struct ss_session *c = ss_create(&t, 0, 0, 70, 70, "console");
    assert(b && c && ss_count(&t) == 3 && ss_find_sid(&t, 60) == b && ss_find(&t, c->id) == c);
    t.active = b->id;
    /* The uid's runtime directory goes only with its last session. */
    assert(ss_remove(&t, b) == 0 && t.active == 0);
    assert(ss_remove(&t, a) == 1);
    assert(ss_create(&t, 5, 5, 80, 80, "x") && ss_create(&t, 6, 6, 81, 81, "y") && ss_create(&t, 7, 7, 82, 82, "z"));
    assert(!ss_create(&t, 8, 8, 83, 83, "w") && errno == EBUSY);
    assert(ss_find(&t, 0) == 0 && ss_find_sid(&t, 0) == 0);
}

int main(void)
{
    protocol();
    table();
    puts("session table and protocol controls passed");
    return 0;
}
