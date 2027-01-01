/*
 * Unit tests of the pinyin engine (hosted, no Wayland): the dictionary's
 * admission, segmentation, ranking, paging, the keys, learning and the
 * learned file, whole and damaged.
 *
 *   ime_tests DICTIONARY FONT_DIR|--score=LIST
 */
#include "engine.h"
#include "panel.h"

#include <time.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;

#define CHECK(what, ...)                                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        ++checks;                                                                                                      \
        if (!(what))                                                                                                   \
        {                                                                                                              \
            ++failures;                                                                                                \
            printf("FAIL %s:%d %s: ", __FILE__, __LINE__, #what);                                                      \
            printf(__VA_ARGS__);                                                                                       \
            putchar('\n');                                                                                             \
        }                                                                                                              \
    } while (0)

static ime_dict dict;
static ime_learn learn;
static ime_engine engine;
static char committed[4096]; /* everything the keys committed */

static int press(uint16_t sym, const char* text, uint32_t mods, uint32_t code)
{
    char commit[IME_COMMIT];
    gui_key key = {.sym = sym, .mods = mods, .pressed = 1, .code = code};
    snprintf(key.utf8, sizeof(key.utf8), "%s", text);
    int taken = ime_engine_key(&engine, &key, commit);
    strcat(committed, commit);
    return taken;
}

static int character(char c)
{
    char text[2] = {c, 0};
    return press(GUI_KEY_CHAR, text, 0, 0);
}

static void type(const char* text)
{
    for (; *text; ++text)
    {
        character(*text);
    }
}

static int release(uint32_t code)
{
    char commit[IME_COMMIT];
    gui_key key = {.sym = GUI_KEY_MODIFIER, .code = code};
    int taken = ime_engine_key(&engine, &key, commit);
    strcat(committed, commit);
    return taken;
}

/* A fresh engine in Chinese, without learned words. */
static void restart(void)
{
    ime_engine_free(&engine);
    ime_learn_free(&learn);
    if (ime_learn_init(&learn) || ime_engine_init(&engine, &dict, &learn))
    {
        abort();
    }
    engine.chinese = 1;
    committed[0] = 0;
}

static const char* candidate(int index)
{
    static char text[IME_TEXT];
    ime_engine_candidate(&engine, index, text);
    return text;
}

static const char* preedit(void)
{
    static char text[512];
    ime_engine_preedit(&engine, text, sizeof(text));
    return text;
}

static int place_of(const char* text)
{
    for (int index = 0; index < ime_engine_candidates(&engine); ++index)
    {
        if (!strcmp(candidate(index), text))
        {
            return index;
        }
    }
    return -1;
}

/* ---- the dictionary ---------------------------------------------------------- */

