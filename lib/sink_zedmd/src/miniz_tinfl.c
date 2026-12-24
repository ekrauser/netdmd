/* Compiles the vendored miniz with the options in miniz_config.h. The
 * vendored files stay unmodified; see third_party/miniz/README.md. */
#include "miniz_config.h"

#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif

#include "../third_party/miniz/miniz.c"

#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
