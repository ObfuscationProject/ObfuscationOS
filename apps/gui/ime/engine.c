/* The pinyin engine (engine.h). */
#include "engine.h"

#include <stdlib.h>
#include <string.h>

/* Costs in eighths of a bit, as the dictionary's. */
#define SYLLABLE_COST 4    /* prefers the cut into fewer syllables */
#define INITIAL_COST 40    /* an initial that stands for its syllable */
#define UNFINISHED_COST 16 /* the last syllable, still being typed */
#define NO_COST 0xffffffffu
/* Steps of one update's search. Abbreviations match much of the dictionary; what is
 * not reached within them is not offered. */
#define STEPS 24000
#define COLLECT 3072
#define EDGES 10

/* One way to read the letters at a position as a syllable. */
struct edge
{
    uint8_t end;
    uint16_t low, high;
    uint8_t cost;
};

/* A word found: a record of the dictionary, or a user's entry. */
struct hit
{
    uint32_t cost, index;
    int16_t learned; /* its entry, or -1: record `index` */
    uint8_t length, end;
    uint8_t cuts[IME_WORD];
};

struct ime_work
{
    struct edge edges[IME_INPUT + 1][EDGES];
    int edge_count[IME_INPUT + 1];
    struct hit hits[COLLECT];
    int hit_count;
    struct hit from[IME_INPUT + 1]; /* the last word of the best sentence up to here */
    int origin[IME_INPUT + 1];
    uint32_t best[IME_INPUT + 1];
    int steps;
    /* the walk */
    int start;
    uint8_t cuts[IME_WORD];
};

/* ---- the input's syllables ------------------------------------------------------ */

static int vowel(char c)
{
    return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u' || c == 'v';
}

/* Past apostrophes: where the next syllable starts. */
static int skip(const ime_engine* engine, int at)
{
    while (at < engine->length && engine->input[at] == '\'')
    {
        ++at;
    }
    return at;
}

/* zh, ch and sh are one initial; `z'h` asks for two. */
static int splits(const char* letters)
{
    return letters[1] == 'h' && (letters[0] == 'z' || letters[0] == 'c' || letters[0] == 's');
}

static void find_edges(ime_engine* engine)
{
    struct ime_work* work = engine->work;
    work->edge_count[engine->length] = 0; /* no word goes on past the end */
    for (int at = 0; at < engine->length; ++at)
    {
        struct edge* edges = work->edges[at];
        int count = 0;
        const char* letters = engine->input + at;
        for (int length = 1; length <= IME_SYLLABLE && at + length <= engine->length; ++length)
        {
            if (letters[length - 1] == '\'')
            {
                break;
            }
            const int last = at + length == engine->length;
            const int initial = !vowel(letters[0]) && (length == 1 || (length == 2 && letters[1] == 'h'));
            struct edge edge = {.end = (uint8_t)skip(engine, at + length)};
            int exact = ime_dict_syllable(engine->dict, letters, (size_t)length);
            if (exact >= 0)
            {
                edge.low = (uint16_t)exact;
                edge.high = (uint16_t)(exact + 1);
            }
            else if (last || (initial && !vowel(letters[length]) && !(length == 1 && splits(letters))))
            {
                if (!ime_dict_prefix(engine->dict, letters, (size_t)length, &edge.low, &edge.high))
                {
                    break;
                }
                edge.cost = last ? UNFINISHED_COST : INITIAL_COST;
            }
            else
            {
                continue;
            }
            if (count < EDGES)
            {
                edges[count++] = edge;
            }
        }
        work->edge_count[at] = count;
    }
}

/* ---- words ------------------------------------------------------------------------ */

/* A word from work->start on: a hit for the candidates and, when it is
 * cheaper, the end of the best sentence up to `end`. */
static void found(struct ime_work* work, struct hit* hit, int collect)
{
    memcpy(hit->cuts, work->cuts, sizeof(hit->cuts));
    uint32_t total = work->best[work->start] + hit->cost;
    if (total < work->best[hit->end])
    {
        work->best[hit->end] = total;
        work->from[hit->end] = *hit;
        work->origin[hit->end] = work->start;
    }
    if (collect && work->hit_count < COLLECT)
    {
        work->hits[work->hit_count++] = *hit;
    }
}