static void test_dictionary(const char* data, size_t size)
{
    ime_dict other;
    CHECK(
        dict.syllables == 406 && dict.characters > 6700,
        "%u syllables, %u characters",
        dict.syllables,
        dict.characters
    );
    char* copy = malloc(size + 1);
    memcpy(copy, data, size);
    copy[size] = 0;
    CHECK(ime_dict_open(&other, copy, size - 1) == -1, "one byte short");
    CHECK(ime_dict_open(&other, copy, size + 1) == -1, "one byte more");
    CHECK(ime_dict_open(&other, copy, 0) == -1 && ime_dict_open(&other, copy, 87) == -1, "less than a header");
    for (size_t at = 0; at < size; at += at < 200 ? 1 : size / 37)
    {
        copy[at] = (char)(copy[at] ^ 0x10);
        CHECK(ime_dict_open(&other, copy, size) == -1, "byte %zu changed", at);
        copy[at] = data[at];
    }
    CHECK(ime_dict_open(&other, copy, size) == 0, "restored");
    if (dict.matrix)
    {
        /* A corrupt class must fail even if the file checksum is valid. */
        copy[dict.tags[1] - dict.data] = (char)IME_CLASSES;
        uint32_t checksum = 0x811c9dc5u;
        for (size_t at = 16; at < size; ++at)
        {
            checksum = (checksum ^ (uint8_t)copy[at]) * 0x01000193u;
        }
        for (int i = 0; i < 4; ++i)
        {
            copy[12 + i] = (char)(checksum >> (8 * i));
        }
        CHECK(ime_dict_open(&other, copy, size) == -1, "invalid language model tag");
    }
    free(copy);

    char name[IME_SYLLABLE + 1];
    int syllable = ime_dict_syllable(&dict, "zhuang", 6);
    CHECK(syllable >= 0 && ime_dict_name(&dict, (unsigned)syllable, name) == 6 && !strcmp(name, "zhuang"), "zhuang");
    CHECK(ime_dict_syllable(&dict, "zhuan", 5) >= 0 && ime_dict_syllable(&dict, "zhuan", 5) != syllable, "zhuan");
    CHECK(ime_dict_syllable(&dict, "zh", 2) == -1 && ime_dict_syllable(&dict, "v", 1) == -1, "no syllables");
    CHECK(ime_dict_syllable(&dict, "lue", 3) == ime_dict_syllable(&dict, "lve", 3), "lue is lve");
    CHECK(ime_dict_has(&dict, 0x4e2d) && !ime_dict_has(&dict, 0x570b) && !ime_dict_has(&dict, 0xffff), "characters");
    uint16_t low, high;
    CHECK(ime_dict_prefix(&dict, "zh", 2, &low, &high) && high - low > 15, "zh starts %d", high - low);
    CHECK(!ime_dict_prefix(&dict, "xz", 2, &low, &high) && !ime_dict_prefix(&dict, "", 0, &low, &high), "none");
}

/* ---- segmentation and ranking --------------------------------------------------- */

static void test_segmentation(void)
{
    static const struct
    {
        const char *typed, *cut, *first;
    } cases[] = {
        {"nihao", "ni'hao", "你好"},
        {"xian", "xian", "先"},
        {"xi'an", "xi'an", "西安"},
        {"fangan", "fang'an", "方案"},
        {"zhongguo", "zhong'guo", "中国"},
        {"lvse", "lv'se", "绿色"},
        {"celue", "ce'lue", "策略"},
        {"zhg", "zh'g", "中国"},
        {"z'h", "z'h", NULL},
        {"woaibeijingtiananmen", "wo'ai'bei'jing'tian'an'men", "我爱北京天安门"},
        {"jintiantianqihenhao", "jin'tian'tian'qi'hen'hao", "今天天气很好"},
        {"qingshurumima", "qing'shu'ru'mi'ma", "请输入密码"},
        {"zheshiyigecaozuoxitong", "zhe'shi'yi'ge'cao'zuo'xi'tong", "这是一个操作系统"},
        {"nihaoma", "ni'hao'ma", "你好吗"},
        {"zhongh", "zhong'h", NULL},
        {"ni'", "ni'", "你"},
        {"i", "i", NULL},
        {"vvv", "vvv", NULL},
        {"nihaov", "ni'hao'v", NULL},
    };

    for (size_t index = 0; index < sizeof(cases) / sizeof(*cases); ++index)
    {
        restart();
        type(cases[index].typed);
        CHECK(!strcmp(preedit(), cases[index].cut), "%s cut as %s", cases[index].typed, preedit());
        if (cases[index].first)
        {
            CHECK(!strcmp(candidate(0), cases[index].first), "%s gives %s", cases[index].typed, candidate(0));
        }
    }
    restart();
    type("xian");
    CHECK(place_of("西安") > 0, "xian also offers xi'an");
    restart();
    type("vvv");
    CHECK(ime_engine_candidates(&engine) == 0, "no candidates for vvv");
    character(' ');
    CHECK(!strcmp(committed, "vvv"), "a blank commits what is no pinyin: %s", committed);
    /* The longest input, in the worst cases for the search. */
    static const char* const heavy[] = {"s", "zh", "a", "n''", "ang", "x'"};
    for (size_t index = 0; index < sizeof(heavy) / sizeof(*heavy); ++index)
    {
        restart();
        for (int count = 0; count < 60; ++count)
        {
            type(heavy[index]);
        }
        CHECK(engine.length <= IME_INPUT && strlen(preedit()) < 3 * IME_INPUT, "%s fills the input", heavy[index]);
        for (int count = 0; count < 60 && ime_engine_composing(&engine); ++count)
        {
            press(GUI_KEY_BACKSPACE, "", 0, 0);
        }
        CHECK(!ime_engine_composing(&engine) && !*committed, "and is erased");
    }
}

