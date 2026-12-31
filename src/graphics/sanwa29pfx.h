#pragma once

#include <stdbool.h>
#include <glad/gl.h>

/* Draws the picture in framebuffer source into the window as a Sanwa 29PFX CRT monitor would show it.
 * The window's framebuffer must be bound for drawing; the read framebuffer binding is not kept.
 * false: nothing was drawn, because this GPU cannot run the effect. */
bool sanwa29pfx_draw(GLuint source, int sourceWidth, int sourceHeight, int x, int y, int width, int height);
