#include "StdInc.h"

#include <zlib.h>

static unsigned char* DeflateCompress(unsigned char* data, int dataLength, int* outLength, int)
{
	uLongf size = compressBound(static_cast<uLong>(dataLength));
	auto out = static_cast<unsigned char*>(malloc(size));

	if (!out)
	{
		return nullptr;
	}

	if (compress2(out, &size, data, static_cast<uLong>(dataLength), Z_BEST_SPEED) != Z_OK)
	{
		free(out);
		return nullptr;
	}

	*outLength = static_cast<int>(size);
	return out;
}

#define STBIW_ZLIB_COMPRESS DeflateCompress
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
