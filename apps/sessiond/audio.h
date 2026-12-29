#ifndef OK_SESSIOND_AUDIO_H
#define OK_SESSIOND_AUDIO_H
#include <stdint.h>

void session_audio_init(void);
int session_audio_new(void);
void session_audio_activate(uint32_t uid);
void session_audio_stop(int logout);
#endif
