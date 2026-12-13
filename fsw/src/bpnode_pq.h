#ifndef BPNODE_PQ_H
#define BPNODE_PQ_H
#define PQ_SIZE (88 + 1088 + 3309)
/* Source creates a package, sink verifies it before decapsulation. */
int BPNode_Package(int source, const unsigned char session[16],
                   unsigned char packet[PQ_SIZE], unsigned char keys[96]);
int BPNode_CheckSavedPackage(const unsigned char session[16], const unsigned char packet[PQ_SIZE]);
#endif
