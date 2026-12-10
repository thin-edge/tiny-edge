/* SPDX-License-Identifier: Apache-2.0
 *
 * The operations a build advertises follow its features: the core's
 * supported-operations message (publish_supported_ops() in tedge_c8y.c)
 * lists c8y_Firmware, c8y_Command, c8y_LogfileRequest, and
 * c8y_RemoteAccessConnect only when the client's configuration
 * (<tedge_config.h>) defines TEDGE_FIRMWARE_UPDATE, TEDGE_SHELL_COMMAND,
 * TEDGE_LOG_UPLOAD, and TEDGE_REMOTE_ACCESS. This checks that the CMake
 * options reach that configuration, on and off: CMake passes what it was
 * given as EXPECT_* (1 or 0).
 */

#include <tedge_config.h>

#include "check.h"

#if defined(TEDGE_FIRMWARE_UPDATE)
#define HAVE_FIRMWARE 1
#else
#define HAVE_FIRMWARE 0
#endif
#if defined(TEDGE_SHELL_COMMAND)
#define HAVE_SHELL 1
#else
#define HAVE_SHELL 0
#endif
#if defined(TEDGE_LOG_UPLOAD)
#define HAVE_LOG_UPLOAD 1
#else
#define HAVE_LOG_UPLOAD 0
#endif
#if defined(TEDGE_REMOTE_ACCESS)
#define HAVE_REMOTE_ACCESS 1
#else
#define HAVE_REMOTE_ACCESS 0
#endif

int main(void)
{
	CHECK(HAVE_FIRMWARE == EXPECT_FIRMWARE);
	CHECK(HAVE_SHELL == EXPECT_SHELL);
	CHECK(HAVE_LOG_UPLOAD == EXPECT_LOG_UPLOAD);
	CHECK(HAVE_REMOTE_ACCESS == EXPECT_REMOTE_ACCESS);
	printf("features: firmware %d, shell %d, log upload %d, remote access "
	       "%d\n",
	       HAVE_FIRMWARE, HAVE_SHELL, HAVE_LOG_UPLOAD, HAVE_REMOTE_ACCESS);
	CHECK_DONE("features");
}
