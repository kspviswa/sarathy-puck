#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

void board_audio_init(void);
int board_audio_write_pcm(const void *data, size_t bytes);
int board_audio_read_pcm(int16_t *out, size_t samples);
void board_audio_set_output_rate(int sample_rate_hz);
void board_audio_output_mute(bool mute);
/** Returns 0 on success. */
int board_i2c_read_reg(uint8_t addr, uint8_t reg, uint8_t *val);