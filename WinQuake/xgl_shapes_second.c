/*
Copyright (C) 1996-1997 Id Software, Inc.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
/* xgl_shapes_second.c: the examination of a texture for its shapes, a
 * second time over, for the worker thread.
 *
 * The examination in xgl_shapes.c works in static scratch space, so one
 * copy of it examines one texture at a time. This is that file compiled
 * again with everything but the examination left out: the same code with
 * scratch space of its own, which the worker uses while the main thread
 * uses the other. See the note at the head of xgl_shapes.c. */
#define XGL_SHAPES_SECOND 1
#include "xgl_shapes.c"
