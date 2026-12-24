/* wheel.c: steering wheels and pedals. SDL's side runs on the input thread (hle_xinput.c), the car's in hle_forza.c. */
#pragma once
#include <stddef.h>
#include <stdint.h>

/* what a wheel's button can do: in a race, then (from WDO_SELECT) in menus */
enum { WDO_GEAR_UP, WDO_GEAR_DOWN, WDO_EBRAKE, WDO_LOOK_BACK, WDO_LOOK_LEFT, WDO_LOOK_RIGHT, WDO_CAMERA, WDO_HUD, WDO_PAUSE,
       WDO_SELECT, WDO_BACK, WDO_UP, WDO_DOWN, WDO_LEFT, WDO_RIGHT, WDO_X, WDO_Y, WDO_BLACK, WDO_WHITE, WDO_START, WHEEL_BUTTONS };
enum { WC_STEER, WC_GAS, WC_BRAKE, WC_BUTTON, WHEEL_CONTROLS = WC_BUTTON + WHEEL_BUTTONS }; /* the last: buttons, from WDO_ 0 */

/* the input thread */
void wheel_start(void);         /* before SDL_Init */
int wheel_takes(uint32_t id);   /* this joystick is a wheel: not to be opened as a gamepad too */
int wheel_tick(int front, const uint16_t rumble[2], int learn); /* learn: the control being set, or < 0; 1: it is set */
void wheel_heed_off(void);      /* often, and without a lock held */

/* the game's thread */
uint32_t wheel_buttons(void);   /* held, a bit per WDO_ */
int wheel_drive(int other, float *steer, float *gas, float *brake); /* 1: the wheel drives; other: something else steers */
int wheel_forceful(void);       /* force feedback is on, and the wheel steers */
void wheel_force(float side, float slip, float mass, float speed); /* the front tyres' sideways force and slip (1: the most
                                                                    * grip), + right; the car's mass and m/s */
void wheel_text(int control, int desc, int learning, char *t, size_t n);
void wheel_reset(void);

/* any thread */
void wheel_hint(char *t, size_t n); /* t stays as it is when there is nothing to say */
void wheel_off(void);           /* the game is about to stop: no more force */
void wheel_set_range(int percent), wheel_set_dead(int percent), wheel_set_force(int percent), wheel_set_reverse(int on);

/* hle_xinput.c */
const char *input_wheel_key(int button), *input_wheel_label(int button);
