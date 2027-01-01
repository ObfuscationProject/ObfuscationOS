#define _GNU_SOURCE
#include "../../apps/gui/packages/packages.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int offline, server, uid, killed, busy, limited;
static size_t room;

int __wrap_connect(int fd, const struct sockaddr* address, socklen_t length)
{
    assert(length == sizeof(struct sockaddr_un) && !strcmp(((const struct sockaddr_un*)address)->sun_path, AD_PATH));
    if (offline)
    {
        errno = ECONNREFUSED;
        return -1;
    }
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    assert(dup2(pair[0], fd) == fd);
    close(pair[0]);
    server = pair[1];
    return 0;
}

ssize_t __wrap_send(int fd, const void* data, size_t size, int flags)
{
    assert(flags == MSG_NOSIGNAL);
    if (busy)
    {
        const char reply[] = "OKADMIN1 ERROR code=busy\n";
        assert(write(server, reply, sizeof(reply) - 1) == sizeof(reply) - 1);
        errno = EPIPE;
        return -1;
    }
    if (limited)
    {
        if (!room)
        {
            errno = EAGAIN;
            return -1;
        }
        if (size > room)
        {
            size = room;
        }
        room -= size;
    }
    return write(fd, data, size);
}

ssize_t __wrap_recv(int fd, void* data, size_t size, int flags)
{
    assert(!flags);
    return read(fd, data, size);
}

int __wrap_getsockopt(int fd, int level, int option, void* data, socklen_t* length)
{
    (void)fd;
    assert(level == SOL_SOCKET && option == SO_PEERCRED && *length == sizeof(struct ucred));
    ((struct ucred*)data)->uid = uid;
    return 0;
}

static const char installed[] = "OK_PKG_ITEM kind=installed name=tool version=1 token=tool=1 size=10 download=0 "
                                "entries=3 summary=4120746f6f6c license=4d4954";
static const char update[] = "OK_PKG_ITEM kind=upgrade name=tool version=2 token=tool=1:1:abc size=400 download=400 "
                             "entries=0 summary=- license=-";
static const char next[] =
    "OK_PKG_ITEM kind=upgrade name=edit version=3 token=edit=2:0:def size=200 download=0 entries=3 summary=- license=-";
static const char available[] = "OK_PKG_ITEM kind=install name=hello version=1 token=hello=-:0:xyz size=123 download=0 "
                                "entries=2 summary=- license=-";
static const char end[] = "OK_PKG_END state=complete";

int __wrap_execv(const char* path, char* const* argv)
{
    assert(!strcmp(path, "/bin/pkg") && !strcmp(argv[1], "--records") && !strcmp(argv[2], "catalog") && !argv[3]);
    dprintf(1, "%s\n%s\n", installed, end);
    if (killed)
    {
        raise(SIGKILL);
    }
    _exit(0);
}

static void record(struct packages* p, const char* line)
{
    packages_record(p, line, strlen(line));
}

static void key(struct packages* p, unsigned code)
{
    gui_key k;
    gui_key_translate(code, 0, 1, &k);
    packages_key(p, &k);
}

static void click(struct packages* p, gui_widget* w)
{
    assert(w->visible && !w->disabled);
    packages_button(p, w->x + 5, w->y + 5, 0x110, 1);
    packages_button(p, w->x + 5, w->y + 5, 0x110, 0);
}

static void wiped(struct packages* p)
{
    gui_secret empty = {0};
    assert(!memcmp(&p->password, &empty, sizeof(empty)));
}

static void send_text(int fd, const char* text)
{
    assert(write(fd, text, strlen(text)) == (ssize_t)strlen(text));
}

