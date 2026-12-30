#include "../../time/zone.h"
#include "setup.h"

#include <stdio.h>
#include <string.h>

/* The installer can preview a language before the session saves it. */
static const char* setup_text(const struct setup* a, const char* en, const char* zh)
{
    gui_locale previous = gui_names_locale();
    gui_locale locale = a->prefs.language ? GUI_LOCALE_ZH : GUI_LOCALE_EN;
    if (locale == previous)
    {
        return gui_text(en, zh);
    }
    gui_names_configure(gui_names_style(), locale);
    const char* label = gui_text(en, zh);
    gui_names_configure(gui_names_style(), previous);
    return label;
}

#define T(en, zh) setup_text(a, en, zh)

const char* setup_event_text(const struct setup* a, int event)
{
    switch (event)
    {
        case LISTED:
            return T("No disks found. Connect a drive and scan again.", "没有找到磁盘。请连接磁盘后重新扫描。");
        case CHECKING:
            return T("Checking the installation image", "正在检查安装映像");
        case WRITING:
            return T("Writing the system", "正在写入系统");
        case VERIFYING:
            return T("Reading back and checking every block", "正在读回并检查每个数据块");
        case COMPLETE:
            return T("System verified and saved", "系统已验证并保存");
        case CHANGED:
            return T("The disk changed. Check its connection and scan again.", "磁盘已更改。请检查连接并重新扫描。");
        case DENIED:
            return T("The selection expired. Scan again and review the disk.", "选择已过期。请重新扫描并核对磁盘。");
        case BAD_IMAGE:
            return T("Image check failed. Make a new installation drive.", "映像检查失败。请重新制作安装盘。");
        case READ_FAILED:
            return T("Cannot read the disk. Check the cable and scan again.", "无法读取磁盘。请检查连接并重新扫描。");
        case WRITE_FAILED:
            return T("Write failed. Reconnect the disk and reinstall.", "写入失败。请重新连接磁盘并重新安装。");
        case VERIFY_FAILED:
            return T("Verification failed. Check the drive and reinstall.", "验证失败。请检查磁盘并重新安装。");
        case SAVE_FAILED:
            return T("Cannot save. Check free space and try again.", "无法保存。请检查可用空间后重试。");
        case RESTARTING:
            return T("Restarting…", "正在重新启动…");
        case REBOOT_FAILED:
            return T("Use Restart in the desktop power menu.", "请在桌面电源菜单中选择重新启动。");
        default:
            return T(
                "Waiting for the installer. Reopen it if this persists.",
                "正在等待安装服务。若一直没有响应，请重新打开安装器。"
            );
    }
}

static const char* contents(struct setup* a, unsigned type)
{
    static const char* const labels[][2] = {
        {"Unrecognized", "未知格式"},
        {"Live system", "安装系统"},
        {"Partitions", "分区表"},
        {"Invalid table", "分区表异常"},
        {"Linux / ext4", "Linux / ext4"},
        {"FAT / exFAT", "FAT / exFAT"},
        {"NTFS", "NTFS"},
        {"ObfuscationOS", "ObfuscationOS"},
        {"Empty", "空白"},
        {"Unfinished", "未完成"},
        {"Free space", "未分配空间"}
    };
    return labels[type][a->prefs.language];
}

static const char* state(struct setup* a, unsigned status)
{
    static const char* const labels[][2] = {
        {"Available", "可安装"},
        {"In use", "使用中"},
        {"Too small", "空间不足"},
        {"Unavailable", "不可用"},
        {"Occupied", "已占用或保留"}
    };
    return labels[status][a->prefs.language];
}

