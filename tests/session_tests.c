/* Hosted actual-code checks of sessiond's session table and protocol.
 * No kernel session or seat is involved; this is not guest evidence. */
#include "../apps/session/compositor_protocol.h"
#include "../apps/session/session.h"

#include <errno.h>

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void protocol(void)
{
    static const char* good[] = {
        "OKSESS1 CREATE tty=console\n",
        "OKSESS1 LIST\n",
        "OKSESS1 FAULT app=files signal=11\n",
        "OKSESS1 ACTIVATE id=1\n",
        "OKSESS1 TERMINATE id=4294967295\n",
        "OKSESS1 CREATED id=7\n",
        "OKSESS1 OK\n",
        "OKSESS1 ERROR code=no-seat-client\n",
        "OKSESS1 STATE\n",
        "OKSESS1 USERS\n",
        "OKSESS1 APPEARANCE id=4294967295 look=112\n",
        "OKSESS1 APPEARANCE id=1 look=000\n",
        "OKSESS1 LOCK id=1\n",
        "OKSESS1 LOGOUT id=1\n",
        "OKSESS1 SHUTDOWN\n",
        "OKSESS1 REBOOT\n",
        "OKSESS1 WATCH\n"
    };
    static const char* bad[] = {
        "OKSESS1 CREATE tty=\n",
        "OKSESS1 CREATE tty=a/b\n",
        "OKSESS1 CREATE tty=../x\n",
        "OKSESS1 CREATE tty=0123456789abcdef\n",
        "OKSESS1 LIST \n",
        "OKSESS1 FAULT app=/bin/wledit signal=11\n",
        "OKSESS1 FAULT app=editor private signal=11\n",
        "OKSESS1 FAULT app=editor signal=11 title=private\n",
        "OKSESS1 FAULT app=editor signal=012\n",
        "OKSESS1 LISTX\n",
        "OKSESS1 APPEARANCE id=0 look=111\n",
        "OKSESS1 APPEARANCE id=1\n",
        "OKSESS1 APPEARANCE id=1 look=211\n",
        "OKSESS1 APPEARANCE id=1 look=121\n",
        "OKSESS1 APPEARANCE id=1 look=113\n",
        "OKSESS1 APPEARANCE id=1 look=11\n",
        "OKSESS1 APPEARANCE id=1 look=1111\n",
        "OKSESS1 APPEARANCE id=1 look=111 look=000\n",
        "OKSESS1 LOCK id=1 look=111\n",
        "OKSESS1 ACTIVATE id=0\n",
        "OKSESS1 ACTIVATE id=01\n",
        "OKSESS1 ACTIVATE id=4294967296\n",
        "OKSESS1 ACTIVATE\n",
        "OKSESS1 ERROR code=Bad\n",
        "OKSESS2 LIST\n",
        "OKSESS1 LIST",
        "OKSESS1 CREATE tty=a\tb\n"
    };
    struct ss_message m;
    char out[SS_LINE + 1];
    for (unsigned i = 0; i < sizeof(good) / sizeof(good[0]); ++i)
    {
        assert(!ss_parse(good[i], strlen(good[i]), &m));
        size_t size = ss_encode(&m, out, sizeof(out));
        assert(size == strlen(good[i]) && !memcmp(out, good[i], size));
    }
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i)
    {
        assert(ss_parse(bad[i], strlen(bad[i]), &m) < 0);
    }
}

