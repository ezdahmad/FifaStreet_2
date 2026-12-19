// Remade overlay. A dedicated thread draws UTF-8 text over the game at native display resolution.
#ifndef FS2_OSD_H
#define FS2_OSD_H

#ifdef __cplusplus
extern "C" {
#endif


void remade_osd_start(void);


void remade_osd_text(const char *line);

#ifdef __cplusplus
}
#endif

#endif
