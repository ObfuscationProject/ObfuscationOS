#ifndef OK_TIME_ZONE_H
#define OK_TIME_ZONE_H

#include <stdint.h>
#include <string.h>

#ifndef TS_ZONE_DIR
#define TS_ZONE_DIR "/etc/okgui"
#endif
#define TS_ZONE_PATH TS_ZONE_DIR "/localtime"

/* Append only. Setup checkpoints use these indices, including the original
 * UTC, Beijing, Tokyo and London. Contemporary recurring rules for 2026.
 * POSIX signs are west-positive. Times after / are local before the change. */
static const struct ts_city
{
    const char *en, *zh, *rule;
} ts_cities[] = {
    {"UTC", "协调世界时", "UTC0"},
    {"Beijing", "北京", "CST-8"},
    {"Tokyo", "东京", "JST-9"},
    {"London", "伦敦", "GMT0BST,M3.5.0/1,M10.5.0/2"},
    {"Anchorage", "安克雷奇", "AKST9AKDT,M3.2.0,M11.1.0"},
    {"Los Angeles", "洛杉矶", "PST8PDT,M3.2.0,M11.1.0"},
    {"Phoenix", "菲尼克斯", "MST7"},
    {"Denver", "丹佛", "MST7MDT,M3.2.0,M11.1.0"},
    {"Mexico City", "墨西哥城", "CST6"},
    {"Chicago", "芝加哥", "CST6CDT,M3.2.0,M11.1.0"},
    {"New York", "纽约", "EST5EDT,M3.2.0,M11.1.0"},
    {"Toronto", "多伦多", "EST5EDT,M3.2.0,M11.1.0"},
    {"Halifax", "哈利法克斯", "AST4ADT,M3.2.0,M11.1.0"},
    {"St Johns", "圣约翰斯", "NST3:30NDT,M3.2.0,M11.1.0"},
    {"Bogota", "波哥大", "COT5"},
    {"Lima", "利马", "PET5"},
    {"Caracas", "加拉加斯", "VET4"},
    {"San Juan", "圣胡安", "AST4"},
    {"Sao Paulo", "圣保罗", "BRT3"},
    {"Buenos Aires", "布宜诺斯艾利斯", "ART3"},
    {"Reykjavik", "雷克雅未克", "GMT0"},
    {"Lisbon", "里斯本", "WET0WEST,M3.5.0/1,M10.5.0/2"},
    {"Paris", "巴黎", "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Berlin", "柏林", "CET-1CEST,M3.5.0,M10.5.0/3"},
    {"Helsinki", "赫尔辛基", "EET-2EEST,M3.5.0/3,M10.5.0/4"},
    {"Istanbul", "伊斯坦布尔", "TRT-3"},
    {"Moscow", "莫斯科", "MSK-3"},
    {"Praia", "普拉亚", "CVT1"},
    {"Accra", "阿克拉", "GMT0"},
    {"Lagos", "拉各斯", "WAT-1"},
    {"Johannesburg", "约翰内斯堡", "SAST-2"},
    {"Nairobi", "内罗毕", "EAT-3"},
    {"Port Louis", "路易港", "MUT-4"},
    {"Riyadh", "利雅得", "AST-3"},
    {"Tehran", "德黑兰", "IRST-3:30"},
    {"Dubai", "迪拜", "GST-4"},
    {"Kabul", "喀布尔", "AFT-4:30"},
    {"Karachi", "卡拉奇", "PKT-5"},
    {"Delhi", "德里", "IST-5:30"},
    {"Kathmandu", "加德满都", "NPT-5:45"},
    {"Dhaka", "达卡", "BDT-6"},
    {"Yangon", "仰光", "MMT-6:30"},
    {"Bangkok", "曼谷", "ICT-7"},
    {"Jakarta", "雅加达", "WIB-7"},
    {"Singapore", "新加坡", "SGT-8"},
    {"Shanghai", "上海", "CST-8"},
    {"Hong Kong", "香港", "HKT-8"},
    {"Taipei", "台北", "CST-8"},
    {"Seoul", "首尔", "KST-9"},
    {"Perth", "珀斯", "AWST-8"},
    {"Darwin", "达尔文", "ACST-9:30"},
    {"Adelaide", "阿德莱德", "ACST-9:30ACDT,M10.1.0,M4.1.0/3"},
    {"Brisbane", "布里斯班", "AEST-10"},
    {"Sydney", "悉尼", "AEST-10AEDT,M10.1.0,M4.1.0/3"},
    {"Noumea", "努美阿", "NCT-11"},
    {"Suva", "苏瓦", "FJT-12"},
    {"Auckland", "奥克兰", "NZST-12NZDT,M9.5.0,M4.1.0/3"},
    {"Apia", "阿皮亚", "WST-13"},
    {"Kiritimati", "基里巴斯圣诞岛", "LINT-14"},
    {"Honolulu", "檀香山", "HST10"},
    {"Pago Pago", "帕果帕果", "SST11"}
};

enum
{
    TS_CITY_COUNT = sizeof(ts_cities) / sizeof(ts_cities[0]),
    TS_ZONE_SIZE = 176,
    /* 44-byte header, 6-byte type, 6-byte abbreviation. The second
     * block adds an 8-byte transition, a type index and a city tag. */
    TS_FIRST_BLOCK = 56,
    TS_SECOND_TYPE = TS_FIRST_BLOCK + 44 + 9,
    TS_CITY_TAG = TS_SECOND_TYPE + 12,
    TS_RULE_START = TS_CITY_TAG + 4 + 1,
    TS_RULE_OVERHEAD = TS_RULE_START + 1
};

