/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BPNODE_EPP_H
#define BPNODE_EPP_H
#include "bpnode_app.h"

/** Associate a BP contact with a configured EPP packet channel. */
BPLib_Status_t BPNode_EppStart(uint32 id);
/** Detach the channel. Repeated stop and teardown are safe. */
void BPNode_EppStop(uint32 id);
/* Wait for direct EPP input within one scheduled ingress turn. */
unsigned BPNode_EppTurn(uint32 id);
/** Pass a single valid EPI 4 data unit to BPLib ingress. */
BPLib_Status_t BPNode_EppReceive(uint32 id, size_t *size);
/** Submit one encoded bundle to the channel. No BP custody is implied. */
BPLib_Status_t BPNode_EppSend(uint32 id, const void *wire, size_t size);
#endif