static void test_ranking(void)
{
    restart();
    type("shi");
    int count = ime_engine_candidates(&engine);
    CHECK(count > 60 && place_of("是") == 0, "%d for shi, first %s", count, candidate(0));
    for (int index = 1; index < engine.count; ++index)
    {
        CHECK(
            engine.candidates[index - 1].end > engine.candidates[index].end
                || (engine.candidates[index - 1].end == engine.candidates[index].end
                    && engine.candidates[index - 1].cost <= engine.candidates[index].cost),
            "candidate %d is out of order",
            index
        );
    }
    for (int index = 0; index < count; ++index)
    {
        char text[IME_TEXT];
        snprintf(text, sizeof(text), "%s", candidate(index));
        CHECK(place_of(text) == index, "%s twice", text);
    }
    restart();
    type("beijing");
    CHECK(
        place_of("北京") == 0 && place_of("背景") > 0 && place_of("北") > place_of("背景"),
        "words before characters"
    );
}

/* ---- the keys ----------------------------------------------------------------------- */

static void test_paging(void)
{
    restart();
    type("shi");
    int count = ime_engine_candidates(&engine);
    press(GUI_KEY_PAGE_UP, "", 0, 0);
    CHECK(engine.selected == 0, "no page before the first");
    press(GUI_KEY_PAGE_DOWN, "", 0, 0);
    CHECK(engine.selected == IME_PAGE, "the second page");
    character('=');
    CHECK(engine.selected == 2 * IME_PAGE, "= is the next page");
    character('-');
    press(GUI_KEY_DOWN, "", 0, 0);
    CHECK(engine.selected == IME_PAGE + 1, "down");
    char wanted[IME_TEXT];
    snprintf(wanted, sizeof(wanted), "%s", candidate(IME_PAGE + 2));
    character('3');
    CHECK(!strcmp(committed, wanted), "3 on the second page: %s, wanted %s", committed, wanted);
    CHECK(!ime_engine_composing(&engine), "done");
    restart();
    type("shi");
    for (int page = 0; page < 1000; ++page)
    {
        press(GUI_KEY_RIGHT, "", 0, 0);
    }
    CHECK(engine.selected == (count - 1) / IME_PAGE * IME_PAGE, "the last page starts at %d", engine.selected);
    for (int row = 0; row < 20; ++row)
    {
        press(GUI_KEY_DOWN, "", 0, 0);
    }
    CHECK(engine.selected == count - 1, "the last candidate");
    if (count % IME_PAGE)
    {
        character('7');
        CHECK(ime_engine_composing(&engine) && !*committed, "a number without a candidate does nothing");
    }
}

static void test_choosing(void)
{
    restart();
    type("woaibeijing");
    int here = place_of("我");
    CHECK(here > 0, "我 is offered");
    ime_engine_choose(&engine, here, committed);
    CHECK(!strcmp(preedit(), "我ai'bei'jing"), "part chosen: %s", preedit());
    CHECK(!*committed && place_of("爱") >= 0, "the rest goes on");
    press(GUI_KEY_BACKSPACE, "", 0, 0);
    CHECK(!strcmp(preedit(), "我ai'bei'jin"), "a letter erased: %s", preedit());
    character('g');
    character(' ');
    CHECK(!strcmp(committed, "我爱北京"), "committed %s", committed);
    restart();
    type("women");
    ime_engine_choose(&engine, place_of("我"), committed);
    for (int count = 0; count < 3; ++count)
    {
        press(GUI_KEY_BACKSPACE, "", 0, 0);
    }
    CHECK(!strcmp(preedit(), "wo"), "a choice taken back with its letters open: %s", preedit());
    ime_engine_choose(&engine, -1, committed);
    ime_engine_choose(&engine, 100000, committed);
    CHECK(!strcmp(preedit(), "wo") && !*committed, "no such candidates");
    press(GUI_KEY_ESCAPE, "", 0, 0);
    CHECK(!ime_engine_composing(&engine) && !*committed, "Escape drops it");
    type("nihao");
    CHECK(press(GUI_KEY_ENTER, "", 0, 0) == 1 && !strcmp(committed, "nihao"), "Enter: the letters, %s", committed);
}