static const char ts_city_codes[] = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
_Static_assert(TS_CITY_COUNT < sizeof(ts_city_codes), "checkpoint alphabet");

static inline int ts_checkpoint_zone(const char* line, size_t size)
{
    if (size < 15 || memcmp(line, "# setup ", 8) || line[14] != '\n')
    {
        return -1;
    }
    for (int i = 0; i < 6; ++i)
    {
        if (i != 3 && (line[i + 8] < '0' || line[i + 8] > "411021"[i]))
        {
            return -1;
        }
    }
    for (int i = 0; i < TS_CITY_COUNT; ++i)
    {
        if (line[11] == ts_city_codes[i])
        {
            return i;
        }
    }
    return -1;
}

struct ts_zone
{
    int city; /* -1 for a manual offset */
    int minutes;
};

/* Emit a TZif2 file. One sentinel transition in the 64-bit block lets
 * musl 1.2.5 use the POSIX footer from the Unix epoch onwards. */
static inline size_t ts_zone_encode(struct ts_zone choice, unsigned char zone[TS_ZONE_SIZE])
{
    int minutes = choice.minutes;
    if (choice.city < -1 || choice.city >= TS_CITY_COUNT || minutes < -720 || minutes > 840)
    {
        return 0;
    }
    const char* rule = NULL;
    if (choice.city >= 0)
    {
        rule = ts_cities[choice.city].rule;
        const char* p = rule;
        while (*p >= 'A' && *p <= 'Z')
        {
            ++p;
        }
        int sign = *p == '-' ? 1 : -1;
        p += *p == '-' || *p == '+';
        minutes = 0;
        while (*p >= '0' && *p <= '9')
        {
            minutes = 10 * minutes + *p++ - '0';
        }
        minutes = sign * (minutes * 60 + (*p == ':' ? (p[1] - '0') * 10 + p[2] - '0' : 0));
    }
    memset(zone, 0, TS_ZONE_SIZE);
    memcpy(zone, "TZif2", 5);
    zone[39] = 1;
    zone[43] = 6;
    uint32_t offset = (uint32_t)(minutes * 60);
    for (unsigned i = 0; i < 4; ++i)
    {
        zone[44 + i] = (unsigned char)(offset >> (24 - 8 * i));
    }
    zone[50] = minutes < 0 ? '-' : '+';
    if (minutes < 0)
    {
        minutes = -minutes;
    }
    zone[51] = (unsigned char)('0' + minutes / 600);
    zone[52] = (unsigned char)('0' + minutes / 60 % 10);
    zone[53] = (unsigned char)('0' + minutes % 60 / 10);
    zone[54] = (unsigned char)('0' + minutes % 10);
    memcpy(zone + TS_FIRST_BLOCK, zone, 44);
    zone[TS_FIRST_BLOCK + 35] = 1;
    memcpy(zone + TS_SECOND_TYPE, zone + 44, 12);
    /* A second, unreferenced abbreviation preserves the city when two
     * places share the same rule. The first remains the UTC offset. */
    zone[TS_FIRST_BLOCK + 43] = 10;
    zone[TS_CITY_TAG] = 'O';
    zone[TS_CITY_TAG + 1] = 'K';
    zone[TS_CITY_TAG + 2] = choice.city < 0 ? '-' : ts_city_codes[choice.city];
    zone[TS_RULE_START - 1] = '\n';
    char fixed[] = "<+0000>-00:00";
    if (!rule)
    {
        memcpy(fixed + 1, zone + 50, 5);
        fixed[7] = zone[50] == '+' ? '-' : '+';
        memcpy(fixed + 8, zone + 51, 2);
        memcpy(fixed + 11, zone + 53, 2);
        rule = fixed;
    }
    size_t n = strlen(rule);
    if (n > TS_ZONE_SIZE - TS_RULE_OVERHEAD)
    {
        return 0;
    }
    memcpy(zone + TS_RULE_START, rule, n);
    zone[TS_RULE_START + n] = '\n';
    return TS_RULE_OVERHEAD + n;
}

/* Only accept an exact product record. Never feed unchecked counts, paths
 * or transition expressions from disk to a libc parser. */
static inline int ts_zone_decode(const unsigned char* bytes, size_t size, struct ts_zone* out)
{
    if (size <= TS_RULE_OVERHEAD || size > TS_ZONE_SIZE)
    {
        return -1;
    }
    struct ts_zone choice = {.city = -1};
    if (bytes[TS_CITY_TAG + 2] == '-')
    {
        uint32_t offset = 0;
        for (unsigned i = 44; i < 48; ++i)
        {
            offset = (offset << 8) | bytes[i];
        }
        choice.minutes = (int32_t)offset / 60;
    }
    else
    {
        for (int i = 0; i < TS_CITY_COUNT; ++i)
        {
            if (bytes[TS_CITY_TAG + 2] == ts_city_codes[i])
            {
                choice.city = i;
                break;
            }
        }
    }
    unsigned char canonical[TS_ZONE_SIZE];
    if (ts_zone_encode(choice, canonical) != size || memcmp(bytes, canonical, size))
    {
        return -1;
    }
    *out = choice;
    return 0;
}
#endif
