/* Build options for the vendored miniz (third_party/miniz). Included before
 * miniz.h everywhere it is used, so the header and the implementation agree.
 * Everything is switched off except the inflater (tinfl): no file I/O, no
 * clock, no zip archives, no compressor, no zlib-style wrappers, no heap. */
#ifndef NETDMD_SINK_ZEDMD_MINIZ_CONFIG_H
#define NETDMD_SINK_ZEDMD_MINIZ_CONFIG_H

#define MINIZ_NO_STDIO
#define MINIZ_NO_TIME
#define MINIZ_NO_ARCHIVE_APIS
#define MINIZ_NO_ARCHIVE_WRITING_APIS
#define MINIZ_NO_DEFLATE_APIS
#define MINIZ_NO_ZLIB_APIS
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#define MINIZ_NO_MALLOC

#endif
