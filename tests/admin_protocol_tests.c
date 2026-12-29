/* scope=model: the lines and strings between admin and admind. */
#include "../apps/admind/protocol.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int refused(const char* line, size_t size)
{
    struct ad_message m;
    memset(&m, 0xa5, sizeof(m));
    if (ad_parse(line, size, &m) == 0)
    {
        return 0;
    }
    /* Nothing of a refused line is left, a secret least of all. */
    const struct ad_message empty = {0};
    return !memcmp(&m, &empty, sizeof(m));
}

static void lines(void)
{
    static const char* const good[] = {
        "OKADMIN1 AUTH secret=6869\n",
        "OKADMIN1 CONTROL secret=6869 OKT1 ZONE -300\n",
        "OKADMIN1 CONTROL secret=- OKN1 DHCP\n",
        "OKADMIN1 PASSWD current=00 new=207e\n",
        "OKADMIN1 RESET name=ann new=61\n",
        "OKADMIN1 RUN tty=0 bytes=1\n",
        "OKADMIN1 RUN tty=9999 bytes=32768\n",
        "OKADMIN1 OK\n",
        "OKADMIN1 DISKS\n",
        "OKADMIN1 ERROR code=denied\n",
        "OKADMIN1 EXIT status=0\n",
        "OKADMIN1 EXIT status=255\n",
    };
    static const char* const bad[] = {
        "",
        "\n",
        "OKADMIN1 \n",
        "OKADMIN1 OK",
        "OKADMIN1 CONTROL secret=1 OKT1 SYNC\n",
        "OKADMIN1 CONTROL secret=- \n",
        "OKADMIN1 CONTROL secret=78 OKT1 SYNC\nOKN1 DHCP\n",
        "OKADMIN1 OK \n",
        "OKADMIN2 OK\n",
        "OKADMIN1 NOPE\n",
        "OKADMIN1 DISKS uid=0\n",
        "OKADMIN1 PASSWD current= new=41\n",
        "OKADMIN1 PASSWD current=61 new=\n",
        "OKADMIN1 PASSWD current=61 new=6X\n",
        "OKADMIN1 PASSWD current=61 new=62 uid=0\n",
        "OKADMIN1 PASSWD current=61 name=ann new=62\n",
        "OKADMIN1 RESET name= new=61\n",
        "OKADMIN1 RESET name=two words new=61\n",
        "OKADMIN1 RESET name=abcdefghijklmnopqrstuvwxyz123456 new=61\n",
        "OKADMIN1 AUTH secret=\n",
        "OKADMIN1 AUTH secret=6\n",
        "OKADMIN1 AUTH secret=6G\n",
        "OKADMIN1 AUTH secret=AA\n",
        "OKADMIN1 AUTH secret=68 69\n",
        "OKADMIN1 RUN tty=1\n",
        "OKADMIN1 RUN tty= bytes=1\n",
        "OKADMIN1 RUN tty=01 bytes=1\n",
        "OKADMIN1 RUN tty=10000 bytes=1\n",
        "OKADMIN1 RUN tty=-1 bytes=1\n",
        "OKADMIN1 RUN tty=1 bytes=\n",
        "OKADMIN1 RUN tty=1 bytes=0\n",
        "OKADMIN1 RUN tty=1 bytes=32769\n",
        "OKADMIN1 RUN tty=1 bytes=4294967297\n",
        "OKADMIN1 RUN tty=1 bytes=1 \n",
        "OKADMIN1 ERROR code=\n",
        "OKADMIN1 ERROR code=Denied\n",
        "OKADMIN1 ERROR code=sixteen-letters-\n",
        "OKADMIN1 EXIT status=\n",
        "OKADMIN1 EXIT status=256\n",
        "OKADMIN1 EXIT status=007\n",
    };
    struct ad_message m;
    char out[AD_LINE];
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); ++i)
    {
        assert(!ad_parse(good[i], strlen(good[i]), &m));
        assert(ad_encode(&m, out) == strlen(good[i]) && !memcmp(out, good[i], strlen(good[i])));
        for (size_t cut = 0; cut < strlen(good[i]); ++cut)
        {
            assert(refused(good[i], cut));
        }
    }
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i)
    {
        assert(refused(bad[i], strlen(bad[i])));
    }
    assert(refused("OKADMIN1 ERROR code=a\0b\n", 24));

    /* Every byte of the longest secret, and one byte more. */
    memset(&m, 0, sizeof(m));
    m.kind = AD_AUTH;
    m.secret_size = AD_SECRET;
    for (unsigned i = 0; i < AD_SECRET; ++i)
    {
        m.secret[i] = (unsigned char)(i * 2 + 1);
    }
    const size_t size = ad_encode(&m, out);
    struct ad_message back;
    assert(size && size <= AD_LINE && !ad_parse(out, size, &back) && !memcmp(&m, &back, sizeof(m)));
    char longer[AD_LINE + 8];
    memcpy(longer, out, size - 1);
    memcpy(longer + size - 1, "00\n", 3);
    assert(refused(longer, size + 2));

    m.kind = AD_PASSWD;
    m.current_size = AD_SECRET;
    memset(m.current, 'x', AD_SECRET);
    const size_t both = ad_encode(&m, out);
    assert(both && both <= AD_LINE && !ad_parse(out, both, &back) && !memcmp(&m, &back, sizeof(m)));
    memcpy(longer, out, both - 1);
    memcpy(longer + both - 1, "00\n", 3);
    assert(refused(longer, both + 2));
    m.current_size = AD_SECRET + 1;
    assert(!ad_encode(&m, out));
    m.current_size = 0;
    assert(!ad_encode(&m, out));
    m.kind = AD_AUTH;
    m.secret_size = 0;
    assert(!ad_encode(&m, out));
    m.secret_size = AD_SECRET + 1;
    assert(!ad_encode(&m, out));
    m.kind = AD_INVALID;
    assert(!ad_encode(&m, out));
    m.kind = AD_ERROR;
    memset(m.code, 'a', sizeof(m.code));
    assert(!ad_encode(&m, out));
}

