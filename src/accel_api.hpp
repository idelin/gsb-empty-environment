// Global-scope inclusion of the Apple Accelerate sparse API.  This must be
// included before any namespace in translation units that use the adapter,
// because the Accelerate headers pull in standard C++ headers.
#pragma once

#if defined(BOXQP_HAVE_ACCELERATE) && defined(__APPLE__)
#include <Accelerate/Accelerate.h>
#endif