static void test_modes(void)
{
    restart();
    engine.chinese = 0;
    CHECK(character('n') == 0 && character(',') == 0 && !*committed, "English passes everything");
    press(GUI_KEY_MODIFIER, "", 0, 42);
    CHECK(release(42) == 0 && engine.chinese, "Shift alone switches");
    press(GUI_KEY_MODIFIER, "", 0, 42);
    press(GUI_KEY_CHAR, "A", GUI_MOD_SHIFT, 30);
    release(42);
    CHECK(engine.chinese && !*committed, "Shift with a letter does not");
    press(GUI_KEY_MODIFIER, "", GUI_MOD_CTRL, 42);
    release(42);
    CHECK(engine.chinese, "nor with Control");
    CHECK(press(GUI_KEY_CHAR, " ", GUI_MOD_CTRL, 57) == 1 && !engine.chinese, "Ctrl+Space switches");
    CHECK(press(GUI_KEY_CHAR, " ", GUI_MOD_CTRL, 57) == 1 && engine.chinese, "and back");
    type("ni");
    press(GUI_KEY_MODIFIER, "", 0, 54);
    release(54);
    CHECK(!engine.chinese && !strcmp(committed, "ni") && !ime_engine_composing(&engine), "letters stay: %s", committed);
    restart();
    type("ni");
    CHECK(press(GUI_KEY_CHAR, "s", GUI_MOD_CTRL, 31) == 0 && !strcmp(committed, "ni"), "Ctrl+S after the letters");
    CHECK(
        press(GUI_KEY_ENTER, "", 0, 0) == 0 && press(GUI_KEY_LEFT, "", 0, 0) == 0
            && press(GUI_KEY_BACKSPACE, "", 0, 0) == 0,
        "nothing composed: the keys pass"
    );
    type("ni");
    CHECK(
        press(GUI_KEY_LEFT, "", 0, 0) == 1 && press(GUI_KEY_TAB, "", 0, 0) == 1 && press(GUI_KEY_DELETE, "", 0, 0) == 1,
        "composing: they do not"
    );
    ime_engine_reset(&engine);
    CHECK(!ime_engine_composing(&engine), "reset");
}

static void test_punctuation(void)
{
    restart();
    type("nihao,");
    CHECK(!strcmp(committed, "你好，"), "%s", committed);
    committed[0] = 0;
    CHECK(character('3') == 0 && character('.') == 0, "3. passes");
    CHECK(character('.') == 1 && !strcmp(committed, "。"), "then a stop: %s", committed);
    committed[0] = 0;
    type("\"\"''?!:;()<>[]\\^_$~`");
    CHECK(!strcmp(committed, "“”‘’？！：；（）《》【】、……——￥～·"), "%s", committed);
    CHECK(character('@') == 0 && character('/') == 0 && character('+') == 0, "others pass");
    committed[0] = 0;
    type("ni");
    CHECK(character('@') == 0 && !strcmp(committed, "你"), "a passing key commits first: %s", committed);
    /* What the punctuation writes is in the CJK font (tests/tools checks the set). */
}