static void changes(struct packages* p)
{
    struct pkg_job job = {.fd = -1, .master = -1, .slave = -1};
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        click(p, p->all);
        assert(p->page == REVIEW && p->total == 2 && p->download == 400 && p->space == 1000);
        assert(gui_focused(&p->ui) == p->cancel);
        key(p, 15);
        key(p, 28);
        assert(p->page == PASSWORD);
        key(p, 30);
        key(p, 48);
        key(p, 28);
        assert(p->submit);
        p->submit = 0;
        uid = attempt == 0;
        assert(pkg_auth(&job, &p->password) == (uid ? -1 : 0));
        wiped(p);
        packages_page(p, AUTHORIZING);
        char buf[AD_LINE];
        struct ad_message m;
        ssize_t size = read(server, buf, sizeof(buf));
        if (uid)
        {
            assert(size < 0 && errno == EAGAIN);
        }
        else
        {
            assert(size > 0 && !ad_parse(buf, (size_t)size, &m) && m.kind == AD_AUTH);
            assert(m.secret_size == 2 && !memcmp(m.secret, "ab", 2));
            send_text(server, "OKADMIN");
            assert(!pkg_poll(&job, p, packages_record, p) && job.master == -1);
            if (attempt == 1)
            {
                send_text(server, "1 ERROR code=denied\n");
                assert(pkg_poll(&job, p, packages_record, p) < 0 && p->error && job.master == -1);
            }
            else
            {
                send_text(server, "1 OK\n");
                assert(!pkg_poll(&job, p, packages_record, p) && p->page == CHANGING);
                size = read(server, buf, sizeof(buf));
                assert(size > 0);
                char* lf = memchr(buf, '\n', size);
                assert(lf && !ad_parse(buf, (size_t)(lf - buf + 1), &m) && m.kind == AD_RUN);
                assert(lf + 1 + m.bytes == buf + size);
                char* args[AD_STRINGS + 1];
                assert(ad_strings(lf + 1, m.bytes, args) == 8);
                assert(!strcmp(args[2], "/bin/pkg") && !strcmp(args[3], "--records") && !strcmp(args[4], "apply"));
                assert(
                    !strcmp(args[5], "upgrade") && !strcmp(args[6], "tool=1:1:abc") && !strcmp(args[7], "edit=2:0:def")
                );
                record(p, "OK_PKG op=recover action=back txn=switch name=test version=1");
                assert(!p->done);
                send_text(job.slave, "noise\r\nOK_PKG_PROG");
                assert(!pkg_poll(&job, p, packages_record, p));
                send_text(job.slave, "RESS phase=download name=tool\r\nOK_PKG op=upgrade name=tool\n");
                assert(!pkg_poll(&job, p, packages_record, p) && p->done == 1 && !strcmp(p->active, "tool"));
                packages_close(p);
                assert(!p->quit && p->page == CLOSING);
                key(p, 1);
                assert(!p->closing && p->page == CHANGING);
                click(p, p->cancel);
                assert(!pkg_poll(&job, p, packages_record, p));
                assert(read(job.slave, buf, 1) == 1 && buf[0] == 'q');
                /* Output can end before the service reports a killed command. */
                int pipefd[2];
                assert(!pipe(pipefd));
                close(pipefd[1]);
                close(job.master);
                job.master = pipefd[0];
                assert(!pkg_poll(&job, p, packages_record, p));
                packages_close(p);
                click(p, p->accept);
                send_text(server, "OKADMIN1 EXIT status=137\n");
                assert(pkg_poll(&job, p, packages_record, p) == -1);
                packages_finish(p, 1);
                assert(p->result && !p->quit && p->reload);
            }
        }
        close(server);
        pkg_dispose(&job);
        if (attempt < 2)
        {
            packages_page(p, BROWSE);
        }
    }
    for (killed = 0; killed < 2; ++killed)
    {
        assert(!pkg_read(&job));
        int status = 0;
        for (int i = 0; !status && i < 1000; ++i)
        {
            status = pkg_poll(&job, p, packages_record, p);
            usleep(1000);
        }
        assert(status == (killed ? -1 : 1));
        packages_finish(p, status < 0);
        assert(p->page == BROWSE && p->count == !killed);
        pkg_dispose(&job);
        key(p, 63);
    }
}