static void secrets(void)
{
    struct ss_message m;
    char line[SS_SECRET_LINE + 64], out[SS_LINE + 1];
    static const char unlock[] = "OKSESS1 UNLOCK id=3 secret=00ff7a\n";
    static const char enroll[] = "OKSESS1 ENROLL user=ada secret=6869\n";
    static const char* bad[] = {
        "OKSESS1 UNLOCK id=3 secret=\n",
        "OKSESS1 UNLOCK id=3 secret=0\n",
        "OKSESS1 UNLOCK id=3\n",
        "OKSESS1 UNLOCK secret=00\n",
        "OKSESS1 UNLOCK id=3 secret=AB\n",
        "OKSESS1 UNLOCK id=3 secret=00 x=1\n",
        "OKSESS1 AUTHENTICATE user=Ada secret=00\n",
        "OKSESS1 AUTHENTICATE user=0a secret=00\n",
        "OKSESS1 AUTHENTICATE user= secret=00\n",
        "OKSESS1 AUTHENTICATE secret=00 user=a\n",
        "OKSESS1 AUTHENTICATE user=a  secret=00\n",
        "OKSESS1 LOCK id=3 secret=00\n",
        "OKSESS1 AUTHENTICATE user=a secret=00 locale=en\n",
        "OKSESS1 ENROLL user=a secret=00 locale=\n",
        "OKSESS1 ENROLL user=a secret=00 locale=fr\n",
        "OKSESS1 ENROLL user=a secret=00 locale=zhx\n",
        "OKSESS1 ENROLL user=a secret=00 locale=zh locale=en\n",
        "OKSESS1 ENROLL user=a locale=zh secret=00\n"
    };
    assert(
        !ss_parse(unlock, strlen(unlock), &m) && m.kind == SS_UNLOCK && m.id == 3 && m.secret_size == 3
        && m.secret[1] == 0xff && m.secret[2] == 0x7a
    );
    assert(!ss_encode(&m, out, sizeof(out))); /* no request with a secret is ever built here */
    assert(
        !ss_parse(enroll, strlen(enroll), &m) && m.kind == SS_ENROLL && !strcmp(m.text, "ada") && m.secret_size == 2
    );
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i)
    {
        assert(ss_parse(bad[i], strlen(bad[i]), &m) < 0);
        for (size_t at = 0; at < sizeof(m); ++at)
        {
            assert(!((const unsigned char*)&m)[at]); /* nothing kept */
        }
    }
    int first = sprintf(line, "OKSESS1 ENROLL_LOGIN user=ada secret=00\n");
    assert(!ss_parse(line, (size_t)first, &m) && m.kind == SS_ENROLL_LOGIN && m.secret_size == 1);
    assert(!m.locale[0]);
    first = sprintf(line, "OKSESS1 ENROLL_LOGIN user=ada secret=00 locale=zh\n");
    assert(!ss_parse(line, (size_t)first, &m) && !strcmp(m.locale, "zh") && m.secret_size == 1);
    assert(!ss_encode(&m, out, sizeof(out)));
    /* The longest secret is SS_SECRET bytes; a line is complete or too long. */
    int head = sprintf(line, "OKSESS1 AUTHENTICATE user=a secret=");
    memset(line + head, 'a', 2 * SS_SECRET + 2);
    line[head + 2 * SS_SECRET] = '\n';
    assert(!ss_parse(line, (size_t)head + 2 * SS_SECRET + 1, &m) && m.secret_size == SS_SECRET);
    line[head + 2 * SS_SECRET] = 'a';
    line[head + 2 * SS_SECRET + 2] = '\n';
    assert(ss_parse(line, (size_t)head + 2 * SS_SECRET + 3, &m) < 0);
    memset(line + head, 'a', sizeof(line) - (size_t)head);
    assert(ss_line(line, 10) == 0 && ss_line(line, SS_LINE) == 0 && ss_line(line, SS_SECRET_LINE - 1) == 0);
    assert(ss_line(line, SS_SECRET_LINE) == -1);
    memset(line, 'a', sizeof(line));
    assert(ss_line(line, SS_LINE - 1) == 0 && ss_line(line, SS_LINE) == -1);
    line[SS_LINE + 5] = '\n';
    assert(ss_line(line, SS_LINE + 6) == -1);
    assert(ss_line("OKSESS1 LIST\nOKSESS1", 20) == 13);
}

static void compositor(void)
{
    struct cp_message m;
    char out[CP_LINE + 1];
    assert(
        cp_encode(CP_START, 4294967295u, 4294967295u, out) <= CP_LINE
        && !strcmp(out, "OKCOMP1 START id=4294967295 uid=4294967295\n")
    );
    cp_encode(CP_GREETER, 9, 72, out);
    assert(!strcmp(out, "OKCOMP1 GREETER uid=72\n"));
    cp_encode(CP_LOCK, 2, 7, out);
    assert(!strcmp(out, "OKCOMP1 LOCK id=2\n"));
    cp_encode(CP_STATUS, 2, 7, out);
    assert(!strcmp(out, "OKCOMP1 STATUS\n"));
#define PARSE(text) cp_parse(text, sizeof(text) - 1, &m)
    assert(!PARSE("OKCOMP1 OK\n") && m.kind == CP_OK && !m.display[0]);
    assert(!PARSE("OKCOMP1 OK display=/run/wayland/session-1\n") && !strcmp(m.display, "/run/wayland/session-1"));
    assert(!PARSE("OKCOMP1 ERROR code=busy\n") && m.kind == CP_ERROR && !strcmp(m.code, "busy"));
    assert(
        !PARSE("OKCOMP1 STATUS active=3 locked=1 greeter=0 sessions=1 ready=1\n") && m.kind == CP_STATUS_REPLY
        && m.active == 3 && m.ready && m.locked == 1 && !m.greeter && m.sessions == 1
    );
    assert(!PARSE("OKCOMP1 EVENT ready id=3\n") && m.kind == CP_READY && m.id == 3);
    assert(!PARSE("OKCOMP1 EVENT idle seconds=600\n") && m.kind == CP_IDLE && m.seconds == 600);
    /* A display outside the compositor's directory would lead a session elsewhere. */
    static const char* bad[] = {
        "OKCOMP1 OK display=/tmp/x\n",
        "OKCOMP1 OK display=/run/wayland/\n",
        "OKCOMP1 OK display=/run/wayland/../x\n",
        "OKCOMP1 OK display=/run/wayland/a/b\n",
        "OKCOMP1 OK \n",
        "OKCOMP1 OKAY\n",
        "OKCOMP1 OK",
        "OKCOMP2 OK\n",
        "OKCOMP1 EVENT ready id=0\n",
        "OKCOMP1 EVENT ready id=01\n",
        "OKCOMP1 EVENT idle seconds=4294967296\n",
        "OKCOMP1 STATUS active=0 locked=2 greeter=0 sessions=0 ready=0\n",
        "OKCOMP1 STATUS active=0 locked=0 greeter=0 sessions=0 ready=1\n",
        "OKCOMP1 STATUS active=1 locked=0 greeter=0 sessions=1 ready=2\n",
        "OKCOMP1 ERROR code=\n",
        "OKCOMP1 OK display=/run/wayland/a b\n",
        "\n"
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i)
    {
        assert(cp_parse(bad[i], strlen(bad[i]), &m) < 0 && m.kind == CP_INVALID);
    }
}