static const char* title(struct setup* a)
{
    static const char* const titles[][2] = {
        {"Choose your language", "选择语言"},
        {"Choose your keyboard", "选择键盘布局"},
        {"Choose your time zone", "选择时区"},
        {"Choose a desktop background", "选择桌面背景"},
        {"Your account", "创建账户"},
        {"Network (optional)", "网络（可选）"},
        {"Looking for disks", "正在查找磁盘"},
        {"Where should we install?", "选择安装位置"},
        {"Review what will be erased", "确认要清除的内容"},
        {"Installing ObfuscationOS", "正在安装 ObfuscationOS"},
        {"Ready to start", "安装完成"},
        {"Installation stopped", "安装已停止"}
    };
    return titles[a->page][a->prefs.language];
}

static const char* choice(struct setup* a, int i)
{
    static const char* const languages[] = {"English", "简体中文"};
    static const char* const keyboards[][2] = {
        {"English (US)", "英语（美国）"},
        {"English (UK, ASCII)", "英语（英国，ASCII）"}
    };
    static const char* const looks[][2] = {{"Night hills", "夜山"}, {"Paper", "白日"}, {"Plain ink", "纯墨"}};
    int lang = a->prefs.language;
    return a->page == LANGUAGE ? languages[i] : a->page == KEYBOARD ? keyboards[i][lang] : looks[i][lang];
}

struct view
{
    struct setup* app;
    gui_canvas* canvas;
    int x, y;
};

static void label(struct view* v, int x, int y, int width, const char* s, uint32_t color, int heading)
{
    struct setup* a = v->app;
    gui_fontset* f = heading ? a->heading : a->text[a->prefs.large];
    size_t n = strlen(s);
    if (!heading && gui_text_width(f, s, n) > width)
    {
        f = a->text[0];
    }
    if (gui_text_width(f, s, n) > width)
    {
        a->clipped = 1;
    }
    gui_draw_text(v->canvas, f, v->x + x, v->y + y, s, n, color);
}

static void control(struct view* v, int x, int y, int width, int height, int action)
{
    struct setup* a = v->app;
    a->controls[a->total++] = (struct control){{v->x + x, v->y + y, width, height}, action};
    if (a->focus == action)
    {
        gui_frame(v->canvas, v->x + x - 4, v->y + y - 4, width + 8, height + 8, 2, GUI_ACCENT);
    }
}

static void button(struct view* v, int x, int y, int width, int action, const char* s)
{
    struct setup* a = v->app;
    int disabled = action == NEXT && a->page == REVIEW && !setup_matches(a);
    int primary = action == NEXT && !disabled;
    if (!disabled)
    {
        gui_box_shadow(v->canvas, v->x + x, v->y + y, width, 40, 6, 3, OK_THEME_SHADOW);
    }
    gui_box(
        v->canvas,
        v->x + x,
        v->y + y,
        width,
        40,
        6,
        disabled  ? GUI_SEPARATOR
        : primary ? GUI_ACCENT
                  : GUI_CANVAS_BG,
        disabled ? GUI_SEPARATOR : GUI_BORDER,
        1
    );
    gui_fontset* font = a->text[a->prefs.large];
    size_t n = strlen(s);
    if (gui_text_width(font, s, n) > width - 16)
    {
        font = a->text[0];
    }
    int left = (width - gui_text_width(font, s, n)) / 2;
    int baseline = (40 - gui_fontset_line_height(font)) / 2 + gui_fontset_ascent(font);
    if (left < 4)
    {
        a->clipped = 1;
    }
    gui_draw_text(
        v->canvas,
        font,
        v->x + x + left,
        v->y + y + baseline,
        s,
        n,
        disabled  ? GUI_TEXT_SECONDARY
        : primary ? GUI_SURFACE
                  : GUI_TEXT
    );
    if (!disabled)
    {
        control(v, x, y, width, 40, action);
    }
}

