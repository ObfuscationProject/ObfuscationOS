/* Hosted keyboard and model checks. No desktop server or real services. */
#include "desktop.h"
#include "prefs.h"
#include "seat_options.h"
#include "tasks.h"

#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>

#include <assert.h>
#include <stdio.h>
#include <string.h>

int gui_text_width(gui_fontset* fonts, const char* text, size_t length)
{
    return (int)length * 8;
}

int gui_fontset_line_height(const gui_fontset* fonts)
{
    return 16;
}

int gui_fontset_ascent(const gui_fontset* fonts)
{
    return 12;
}

size_t gui_text_step(gui_fontset* fonts, const char* text, size_t length, size_t caret, size_t anchor, int step)
{
    (void)fonts;
    (void)anchor;
    return step < 0 ? gui_cluster_previous(text, length, caret) : gui_cluster_next(text, length, caret);
}

int gui_text_caret_x(gui_fontset* fonts, const char* text, size_t length, size_t offset)
{
    return (int)offset * 8;
}

int gui_draw_text(
    gui_canvas* canvas,
    gui_fontset* fonts,
    int x,
    int baseline,
    const char* text,
    size_t length,
    uint32_t rgb
)
{
    return (int)length * 8;
}

static gui_key enter = {.pressed = 1, .sym = GUI_KEY_ENTER}, escape = {.pressed = 1, .sym = GUI_KEY_ESCAPE};
static gui_key right = {.pressed = 1, .sym = GUI_KEY_RIGHT};
static int signal_sent, requests;
static char sent[96];

static int send_signal(void* context, long pid, unsigned long long start, int number)
{
    assert(pid == 7 && start == 21);
    signal_sent = number;
    return 0;
}

static int service_count = 2;

static int services(void* context, struct nc_status rows[NC_SERVICES])
{
    rows[0] = (struct nc_status){.service = "timed", .phase = "ready", .pid = 7};
    rows[1] = (struct nc_status){.service = "netd", .phase = "stopped"};
    return service_count;
}

static enum pw_result control(void* context, const char* command, const gui_secret* secret)
{
    assert(!strncmp(command, "OKSEAT1 ", 8) || secret->length == 1);
    assert(strlen(command) < sizeof(sent));
    strcpy(sent, command);
    requests++;
    return PW_WAITING;
}

static void history(void)
{
    static tasks_snapshot sample;
    tasks_history h = {0};
    tasks_parse_processors("cpu 3 2 3 4\ncpu0 20 0 0 80\ncpu1 4 0 3 3\ncpu64 3 0 0 4\n", &sample.totals);
    tasks_parse_traffic("eth0: 60 1 0 0 0 0 0 0 40 1 0 0\n", 0, &sample.totals);
    tasks_parse_traffic("8 0 vda 1 2 4 0 2 1 6 0\n8 1 vda1 1 2 4 0 2 1 6 0\n", 1, &sample.totals);
    assert(
        sample.totals.busy[1] == 7 && sample.totals.all[0] == 100 && sample.totals.network == 100
        && sample.totals.disk == 5120
    );
    sample.total_kb = 100;
    sample.free_kb = 35;
    tasks_history_add(&h, &sample, 0);
    assert(h.values[0][0] == -1 && h.values[TASKS_MEMORY_GRAPH][0] == 650 && h.values[TASKS_NET_GRAPH][0] == -1);
    sample.totals.busy[0] += 25;
    sample.totals.all[0] += 100;
    sample.totals.disk += 1024;
    sample.totals.network += 300;
    tasks_history_add(&h, &sample, 200);
    assert(
        h.values[0][1] == 250 && h.values[1][1] == -1 && h.values[TASKS_NET_GRAPH][1] == 150
        && h.values[TASKS_DISK_GRAPH][1] == 512
    );
    sample.totals.disk = 1;
    sample.totals.have_network = 0;
    tasks_history_add(&h, &sample, 100);
    assert(h.values[TASKS_DISK_GRAPH][2] == -1 && h.values[TASKS_NET_GRAPH][2] == -1);
    for (int i = 0; i < TASKS_POINTS; i++)
    {
        tasks_history_add(&h, &sample, 100);
    }
    assert(h.count == TASKS_POINTS && h.next == 3);
    assert(tasks_interval(100, 30000, 1) > 3000 && tasks_interval(2000, 500, 0) == 8000);
    tasks_row row;
    const char* stat = "42 (a) S 7 42 42 0 -1 0 0 0 0 0 120 3 0 0 20 0 3 0 500 102400 25\n";
    assert(!tasks_parse_stat(stat, strlen(stat), 4, &row) && row.threads == 3 && row.files == -1 && row.start == 500);
}

