/** @file Check the mission-selected sink entry points without creating a flight file.
 * The integration video_sink_regression target exercises actual enabled writes,
 * partial writes, and cleanup with an instrumented OSAL file implementation. */
#include "bpnode_video_sink.h"
#include "utassert.h"
#include "uttest.h"

/** Invalid inputs must be harmless before a file is opened. Only an enabled
 * sink validates data. A disabled sink is a no-op for the contact task. */
static void TestVideoSinkBeforeOpen(void)
{
#ifdef BPNODE_VIDEO_SINK_ENABLE
    UtAssert_INT32_EQ(BPNode_VideoSink_Write(NULL, NULL, 0), BPLIB_NULL_PTR_ERROR);
#else
    UtAssert_INT32_EQ(BPNode_VideoSink_Write(NULL, NULL, 0), BPLIB_SUCCESS);
#endif
    UtAssert_VOIDCALL(BPNode_VideoSink_Close());
    UtAssert_VOIDCALL(BPNode_VideoSink_Close());
}

/** Register the lifecycle contract with the native cFS coverage runner. */
void UtTest_Setup(void)
{
    UtTest_Add(TestVideoSinkBeforeOpen, NULL, NULL, "Video sink before first open");
}
