/* Tiny log file for the EasyNoise app (in %APPDATA%\EasyNoise\easynoise.log). */

#pragma once

#include <wchar.h>

/* Opens the log (truncates it if it has grown large). Safe to skip: logging
 * is then silently off. */
void en_log_open(void);

/* printf style, appends one timestamped line. Thread safe. */
void en_log(const wchar_t *format, ...);

/* Full path of the settings/log folder, created on demand. */
const wchar_t *en_data_dir(void);
