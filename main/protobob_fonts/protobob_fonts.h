#pragma once
// Plus Jakarta Sans (SIL Open Font License 1.1, OFL.txt) for the ProtoBOB screen's AT Dev look,
// converted with lv_font_conv 1.5.3 (4 bpp, uncompressed) from @fontsource/plus-jakarta-sans
// 5.3.0 (latin). Name: pb_jakarta_<weight>_<px>. Glyphs: ASCII + ° · – — ↑ ↓, except 800_56
// (letters, space, '.'), 700_76 (digits, '.', '-', space) and 700_32 (digits, space).
#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

LV_FONT_DECLARE(pb_jakarta_800_56) // the hero word: Ready / Driving
LV_FONT_DECLARE(pb_jakarta_700_76) // the speed
LV_FONT_DECLARE(pb_jakarta_800_34) // Drive / Stop / Go to target / Turn seat
LV_FONT_DECLARE(pb_jakarta_700_32) // ride height digits
LV_FONT_DECLARE(pb_jakarta_700_27) // tiles, tabs, the base's place
LV_FONT_DECLARE(pb_jakarta_700_24) // Manual / Assist / Auto, seat presets
LV_FONT_DECLARE(pb_jakarta_600_22) // top line, range, status lines, seat readouts
LV_FONT_DECLARE(pb_jakarta_700_20) // section labels, the hero's chip
LV_FONT_DECLARE(pb_jakarta_600_18) // button second lines, map labels, small notes

#ifdef __cplusplus
}
#endif
