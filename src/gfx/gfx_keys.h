#ifndef XS_GFX_KEYS_H
#define XS_GFX_KEYS_H

/* key names from PC keyboard codes (scan code set 1; extended for the E0
   keys) and from Linux evdev codes. NULL for keys without a name. */
const char *gfx_key_pc(unsigned code, int extended);
const char *gfx_key_evdev(unsigned code);

#endif