static void shortcut(tasks_app* app, char c)
{
    gui_key key = {.sym = GUI_KEY_CHAR, .pressed = 1, .mods = GUI_MOD_CTRL, .utf8 = {c}};
    tasks_key(app, &key);
}

static enum pw_result control_reply(const char* line)
{
    int sockets[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM, 0, sockets));
    struct pw_call call = {.fd = sockets[0]};
    assert(write(sockets[1], line, strlen(line)) == (ssize_t)strlen(line));
    close(sockets[1]);
    enum pw_result result = pw_read(&call);
    close(sockets[0]);
    return result;
}

static int control_messages(void)
{
    static tasks_app tasks;
    static prefs_app prefs;
    tasks_io io = {.services = services};
    assert(!tasks_init(&tasks, NULL, NULL, &io, 700, 480));
    assert(!prefs_init(&prefs, NULL, NULL, &(prefs_io){0}, 440, 420));
    /* Shared asynchronous control path. Keep waiting across a fragment,
     * and clear the busy state without claiming success on disconnection. */
    int pair[2];
    assert(!socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, pair));
    struct pw_call call = {.fd = pair[0]};
    assert(pw_read(&call) == PW_WAITING);
    assert(write(pair[1], "OKADM", 5) == 5 && pw_read(&call) == PW_WAITING);
    tasks_control_result(&tasks, PW_WAITING);
    prefs_system_result(&prefs, PW_WAITING);
    assert(tasks.waiting && prefs.waiting && tasks.back->disabled && prefs.submit->disabled);
    close(pair[1]);
    enum pw_result eof = pw_read(&call);
    close(pair[0]);
    assert(eof == PW_UNCERTAIN && control_reply("malformed\n") == PW_UNCERTAIN);
    tasks_control_result(&tasks, eof);
    prefs_system_result(&prefs, eof);
    assert(!tasks.waiting && !prefs.waiting && !tasks.back->disabled && !prefs.submit->disabled);
    tasks_control_result(&tasks, control_reply("OKADMIN1 ERROR code=required\n"));
    int required = !strcmp(
        tasks.status->text,
        gui_text("Cannot stop this service because restarts depend on it.", "无法停止此服务，重新启动服务时需要它。")
    );
    enum pw_result lost = control_reply("OKADMIN1 ERROR code=uncertain\n");
    tasks_control_result(&tasks, lost);
    prefs_system_result(&prefs, lost);
    const char* check = gui_text("No confirmation. Check the current state.", "未收到确认，请检查当前状态。");
    int service = !strcmp(tasks.status->text, check);
    int setting = !strcmp(prefs.status->text, check);
    service_count = -1;
    tasks_refresh_services(&tasks);
    assert(!tasks.service_count && tasks.start->disabled && tasks.stop->disabled);
    service_count = 0;
    tasks_refresh_services(&tasks);
    assert(!tasks.service_count && tasks.service_list->empty_text);
    service_count = 2;
    tasks_refresh_services(&tasks);
    assert(tasks.service_count == 2 && !tasks.start->disabled);
    assert(!strcmp(tasks.status->text, gui_text("Choose a service, then Start or Stop.", "选择服务后启动或停止。")));
    const char* name = "中文中文中文中文中文中文中文中文中文中文中文中文中文中文中文中文";
    char sample[256];
    snprintf(sample, sizeof(sample), "42 (%s) S 7 42 42 0 -1 0 0 0 0 0 120 3 0 0 20 0 3 0 500 102400 25\n", name);
    tasks_row row;
    assert(!tasks_parse_stat(sample, strlen(sample), 4, &row));
    assert(strlen(row.name) == 45 && !memcmp(row.name, name, 45));
    tasks_free(&tasks);
    prefs_free(&prefs);
    if (!required || !service || !setting)
    {
        fprintf(stderr, "Control messages: required=%d service-lost=%d settings-lost=%d\n", required, service, setting);
    }
    return required && service && setting;
}

