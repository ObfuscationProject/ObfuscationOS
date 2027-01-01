#ifndef OK_MEDIA_H
#define OK_MEDIA_H
#include "../image/image.h"

enum media_type
{
    MEDIA_UNKNOWN,
    MEDIA_WAVE,
    MEDIA_FLAC,
    MEDIA_MP3,
    MEDIA_VORBIS
};

enum
{
    MEDIA_RATE = 48000,
    MEDIA_RATE_MAX = 384000,
    MEDIA_TEXT = 192
};
typedef struct media media;

typedef struct media_info
{
    enum media_type type;
    unsigned rate, channels, bits;
    uint64_t frames;
    char title[MEDIA_TEXT], artist[MEDIA_TEXT], album[MEDIA_TEXT];
    image cover;
} media_info;

/* The probe borrows a regular file and leaves its offset alone. */
enum media_type media_probe(int fd);
media* media_open(const char* path);
/* Playback needs no artwork or display strings. */
media* media_open_audio(const char* path);
void media_title(char dst[MEDIA_TEXT], const char* filename);
const media_info* media_get(const media* m);
/* Native stereo s16. Seek and length use source frames, before conversion. */
size_t media_read(media* m, int16_t* stereo, size_t frames);
/* The same at MEDIA_RATE. A result below frames is the end. */
size_t media_play(media* m, int16_t* stereo, size_t frames);
int media_seek(media* m, uint64_t frame);
unsigned media_errors(const media* m);
void media_close(media* m);
#endif
