/* Exercise netd's actual writer and loader inside a private working directory. */
#include "../../apps/net/net.c"

#include <assert.h>
#include <stdlib.h>

static unsigned uid = 1000;
static int fail_sync;

static int temporary(char* path)
{
    assert(!strcmp(path, "/etc/.nXXXXXX"));
    strcpy(path, ".nXXXXXX");
    return mkstemp(path);
}

static int sync_file(int fd)
{
    return fail_sync ? -1 : fsync(fd);
}

#undef NET_CONFIG_PATH
#define NET_CONFIG_PATH "net.conf"
#undef NET_POLICY_PATH
#define NET_POLICY_PATH "net.user"
#define geteuid() uid
#define open(path, flags) open(".", flags)
#define mkstemp temporary
#define fsync sync_file
#define unlink(path) unlink(!strcmp(path, "/etc/okgui/offline") ? "offline" : (path))
#define main netd_main
#include "../../apps/net/netd.c"
#undef main
#undef open

int main(void)
{
    struct config config = {.dhcp = 1};
    char* args[] =
        {"on", "yes", "192.0.2.8/24", "192.0.2.1", "192.0.2.53", "2001:db8::8/64", "fe80::1", "2001:db8::53"};
    assert(!close(open("offline", O_CREAT | O_WRONLY, 0600)));
    assert(save_policy(args) == 1 && access(NET_POLICY_PATH, F_OK) < 0 && !access("offline", F_OK));
    uid = 0;
    assert(!save_policy(args) && access("offline", F_OK) < 0);
    assert(!load_policy(&config) && config.policy && !config.dhcp && config.have_gateway && config.address[3] == 8);
    assert(
        !strcmp(config.ipv6, "on") && config.temporary && !strcmp(config.address6, args[5])
        && !strcmp(config.gateway6, args[6])
    );
    assert(
        config.manual_dns && config.nameserver_count == 2 && config.nameservers[0].family == 4
        && config.nameservers[1].family == 6
    );
    struct config boot;
    const char image[] = "dhcp yes\nfallback static\naddress 192.0.2.4/24\n";
    assert(!net_write_file(NET_CONFIG_PATH, image, sizeof(image) - 1));
    assert(!load_config(NET_CONFIG_PATH, &config, &boot) && !config.dhcp && config.address[3] == 8);
    assert(!control_parse("OKN1 DHCP\n", 10, 0, &boot, &config));
    assert(config.dhcp && config.fallback_static && config.address[3] == 4 && !config.have_gateway);
    assert(config.manual_dns && config.nameserver_count == 2 && !strcmp(config.address6, args[5]));
    assert(!policy_changed(&config));
    struct stat file;
    assert(!stat(NET_POLICY_PATH, &file) && (file.st_mode & 0777) == 0644);
    args[3] = "192.0.2.255";
    assert(save_policy(args) == 2);
    args[3] = "192.0.2.0";
    assert(save_policy(args) == 2);
    args[2] = "192.0.2.1/31";
    fail_sync = 1;
    assert(save_policy(args) == 1 && !stat(NET_POLICY_PATH, &file) && config.policy == file.st_ino);
    fail_sync = 0;
    assert(!save_policy(args) && !stat(NET_POLICY_PATH, &file) && config.policy != file.st_ino);
    assert(policy_changed(&config));
    assert(!save_policy((char*[]){"auto", "no", "", "", "", "", "", ""}));
    config = (struct config){.dhcp = 1};
    assert(!load_policy(&config) && config.dhcp && !config.manual_dns && !config.temporary && !config.have_address);
    return 0;
}
