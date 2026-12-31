/* Service snapshots are read-only here. All writes go through a request. */
#ifndef OK_SETTINGS_SYSTEM_H
#define OK_SETTINGS_SYSTEM_H
#include "../control.h"
#include "../local_clock.h"
#include "prefs.h"
#include "seat_options.h"

#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>
#include <time.h>

#include <dirent.h>
#include <stdlib.h>

static void field_from(const char* path, const char* key, char* out, size_t capacity)
{
    FILE* f = fopen(path, "r");
    if (!f)
    {
        return;
    }
    char line[256];
    size_t length = strlen(key);
    while (fgets(line, sizeof(line), f))
    {
        if (!strncmp(line, key, length))
        {
            size_t n = strcspn(line + length, "\r\n");
            if (n < capacity)
            {
                memcpy(out, line + length, n);
                out[n] = 0;
            }
            break;
        }
    }
    fclose(f);
}

static void inventory(prefs_info* info, int storage)
{
    // A loaded block module need not own the root.
    char line[256], name[48];
    FILE* disks = storage ? fopen("/run/disks", "r") : NULL;
    if (disks)
    {
        while (fgets(line, sizeof(line), disks) && info->count < 76)
        {
            /* A fragment of an overlong device name is not a new record. */
            if (!strchr(line, '\n'))
            {
                int c;
                while ((c = fgetc(disks)) != EOF && c != '\n')
                {
                }
                continue;
            }
            unsigned logical, system, part;
            int end = 0;
            if (sscanf(
                    line,
                    "%27[a-zA-Z0-9_-]%*1[ ]%4u%*1[ ]%*20[0-9]%*1[ ]%1u%*1[ ]%3u%n",
                    name,
                    &logical,
                    &system,
                    &part,
                    &end
                ) == 4
                && line[end] == '\n' && (logical == 512 || logical == 4096) && system <= 1 && part <= 128
                && (system || !part))
            {
                const char* label = system ? gui_text("System disk", "系统磁盘") : gui_text("Disk", "磁盘");
                snprintf(info->lines[info->count++], 112, "%s   %s", label, name);
            }
        }
        fclose(disks);
        return;
    }
    FILE* f = fopen("/run/devd/devices", "r");
    if (!f)
    {
        return;
    }
    int processors = 0;
    while (fgets(line, sizeof(line), f) && info->count < 76)
    {
        if (storage && !strcmp(line, "module name=virtio-blk\n"))
        {
            strcpy(info->lines[info->count++], "Virtio Block");
        }
        if (storage && strstr(line, " type=block ") && sscanf(line, "node path=%47s", name) == 1)
        {
            snprintf(info->lines[info->count++], 112, gui_text("Disk   %s", "磁盘   %s"), name);
        }
        if (!strncmp(line, "cpu id=", 7) && strstr(line, " online=1"))
        {
            processors++;
        }
    }
    fclose(f);
    if (!storage)
    {
        snprintf(info->lines[info->count++], 112, gui_text("Online processors   %d", "在线处理器   %d"), processors);
    }
}

/* Cap the visit and never follow a link out of the home directory. */
struct usage
{
    unsigned long long bytes[3];
    int left, partial;
};

static void home_usage(int fd, int depth, struct usage* usage)
{
    DIR* dir = fd >= 0 ? fdopendir(fd) : NULL;
    if (!dir)
    {
        if (fd >= 0)
        {
            close(fd);
        }
        usage->partial = 1;
        return;
    }
    for (struct dirent* entry; (entry = readdir(dir));)
    {
        const char* name = entry->d_name;
        if (!strcmp(name, ".") || !strcmp(name, ".."))
        {
            continue;
        }
        if (usage->left <= 0)
        {
            usage->partial = 1;
            break;
        }
        usage->left--;
        struct stat st;
        if (fstatat(fd, name, &st, AT_SYMLINK_NOFOLLOW))
        {
            usage->partial = 1;
            continue;
        }
        if (S_ISDIR(st.st_mode))
        {
            if (depth)
            {
                home_usage(openat(fd, name, O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC), depth - 1, usage);
            }
            else
            {
                usage->partial = 1;
            }
        }
        if (!S_ISREG(st.st_mode) || st.st_size < 0)
        {
            continue;
        }
        const char* ext = strrchr(name, '.');
        int kind = ext && (!strcmp(ext, ".png") || !strcmp(ext, ".jpg") || !strcmp(ext, ".gif") || !strcmp(ext, ".ppm"))
                       ? 0
                   : ext && (!strcmp(ext, ".txt") || !strcmp(ext, ".md") || !strcmp(ext, ".log")) ? 1
                                                                                                  : 2;
        usage->bytes[kind] += (unsigned long long)st.st_size;
    }
    closedir(dir);
}

static struct gui_clock settings_clock;

