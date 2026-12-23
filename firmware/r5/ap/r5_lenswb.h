#ifndef R5_LENSWB_H
#define R5_LENSWB_H

#include <stddef.h>
#include <stdint.h>
#include "r5_lenswb_proto.h"

#define R5_LENSWB_MENU_ID        0x638u
#define R5_LENSWB_ROW_FIRST      0x1680u
#define R5_LENSWB_ROW_COUNT      2u
#define R5_LENSWB_TITLE_RESOURCE 0x02ff4700u
#define R5_LENSWB_NAME_RESOURCE  0x02ff4701u /* +0=关, +1=开 */
#define R5_LENSWB_HELP_RESOURCE  0x02ff4703u

extern unsigned char r5_lenswb_menu_descriptor[0xc0];

/* Pure parser / matcher (host-testable without camera IO). */
int r5_lenswb_parse(const uint8_t *bytes, size_t len, struct r5_lenswb_table *out);
void r5_lenswb_encode_empty(uint8_t out[LWB_HEADER_SIZE]);
int r5_lenswb_match(const struct r5_lenswb_table *table, const char *raw_name,
                    size_t raw_len, uint16_t *out_r, uint16_t *out_b);
uint32_t r5_lenswb_fnv1a(const uint8_t *p, size_t n);

/* Menu integration hooks (UI thread, zero IO). */
void r5_lenswb_menu_register_extra(void *m);
void r5_lenswb_rows_register_extra(void *m);
unsigned r5_lenswb_menu_row_available(unsigned id);
const char *r5_lenswb_menu_text(unsigned id);
unsigned r5_lenswb_menu_gui_changed(void);
unsigned r5_lenswb_menu_selected(void);
void r5_lenswb_menu_stage(unsigned raw);
int r5_lenswb_menu_commit(unsigned alias);
int r5_lenswb_menu_blocked(void);

/* Runtime / boot / IPC hooks (worker & inbound thread). */
int r5_lenswb_boot_done(void);
void r5_lenswb_boot(const uint32_t media_live[2], uint32_t required_mask, int cold);
int r5_lenswb_inbound(const uint8_t *p, uint32_t source);
void r5_lenswb_service(void);

#endif