/* The records [low, high) share the syllables before `depth`, read up to `at`. */
static void walk(
    ime_engine* engine,
    int length,
    int depth,
    int at,
    uint32_t low,
    uint32_t high,
    uint32_t cost,
    int collect
)
{
    struct ime_work* work = engine->work;
    const ime_dict* dict = engine->dict;
    if (depth == length)
    {
        /* Sorted by cost: only the first can end a best sentence. */
        for (uint32_t index = low; index < high && (collect || index == low); ++index)
        {
            struct hit hit = {
                .cost = cost + ime_dict_cost(dict, length, index),
                .index = index,
                .learned = -1,
                .length = (uint8_t)length,
                .end = (uint8_t)at
            };
            found(work, &hit, collect);
        }
        return;
    }
    if (engine->length - at < length - depth)
    {
        return;
    }
    for (int number = 0; number < work->edge_count[at]; ++number)
    {
        const struct edge* edge = &work->edges[at][number];
        uint32_t from = ime_dict_lower(dict, length, low, high, depth, edge->low);
        work->cuts[depth] = edge->end;
        while (from < high && work->steps > 0)
        {
            --work->steps;
            unsigned syllable = ime_dict_syllable_at(dict, length, from, depth);
            if (syllable >= edge->high)
            {
                break;
            }
            uint32_t next = ime_dict_lower(dict, length, from + 1, high, depth, syllable + 1);
            walk(engine, length, depth + 1, edge->end, from, next, cost + edge->cost + SYLLABLE_COST, collect);
            work->cuts[depth] = edge->end;
            from = next;
        }
    }
}

static void walk_learned(ime_engine* engine, int number, int depth, int at, uint32_t cost, int collect)
{
    struct ime_work* work = engine->work;
    const ime_learned* entry = &engine->learn->entries[number];
    if (depth == entry->length)
    {
        struct hit hit = {
            .cost = cost + ime_learn_cost(entry),
            .learned = (int16_t)number,
            .length = entry->length,
            .end = (uint8_t)at
        };
        found(work, &hit, collect);
        return;
    }
    for (int edge_number = 0; edge_number < work->edge_count[at]; ++edge_number)
    {
        const struct edge* edge = &work->edges[at][edge_number];
        if (entry->syllables[depth] < edge->low || entry->syllables[depth] >= edge->high)
        {
            continue;
        }
        work->cuts[depth] = edge->end;
        /* The user abbreviates what they wrote before: half the price. */
        walk_learned(engine, number, depth + 1, edge->end, cost + edge->cost / 2 + SYLLABLE_COST, collect);
        work->cuts[depth] = edge->end;
    }
}

static void word_of(const ime_engine* engine, const struct hit* hit, int start, ime_word* word)
{
    memset(word, 0, sizeof(*word));
    word->length = hit->length;
    word->start = (uint8_t)start;
    word->end = hit->end;
    word->cost = hit->cost;
    memcpy(word->cuts, hit->cuts, sizeof(word->cuts));
    if (hit->learned >= 0)
    {
        const ime_learned* entry = &engine->learn->entries[hit->learned];
        memcpy(word->syllables, entry->syllables, sizeof(word->syllables));
        memcpy(word->codes, entry->codes, sizeof(word->codes));
        return;
    }
    for (int position = 0; position < hit->length; ++position)
    {
        word->syllables[position] = (uint16_t)ime_dict_syllable_at(engine->dict, hit->length, hit->index, position);
        word->codes[position] = ime_dict_code_at(engine->dict, hit->length, hit->index, position);
    }
}

/* ---- candidates --------------------------------------------------------------------- */

/* The longest first, then the cheapest; the rest only fixes the order. */
static int by_rank(const void* a, const void* b)
{
    const struct hit *first = a, *second = b;
    if (first->end != second->end)
    {
        return first->end > second->end ? -1 : 1;
    }
    if (first->cost != second->cost)
    {
        return first->cost < second->cost ? -1 : 1;
    }
    if (first->length != second->length)
    {
        return first->length < second->length ? -1 : 1;
    }
    if (first->learned != second->learned)
    {
        return first->learned > second->learned ? -1 : 1;
    }
    return first->index < second->index ? -1 : first->index > second->index;
}

static int front(const ime_engine* engine)
{
    return engine->chosen_count ? engine->chosen[engine->chosen_count - 1].end : skip(engine, 0);
}

