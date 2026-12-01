#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void board_audio_init(void);
int board_audio_write_pcm(const void *data, size_t bytes);
int board_audio_read_pcm(int16_t *out, size_t samples);
void board_audio_set_output_rate(int sample_rate_hz);
void board_audio_output_mute(bool mute);

#define BOARD_AUDIO_VOL_MIN 0
#define BOARD_AUDIO_VOL_MAX 100
#define BOARD_AUDIO_VOL_DEFAULT 65
/** Step for KEY2/KEY3 volume (5 = fine; set to 10 for coarser). */
#define BOARD_AUDIO_VOL_STEP 5

uint8_t board_audio_get_volume(void);
void board_audio_set_volume(uint8_t level);
/** Short tone at current output level; blocks the caller. */
void board_audio_play_beep_hz(int freq_hz, int duration_ms);

/** Returns 0 on success. */
int board_i2c_read_reg(uint8_t addr, uint8_t reg, uint8_t *val);