static int strings_of(const char* text, size_t size, char* strings[AD_STRINGS + 1])
{
    static char bytes[AD_BYTES];
    memcpy(bytes, text, size);
    return ad_strings(bytes, size, strings);
}

#define STRINGS(text) strings_of(text, sizeof(text), strings)

static void commands(void)
{
    char* strings[AD_STRINGS + 1];
    assert(STRINGS("/home/ann\0xterm-256color\0pkg\0install\0") == 5);
    assert(!strcmp(strings[AD_DIRECTORY], "/home/ann") && !strcmp(strings[AD_TERM], "xterm-256color"));
    assert(!strcmp(strings[AD_COMMAND], "pkg") && !strcmp(strings[4], "") && !strings[5]);
    assert(STRINGS("/\0") == 2 && !strings[AD_COMMAND]); /* a shell, no terminal type */
    assert(STRINGS("/") < 0);                            /* no type at all */
    assert(STRINGS("home\0") < 0);
    assert(STRINGS("\0") < 0);
    assert(STRINGS("/\0vt100\0") < 0); /* an empty command */
    assert(STRINGS("/\0../x") < 0);
    assert(STRINGS("/\0a b") < 0);
    assert(STRINGS("/\0aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa") == 2);
    assert(STRINGS("/\0aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa") < 0);
    assert(strings_of("/\0\0ls", 5, strings) < 0); /* no final NUL */
    assert(strings_of("", 0, strings) < 0);

    static char many[(AD_STRINGS + 1) * 2 + 1];
    size_t size = 0;
    many[size++] = '/';
    many[size++] = 0;
    many[size++] = 0;
    for (int i = AD_COMMAND; i < AD_STRINGS; ++i)
    {
        many[size++] = 'a';
        many[size++] = 0;
    }
    assert(strings_of(many, size, strings) == AD_STRINGS && !strings[AD_STRINGS]);
    many[size++] = 'a';
    many[size++] = 0;
    assert(strings_of(many, size, strings) < 0);
}

int main(void)
{
    lines();
    commands();
    puts("OK admin protocol scope=model");
    return 0;
}