static uint32_t text_hash(const ime_word* word)
{
    uint32_t hash = word->length;
    for (int position = 0; position < word->length; ++position)
    {
        hash = hash * 0x01000193u ^ word->codes[position];
    }
    return hash ^ hash >> 15;
}

static void collect(ime_engine* engine)
{
    struct ime_work* work = engine->work;
    static const int slots = 2048; /* a power of two above IME_CANDIDATES */
    int16_t seen[2048];
    memset(seen, 0xff, sizeof(seen));
    qsort(work->hits, (size_t)work->hit_count, sizeof(*work->hits), by_rank);
    engine->count = 0;
    for (int number = 0; number < work->hit_count && engine->count < IME_CANDIDATES; ++number)
    {
        ime_word* word = &engine->candidates[engine->count];
        word_of(engine, &work->hits[number], front(engine), word);
        /* The same text by another reading or cut: the better one came first. */
        uint32_t slot = text_hash(word) & (uint32_t)(slots - 1);
        while (seen[slot] >= 0)
        {
            const ime_word* other = &engine->candidates[seen[slot]];
            if (other->length == word->length && !memcmp(other->codes, word->codes, sizeof(word->codes)))
            {
                break;
            }
            slot = (slot + 1) & (uint32_t)(slots - 1);
        }
        if (seen[slot] >= 0)
        {
            continue;
        }
        seen[slot] = (int16_t)engine->count++;
    }
}

static void update(ime_engine* engine)
{
    struct ime_work* work = engine->work;
    engine->count = engine->sentence_count = 0;
    engine->sentence_at = -1;
    engine->selected = 0;
    if (!engine->length)
    {
        return;
    }
    find_edges(engine);
    const int start = front(engine);
    for (int at = 0; at <= engine->length; ++at)
    {
        work->best[at] = NO_COST;
    }
    work->best[start] = 0;
    work->hit_count = 0;
    int reached = start;
    for (int at = start; at < engine->length; ++at)
    {
        if (work->best[at] == NO_COST)
        {
            continue;
        }
        const int first = at == start;
        work->start = at;
        /* Half for the candidates, the rest for the sentence's other words. */
        work->steps = first ? STEPS / 2 : STEPS / 2 / (engine->length - start);
        for (int number = 0; number < engine->learn->count; ++number)
        {
            walk_learned(engine, number, 0, at, 0, first);
        }
        /* Single characters first: with them every cut has some sentence. */
        for (int length = 1; length <= IME_WORD; ++length)
        {
            walk(engine, length, 0, at, 0, engine->dict->groups[length].count, 0, first);
        }
    }
    for (int at = start; at <= engine->length; ++at)
    {
        if (work->best[at] != NO_COST)
        {
            reached = at;
        }
    }
    if (reached == start)
    {
        return;
    }
    for (int at = reached; at > start; at = work->origin[at])
    {
        ++engine->sentence_count;
    }
    for (int at = reached, number = engine->sentence_count; at > start; at = work->origin[at])
    {
        word_of(engine, &work->from[at], work->origin[at], &engine->sentence[--number]);
    }
    collect(engine);
    if (engine->sentence_count < 2)
    {
        return;
    }
    char sentence[IME_TEXT], other[IME_TEXT];
    engine->sentence_at = 0;
    ime_engine_candidate(engine, 0, sentence);
    engine->sentence_at = -1;
    for (int index = 0; index < engine->count && engine->candidates[index].end == reached; ++index)
    {
        ime_engine_candidate(engine, index, other);
        if (!strcmp(sentence, other))
        {
            return; /* it is there as one word */
        }
    }
    engine->sentence_at = 0;
    while (engine->sentence_at < engine->count && engine->candidates[engine->sentence_at].end == reached
           && engine->candidates[engine->sentence_at].cost <= work->best[reached])
    {
        ++engine->sentence_at;
    }
}

int ime_engine_candidates(const ime_engine* engine)
{
    return engine->count + (engine->sentence_at >= 0);
}

static size_t append_word(char* out, size_t used, const ime_word* word)
{
    for (int position = 0; position < word->length; ++position)
    {
        used += (size_t)gui_utf8_encode(word->codes[position], out + used);
    }
    out[used] = 0;
    return used;
}