static void disk_line(struct view* v, int y, unsigned i, int selected)
{
    struct setup* a = v->app;
    const struct setup_reply* row = &a->rows[i];
    char buf[80];
    uint32_t color = selected ? GUI_SURFACE : GUI_TEXT;
    gui_box(v->canvas, v->x + 32, v->y + y, WIDTH - 64, 54, 6, selected ? GUI_BORDER : GUI_SURFACE, GUI_BORDER, 1);
    label(v, 46, y + 22, 330, row->target, color, 0);
    snprintf(buf, sizeof(buf), "%llu MiB", (unsigned long long)(row->sectors / 2048));
    label(v, 388, y + 22, 220, buf, color, 0);
    label(v, 656, y + 22, 128, state(a, row->state), color, 0);
    label(v, 46, y + 45, 606, row->model, color, 0);
    label(v, 656, y + 45, 128, contents(a, row->content), color, 0);
    if (a->page == DISKS)
    {
        control(v, 32, y, WIDTH - 64, 54, CHOICE + (int)i);
    }
}

static void entry(struct view* v, int y)
{
    struct setup* a = v->app;
    int focused = a->focus == FIELD;
    gui_box(
        v->canvas,
        v->x + 32,
        v->y + y,
        WIDTH - 64,
        44,
        6,
        GUI_SURFACE,
        focused ? GUI_ACCENT : GUI_BORDER,
        focused ? 2 : 1
    );
    control(v, 32, y, WIDTH - 64, 44, FIELD);
    label(v, 48, y + 29, 720, a->typed, GUI_TEXT, 0);
    if (!focused)
    {
        return;
    }
    int offset = gui_text_width(a->text[a->prefs.large], a->typed, strlen(a->typed));
    gui_fill(v->canvas, v->x + 49 + offset, v->y + y + 10, 2, 24, GUI_ACCENT);
}

