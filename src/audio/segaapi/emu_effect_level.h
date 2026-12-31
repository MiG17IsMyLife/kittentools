#ifndef SEGAAPI_EMU_EFFECT_LEVEL_H
#define SEGAAPI_EMU_EFFECT_LEVEL_H

#define EMU_FULL_SCALE 2147483648.0f
#define EMU_SQRT_HALF 0.70710678f

/* The voices reach the DSP at a quarter of full scale; the output stage restores it. */
#define EMU_HEADROOM 4.0f
/* DirectSound line level, -1.5 dB. It also scales the dry sound, which is left at 1.0 here. */
#define EMU_LINE_LEVEL 0.84139514f

/* MixerEax4::SetStripAuxLevel scales the effect sends by sqrt(1/2) on top of the line level. */
#define EMU_EFFECT_SEND (EMU_LINE_LEVEL * EMU_SQRT_HALF / EMU_HEADROOM)
#define EMU_EFFECT_RETURN (EMU_HEADROOM / (EMU_LINE_LEVEL * EMU_FULL_SCALE))

#endif