/* The words of candidate `index`. */
static const ime_word* words_of(const ime_engine* engine, int index, int* count)
{
    if (index == engine->sentence_at)
    {
        *count = engine->sentence_count;
        return engine->sentence;
    }
    *count = 1;
    return &engine->candidates[index - (engine->sentence_at >= 0 && index > engine->sentence_at)];
}

size_t ime_engine_candidate(const ime_engine* engine, int index, char out[IME_TEXT])
{
    int count;
    size_t used = 0;
    out[0] = 0;
    if (index < 0 || index >= ime_engine_candidates(engine))
    {
        return 0;
    }
    const ime_word* words = words_of(engine, index, &count);
    for (int number = 0; number < count; ++number)
    {
        used = append_word(out, used, &words[number]);
    }
    return used;
}

/* ---- composing ------------------------------------------------------------------------ */

int ime_engine_init(ime_engine* engine, const ime_dict* dict, ime_learn* learn)
{
    memset(engine, 0, sizeof(*engine));
    engine->dict = dict;
    engine->learn = learn;
    engine->sentence_at = -1;
    engine->candidates = calloc(IME_CANDIDATES, sizeof(*engine->candidates));
    engine->work = calloc(1, sizeof(*engine->work));
    if (engine->candidates && engine->work)
    {
        return 0;
    }
    ime_engine_free(engine);
    return -1;
}

void ime_engine_free(ime_engine* engine)
{
    free(engine->candidates);
    free(engine->work);
    engine->candidates = NULL;
    engine->work = NULL;
}

int ime_engine_composing(const ime_engine* engine)
{
    return engine->length != 0;
}

void ime_engine_reset(ime_engine* engine)
{
    engine->length = 0;
    engine->input[0] = 0;
    engine->chosen_count = 0;
    engine->shift_alone = engine->digit_before = 0;
    update(engine);
}

size_t ime_engine_preedit(const ime_engine* engine, char* out, size_t capacity)
{
    /* Chosen characters take three bytes and the letters twice their number
     * at most, for the cuts. */
    char text[IME_TEXT + 2 * IME_INPUT + 1];
    size_t used = 0;
    text[0] = 0;
    for (int number = 0; number < engine->chosen_count; ++number)
    {
        used = append_word(text, used, &engine->chosen[number]);
    }
    int at = front(engine);
    for (int number = 0; number < engine->sentence_count; ++number)
    {
        const ime_word* word = &engine->sentence[number];
        for (int position = 0; position < word->length; ++position)
        {
            if (at > front(engine))
            {
                text[used++] = '\'';
            }
            for (; at < word->cuts[position]; ++at)
            {
                if (engine->input[at] != '\'')
                {
                    text[used++] = engine->input[at];
                }
            }
        }
    }
    /* What was not read as syllables, and an apostrophe just typed. */
    if (at > front(engine) && (at < engine->length || engine->input[engine->length - 1] == '\''))
    {
        text[used++] = '\'';
    }
    for (; at < engine->length; ++at)
    {
        text[used++] = engine->input[at];
    }
    text[used] = 0;
    if (used >= capacity)
    {
        used = gui_cluster_floor(text, used, capacity - 1);
    }
    memcpy(out, text, used);
    out[used] = 0;
    return used;
}

/* Everything chosen, then the letters left, as typed. */
static void commit_all(ime_engine* engine, char* commit)
{
    size_t used = strlen(commit);
    int rest = front(engine);
    for (int number = 0; number < engine->chosen_count; ++number)
    {
        used = append_word(commit, used, &engine->chosen[number]);
    }
    memcpy(commit + used, engine->input + rest, (size_t)(engine->length - rest));
    commit[used + (size_t)(engine->length - rest)] = 0;
    ime_engine_reset(engine);
}

/* The letters as typed, without any choice. */
void ime_engine_commit_letters(ime_engine* engine, char* commit)
{
    engine->chosen_count = 0;
    size_t used = strlen(commit);
    memcpy(commit + used, engine->input, (size_t)engine->length + 1);
    ime_engine_reset(engine);
}

/* The composition is whole: each word chosen counts, and all of them together
 * as a word of their own when they are short enough. */
