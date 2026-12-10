/*  Wii U port of Kronos: the OpenGL names that the renderer state in ygl.h uses, for builds without OpenGL
    (KRONOS_NULLVID). Types and constants only: nothing here draws. GPL-2.0-or-later, as Kronos.
*/
#ifndef KRONOS_NULLGL_H
#define KRONOS_NULLGL_H

#include <stddef.h>
#include <stdint.h>

typedef unsigned int GLenum;
typedef unsigned char GLboolean;
typedef unsigned int GLbitfield;
typedef void GLvoid;
typedef signed char GLbyte;
typedef unsigned char GLubyte;
typedef short GLshort;
typedef unsigned short GLushort;
typedef int GLint;
typedef unsigned int GLuint;
typedef int GLsizei;
typedef float GLfloat;
typedef double GLdouble;
typedef char GLchar;
typedef ptrdiff_t GLintptr;
typedef ptrdiff_t GLsizeiptr;
typedef struct __GLsync *GLsync;

#endif
