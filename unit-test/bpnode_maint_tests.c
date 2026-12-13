/*
 * NASA Docket No. GSC-19,559-1, and identified as "Delay/Disruption Tolerant Networking 
 * (DTN) Bundle Protocol (BP) v7 Core Flight System (cFS) Application Build 7.0
 *
 * Licensed under the Apache License, Version 2.0 (the "License"); you may not use this 
 * file except in compliance with the License. You may obtain a copy of the License at 
 *
 * http://www.apache.org/licenses/LICENSE-2.0 
 *
 * Unless required by applicable law or agreed to in writing, software distributed under 
 * the License is distributed on an "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF 
 * ANY KIND, either express or implied. See the License for the specific language 
 * governing permissions and limitations under the License. The copyright notice to be 
 * included in the software is as follows: 
 *
 * Copyright 2025 United States Government as represented by the Administrator of the 
 * National Aeronautics and Space Administration. All Rights Reserved.
 *
 */

/**
 * \file
 *  Unit tests for bpnode_maint.c
 */

/*
** Include Files
*/

#include "bpnode_maint.h"
#include "bplib_stor.h"
#include "bplib_ct.h"
#include "bpnode_test_utils.h"


/*
** Function Definitions
*/

/* Test nominal task creation */
void Test_BPNode_MaintCreateTask_Nominal(void)
{
    UtAssert_INT32_EQ(BPNode_MaintCreateTask(), CFE_SUCCESS);

    UtAssert_STUB_COUNT(BPLib_EM_SendEvent, 0);
    UtAssert_STUB_COUNT(CFE_ES_CreateChildTask, 1);
}

/* Test task creation when child task creation fails */
void Test_BPNode_MaintCreateTask_CrErr(void)
{
    UT_SetDefaultReturnValue(UT_KEY(CFE_ES_CreateChildTask), CFE_ES_BAD_ARGUMENT);

    UtAssert_INT32_EQ(BPNode_MaintCreateTask(), CFE_ES_BAD_ARGUMENT);

    UtAssert_STUB_COUNT(CFE_ES_CreateChildTask, 1);
    UtAssert_STUB_COUNT(BPLib_EM_SendEvent, 1);
    BPNode_Test_Verify_Event(0, BPNODE_MAINT_CREATE_ERR_EID, 
                "Failed to create Maintenance Task. Error = 0x%08X.");    
}

/* A restart establishes a fresh elapsed-time baseline at the platform clock. */
void Test_BPNode_Maint_TaskInit_Nominal(void)
{
    UT_SetDefaultReturnValue(UT_KEY(BPLib_TIME_GetMonotonicTime), 5000);
    UtAssert_INT32_EQ(BPNode_Maint_TaskInit(0), CFE_SUCCESS);
    UtAssert_True(BPNode_AppData.MaintData.LastMaintenanceMs == 5000, "Startup establishes the clock baseline");
}

/* Drive one real maintenance wakeup at a controlled platform time. */
static void WakeAt(int32 Milliseconds)
{
    UT_SetDefaultReturnValue(UT_KEY(BPLib_TIME_GetMonotonicTime), Milliseconds);
    BPNode_Maint_TaskMain(0);
}

/* Early, repeated, delayed and reset clock values must not cause extra passes.
 * Egress still receives service on every wakeup, including quiet ones. */
void Test_BPNode_Maint_TaskMain_Nominal(void)
{
    UT_SetDefaultReturnValue(UT_KEY(BPLib_TIME_GetMonotonicTime), 5000);
    BPNode_Maint_TaskInit(0);
    WakeAt(5200);
    WakeAt(5999);
    UtAssert_STUB_COUNT(BPLib_NC_RunMaintenanceActivities, 0);
    WakeAt(6000);
    WakeAt(6000);
    UtAssert_STUB_COUNT(BPLib_NC_RunMaintenanceActivities, 1);
    WakeAt(10725);
    UtAssert_STUB_COUNT(BPLib_NC_RunMaintenanceActivities, 2);
    WakeAt(25);
    WakeAt(1024);
    UtAssert_STUB_COUNT(BPLib_NC_RunMaintenanceActivities, 2);
    WakeAt(1025);
    UtAssert_STUB_COUNT(BPLib_NC_RunMaintenanceActivities, 3);
    /* Four intermediate wakes, three full passes and one clock rebase. */
    UtAssert_STUB_COUNT(BPLib_STOR_FlushPending, 4);
    UtAssert_STUB_COUNT(BPLib_STOR_ReclaimReleased, 4);
    UtAssert_STUB_COUNT(BPLib_CT_CheckCcsTimeout, 4);
    UtAssert_STUB_COUNT(BPLib_STOR_Egress, 8);
    UtAssert_STUB_COUNT(BPLib_NC_CleanupStorage, 0);
}

/* An explicit cleanup request is independent of the periodic deadline. */
void Test_BPNode_Maint_TaskMain_Cleanup(void)
{
    BPNode_Maint_TaskInit(0);
    UT_SetDeferredRetcode(UT_KEY(BPNode_NotifGetCount), 1, 1);
    WakeAt(1);
    UtAssert_STUB_COUNT(BPLib_NC_CleanupStorage, 1);
    UtAssert_STUB_COUNT(BPNode_NotifUnset, 1);
    UtAssert_STUB_COUNT(BPLib_NC_RunMaintenanceActivities, 0);
    UtAssert_STUB_COUNT(BPLib_STOR_Egress, 1);
}

/* Register the test cases to execute with the unit test tool */
void UtTest_Setup(void)
{
    ADD_TEST(Test_BPNode_MaintCreateTask_Nominal);
    ADD_TEST(Test_BPNode_MaintCreateTask_CrErr);
    
    ADD_TEST(Test_BPNode_Maint_TaskInit_Nominal);

    ADD_TEST(Test_BPNode_Maint_TaskMain_Nominal);
    ADD_TEST(Test_BPNode_Maint_TaskMain_Cleanup);
}