static void learn_chosen(ime_engine* engine)
{
    uint16_t syllables[IME_WORD], codes[IME_WORD];
    int length = 0;
    for (int number = 0; number < engine->chosen_count; ++number)
    {
        const ime_word* word = &engine->chosen[number];
        if (word->length > 1 || engine->chosen_count == 1)
        {
            ime_learn_use(engine->learn, engine->dict, word->syllables, word->codes, word->length);
        }
        for (int position = 0; position < word->length; ++position, ++length)
        {
            if (length < IME_WORD)
            {
                syllables[length] = word->syllables[position];
                codes[length] = word->codes[position];
            }
        }
    }
    if (engine->chosen_count > 1 && length <= IME_WORD)
    {
        ime_learn_use(engine->learn, engine->dict, syllables, codes, length);
    }
}

void ime_engine_choose(ime_engine* engine, int index, char commit[IME_COMMIT])
{
    if (index < 0 || index >= ime_engine_candidates(engine))
    {
        return;
    }
    int count;
    const ime_word* words = words_of(engine, index, &count);
    for (int number = 0; number < count; ++number)
    {
        engine->chosen[engine->chosen_count++] = words[number];
    }
    if (front(engine) >= engine->length)
    {
        learn_chosen(engine);
        commit_all(engine, commit);
    }
    else
    {
        update(engine);
    }
}

void ime_engine_toggle(ime_engine* engine, char commit[IME_COMMIT])
{
    if (ime_engine_composing(engine))
    {
        ime_engine_commit_letters(engine, commit);
    }
    engine->chinese = !engine->chinese;
    engine->shift_alone = 0;
}

/* The highlighted candidate and what follows it: all of the input. */
static void commit_best(ime_engine* engine, char* commit)
{
    while (ime_engine_composing(engine))
    {
        if (!ime_engine_candidates(engine))
        {
            commit_all(engine, commit);
            return;
        }
        ime_engine_choose(engine, engine->selected, commit);
    }
}

static const char* punctuation(ime_engine* engine, char c)
{
    switch (c)
    {
        case ',':
            return "\xef\xbc\x8c";
        case '.':
            return engine->digit_before ? NULL : "\xe3\x80\x82"; /* 3.14 */
        case '?':
            return "\xef\xbc\x9f";
        case '!':
            return "\xef\xbc\x81";
        case ':':
            return engine->digit_before ? NULL : "\xef\xbc\x9a"; /* 12:30 */
        case ';':
            return "\xef\xbc\x9b";
        case '(':
            return "\xef\xbc\x88";
        case ')':
            return "\xef\xbc\x89";
        case '<':
            return "\xe3\x80\x8a";
        case '>':
            return "\xe3\x80\x8b";
        case '[':
            return "\xe3\x80\x90";
        case ']':
            return "\xe3\x80\x91";
        case '\\':
            return "\xe3\x80\x81";
        case '^':
            return "\xe2\x80\xa6\xe2\x80\xa6";
        case '_':
            return "\xe2\x80\x94\xe2\x80\x94";
        case '$':
            return "\xef\xbf\xa5";
        case '~':
            return "\xef\xbd\x9e";
        case '`':
            return "\xc2\xb7";
        case '"':
            engine->double_quote_open = !engine->double_quote_open;
            return engine->double_quote_open ? "\xe2\x80\x9c" : "\xe2\x80\x9d";
        case '\'':
            engine->quote_open = !engine->quote_open;
            return engine->quote_open ? "\xe2\x80\x98" : "\xe2\x80\x99";
        default:
            return NULL;
    }
}

static int type_letter(ime_engine* engine, char c)
{
    if (engine->length < IME_INPUT)
    {
        engine->input[engine->length++] = c;
        engine->input[engine->length] = 0;
        update(engine);
    }
    return 1;
}

static void backspace(ime_engine* engine)
{
    engine->input[--engine->length] = 0;
    /* With no letters left after them, the last words chosen are open again. */
    while (engine->chosen_count && engine->chosen[engine->chosen_count - 1].end >= engine->length)
    {
        --engine->chosen_count;
    }
    update(engine);
}

static void highlight(ime_engine* engine, int to)
{
    int count = ime_engine_candidates(engine);
    if (count)
    {
        engine->selected = to < 0 ? 0 : to >= count ? count - 1 : to;
    }
}

/* The page `step` further, its first candidate highlighted. */
void ime_engine_turn(ime_engine* engine, int step)
{
    int page = engine->selected / IME_PAGE + step;
    if (page >= 0 && page * IME_PAGE < ime_engine_candidates(engine))
    {
        engine->selected = page * IME_PAGE;
    }
}

