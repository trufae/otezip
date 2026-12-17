/* With the default include path, <zlib.h> must stay the system zlib's. */
#if defined(__has_include)
#if __has_include(<zlib.h>)
#include <zlib.h>
#ifdef OTEZIP_ZLIB_H
#error "<zlib.h> resolved to OTEZIP with the default include path"
#endif
#endif
#endif

int main(void) {
	return 0;
}