static void protocol(struct packages* p, gui_canvas* canvas, int zh)
{
    struct pkg_job job = {.fd = -1, .master = -1, .slave = -1};
    record(p, "OK_PKG_ERROR reason=recover");
    packages_finish(p, 1);
    assert(!p->count && p->repair->visible);
    for (busy = 1; busy >= 0; --busy)
    {
        click(p, p->repair);
        assert(p->page == REVIEW && p->total == 1);
        packages_draw(p, canvas);
        click(p, p->accept);
        key(p, 30);
        key(p, 28);
        assert(p->submit);
        p->submit = 0;
        assert(!pkg_auth(&job, &p->password));
        wiped(p);
        packages_page(p, AUTHORIZING);
        if (busy)
        {
            assert(pkg_poll(&job, p, packages_record, p) < 0 && p->error && strstr(p->error, zh ? "正忙" : "busy"));
            packages_page(p, BROWSE);
        }
        else
        {
            char buf[AD_LINE];
            struct ad_message m;
            ssize_t size = read(server, buf, sizeof(buf));
            assert(size > 0 && !ad_parse(buf, (size_t)size, &m) && m.kind == AD_AUTH);
            send_text(server, "OKADMIN1 OK\n");
            assert(!pkg_poll(&job, p, packages_record, p) && p->page == CHANGING && !p->cancel->visible);
            size = read(server, buf, sizeof(buf));
            static const char args[] = "/\0\0/bin/pkg\0--records\0recover";
            assert(size > (ssize_t)sizeof(args) && !memcmp(buf + size - sizeof(args), args, sizeof(args)));
            record(p, "OK_PKG op=recover state=clean");
            assert(p->done == 1);
            packages_finish(p, 0);
        }
        close(server);
        pkg_dispose(&job);
    }
    busy = 0;
    for (int i = 0; i < 128; ++i)
    {
        record(p, update);
        snprintf(p->items[i].token, sizeof(p->items[i].token), "tool%03d=1:1:%0115d", i, i);
    }
    record(p, end);
    packages_finish(p, 0);
    assert(!p->repair->visible);
    for (int fail = 1; fail >= 0; --fail)
    {
        click(p, p->all);
        int pair[2];
        assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
        job.fd = pair[0];
        send_text(pair[1], "OKADMIN1 OK\n");
        packages_page(p, AUTHORIZING);
        if (fail)
        {
            ++p->total;
            assert(pkg_poll(&job, p, packages_record, p) < 0 && p->page == CHANGING && p->error);
            packages_page(p, BROWSE);
        }
        else
        {
            limited = 1;
            room = 4096;
            char buf[AD_BYTES + AD_LINE];
            size_t used = 0;
            do
            {
                assert(!pkg_poll(&job, p, packages_record, p));
                assert(!pkg_poll(&job, p, packages_record, p));
                ssize_t n = read(pair[1], buf + used, sizeof(buf) - used);
                assert(n > 0 && n <= 4096);
                used += (size_t)n;
                room = 4096;
            } while (job.pending);
            limited = 0;
            char *lf = memchr(buf, '\n', used), *args[AD_STRINGS + 1];
            struct ad_message m;
            assert(used > 3 * 4096 && lf && !ad_parse(buf, (size_t)(lf - buf + 1), &m) && m.kind == AD_RUN);
            assert(lf + 1 + m.bytes == buf + used && ad_strings(lf + 1, m.bytes, args) == 134);
            for (int i = 0; i < 128; ++i)
            {
                assert(!strcmp(args[6 + i], p->items[i].token));
            }
            packages_finish(p, 1);
        }
        close(pair[1]);
        pkg_dispose(&job);
    }
}