static void processes(void)
{
    static tasks_app app;
    tasks_io io = {.kill = send_signal, .control = control, .services = services};
    assert(!tasks_init(&app, NULL, NULL, &io, 700, 480));
    const char* rows =
        "T 100 10 200 200 100\nC 0 5 100\nC 1 5 100\nI 1 1024 1 2048\n"
        "P 3 7 100 S 1 23 2 30 user child\nD 3 4 1 123 456\n"
        "P 7 1 0 S 1 21 4 20 root timed\nP 8 9 100 S 1 22 1 1 user loop\nP 9 8 100 S 1 24 1 1 user cycle\n";
    tasks_sample(&app, rows, strlen(rows));
    assert(app.rows[0].files == 4 && app.rows[0].write_bytes == 456 && app.history.last.disk == 2048);
    shortcut(&app, 'g');
    assert(app.history.cpu == 1);
    shortcut(&app, 't');
    assert(app.tree && app.shown_count == 4 && app.shown[0] == 1 && app.depth[0] == 1);
    tasks_key(&app, &(gui_key){.sym = GUI_KEY_DOWN, .pressed = 1});
    assert(app.selected == 7);
    shortcut(&app, 'p');
    assert(app.step == TASKS_ASK && gui_focused(&app.ui) == app.cancel_button && !signal_sent);
    tasks_key(&app, &enter);
    assert(!signal_sent && app.step == TASKS_IDLE);
    shortcut(&app, 'p');
    gui_focus(&app.ui, app.confirm_button);
    tasks_key(&app, &enter);
    assert(signal_sent == SIGSTOP);
    app.rows[1].state = 'T';
    shortcut(&app, 'p');
    assert(app.signal == SIGCONT);
    const char* replacement = "T 200 20 400 200 100\nP 7 1 0 S 1 75 4 20 root other\n";
    tasks_sample(&app, replacement, strlen(replacement));
    assert(app.step == TASKS_IDLE && signal_sent == SIGSTOP);
    shortcut(&app, 's');
    assert(app.services && app.service_count == 2 && app.service_list->visible);
    app.service_list->selected = 1;
    gui_focus(&app.ui, app.start);
    tasks_key(&app, &enter);
    assert(app.authorizing && gui_focused(&app.ui) == app.admin && !requests);
    tasks_key(&app, &(gui_key){.sym = GUI_KEY_CHAR, .pressed = 1, .utf8 = {'x'}});
    tasks_key(&app, &enter);
    assert(app.waiting && !app.secret.length && !strcmp(sent, NC_PREFIX "START netd"));
    tasks_control_result(&app, PW_DENIED);
    assert(!app.authorizing && !app.waiting && app.services);
    gui_focus(&app.ui, app.start);
    service_count = 1;
    tasks_refresh_services(&app);
    assert(!app.service_list->selected && gui_focused(&app.ui) == app.service_list);
    service_count = 0;
    tasks_refresh_services(&app);
    assert(app.service_list->empty_text && app.start->disabled && app.stop->disabled);
    service_count = 2;
    tasks_key(&app, &escape);
    assert(!app.services);
    tasks_free(&app);
}

static int current_city;

static void clock_snapshot(enum prefs_page page, prefs_info* info)
{
    assert(page == PREFS_TIME);
    info->first = current_city;
}

