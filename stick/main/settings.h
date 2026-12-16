// Per-stick settings kept in NVS, so one firmware serves both sticks.
//
// side: which hand this stick is in today (0 = left "Tim", 1 = right "Penny").
//       The name follows the side, not the board. Set on the power-on picker
//       or with the `side` command.
// instrument: only Timpani so far.
// mode, sensitivity: set on the setup screen; applied to the hit detector at
//       start and on change. `det` changes from the console are kept only
//       after `det save`.
#pragma once

#include <stdint.h>

#include "esp_err.h"
#include "tp_hitdet.h"

typedef enum { INSTRUMENT_TIMPANI = 0, INSTRUMENT_COUNT } instrument_t;

esp_err_t settings_init(void);          // NVS init + load; call first

uint8_t settings_side(void);            // TP_STICK_ID_L / TP_STICK_ID_R
esp_err_t settings_set_side(uint8_t side);
const char *settings_stick_name(void);  // "Tim" / "Penny"
const char *settings_device_name(void); // "TimPenny Tim" / "TimPenny Penny"

instrument_t settings_instrument(void);
esp_err_t settings_set_instrument(instrument_t inst);
const char *settings_instrument_name(instrument_t inst);

#define SETTINGS_SENS_MIN     1
#define SETTINGS_SENS_MAX     5
#define SETTINGS_SENS_DEFAULT 3     // the thresholds tuned from captures

uint8_t settings_mode(void);            // TP_DET_MODE_PAD / TP_DET_MODE_AIR
esp_err_t settings_set_mode(uint8_t mode);
uint8_t settings_sensitivity(void);     // 1 (needs harder strokes) .. 5 (lightest)
esp_err_t settings_set_sensitivity(uint8_t level);

// Write mode and the sensitivity thresholds into a detector config.
void settings_apply_detector(tp_det_cfg_t *cfg);

// Detector tweaks kept over power off (`det save`): every setting that
// differs from the default, except those owned by the setup screen (mode,
// sensitivity thresholds) and the Hub (drum count, bounds). Applied at
// start-up before the setup screen's settings.
int settings_det_apply_saved(tp_det_cfg_t *cfg);   // returns how many applied
esp_err_t settings_det_save(const tp_det_cfg_t *cfg);
esp_err_t settings_det_forget(void);                // back to the defaults at the next start
int settings_det_saved(int index, const char **name, int *value);   // 0 past the end