/* A key while letters are being composed. */
static int composing_key(ime_engine* engine, const gui_key* key, char* commit)
{
    if (key->mods & (GUI_MOD_CTRL | GUI_MOD_ALT))
    {
        ime_engine_commit_letters(engine, commit);
        return 0;
    }
    char c = key->sym == GUI_KEY_CHAR ? key->utf8[0] : 0;
    switch (key->sym)
    {
        case GUI_KEY_CHAR:
            if ((c >= 'a' && c <= 'z') || c == '\'')
            {
                return type_letter(engine, c);
            }
            if (c == ' ')
            {
                if (ime_engine_candidates(engine))
                {
                    ime_engine_choose(engine, engine->selected, commit);
                }
                else
                {
                    commit_all(engine, commit);
                }
                return 1;
            }
            if (c >= '0' && c <= '9')
            {
                int index = engine->selected / IME_PAGE * IME_PAGE + c - '1';
                if (c >= '1' && c < '1' + IME_PAGE)
                {
                    ime_engine_choose(engine, index, commit);
                }
                return 1;
            }
            if (c == '-' || c == '=')
            {
                ime_engine_turn(engine, c == '=' ? 1 : -1);
                return 1;
            }
            commit_best(engine, commit);
            const char* mark = punctuation(engine, c);
            if (mark)
            {
                strcat(commit, mark);
            }
            return mark != NULL;
        case GUI_KEY_ENTER:
            ime_engine_commit_letters(engine, commit);
            return 1;
        case GUI_KEY_ESCAPE:
            ime_engine_reset(engine);
            return 1;
        case GUI_KEY_BACKSPACE:
            backspace(engine);
            return 1;
        case GUI_KEY_UP:
            highlight(engine, engine->selected - 1);
            return 1;
        case GUI_KEY_DOWN:
            highlight(engine, engine->selected + 1);
            return 1;
        case GUI_KEY_PAGE_UP:
        case GUI_KEY_LEFT:
            ime_engine_turn(engine, -1);
            return 1;
        case GUI_KEY_PAGE_DOWN:
        case GUI_KEY_RIGHT:
            ime_engine_turn(engine, 1);
            return 1;
        default:
            return 1; /* nothing else moves the caret under the composition */
    }
}

static int is_shift(uint32_t code)
{
    return code == 42 || code == 54;
}

int ime_engine_key(ime_engine* engine, const gui_key* key, char commit[IME_COMMIT])
{
    commit[0] = 0;
    if (!key->pressed)
    {
        if (is_shift(key->code) && engine->shift_alone)
        {
            ime_engine_toggle(engine, commit);
        }
        return 0;
    }
    if (is_shift(key->code))
    {
        engine->shift_alone = key->pressed == 1 && !(key->mods & (GUI_MOD_CTRL | GUI_MOD_ALT | GUI_MOD_SHIFT));
        return 0;
    }
    engine->shift_alone = 0;
    if (key->sym == GUI_KEY_MODIFIER)
    {
        return 0;
    }
    const int control = (key->mods & (GUI_MOD_CTRL | GUI_MOD_ALT | GUI_MOD_SHIFT)) == GUI_MOD_CTRL;
    if (control && key->sym == GUI_KEY_CHAR && key->utf8[0] == ' ')
    {
        if (key->pressed == 1)
        {
            ime_engine_toggle(engine, commit);
        }
        return 1;
    }
    if (!engine->chinese)
    {
        return 0;
    }
    int taken;
    char c = key->sym == GUI_KEY_CHAR ? key->utf8[0] : 0;
    if (ime_engine_composing(engine))
    {
        taken = composing_key(engine, key, commit);
    }
    else if (key->mods & (GUI_MOD_CTRL | GUI_MOD_ALT))
    {
        return 0;
    }
    else if (c >= 'a' && c <= 'z')
    {
        taken = type_letter(engine, c);
    }
    else
    {
        const char* mark = c ? punctuation(engine, c) : NULL;
        if (mark)
        {
            strcpy(commit, mark);
        }
        taken = mark != NULL;
    }
    engine->digit_before = !taken && c >= '0' && c <= '9';
    return taken;
}