static void settings(void)
{
    static prefs_app app;
    prefs_io io = {.control = control};
    assert(!prefs_init(&app, NULL, NULL, &io, 440, 420));
    gui_focus(&app.ui, app.system);
    prefs_key(&app, &enter);
    assert(app.page == PREFS_SYSTEM && app.pages->item_count == PREFS_PAGES - PREFS_NETWORK);
    for (int page = PREFS_NETWORK; page < PREFS_PAGES; page++)
    {
        app.pages->selected = page - PREFS_NETWORK;
        prefs_key(&app, &enter);
        assert((int)app.page == page);
        if (page == PREFS_KEYBOARD)
        {
            assert(!strcmp(app.first->items[0], "QWERTY") && !strcmp(app.first->items[1], "QWERTZ"));
        }
        char command[96];
        if (page == PREFS_NETWORK)
        {
            assert(app.admin->visible && !prefs_command(&app, command) && !strcmp(command, "OKN1 DHCP"));
            prefs_key(&app, &right);
            assert(app.router->visible);
            gui_set_text(app.value, "192.0.2.7/24");
            assert(!prefs_command(&app, command) && !strcmp(command, "OKN1 FIXED 192.0.2.7/24 -"));
            prefs_key(&app, &right);
            assert(strstr(app.first_label, "IPv4 DNS"));
            gui_set_text(app.value, "1.2.3.4\n");
            assert(prefs_command(&app, command) < 0);
            gui_set_text(app.value, "");
            assert(!prefs_command(&app, command) && !strcmp(command, "OKR1 DNS auto"));
        }
        else if (page == PREFS_TIME)
        {
            assert(app.pages->visible && app.pages->item_count > 50);
            app.io.inspect = clock_snapshot;
            current_city = 2;
            assert(prefs_refresh_time(&app) && !prefs_refresh_time(&app));
            assert(!prefs_command(&app, command) && !strcmp(command, "OKT1 ZONE @2"));
            gui_set_text(app.value, "LoNd");
            prefs_filter_cities(&app);
            current_city = 1;
            assert(prefs_refresh_time(&app) && !strcmp(app.value->text, "LoNd"));
            app.io.inspect = NULL;
            assert(app.pages->item_count == 1 && !prefs_command(&app, command) && !strcmp(command, "OKT1 ZONE @3"));
            gui_set_text(app.value, "北京");
            prefs_filter_cities(&app);
            assert(app.pages->item_count == 1 && !prefs_command(&app, command) && !strcmp(command, "OKT1 ZONE @1"));
            gui_set_text(app.value, "841");
            assert(prefs_command(&app, command) < 0);
            gui_set_text(app.value, "-210");
            assert(!prefs_command(&app, command) && !strcmp(command, "OKT1 ZONE -210"));
            prefs_key(&app, &right);
            assert(!app.value->visible && !prefs_command(&app, command) && !strcmp(command, "OKT1 SYNC"));
        }
        else if (page == PREFS_STORAGE || page == PREFS_ABOUT)
        {
            assert(!app.submit->visible && !app.admin->visible);
        }
        else
        {
            assert(!app.admin->visible && app.second->visible);
            prefs_key(&app, &right);
            gui_focus(&app.ui, app.submit);
            prefs_key(&app, &enter);
            assert(
                app.waiting && strstr(sent, "first=1 second=0")
                && strstr(
                    sent,
                    page == PREFS_MOUSE      ? "MOUSE"
                    : page == PREFS_KEYBOARD ? "KEYBOARD"
                                             : "DEFAULTS"
                )
            );
            prefs_system_result(&app, PW_CHANGED);
        }
        prefs_key(&app, &escape);
        assert(app.page == PREFS_SYSTEM);
    }
    prefs_free(&app);
    gui_repeat options = {.qwertz = 1, .wheel = -3};
    assert(
        gui_seat_code(&options, 21) == 44 && gui_seat_code(&options, 44) == 21 && gui_seat_scroll(&options, 2) == -6
    );
}

static void notifications(void)
{
    dk_inbox box = {0};
    char text[160];
    int action;
    const char* valid = "OKNOTE1 O 保存成功\n";
    assert(!dk_post_parse(valid, strlen(valid), text, &action) && action && !strcmp(text, "保存成功"));
    const char* bad[] = {
        "OKNOTE1 sender=timed message\n",
        "OKNOTE1 - x\ny\n",
        "OKNOTE1 O \n",
        "OKNOTE1 O \xff\n",
        "OKNOTE1 - \xe2\x80\xae\n"
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(*bad); i++)
    {
        assert(dk_post_parse(bad[i], strlen(bad[i]), text, &action) < 0);
    }
    for (int i = 0; i < 4; i++)
    {
        assert(dk_post_allowed(&box, "one", 20));
    }
    assert(!dk_post_allowed(&box, "one", 21) && dk_post_allowed(&box, "two", 21));
    for (int i = 0; i < 11; i++)
    {
        char name[16];
        snprintf(name, sizeof(name), "app%d", i);
        assert(dk_post_allowed(&box, name, 22));
    }
    assert(!dk_post_allowed(&box, "three", 23) && dk_post_allowed(&box, "one", 10020));
    box.quiet = 1;
    for (int i = 0; i <= DK_NOTICES; i++)
    {
        dk_remember(&box, &(dk_notice){.title = "Test"}, i == DK_NOTICES ? "own" : NULL);
    }
    assert(box.count == DK_NOTICES && box.quiet && !strcmp(box.items[0].reopen, "own"));
    box.selected = 0;
    dk_remove(&box);
    assert(box.count == DK_NOTICES - 1 && !box.items[0].reopen[0]);
    assert(dk_low_space(0, 5, 100) && dk_low_space(1, 9, 100) && !dk_low_space(1, 11, 100));
}

int main(void)
{
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_EN);
    int messages = control_messages();
    history();
    processes();
    settings();
    gui_names_configure(GUI_NAMES_PLAIN, GUI_LOCALE_ZH);
    settings();
    assert(control_messages() && messages);
    notifications();
    puts("desktop monitor models passed");
}