static void test_options(void)
{
    const unsigned toggle = GUI_MOD_CTRL | GUI_MOD_ALT;
    restart();
    type("nh");
    CHECK(!strcmp(candidate(0), "你好"), "greeting by initials");
    CHECK(press(GUI_KEY_CHAR, "i", toggle, 23) && !engine.initials && place_of("你好") < 0, "strict spelling");
    CHECK(press(GUI_KEY_CHAR, "i", toggle, 23) && !strcmp(candidate(0), "你好"), "recompute in place");
    ime_engine_reset(&engine);
    type("zongguo");
    CHECK(place_of("中国") < 0, "fuzzy off by default");
    CHECK(press(GUI_KEY_CHAR, "f", toggle, 33) && place_of("中国") >= 0, "z and zh");
    ime_engine_reset(&engine);
    type("lihao");
    CHECK(place_of("你好") >= 0, "n and l");
    ime_engine_reset(&engine);
    type("beijin");
    CHECK(place_of("北京") >= 0, "in and ing");
    ime_engine_reset(&engine);
    type("shi");
    CHECK(!strcmp(candidate(0), "是"), "exact spelling wins");
    press(GUI_KEY_END, "", 0, 107);
    CHECK(engine.selected == ime_engine_candidates(&engine) - 1, "End");
    press(GUI_KEY_HOME, "", 0, 102);
    CHECK(!engine.selected, "Home");
    ime_engine_reset(&engine);
    type("nihao ");
    CHECK(learn.count, "learning on");
    CHECK(
        press(GUI_KEY_DELETE, "", GUI_MOD_CTRL | GUI_MOD_SHIFT, 111) && learn.changed && !learn.count && !learn.clock,
        "forget learned words"
    );
    learn.changed = 0;
    CHECK(press(GUI_KEY_CHAR, "l", toggle, 38) && engine.no_learning, "pause learning");
    type("nihao,");
    type("woaibeijing");
    ime_engine_choose(&engine, 0, committed);
    CHECK(!learn.changed && !learn.count && !learn.clock, "no punctuation or pointer learning");
    CHECK(press(GUI_KEY_CHAR, "l", toggle, 38) && !engine.no_learning, "resume learning");
    type("nihao ");
    CHECK(learn.count && learn.changed, "learn again");

    restart();
    type("nihao");
    CHECK(!character('O') && !strcmp(committed, "你好") && !character('p') && !character('2'), "literal word");
    CHECK(character(',') && !strcmp(committed, "你好，") && character('n'), "punctuation ends Latin input");
    ime_engine_reset(&engine);
    CHECK(press(GUI_KEY_CHAR, ".", GUI_MOD_CTRL, 52) && !character(','), "ASCII punctuation");
    committed[0] = 0;
    type("nihao");
    CHECK(!character('.') && !strcmp(committed, "你好"), "forward punctuation after conversion");
    committed[0] = 0;
    CHECK(press(GUI_KEY_CHAR, " ", GUI_MOD_SHIFT, 57), "width toggle");
    type("Ab3+ ");
    CHECK(!strcmp(committed, "Ａｂ３＋　"), "full width: %s", committed);
    CHECK(press(GUI_KEY_CHAR, " ", GUI_MOD_SHIFT, 57) && !character('4'), "half width");
}

/* ---- learning --------------------------------------------------------------------------- */

/* A learned word must not reach past the letters typed so far. */
static void test_learned_prefix(void)
{
    restart();
    type("nihao ni");
    CHECK(engine.candidates[0].end == 2 && place_of("你好") < 0, "%s for ni", candidate(0));
}

static void choose_text(const char* typed, const char* text)
{
    type(typed);
    int index = place_of(text);
    CHECK(index >= 0, "%s is not offered for %s", text, typed);
    ime_engine_choose(&engine, index, committed);
}

