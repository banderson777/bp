/** Source admission policy for the native BPNode file feeder. */
#ifndef BPNODE_DEMO_WINDOW_H
#define BPNODE_DEMO_WINDOW_H

#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/** Resolve the per-process setting at startup. A missing setting selects the
 * role default. Decimal 0 suspends new admissions and "max" selects ULONG_MAX.
 * Reject malformed or out-of-range values without changing the output. */
static inline bool BPNode_DemoParseWindow(const char *setting, bool ground, unsigned long *window)
{
    if (setting == NULL || strcmp(setting, "max") == 0)
    {
        *window = setting != NULL || ground ? ULONG_MAX : 1024UL;
        return true;
    }
    if (*setting == '\0' || setting[strspn(setting, "0123456789")] != '\0')
        return false;
    errno = 0;
    unsigned long parsed = strtoul(setting, NULL, 10);
    if (errno == ERANGE)
        return false;
    *window = parsed;
    return true;
}

/** Return the smaller of the tick budget and available custody slots. Check
 * for a full window before subtracting so over-capacity and maximum-width
 * counters cannot wrap into a large admission allowance. */
static inline unsigned BPNode_DemoFeedAllowance(unsigned batch, size_t outstanding, unsigned long window)
{
    if (outstanding >= window)
        return 0;
    unsigned long remaining = window - outstanding;
    return remaining < batch ? (unsigned)remaining : batch;
}
#endif