static void failures(gui_chrome* chrome, int zh)
{
    struct packages p;
    assert(!packages_init(&p, chrome));
    record(&p, end);
    packages_finish(&p, 0);
    assert(!p.count && !p.error && !p.change->visible);
    key(&p, 63);
    record(
        &p,
        "OK_PKG_ITEM kind=install name=abcdefghijklmnopqrstuvwxyz version=1 token=t size=1 download=0 entries=1 "
        "summary=- license=-"
    );
    record(&p, end);
    packages_finish(&p, 0);
    assert(!p.count && p.error && strstr(p.error, zh ? "无法读取" : "Could not read"));
    struct pkg_job job = {.fd = -1, .master = -1, .slave = -1};
    offline = 1;
    p.password.length = 1;
    p.password.bytes[0] = 'a';
    assert(pkg_auth(&job, &p.password) < 0);
    wiped(&p);
    offline = 0;
    pkg_dispose(&job);
    for (int broken = 0; broken < 3; broken++)
    {
        int pair[2];
        assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
        job.fd = pair[0];
        assert(!pkg_poll(&job, &p, packages_record, &p));
        if (broken == 0)
        {
            job.ticks = 1199;
        }
        else if (broken == 1)
        {
            send_text(pair[1], "OKADM");
            assert(!pkg_poll(&job, &p, packages_record, &p));
            close(pair[1]);
        }
        else
        {
            send_text(pair[1], "not an answer\n");
        }
        assert(pkg_poll(&job, &p, packages_record, &p) < 0);
        if (broken != 1)
        {
            close(pair[1]);
        }
        pkg_dispose(&job);
    }
    key(&p, 63);
    record(&p, "OK_PKG_SOURCE download=1 space=2junk");
    record(&p, available);
    record(&p, end);
    packages_finish(&p, 0);
    assert(!p.count && p.error && !p.online->visible);
    key(&p, 63);
    record(&p, available);
    record(&p, end);
    packages_finish(&p, 0);
    click(&p, p.change);
    assert(p.total == 1 && !p.error && !p.invalid);
    packages_page(&p, CHANGING);
    const char* bad[] = {
        "OK_PKG op=unknown",
        "OK_PKG op=install",
        "OK_PKG op=remove name=hello",
        "OK_PKG op=install name=other",
        "OK_PKG_PROGRESS phase=commit name=abcdefghijklmnopqrstuvwxyz"
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i)
    {
        record(&p, bad[i]);
        assert(p.invalid && !p.done && !p.final_commit);
        p.invalid = 0;
    }
    record(&p, "OK_PKG op=install name=hello version=1 state=unchanged");
    packages_finish(&p, 0);
    assert(!p.failed);
    packages_free(&p);
}