static void test_learning(void)
{
    restart();
    type("beijing");
    int before = place_of("背景");
    ime_engine_reset(&engine);
    for (int count = 0; count < 4; ++count)
    {
        choose_text("beijing", "背景");
    }
    type("beijing");
    CHECK(before > 0 && place_of("背景") == 0, "背景 from %d to %d", before, place_of("背景"));
    ime_engine_reset(&engine);
    /* A phrase of single choices is one word afterwards. */
    type("wuyanzu");
    CHECK(place_of("吴彦祖") < 0, "not in the dictionary");
    static const char* const parts[] = {"吴", "彦", "祖"};
    for (int part = 0; part < 3; ++part)
    {
        ime_engine_choose(&engine, place_of(parts[part]), committed);
    }
    CHECK(!ime_engine_composing(&engine), "all chosen");
    type("wuyanzu");
    CHECK(place_of("吴彦祖") >= 0 && place_of("吴彦祖") <= 1, "learned, at %d", place_of("吴彦祖"));
    ime_engine_reset(&engine);
    type("wyz");
    CHECK(place_of("吴彦祖") >= 0, "and by its initials");

    size_t size, again_size;
    char* file = ime_learn_format(&learn, &dict, &size);
    CHECK(!learn.changed && strstr(file, " bei jing 背景\n") && strstr(file, " wu yan zu 吴彦祖\n"), "%s", file);
    ime_learn other;
    ime_learn_init(&other);
    CHECK(ime_learn_parse(&other, &dict, file, size) == 0 && other.count == learn.count, "read back %d", other.count);
    char* again = ime_learn_format(&other, &dict, &again_size);
    CHECK(size == again_size && !memcmp(file, again, size), "the same file again");
    free(again);
    /* Damage: every cut and every changed byte is noticed, and leaves nothing. */
    for (size_t length = 0; length < size; ++length)
    {
        CHECK(ime_learn_parse(&other, &dict, file, length) == -1 && !other.count, "cut at %zu", length);
    }
    char* copy = malloc(size);
    for (size_t at = 0; at < size; ++at)
    {
        memcpy(copy, file, size);
        copy[at] = (char)(copy[at] ^ 0x04);
        CHECK(ime_learn_parse(&other, &dict, copy, size) == -1 && !other.count, "byte %zu changed", at);
        copy[at] = 0;
        CHECK(ime_learn_parse(&other, &dict, copy, size) == -1, "byte %zu zeroed", at);
    }
    free(copy);
    free(file);

    /* Full: the least recently used entry goes. */
    uint16_t syllables[4] = {0}, codes[4] = {0x4e00, 0x4e00, 0x4e00, 0x4e00};
    for (int number = 0; number < IME_LEARNED + 10; ++number)
    {
        codes[1] = (uint16_t)(0x4e00 + number % 64);
        codes[2] = (uint16_t)(0x4e00 + number / 64);
        ime_learn_use(&other, &dict, syllables, codes, 4);
    }
    CHECK(other.count == IME_LEARNED, "%d entries", other.count);
    int oldest = 0;
    for (int index = 0; index < other.count; ++index)
    {
        oldest |= other.entries[index].codes[2] == 0x4e00 && other.entries[index].codes[1] < 0x4e00 + 10;
    }
    CHECK(!oldest, "the oldest are gone");
    file = ime_learn_format(&other, &dict, &size);
    CHECK(size < IME_LEARNED_FILE, "a full file has %zu bytes", size);
    free(file);
    ime_learn_free(&other);
}

/* Random keys: no crash, and the text stays within its bounds. */
static void test_random(void)
{
    restart();
    uint32_t seed = 20261222;
    static const char keys[] = "nihaozhonguwxsebdtlvqjr'''  123456789,.-=";
    for (int count = 0; count < 6000; ++count)
    {
        seed = seed * 1103515245u + 12345u;
        unsigned pick = (seed >> 16) % 64;
        committed[0] = 0;
        if (pick < sizeof(keys) - 1)
        {
            character(keys[pick]);
        }
        else
        {
            press((uint16_t)(GUI_KEY_CHAR + 1 + pick % 14), "", 0, 0);
        }
        CHECK(strlen(committed) < IME_COMMIT && strlen(preedit()) < IME_TEXT + 2 * IME_INPUT, "key %d", count);
        CHECK(engine.selected < ime_engine_candidates(&engine) || !ime_engine_candidates(&engine), "selected");
        if (ime_engine_composing(&engine) && !engine.chinese)
        {
            CHECK(0, "composing in English");
        }
    }
}

/* ---- the window ------------------------------------------------------------------------------ */

