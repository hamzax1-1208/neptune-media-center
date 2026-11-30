	.set noreorder

#include "pspimport.s"

/* The one sceMpegbase function the direct decode path needs and the SDK's stub library does not
 * carry: YCbCr -> RGBA for a picture decoded by sceMpegAvcDecode in NAL mode. Only linked in
 * KI_DIRECT test builds (see the Makefile).
 *
 * 0x00090000 is a weak, deferred import: the EBOOT still loads if the library is not there, and
 * the stub is linked when the module that owns it comes up. video.c checks that it actually was
 * linked before calling it. */

	IMPORT_START	"sceMpegbase",0x00090000
	IMPORT_FUNC	"sceMpegbase",0x91929A21,sceMpegBaseCscAvc