static void test(const char* dir, int zh)
{
    gui_names_configure(GUI_NAMES_PLAIN, zh ? GUI_LOCALE_ZH : GUI_LOCALE_EN);
    gui_chrome chrome;
    assert(gui_chrome_open_app(&chrome, dir, "Package Manager", GUI_FACE_UI, 14));
    failures(&chrome, zh);
    struct packages p;
    assert(!packages_init(&p, &chrome));
    gui_canvas c;
    static uint32_t pixels[620 * (GUI_CONTENT_Y + 408)];
    gui_canvas_init(&c, pixels, 620, GUI_CONTENT_Y + 408, 620);
    record(&p, "OK_PKG_ERROR reason=index");
    record(
        &p,
        "OK_PKG_ITEM kind=install name=mixed version=1 token=t size=1 download=0 entries=1 summary=e4b8ad4162ff007fc3 "
        "license=ff"
    );
    record(&p, end);
    packages_finish(&p, 0);
    assert(p.count == 1 && !strcmp(p.items[0].summary, "中Ab????") && !strcmp(p.items[0].license, "?"));
    const char* warning = p.error;
    assert(warning);
    gui_set_text(p.search, "aB");
    packages_filter(&p);
    assert(p.list->item_count == 1);
    click(&p, p.change);
    click(&p, p.accept);
    key(&p, 28);
    assert(p.error && p.error != warning);
    key(&p, 1);
    assert(p.error == warning);
    gui_set_text(p.search, "");
    key(&p, 63);
    protocol(&p, &c, zh);
    record(&p, "OK_PKG_SOURCE download=33280 space=66560");
    record(&p, installed);
    record(&p, "OK_PKG_ADD command=runme");
    record(&p, available);
    record(&p, update);
    record(&p, next);
    record(&p, end);
    packages_finish(&p, 0);
    assert(p.count == 4 && p.list->item_count == 3 && p.updates == 2);
    assert(!strcmp(p.items[0].summary, "A tool") && !strcmp(p.items[0].license, "MIT"));
    packages_draw(&p, &c);
    click(&p, p.all);
    packages_draw(&p, &c);
    uint32_t review = gui_canvas_digest(&c);
    /* The download must be identifiable within a mixed batch. */
    p.items[2].download = 0;
    packages_draw(&p, &c);
    assert(gui_canvas_digest(&c) != review);
    p.items[2].download = 400;
    key(&p, 1);
    click(&p, p.online);
    assert(p.page == REVIEW && p.update_index && p.download == 33280 && p.space == 66560);
    packages_draw(&p, &c);
    key(&p, 1);
    click(&p, p.change);
    packages_draw(&p, &c);
    assert(p.page == REVIEW && !p.submit && p.space == 123 && !p.download);
    click(&p, p.accept);
    key(&p, 30);
    gui_text_state state;
    assert(!gui_ui_text_state(&p.ui, &state) && p.password.length == 1);
    packages_draw(&p, &c);
    key(&p, 1);
    wiped(&p);
    assert(p.page == BROWSE && !p.submit);
    assert(gui_focused(&p.ui) == p.change);
    packages_key(&p, &(gui_key){.sym = GUI_KEY_CHAR, .pressed = 1, .mods = GUI_MOD_CTRL, .utf8 = "f"});
    key(&p, 15);
    key(&p, 106);
    assert(p.tabs->selected == 1 && p.list->item_count == 1 && p.remove->visible);
    click(&p, p.remove);
    assert(p.page == REVIEW && !p.space && !p.download);
    key(&p, 28);
    assert(p.page == BROWSE && gui_focused(&p.ui) == p.remove);
    packages_key(&p, &(gui_key){.sym = GUI_KEY_CHAR, .pressed = 1, .mods = GUI_MOD_CTRL, .utf8 = "f"});
    key(&p, 19);
    assert(!strcmp(p.search->text, "r") && p.list->item_count == 1);
    key(&p, 44);
    assert(!p.list->item_count && !p.remove->visible);
    key(&p, 28);
    assert(gui_focused(&p.ui) == p.search);
    packages_draw(&p, &c);
    key(&p, 1);
    key(&p, 108);
    assert(gui_focused(&p.ui) == p.list && !p.search->length && !p.list->selected);
    packages_key(&p, &(gui_key){.sym = GUI_KEY_F5, .pressed = 2});
    assert(p.page == BROWSE);
    changes(&p);
    assert(!p.online->visible);
    record(&p, "OK_PKG_ERROR reason=signature");
    assert(p.error && strstr(p.error, zh ? "签名" : "signature"));
    record(&p, "OK_PKG_ITEM kind=installed");
    record(&p, end);
    packages_finish(&p, 0);
    assert(!p.count && p.error && !p.remove->visible);
    p.error = NULL;
    p.total = 1;
    p.done = p.stop = 0;
    packages_page(&p, CHANGING);
    record(&p, "OK_PKG_PROGRESS phase=commit name=one");
    assert(!p.cancel->visible);
    packages_close(&p);
    click(&p, p.accept);
    assert(p.closing && !p.quit);
    packages_finish(&p, 0);
    assert(!p.quit && p.result && p.reload);
    packages_page(&p, CHANGING);
    record(&p, "OK_PKG op=install name=one");
    record(&p, "OK_PKG_ERROR reason=launcher");
    packages_finish(&p, 0);
    assert(!p.quit && strstr(p.result, zh ? "菜单项" : "menu entry"));
    record(&p, "OK_PKG_ERROR reason=index");
    record(&p, end);
    packages_finish(&p, 0);
    assert(p.error == p.result && p.catalog_error && p.catalog_error != p.error);
    /* Closing succeeds only after the new request receives its own completion. */
    p.error = NULL;
    p.update_index = 1;
    p.done = 0;
    packages_page(&p, CHANGING);
    record(&p, "OK_PKG op=update serial=12");
    assert(p.done == 1 && !p.invalid);
    packages_finish(&p, 0);
    assert(p.quit);
    packages_free(&p);
    gui_chrome_close(&chrome);
}

int main(int argc, char** argv)
{
    assert(argc == 2);
    test(argv[1], 0);
    test(argv[1], 1);
    puts("PASS package review, controls, records, admin protocol and interruptions");
    return 0;
}