static void test_panel(const char* font_dir)
{
    ime_panel panel = {
        .fonts = gui_open_ui_fonts(font_dir, IME_FONT),
        .small = gui_open_ui_fonts(font_dir, OK_THEME_FONT_STATUS)
    };
    CHECK(panel.fonts && panel.small, "the fonts open");
    if (!panel.fonts || !panel.small)
    {
        return;
    }
    restart();
    type("shi");
    int width, height;
    ime_panel_size(&panel, &engine, &width, &height);
    uint32_t* pixels = calloc((size_t)(width * height), sizeof(*pixels));
    gui_canvas canvas;
    gui_canvas_init(&canvas, pixels, width, height, width);
    ime_panel_draw(&panel, &engine, &canvas);
    uint32_t first = gui_canvas_digest(&canvas);
    CHECK((pixels[0] & 0xffffffu) == OK_THEME_INK, "an ink border");
    int seen = 0, last = IME_HIT_NONE;
    for (int y = 0; y < height; ++y)
    {
        int hit = ime_panel_hit(&panel, &engine, width, width / 2, y);
        if (hit >= 0 && hit != last)
        {
            CHECK(hit == seen++, "row %d at %d", hit, y);
        }
        last = hit;
    }
    CHECK(seen == IME_PAGE, "%d rows", seen);
    CHECK(
        ime_panel_hit(&panel, &engine, width, 12, height - 8) == IME_HIT_BACK
            && ime_panel_hit(&panel, &engine, width, width - 12, height - 8) == IME_HIT_NEXT
            && ime_panel_hit(&panel, &engine, width, -1, 5) == IME_HIT_NONE,
        "the arrows"
    );
    press(GUI_KEY_DOWN, "", 0, 0);
    ime_panel_draw(&panel, &engine, &canvas);
    CHECK(gui_canvas_digest(&canvas) != first, "the highlight moves");
    free(pixels);
    gui_fontset_close(panel.fonts);
    gui_fontset_close(panel.small);
}

/* Each spelling starts with no history. Count only complete first choices. */
static int score(const char* path)
{
    FILE* file = fopen(path, "r");
    if (!file)
    {
        return 2;
    }
    char spelling[IME_INPUT + 1], expected[IME_TEXT];
    int total = 0, exact = 0;
    long keys = 0;
    clock_t elapsed = 0;
    while (fscanf(file, "%48s %144s", spelling, expected) == 2)
    {
        restart();
        clock_t begin = clock();
        type(spelling);
        elapsed += clock() - begin;
        keys += (long)strlen(spelling);
        ++total;
        character(' ');
        if (!ime_engine_composing(&engine) && !strcmp(committed, expected))
        {
            ++exact;
        }
        else
        {
            printf("%s expected %s got %s\n", spelling, expected, committed);
        }
    }
    int ok = feof(file) && keys;
    fclose(file);
    printf(
        "Top 1 %d/%d, %ld keys, %.1f us/key (CPU)\n",
        exact,
        total,
        keys,
        keys ? 1e6 * elapsed / CLOCKS_PER_SEC / keys : 0
    );
    return ok ? 0 : 2;
}

int main(int argc, char** argv)
{
    char* data;
    size_t size;
    if (argc != 3 || gui_read_file(argv[1], 4u << 20, &data, &size) || ime_dict_open(&dict, data, size))
    {
        fprintf(stderr, "usage: ime_tests DICTIONARY FONT_DIR|--score=LIST\n");
        return 2;
    }
    if (strncmp(argv[2], "--score=", 8) == 0)
    {
        int status = score(argv[2] + 8);
        ime_engine_free(&engine);
        ime_learn_free(&learn);
        free(data);
        return status;
    }
    test_dictionary(data, size);
    test_segmentation();
    test_ranking();
    test_paging();
    test_choosing();
    test_modes();
    test_punctuation();
    test_options();
    test_learned_prefix();
    test_learning();
    test_random();
    test_panel(argv[2]);
    ime_engine_free(&engine);
    ime_learn_free(&learn);
    free(data);
    printf("ime_tests: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
