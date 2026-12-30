/* Hosted actual-code checks of devd's inventory model and configuration
 * parser. No device is scanned; this is not guest evidence. */
#include "../apps/devd/inventory.h"
#include "../apps/disks/device.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static struct dd_entry node(const char* path, char type, unsigned major, unsigned minor, unsigned mode)
{
    struct dd_entry e = {.kind = DD_NODE, .type = type, .major = major, .minor = minor, .mode = mode};
    strcpy(e.name, path);
    return e;
}

static struct dd_entry cpu(const char* id, int online)
{
    struct dd_entry e = {.kind = DD_CPU, .type = online ? '1' : '0'};
    strcpy(e.name, id);
    return e;
}

static char seen[16][64];
static unsigned seen_count;

static void record(void* context, enum dd_change change, const struct dd_entry* e)
{
    (void)context;
    assert(seen_count < 16);
    snprintf(
        seen[seen_count++],
        sizeof(seen[0]),
        "%c%s",
        change == DD_ADDED     ? '+'
        : change == DD_REMOVED ? '-'
                               : '~',
        e->name
    );
}

static void policy(void)
{
    static struct dd_snapshot published, scan;
    const struct dd_rule rule = {.path = "/dev/seat0", .uid = 71, .gid = 71, .mode = 0600};
    struct dd_entry seat = node(rule.path, 'c', 10, 242, 0666);
    seat.inode = 42;
    assert(!dd_add(&published, &seat));
    scan = published;
    scan.entries[0].uid = scan.entries[0].gid = 71;
    scan.entries[0].mode = 0600;
    dd_policy_applied(&published, &rule, 43);
    assert(dd_diff(&published, &scan, 0, 0) == 1);
    dd_policy_applied(&published, &rule, seat.inode);
    assert(!dd_diff(&published, &scan, 0, 0));
    char text[DD_SNAPSHOT_BYTES];
    assert(dd_encode(&published, 1, text, sizeof(text)) && strstr(text, "mode=0600 uid=71 gid=71"));
    scan.entries[0].uid = 0;
    assert(dd_diff(&published, &scan, 0, 0) == 1);
    scan = published;
    ++scan.entries[0].inode;
    assert(dd_diff(&published, &scan, 0, 0) == 1);
}

static void inventory(void)
{
    static struct dd_snapshot a, b;
    struct dd_entry e;
    dd_reset(&a);
    e = node("/dev/seat0", 'c', 10, 242, 0666);
    assert(!dd_add(&a, &e));
    e = cpu("10", 1);
    assert(!dd_add(&a, &e));
    e = cpu("2", 1);
    assert(!dd_add(&a, &e));
    e = node("/dev/console", 'c', 5, 1, 0600);
    assert(!dd_add(&a, &e));
    e = node("/dev/pts", 'd', 0, 0, 0755);
    assert(!dd_add(&a, &e));
    dd_sort(&a);
    assert(!strcmp(a.entries[0].name, "/dev/console") && !strcmp(a.entries[2].name, "/dev/seat0"));
    assert(!strcmp(a.entries[3].name, "2") && !strcmp(a.entries[4].name, "10")); /* numeric CPU order */
    b = a;
    assert(dd_diff(&a, &b, 0, 0) == 0);
    b.entries[2].inode = 9; /* same path, another node */
    assert(dd_diff(&a, &b, 0, 0) == 1);
    b.entries[2].inode = 0;
    /* A PTY appears, CPU 2 goes offline, the console disappears. */
    e = node("/dev/pts/0", 'c', 136, 0, 0620);
    assert(!dd_add(&b, &e));
    b.entries[3].type = '0';
    b.entries[0] = b.entries[--b.count];
    dd_sort(&b);
    seen_count = 0;
    assert(dd_diff(&a, &b, record, 0) == 3);
    assert(!strcmp(seen[0], "-/dev/console") && !strcmp(seen[1], "+/dev/pts/0") && !strcmp(seen[2], "~2"));
    char text[DD_SNAPSHOT_BYTES];
    size_t size = dd_encode(&b, 7, text, sizeof(text));
    assert(size && strlen(text) == size);
    assert(strstr(text, "OK_DEVD_SNAPSHOT 1 generation=7 count=5\n") == text);
    assert(strstr(text, "node path=/dev/pts/0 type=char inode=0 dev=136:0 mode=0620 uid=0 gid=0\n"));
    assert(strstr(text, "node path=/dev/pts type=dir inode=0 mode=0755 uid=0 gid=0\n"));
    assert(strstr(text, "cpu id=2 online=0\n") && strstr(text, "cpu id=10 online=1\n"));
    assert(!strcmp(text + size - 4, "END\n"));
    assert(dd_encode(&b, 7, text, 40) == 0); /* does not fit */
    e = node("/dev/null", 'c', 0, 0, 0666);
    e.inode = 3;
    dd_reset(&a);
    assert(!dd_add(&a, &e) && dd_encode(&a, 1, text, sizeof(text)));
    assert(strstr(text, "node path=/dev/null type=char inode=3 dev=unreported mode=0666 uid=0 gid=0\n"));
    dd_reset(&a);
    const char disks[] = "sata40p2 512 9000 0 0\nnvme32n7 4096 17179869184 1 2\n";
    assert(!dd_disks(&a, disks, sizeof(disks) - 1));
    dd_sort(&a);
    assert(a.count == 2 && dd_encode(&a, 8, text, sizeof(text)));
    assert(strstr(text, "disk name=nvme32n7 logical_bytes=4096 sectors512=17179869184 selected=1 partition=2\n"));
    assert(strstr(text, "disk name=sata40p2 logical_bytes=512 sectors512=9000 selected=0 partition=0\n"));
    /* An empty card reader is a disk without sectors, never the root. */
    const char empty[] = "vda 512 9000 1 0\nusb0 512 0 0 0\n";
    dd_reset(&b);
    assert(!dd_disks(&b, empty, sizeof(empty) - 1) && b.count == 2);
    const char* invalid[] = {
        "a 512 0 1 0\n",
        "a 512 1 1 0\nb 512 01 0 0\n",
        "a 512 1 1 0\na 512 1 0 0\n",
        "a 512 1 1 0\nb 512 1 1 0\n",
        "a 512 18446744073709551616 1 0\n",
        "a 512 1 0 2\n",
        "a 4096 1 1 0"
    };
    for (unsigned i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i)
    {
        assert(dd_disks(&a, invalid[i], strlen(invalid[i])) && a.count == 2);
    }
    /* Capacity and names. */
    dd_reset(&a);
    for (unsigned i = 0; i < DD_ENTRIES; ++i)
    {
        e = cpu("1", 1);
        assert(!dd_add(&a, &e));
    }
    assert(dd_add(&a, &e) < 0);
    dd_reset(&a);
    memset(e.name, 'x', sizeof(e.name));
    assert(dd_add(&a, &e) < 0);
    e.name[0] = 0;
    assert(dd_add(&a, &e) < 0);
}