static inline void inspect_system(enum prefs_page page, prefs_info* info)
{
    if (page == PREFS_NETWORK)
    {
        const char* state = "/run/netd/state";
        char applied[12] = "", method[12] = "", link[20] = "", address6[48] = "", dns[48] = "";
        field_from(state, "interface ", link, sizeof(link));
        field_from(state, "method ", method, sizeof(method));
        field_from(state, "applied ", applied, sizeof(applied));
        field_from(state, "address ", info->address, sizeof(info->address));
        field_from(state, "gateway ", info->gateway, sizeof(info->gateway));
        field_from(state, "address6 ", address6, sizeof(address6));
        field_from("/run/netd/resolv.conf", "nameserver ", dns, sizeof(dns));
        // The temporary resolver control accepts only IPv4.
        strcpy(info->dns, !strchr(dns, ':') && strlen(dns) < sizeof(info->dns) ? dns : "");
        info->first = !strcmp(method, "static");
        snprintf(
            info->summary,
            sizeof(info->summary),
            "%s  %s  %s   DNS %s",
            link,
            (!strcmp(applied, "yes") || address6[0]) ? gui_text("Connected", "已连接") : gui_text("Offline", "未连接"),
            !strcmp(applied, "yes") ? info->address : address6,
            *dns ? dns : "—"
        );
    }
    else if (page == PREFS_TIME)
    {
        char sync[16] = "", date[32] = "";
        field_from("/run/timed.sync", "", sync, sizeof(sync));
        struct tm local;
        if (gui_local_time(&settings_clock, time(NULL), &local))
        {
            strftime(date, sizeof(date), "%Y-%m-%d %H:%M %z", &local);
            gui_report("OK_PREFS local=%s\n", date);
        }
        struct ts_zone choice = settings_clock.choice;
        info->first = choice.city;
        info->zone[0] = 0;
        if (choice.city < 0)
        {
            snprintf(info->zone, sizeof(info->zone), "%d", choice.minutes);
        }
        snprintf(
            info->summary,
            sizeof(info->summary),
            "%s   %s",
            date,
            !strcmp(sync, "ok")            ? gui_text("Synchronized", "已同步")
            : !strcmp(sync, "pending")     ? gui_text("Synchronizing…", "正在同步…")
            : !strcmp(sync, "interrupted") ? gui_text("Sync interrupted", "同步中断")
            : !strcmp(sync, "failed")      ? gui_text("Sync failed", "同步失败")
                                           : gui_text("No sync yet", "尚未同步")
        );
    }
    else if (page == PREFS_STORAGE)
    {
        struct statvfs fs;
        if (!statvfs("/", &fs) && fs.f_frsize)
        {
            unsigned long long unit = fs.f_frsize;
            snprintf(
                info->summary,
                sizeof(info->summary),
                gui_text("/   %llu MiB free of %llu MiB", "/   可用 %llu MiB，共 %llu MiB"),
                fs.f_bavail * unit / 1048576,
                fs.f_blocks * unit / 1048576
            );
        }
        else
        {
            strcpy(info->summary, gui_text("Capacity unavailable", "容量不可用"));
        }
        struct usage usage = {.left = 1024};
        const char* home = getenv("HOME");
        home_usage(home ? open(home, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC) : -1, 5, &usage);
        strcpy(
            info->lines[info->count++],
            usage.partial ? gui_text("Home (partial file sizes)", "主目录（部分文件大小）")
                          : gui_text("Home file sizes", "主目录文件大小")
        );
        const char* names[] =
            {gui_text("Pictures", "图片"), gui_text("Documents", "文档"), gui_text("Other files", "其他文件")};
        for (int i = 0; i < 3; i++)
        {
            snprintf(info->lines[info->count++], 112, "%s    %llu KiB", names[i], usage.bytes[i] / 1024);
        }
        inventory(info, 1);
    }
    else if (page == PREFS_ABOUT)
    {
        char version[64] = "", ram[48] = "";
        field_from("/etc/os-release", "VERSION_ID=", version, sizeof(version));
        snprintf(info->summary, sizeof(info->summary), "ObfuscationOS %s", version);
        struct utsname u;
        if (!uname(&u))
        {
            snprintf(info->lines[info->count++], 112, "%.32s   %.32s  %.32s", u.machine, u.sysname, u.release);
        }
        inventory(info, 0);
        field_from("/proc/meminfo", "MemTotal:", ram, sizeof(ram));
        if (*ram)
        {
            snprintf(info->lines[info->count++], 112, gui_text("Memory   %s", "内存   %s"), ram);
        }
        strcpy(info->lines[info->count++], gui_text("Licences", "许可证"));
        strcpy(info->lines[info->count++], "ObfuscationOS    GNU GPL v3");
        strcpy(info->lines[info->count++], "musl    MIT");
        strcpy(info->lines[info->count++], "/usr/share/licenses");
        DIR* dir = opendir("/usr/share/licenses");
        if (dir)
        {
            for (struct dirent* e; info->count < 80 && (e = readdir(dir));)
            {
                if (e->d_name[0] != '.')
                {
                    snprintf(info->lines[info->count++], 112, "    %.96s", e->d_name);
                }
            }
            closedir(dir);
        }
    }
    else
    {
        info->second = page == PREFS_KEYBOARD;
        gui_seat_options(
            page == PREFS_MOUSE      ? "mouse"
            : page == PREFS_DEFAULTS ? "defaults"
                                     : "keyboard",
            &info->first,
            &info->second
        );
        strcpy(
            info->summary,
            page == PREFS_DEFAULTS
                ? gui_text(
                      "Files uses these programs. Pictures use Viewer.",
                      "文件管理器使用这些程序，图片由看图程序打开。"
                  )
                : gui_text("Refocus a window to use the new settings.", "重新聚焦窗口即可使用新设置。")
        );
    }
}
#endif
