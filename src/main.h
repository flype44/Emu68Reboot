#ifndef MAIN_H
#define MAIN_H

#include <exec/types.h>

#define DEVICETREE_NAME "devicetree.resource"

#define AUTHOR    "Philippe CARPENTIER"
#define NAME      "Emu68Reboot"
#define VERSION   "1.2.0"
#define DATE      "21.12.2026"
#ifdef __GNUC__
#define COMPILER  "GCC 6.5"
#else
#define COMPILER  "SAS/C 6.59"
#endif
#define VERSTRING "$VER: " NAME " " VERSION " (" DATE ") [" COMPILER "] " AUTHOR

#endif /* MAIN_H */