void setup_draw(struct setup* a, gui_canvas* canvas, int x, int y)
{
    struct view view = {a, canvas, x, y}, *v = &view;
    a->total = a->clipped = 0;
    gui_fill(canvas, x, y, WIDTH, HEIGHT, GUI_CANVAS_BG);
    gui_fill(canvas, x, y, WIDTH, 68, OK_THEME_DAI);
    gui_fill_round(canvas, x + 28, y + 16, 36, 36, 6, GUI_ACCENT);
    label(v, 36, 43, 26, "装", GUI_SURFACE, 1);
    label(
        v,
        82,
        42,
        420,
        a->first ? T("First start", "首次启动") : T("Install ObfuscationOS", "安装 ObfuscationOS"),
        GUI_SURFACE,
        0
    );
    button(
        v,
        618,
        14,
        176,
        SIZE,
        a->prefs.large ? T("Normal text  F2", "标准文字  F2") : T("Large text  F2", "大号文字  F2")
    );
    label(v, 32, 111, 760, a->show_log ? T("Installation log", "安装日志") : title(a), GUI_TEXT, 1);
    const char* next = T("Continue", "继续");
    char buf[160];
    if (a->show_log)
    {
        if (!a->lines)
        {
            label(
                v,
                32,
                156,
                760,
                T("No events yet. Close the log with F3.", "暂无记录。按 F3 关闭日志。"),
                GUI_TEXT,
                0
            );
        }
        for (unsigned i = 0; i < a->lines; ++i)
        {
            label(v, 32, 156 + 31 * (int)i, 760, a->log[i], GUI_TEXT, 0);
        }
    }
    else if (a->page <= LOOK)
    {
        label(
            v,
            32,
            148,
            760,
            a->page == ZONE ? (a->first ? T("Type a city name or use the arrows.", "输入城市英文名或使用方向键。")
                                        : T("Live system only. Type a city name or use the arrows.",
                                            "仅更改现场系统。输入城市英文名或使用方向键。"))
            : a->page == KEYBOARD
                ? T("Try the keys below. Passwords use 1–128 printable ASCII characters.",
                    "请在下方试用键盘。口令限 1 至 128 个可打印的 ASCII 字符。")
                : T("Use the arrow keys to choose, then press Enter.", "使用方向键选择，然后按回车键。"),
            GUI_TEXT_SECONDARY,
            0
        );
        int start = a->page == ZONE ? (int)setup_selection(a) / VISIBLE * VISIBLE : 0;
        for (int i = start; i < setup_choices(a) && i < start + VISIBLE; ++i)
        {
            int top = 172 + (i - start) * 60, current = setup_selection(a) == (unsigned)i;
            gui_box(canvas, x + 32, y + top, 760, 48, 6, current ? GUI_BORDER : GUI_SURFACE, GUI_BORDER, 1);
            if (a->page == ZONE)
            {
                snprintf(buf, sizeof(buf), "%s   %s", ts_cities[i].en, ts_cities[i].zh);
            }
            label(v, 52, top + 31, 700, a->page == ZONE ? buf : choice(a, i), current ? GUI_SURFACE : GUI_TEXT, 0);
            if (current)
            {
                gui_disc(canvas, x + 764, y + top + 24, 6, OK_THEME_GAMBOGE);
            }
            control(v, 32, top, 760, 48, CHOICE + i);
        }
        if (a->page == KEYBOARD)
        {
            entry(v, 316);
        }
        if (a->page == ZONE)
        {
            button(v, 174, 478, 140, PREVIOUS, T("Previous", "上一个"));
            button(v, 328, 478, 140, FOLLOWING, T("Next", "下一个"));
            snprintf(buf, sizeof(buf), "%d / %d", (int)setup_selection(a) + 1, TS_CITY_COUNT);
            label(v, 490, 506, 88, buf, GUI_TEXT, 0);
        }
        if (a->page == LOOK)
        {
            label(
                v,
                32,
                396,
                760,
                T("Your new password will also be the first administrator password.",
                  "接下来设置账户名和口令。管理员的初始口令与此相同。"),
                GUI_TEXT,
                0
            );
        }
        if (a->page != LANGUAGE)
        {
            button(v, 32, 478, 120, BACK, T("Back", "上一步"));
        }
    }
    else if (a->page == NETWORK)
    {
        label(
            v,
            32,
            174,
            760,
            a->network ? T("Use automatic wired networking (DHCP)?", "是否使用自动有线网络（DHCP）？")
                       : T("This image has no network service.", "此映像没有网络服务。"),
            GUI_TEXT,
            0
        );
        label(
            v,
            32,
            216,
            760,
            T("Skip to finish without configuring a network. You can work offline.", "跳过网络配置即可离线使用。"),
            GUI_TEXT,
            0
        );
        if (a->network)
        {
            button(v, 32, 478, 216, SKIP, T("Skip network", "跳过网络配置"));
        }
        next = a->network ? T("Use DHCP", "使用 DHCP") : T("Skip network", "跳过网络配置");
    }
    else if (a->page == SCAN)
    {
        label(
            v,
            32,
            170,
            760,
            T("Checking available space. Empty partitions are checked in full.",
              "正在检查可用空间。空白分区将被完整检查。"),
            GUI_TEXT,
            0
        );
        next = NULL;
    }
    else if (a->page == DISKS)
    {
        label(
            v,
            32,
            144,
            760,
            T("Choose a disk, empty partition or free space. Allow 128 MiB for ext4.",
              "选择整块磁盘、空白分区或未分配空间。ext4 至少需要 128 MiB。"),
            GUI_TEXT,
            0
        );
        for (unsigned i = a->top; i < a->count && i < a->top + VISIBLE; ++i)
        {
            disk_line(v, 162 + (int)(i - a->top) * 62, i, i == a->selected);
        }
        snprintf(buf, sizeof(buf), "%u / %u", a->selected + 1, a->count);
        label(v, 32, 441, 160, buf, GUI_TEXT, 0);
        button(v, 32, 478, 100, BACK, T("Back", "上一步"));
        button(v, 152, 478, 126, RESCAN, T("Rescan", "重新扫描"));
        button(v, 298, 478, 84, PREVIOUS, T("Up", "上移"));
        button(v, 402, 478, 96, FOLLOWING, T("Down", "下移"));
        next = a->rows[a->selected].state == AVAILABLE ? T("Review", "核对") : NULL;
        if (!next)
        {
            label(
                v,
                196,
                441,
                596,
                T("Choose another target or reconnect it and rescan.", "请选择其他位置，或重新连接后扫描。"),
                GUI_ACCENT,
                0
            );
        }
    }
    else if (a->page == REVIEW)
    {
        const struct setup_reply* row = &a->rows[a->selected];
        disk_line(v, 142, a->selected, 0);
        label(
            v,
            32,
            242,
            760,
            row->content == CONTENT_GAP ? T("Create a GPT partition here. Keep all existing partitions.",
                                            "将在此创建 GPT 分区，保留所有现有分区。")
            : row->part                 ? T("Only this partition will be erased. Other partitions will be kept.",
                                            "仅清除此分区。其他分区将保留。")
                                        : T("Replace all partitions and data with one new GPT partition.",
                                            "此磁盘上的所有分区和数据将被一个新 GPT 分区取代。"),
            GUI_ACCENT,
            0
        );
        label(
            v,
            32,
            278,
            760,
            T("Back up anything you want to keep. This cannot be undone.", "请先备份重要数据。此操作无法撤销。"),
            GUI_TEXT,
            0
        );
        snprintf(buf, sizeof(buf), T("Type %s below to confirm.", "请在下方输入 %s 以确认。"), row->target);
        label(v, 32, 332, 760, buf, GUI_TEXT, 0);
        entry(v, 350);
        label(
            v,
            32,
            435,
            760,
            T("The system uses up to 128 GiB. Extra space stays unused.", "系统最多使用 128 GiB，超出部分将保留不用。"),
            GUI_TEXT_SECONDARY,
            0
        );
        button(v, 32, 478, 120, BACK, T("Back", "上一步"));
        next =
            row->content == CONTENT_GAP ? T("Create and install", "创建并安装") : T("Erase and install", "清除并安装");
    }
    else if (a->page == PROGRESS)
    {
        label(v, 32, 169, 760, setup_event_text(a, a->stage), GUI_TEXT, 0);
        gui_fill(canvas, x + 32, y + 207, 760, 12, GUI_SEPARATOR);
        gui_fill(canvas, x + 32, y + 207, (int)(760 * a->percent / 100), 12, GUI_ACCENT);
        snprintf(buf, sizeof(buf), "%u%%", a->percent);
        label(v, 32, 254, 180, buf, GUI_TEXT, 0);
        label(
            v,
            32,
            308,
            760,
            T("Keep the computer on and the drives connected.", "请保持电源和磁盘连接。"),
            GUI_TEXT,
            0
        );
    }
    else if (a->page == DONE)
    {
        label(v, 32, 165, 760, setup_event_text(a, COMPLETE), GUI_TEXT, 0);
        label(
            v,
            32,
            210,
            760,
            T("After shutdown, remove the live drive. Keep the installed disk first.",
              "关机后移除安装盘。将已安装的磁盘排在系统盘首位。"),
            GUI_TEXT,
            0
        );
        label(
            v,
            32,
            248,
            760,
            T("Boot details · No firmware loader. Use the matching distro/kernel.bin.",
              "启动详情 · 未安装固件引导程序。请使用对应的 distro/kernel.bin。"),
            GUI_TEXT,
            0
        );
        const char* boot =
#if defined(__x86_64__)
            T("x86_64   BIOS boots kernel.bin as the first IDE drive.",
              "x86_64   BIOS 从第一块 IDE 磁盘 kernel.bin 引导。");
#elif defined(__i386__)
            T("i386   BIOS boots kernel.bin as the first IDE drive.",
              "i386   BIOS 从第一块 IDE 磁盘 kernel.bin 引导。");
#elif defined(__aarch64__)
            "aarch64   -M virt -cpu cortex-a57 -kernel kernel.bin";
#elif defined(__arm__)
            "arm32   -M virt -cpu cortex-a15 -kernel kernel.bin";
#elif defined(__riscv)
#if __riscv_xlen == 64
            "rv64   -M virt -bios none -kernel kernel.bin";
#else
            "rv32   -M virt -bios none -kernel kernel.bin";
#endif
#elif defined(__loongarch__)
            "loongarch64   -M virt -kernel kernel.bin";
#elif defined(__mips__) && __SIZEOF_POINTER__ == 8
            "mips64   -M malta -cpu MIPS64R2-generic -kernel kernel.bin";
#elif defined(__mips__)
            "mips   -M malta -kernel kernel.bin";
#elif defined(__powerpc__)
            "ppc   -M ppce500 -cpu e500v2_v22 -smp 1 -kernel kernel.bin";
#else
#error Unknown installer profile
#endif
        label(v, 32, 286, 760, boot, GUI_TEXT, 0);
        if (a->selected < a->count && a->rows[a->selected].logical == 4096)
        {
            label(
                v,
                32,
                324,
                760,
                T("Keep 4096-byte sectors. Use scripts/qemu_desktop.py with",
                  "保留 4096 字节扇区。运行 scripts/qemu_desktop.py 并添加"),
                GUI_TEXT,
                0
            );
            label(
                v,
                32,
                362,
                760,
                T("--storage nvme --sector-size 4096. See docs/INSTALLING.md.",
                  "--storage nvme --sector-size 4096。详见 docs/INSTALLING.md。"),
                GUI_TEXT,
                0
            );
        }
        else
        {
            label(
                v,
                32,
                324,
                760,
                T("In a matching release, use the installed image as disk.img.",
                  "使用相同版本的发行包时，请将已安装的磁盘映像用作 disk.img。"),
                GUI_TEXT,
                0
            );
            label(
                v,
                32,
                362,
                760,
                T("Start with ./start.sh or start.cmd. See docs/INSTALLING.md.",
                  "运行 ./start.sh 或 start.cmd。详见 docs/INSTALLING.md。"),
                GUI_TEXT,
                0
            );
        }
        if (a->error)
        {
            label(v, 32, 400, 760, setup_event_text(a, a->error), GUI_ACCENT, 0);
        }
    }
    else if (a->page == FAILED)
    {
        label(v, 32, 174, 760, setup_event_text(a, a->error), GUI_ACCENT, 0);
    }
    if (a->page >= PROGRESS)
    {
        button(
            v,
            32,
            478,
            174,
            LOG,
            a->show_log ? T("Hide log  F3", "隐藏日志  F3") : T("Show log  F3", "显示日志  F3")
        );
        button(v, 228, 478, 148, SAVE, T("Save log", "保存日志"));
        if (a->saved)
        {
            label(
                v,
                32,
                442,
                760,
                a->saved == 2
                    ? T("Log saved in your home folder.", "日志已保存到主文件夹。")
                    : T("Cannot save. Move the previous log and retry.", "无法保存。请移走上次保存的日志后重试。"),
                GUI_TEXT,
                0
            );
        }
        next = a->page == DONE ? T("Restart", "重新启动") : a->page == FAILED ? T("Scan again", "重新扫描") : NULL;
    }
    if ((a->first || a->page == ZONE) && a->error)
    {
        label(v, 32, 442, 760, setup_event_text(a, a->error), GUI_ACCENT, 0);
    }
    if (next)
    {
        button(v, 580, 478, 212, NEXT, next);
    }
}

int setup_fonts(struct setup* a, const gui_font_data* data)
{
    a->text[0] = gui_font_data_open(data, GUI_FACE_UI, 16);
    a->text[1] = gui_font_data_open(data, GUI_FACE_UI, 20);
    a->heading = gui_font_data_open(data, GUI_FACE_BOLD, 24);
    return a->text[0] && a->text[1] && a->heading;
}