static void graphical(void)
{
    struct ss_table t;
    ss_init(&t);
    uint32_t id = ss_reserve(&t);
    assert(id == 1 && ss_count(&t) == 0);
    struct ss_session* c = ss_create(&t, 0, 0, 40, 40, "console");
    assert(c && c->id == 2 && c->phase == SS_CONSOLE && !ss_find_graphical(&t));
    struct ss_session* g = ss_create_graphical(&t, id, 1000, 1000, 50, "ada");
    assert(
        g && g->id == 1 && g->sid == 50 && g->phase == SS_RUNNING && ss_find_graphical(&t) == g
        && !strcmp(g->name, "ada")
    );
    assert(ss_can_end(g, 1000, 50, 0) && ss_can_end(g, 0, 101, 0));
    assert(!ss_can_end(g, 1000, 51, 0) && !ss_can_end(g, 1001, 50, 0));
    assert(!ss_can_end(g, 72, 90, 1) && ss_can_end(NULL, 72, 90, 1));
    assert(!ss_can_end(NULL, 1000, 50, 0));
    assert(!ss_create_graphical(&t, ss_reserve(&t), 1001, 1001, 60, "bob") && errno == EBUSY);
    assert(!ss_create_graphical(&t, 1, 1001, 1001, 60, "bob") && errno == EINVAL);
    assert(!ss_create(&t, 1000, 1000, 50, 50, "pts0") && errno == EEXIST);
    strcpy(g->look, "111");
    assert(ss_remove(&t, g) == 1 && !ss_find_graphical(&t));
    g = ss_create_graphical(&t, 8, 1001, 1001, 60, "bob");
    assert(g && !g->look[0]);
    assert(!ss_create_graphical(&t, 9, 1001, 1001, 60, "Bob") && errno == EINVAL);
}

static void table(void)
{
    struct ss_table t;
    ss_init(&t);
    struct ss_session* a = ss_create(&t, 1000, 1000, 50, 50, "pts0");
    assert(a && a->id == 1);
    assert(!ss_create(&t, 1000, 1000, 51, 50, "pts1") && errno == EEXIST); /* one record per kernel session */
    assert(!ss_create(&t, 1000, 1000, 0, 52, "pts1") && errno == EINVAL);
    assert(!ss_create(&t, 1000, 1000, 52, 52, "bad/tty") && errno == EINVAL);
    struct ss_session* b = ss_create(&t, 1000, 1000, 60, 60, "pts1");
    struct ss_session* c = ss_create(&t, 0, 0, 70, 70, "console");
    assert(b && c && ss_count(&t) == 3 && ss_find_sid(&t, 60) == b && ss_find(&t, c->id) == c);
    assert(!ss_create(&t, 1000, 1000, 61, 61, "pts2") && errno == EBUSY);
    /* The uid's runtime directory goes only with its last session. */
    assert(ss_remove(&t, b) == 0 && !ss_find(&t, 2));
    assert(ss_remove(&t, a) == 1);
    assert(ss_create(&t, 5, 5, 80, 80, "x") && ss_create(&t, 6, 6, 81, 81, "y") && ss_create(&t, 7, 7, 82, 82, "z"));
    for (int32_t sid = 90; ss_count(&t) < SS_SESSIONS - 1; ++sid)
    {
        assert(ss_create(&t, sid, sid, sid, sid, "f"));
    }
    assert(!ss_create(&t, 8, 8, 83, 83, "w") && errno == EBUSY);
    assert(ss_create_graphical(&t, ss_reserve(&t), 1000, 1000, 120, "ada"));
    assert(ss_count(&t) == SS_SESSIONS);
    assert(ss_find(&t, 0) == 0 && ss_find_sid(&t, 0) == 0);
}

int main(void)
{
    protocol();
    secrets();
    compositor();
    graphical();
    table();
    puts("session table and protocol controls passed");
    return 0;
}
