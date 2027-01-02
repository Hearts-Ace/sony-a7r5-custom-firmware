#ifndef R5_DCAL_H
#define R5_DCAL_H

#include <stddef.h>
#include <stdint.h>
#include "r5_dcal_proto.h"

#define R5_DCAL_MENU_ID        0x639u
#define R5_DCAL_ROW_FIRST      0x1682u
#define R5_DCAL_ROW_COUNT      2u
#define R5_DCAL_TITLE_RESOURCE 0x02ff4710u
#define R5_DCAL_NAME_RESOURCE  0x02ff4711u /* +0=关, +1=开 */
#define R5_DCAL_HELP_RESOURCE  0x02ff4713u

extern unsigned char r5_dcal_menu_descriptor[0xc0];

/* Pure parser / encoder / IPC packet builders (host-testable without camera IO). */
int r5_dcal_parse(const uint8_t *bytes, size_t len,
                  struct r5_dcal_profile *out_lcd,
                  struct r5_dcal_analytic *out_analytic,
                  uint32_t *out_master);
void r5_dcal_encode_empty(uint8_t out[DCAL_FILE_SIZE]);
void r5_dcal_build_set_lcd_pkt(const struct r5_dcal_profile *lcd, uint32_t active,
                               uint32_t seq, uint8_t out[DCAL_SET_LCD_LEN]);
void r5_dcal_build_set_analytic_pkt(const struct r5_dcal_analytic *analytic, uint32_t active,
                                    uint8_t out[DCAL_SET_ANALYTIC_LEN]);

/* Menu integration hooks (UI thread, zero IO). */
void r5_dcal_menu_register_extra(void *m);
void r5_dcal_rows_register_extra(void *m);
unsigned r5_dcal_menu_row_available(unsigned id);
const char *r5_dcal_menu_text(unsigned id);
unsigned r5_dcal_menu_gui_changed(void);
unsigned r5_dcal_menu_selected(void);
void r5_dcal_menu_stage(unsigned raw);
int r5_dcal_menu_commit(unsigned alias);
int r5_dcal_menu_blocked(void);

/* Runtime / boot hooks (worker thread). */
int r5_dcal_boot_done(void);
void r5_dcal_boot(const uint32_t media_live[2], uint32_t required_mask, int cold);
void r5_dcal_service(void);

#endif
