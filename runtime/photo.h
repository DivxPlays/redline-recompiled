/* Photo Mode and the pictures saved (photo.c) */
#pragma once
#include <stdint.h>
#include <wchar.h>

typedef struct {
    float ahead, side, up;   /* -1 to 1: how fast the camera flies; ahead is level */
    float turn, pitch, tilt; /* right, up, and the picture over to the right */
    float zoom;
    int level; /* upright again */
} PhotoMove;
int photo_on(void); /* Photo Mode is on, or being entered or left; any thread */
void photo_toggle(void);
void photo_stop(void);                 /* the replay it was in is gone */
void photo_move(const PhotoMove *m);   /* what the player holds now */

typedef struct {
    const uint8_t *px; /* 32-bit BGRX rows */
    uint32_t pitch, w, h;
    volatile long done;
} Photo;
void photo_take(void);  /* the next frame becomes a picture; any thread */
int photo_wanted(void); /* once for each */
void photo_save(Photo *p);
void photo_failed(void);
void photo_finish(void);
const char *photo_note(void);
