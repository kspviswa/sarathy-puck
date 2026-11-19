#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*microwakeword_cb_t)(void);
typedef int (*microwakeword_read_fn)(int16_t *out, size_t samples);

void microwakeword_start(microwakeword_read_fn read_pcm, microwakeword_cb_t on_detected);
void microwakeword_set_paused(bool paused);

#ifdef __cplusplus
}
#endif