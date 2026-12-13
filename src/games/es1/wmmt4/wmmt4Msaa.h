#pragma once

/* Multisampling of the framebuffer objects the game draws its scene into.
 * Not supported: framebuffers with one color and a depth texture of their own, and coverage sampling.
 * samples: 0, 2, 4 or 8. */
void wmmt4_msaa_configure(int samples);