static void cpulists(void)
{
    uint64_t mask;
    assert(!dd_cpulist("0\n", 2, &mask) && mask == 1);
    assert(!dd_cpulist("0-3,5\n", 6, &mask) && mask == 0x2f);
    assert(!dd_cpulist("\n", 1, &mask) && mask == 0);
    assert(!dd_cpulist("0,63", 4, &mask) && mask == (1ull | 1ull << 63));
    static const char* bad[] = {"0-", "-1", "3-1", "0,,1", "0,", "64", "01", "0-0", "a", "0 1", "0-100"};
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i)
    {
        assert(dd_cpulist(bad[i], strlen(bad[i]), &mask) < 0);
    }
}

static void configuration(void)
{
    struct dd_config c;
    const char good[] = "OK_DEVD_CONFIG 1\n# seat policy\nnode /dev/seat0 0 0 0600\nnode /dev/input/event0 0 13 660\n"
                        "load virtio-rng\ninterval-ms 250\n\n";
    assert(!dd_config_parse(good, sizeof(good) - 1, &c));
    assert(c.rules == 2 && c.loads == 1 && c.interval_ms == 250);
    assert(
        !strcmp(c.rule[0].path, "/dev/seat0") && c.rule[0].mode == 0600 && c.rule[1].gid == 13 && c.rule[1].mode == 0660
    );
    assert(!strcmp(c.load[0], "virtio-rng"));
    const char minimal[] = "OK_DEVD_CONFIG 1\n";
    assert(!dd_config_parse(minimal, sizeof(minimal) - 1, &c) && c.interval_ms == 500 && !c.rules);
    static const char* bad[] = {
        "OK_DEVD_CONFIG 2\n",
        "OK_DEVD_CONFIG 1\nnode /dev/seat0 0 0 0600",
        "OK_DEVD_CONFIG 1\nnode /etc/x 0 0 0600\n",
        "OK_DEVD_CONFIG 1\nnode /dev/../x 0 0 0600\n",
        "OK_DEVD_CONFIG 1\nnode /dev//x 0 0 0600\n",
        "OK_DEVD_CONFIG 1\nnode /dev/seat0 0 0 0800\n",
        "OK_DEVD_CONFIG 1\nnode /dev/seat0 0 0 06000\n",
        "OK_DEVD_CONFIG 1\nnode /dev/seat0 00 0 0600\n",
        "OK_DEVD_CONFIG 1\nnode /dev/seat0 0 0 0600 x\n",
        "OK_DEVD_CONFIG 1\nnode /dev/seat0 0 0 0600 \n",
        "OK_DEVD_CONFIG 1\nnode /dev/seat0 4294967295 0 0600\n",
        "OK_DEVD_CONFIG 1\nnode /dev/seat0 0 0 0600\nnode /dev/seat0 0 0 0644\n",
        "OK_DEVD_CONFIG 1\nload ../evil\n",
        "OK_DEVD_CONFIG 1\nload Virtio\n",
        "OK_DEVD_CONFIG 1\ninterval-ms 50\n",
        "OK_DEVD_CONFIG 1\ninterval-ms 10001\n",
        "OK_DEVD_CONFIG 1\nunknown x\n",
        "OK_DEVD_CONFIG 1\n\tnode\n",
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i)
    {
        assert(dd_config_parse(bad[i], strlen(bad[i]), &c) < 0);
    }
}

static void hot_disks(void)
{
    struct dd_snapshot base = {0};
    const char text[] = "vda 512 1024 1 0\nusb0 512 0 0 0\nusb1 512 0 0 0\n";
    assert(!dd_disks(&base, text, sizeof(text) - 1));
    struct media_snapshot media = {
        .slots = {[1] = {.name = "usb0"}, [2] = {.name = "usb1", .arrival = 1, .sectors = 64}}
    };
    struct dd_snapshot first = base;
    dd_media(&first, &media);
    assert(first.count == 2 && first.entries[1].sectors == 64 && !strcmp(first.entries[1].name, "usb1"));
    media.slots[2].arrival++;
    struct dd_snapshot next = base;
    dd_media(&next, &media);
    assert(dd_diff(&first, &next, NULL, NULL) == 1);
    media.slots[2].sectors = 0;
    dd_media(&base, &media);
    assert(base.count == 1 && !strcmp(base.entries[0].name, "vda"));
}

int main(void)
{
    hot_disks();
    inventory();
    policy();
    cpulists();
    configuration();
    puts("devd inventory, cpulist and configuration controls passed");
    return 0;
}
