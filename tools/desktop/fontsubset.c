/*
 * fontsubset: subset an OpenType font to a list of code points with the
 * pinned HarfBuzz's hb-subset library (host tool of tools/build_desktop.py;
 * nothing it builds runs on a target).
 *
 *   fontsubset INPUT CODEPOINTS OUTPUT [FEATURES]
 *
 * CODEPOINTS holds one hexadecimal code point per line. The subset keeps
 * hinting, layout tables and the name table as hb-subset does by default;
 * FEATURES (comma-separated OpenType tags) replaces the layout features
 * whose glyph closure is kept (hb-subset's default list includes vertical
 * and localized forms, which would double a CJK subset). It prints the glyph
 * counts and the number of code points the font did not have.
 */
#include <hb-subset.h>
#include <hb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char** argv)
{
    if (argc != 4 && argc != 5)
    {
        fprintf(stderr, "usage: fontsubset INPUT CODEPOINTS OUTPUT [FEATURES]\n");
        return 2;
    }
    hb_blob_t* blob = hb_blob_create_from_file_or_fail(argv[1]);
    if (!blob)
    {
        fprintf(stderr, "fontsubset: cannot read %s\n", argv[1]);
        return 1;
    }
    hb_face_t* face = hb_face_create(blob, 0);
    hb_set_t* available = hb_set_create();
    hb_face_collect_unicodes(face, available);
    hb_subset_input_t* input = hb_subset_input_create_or_fail();
    hb_set_t* unicodes = hb_subset_input_unicode_set(input);
    if (input && argc == 5)
    {
        hb_set_t* features = hb_subset_input_set(input, HB_SUBSET_SETS_LAYOUT_FEATURE_TAG);
        hb_set_clear(features);
        for (const char* tag = argv[4]; *tag;)
        {
            const char* end = strchr(tag, ',');
            size_t length = end ? (size_t)(end - tag) : strlen(tag);
            hb_set_add(features, hb_tag_from_string(tag, (int)length));
            tag += length + (end ? 1 : 0);
        }
    }
    FILE* list = fopen(argv[2], "r");
    if (!list || !input)
    {
        fprintf(stderr, "fontsubset: cannot read %s\n", argv[2]);
        return 1;
    }
    unsigned requested = 0, missing = 0, codepoint;
    while (fscanf(list, "%x", &codepoint) == 1)
    {
        ++requested;
        if (hb_set_has(available, codepoint))
        {
            hb_set_add(unicodes, codepoint);
        }
        else
        {
            ++missing;
        }
    }
    fclose(list);
    hb_face_t* subset = hb_subset_or_fail(face, input);
    if (!subset)
    {
        fprintf(stderr, "fontsubset: hb_subset_or_fail failed\n");
        return 1;
    }
    hb_blob_t* result = hb_face_reference_blob(subset);
    unsigned length = 0;
    const char* data = hb_blob_get_data(result, &length);
    FILE* out = fopen(argv[3], "wb");
    if (!out || fwrite(data, 1, length, out) != length || fclose(out))
    {
        fprintf(stderr, "fontsubset: cannot write %s\n", argv[3]);
        return 1;
    }
    printf(
        "fontsubset input_glyphs=%u output_glyphs=%u requested=%u kept=%u missing=%u bytes=%u\n",
        hb_face_get_glyph_count(face),
        hb_face_get_glyph_count(subset),
        requested,
        hb_set_get_population(unicodes),
        missing,
        length
    );
    hb_blob_destroy(result);
    hb_face_destroy(subset);
    hb_subset_input_destroy(input);
    hb_set_destroy(available);
    hb_face_destroy(face);
    hb_blob_destroy(blob);
    return 0;
}
