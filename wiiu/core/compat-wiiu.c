/*  C library pieces the Wii U toolchain (devkitPPC newlib) lacks. Wii U port of Kronos, GPL-2.0-or-later.

    basename: libgen.h declares it, newlib in devkitPPC has no implementation; ctrl/src/stv.c uses it.
*/
#include <string.h>

char *basename(char *path)
{
   char *end, *slash;
   static char dot[] = ".";
   if (!path || !*path)
      return dot;
   end = path + strlen(path) - 1;
   while (end > path && *end == '/')   /* POSIX: trailing slashes are not part of the name */
      *end-- = 0;
   slash = strrchr(path, '/');
   return slash && slash[1] ? slash + 1 : path;
}
