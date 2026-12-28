# Local integration modifications

This BPNode tree contains modifications maintained by banderson777 for
https://github.com/banderson777/bpsec-bplib-integration .
Original upstream: https://github.com/nasa/bp
Upstream base commit: `c9cc1dd9adfe788fe8df4c63ed6ee6b5d6afb668`

Original copyright/license notices are retained. Modified file notices and this
manifest identify local work; commit history records the exact changes. Detailed
fix reviews, regression tests and validation evidence live in the main integration
repository's docs/ directory. This branch supports the native integration lab.

## Shared rover contact

An opt-in native worker can send both bundle and custody sessions
through the integration radio gateway. Use BPNODE_ROVER_FLOW with
the existing LTP mission and set both BPNODE_ROVER_CONTACT_BASE
and BPNODE_ROVER_CUSTODY_MS. The port base must be 1024–65520
with a disjoint 16-port range from BPNODE_DEMO_PORT_BASE. The
custody timer must be 1–60000 ms. Inbound ports stay at the local
base. LTP returns reports to the gateway socket that sent the
segment. With neither setting the original direct path is unchanged.
A missing companion setting or invalid range fails initialization.

The gateway owns scheduling, propagation and a shared rate budget.
Keep endpoint and custody keys in the workers. The example mission
uses 3600 ms checkpoint/report timers and 8000 ms custody on the
Earth links. The suit and orbital contacts keep 1000 ms timers.
See docs/alma-rover-contact.md in the integration repository for
the measured backlog, CLI, rate and full reproduction procedure.

## Concurrent rover contact workers

The native LTP mission may run three worker processes concurrently
under one administrative identity, ipn:20.0. Use the matching integration
BSL bridge with BPLib_BSL_RoverInit. Keep BPNODE_DEMO_LTP=1, a private
runtime directory per worker, and separate LTP engines and databases.
The slot is a local cFS workspace selector. The bridge pins the actual
source, destination and adjacent custodians before the first packet.

| BPNODE_ROVER_FLOW | Source slot 1 | Transit slot 2 | Destination slot 5 |
| --- | --- | --- | --- |
| science | rover 20 | — | MOC 50 |
| command | MOC 50 | — | rover 20 |
| suit | suit 10 | rover 20 | orbiter 40 |

Use BPNODE_LTP_ENGINE_ID and BPNODE_LTP_PEER_0 on every worker. Transit
also needs BPNODE_LTP_PEER_1 downstream. Every directed hop requires its
own 64-byte BIB key. Only endpoints receive video.key (32 bytes).
Do not reuse the flow's database with a different route or key set.
The source and destination use service 1. Each channel has its own
contact ports, so only its pinned pair can enter. The original linear
policy remains the default. See scripts/rover.py and docs/alma-rover.md
in the integration checkout for the complete launch and restart test.

## Orbital contact worker diagnostics

The instrumented four-MOC mission marks the service intervals of the ground-facing orbital egress worker and the reciprocal ground ingress worker. These marks distinguish a worker waiting for its next wake from a worker already busy serving a transfer. The ordinary flight build omits the diagnostic calls.

## Elapsed-time maintenance

The maintenance child uses the platform monotonic clock to service the one-second
BPLib maintenance interval on the first available wakeup. The previous counter assumed
ten work notifications per second. The lunar demo supplies about five, so time-based
custody signal checks and storage cleanup could take two seconds or longer between
passes. One late wakeup services the interval once. A backwards clock reading starts
a fresh interval. Storage egress still runs on every wakeup, and a requested cleanup
still runs immediately on that wakeup. The maintenance unit test drives a controlled
clock through startup, early, exact, late, repeated and backwards readings.

## Four-MOC worker schedule

In the ten-node demo, contact zero supplies the 10 Hz work schedule while the link
tasks check their contacts at 200 ms intervals. A work wake between contact checks
lets a source retry admission and lets workers service new data or returning custody
signals sooner. Other contacts cannot issue work wakes. The five- and seven-node
profiles retain their original work cadence. A virtual-time integration regression
exercises the actual link loop without relying on host timing.

## Native delivery sanitizer test

The demo looks up each contact worker when it starts the corresponding cFE child task.
The entry-point table is local to startup. This lets the standalone delivery regression
exercise the same receipt and file-publication code under AddressSanitizer without linking
the cFE scheduler or replacing it with test stubs.

## Four-MOC load measurements

In the four-MOC demo, setting `BPNODE_DEMO_MEASURE_LOAD` records source admission,
protected ingress and authenticated application delivery on the Linux monotonic clock.
The integration load runner enables this probe and joins the records to the offered
segments. Its custody acceptance test also reopens each node's SQLite store after shutdown.

## Modified and added source/configuration

- `CMakeLists.txt`
- `config/default_bpnode_mission_cfg.h`
- `dtn_defs/targets.cmake`
- `fsw/fwp/fwp_tablep.c`
- `fsw/src/bpnode_app.c`
- `fsw/src/bpnode_cla_in.c`
- `fsw/src/bpnode_cla_in.h`
- `fsw/src/bpnode_cla_out.c`
- `fsw/tables/bpnode_mib_pn.c`
- `fsw/tables/bpnode_mib_ps.c`
- `.gitignore`
- `fsw/src/bpnode_demo.c`
- `fsw/src/bpnode_demo.h`
- `fsw/src/bpnode_video_sink.c`
- `fsw/src/bpnode_video_sink.h`

`LOCAL_CHANGES.md` is also added for attribution. Source changes were reviewed and
tested in the integration project; recorded historical validations refer to their
pinned source snapshots. Publication adds attribution notices and Git packaging
without changing the tested program logic.

### TCPCLv4 ingress burst servicing

After a nonempty TCPCLv4 receive, the contact worker can recheck an empty
poll up to `BPNODE_TCPCLA_BURST_RECHECKS` times (default 8, formerly 1).
Each wait yields for 1 ms outside the session mutex. A sender often needs
more than one millisecond to commit its response deadline after a transfer
ACK. The worker returns on initial idle, exhausted bit or recheck budget,
failed delay or transport error. STCP, UDP and Software Bus are unchanged.

### Custody send completion

`fsw/src/bpnode_cla_out.c` pairs BPLib's EgressBegin and EgressComplete
around the actual send, including demo encoding errors. TCPCL success means
the final segment was acknowledged. Only a custody disposition or expiration
can end retention. Rebuild against the matching BPLib headers and library.

In `fsw/src/bpnode_demo.c` EOF still validates every authenticated receipt
against the output. Reconstructed files retain their per-file data sync.
One output-directory barrier covers all validated files before completion.
An ordinary data ADU and the completion marker keep separate syncs.
This reduces the chance that an EOF response misses the sender's contact.

### Source custody admission

The native demo file feeder reads `BPNODE_DEMO_SOURCE_CUSTODY_WINDOW` at
startup. Set an unsigned decimal count or `max` for the platform's
`ULONG_MAX`. Zero holds new source files. The default is 1,024 at lunar and
orbital nodes and `ULONG_MAX` at Earth stations, simulated cloud nodes, and
mission centers. Only a node originating files applies this gate. A tick admits
at most the configured feed batch and the remaining custody slots. The window
does not reserve memory or change downstream custody acceptance or release.

The file feeder also accepts `BPNODE_DEMO_FEED_BATCH` from 1 through
`UINT_MAX`, with a default of eight files per scheduler tick. A tick ends
early when the next file is absent, the custody allowance is exhausted or
native ingress refuses the file. A refused file remains at the head of the
input for the next tick.

## Strict custody and endpoint policy

Rebuild with the matching BPLib and integration headers. Before workers
start, bpnode_demo.c configures one optional old ipn:N.0 peer through
BPNODE_DEMO_LEGACY_CCS_PEER=N. Zero and malformed values are startup
errors. Omit it to require CCSDS 734.6-O-1 type-13 collections.
BPNODE_DEMO_SECURITY_PROFILE defaults to bcb (AES-256-GCM). Select bib
with BPNODE_DEMO_BIB_KEY_FILE for integrity alone. The historical lunar
and BPK1 fixtures require explicit experimental-combined selection.
A stray integrity key is an error in bcb mode. See the integration
standards-profiles.md matrix for the RFC 9172 §3.9 restriction and tests.

## Read-only ingress setup

UDP and TCP ingress setup read the same contact configuration through a
pointer to const. Only the runtime transport state is mutable here. This
removes a redundant TCP alias and resolves the Cppcheck 2.19 strict analysis
finding without changing the configured addresses, ports or contact lifetime.

## Optional LTP/UDP contact

The native adapter resolves per-contact light time, processing margin,
timer overrides, retry limit, segment size and receive slots before start.
`BPNode_LtpSetAvailable` signals a temporary gap. Hard stop invalidates
the sender generation without holding the lifecycle mutex across a wait.
See `docs/ltp-lunar.md` in the C integration repository for defaults,
contact-index overrides and delayed five-node evidence (LTP1–LTP3).


The integration workspace supplies the Linux LTP/UDP wire implementation
alongside the TCP CLA. BPNode builds the LTP adapter only with
`BPNODE_ENABLE_LTP=ON`. The previously empty LTP switch cases could
complete an outbound ticket without sending any bytes. Disabled builds
now reject setup, start and egress for LTP. Enabled builds bind a UDP
induct per contact and check the full report before egress completion.
The existing BP custody policy remains in BPLib. See the integration
repository's `docs/ltp.md` for the profile, environment and regression steps.

## Optional Encapsulation Packet Protocol

Set `BPNODE_ENABLE_EPP=ON` to build the direct `BPLib_EPP_CLA` contact
and the host packet channel supplied by the integration repository.
The contact owns one socket for both directions. A successful write
only confirms local submission. Disabled EPP contacts must fail setup
and egress. When LTP is also compiled, `BPNODE_LTP_EPP_0=1` selects
an EPI 1 packet for every LTP segment on contact zero, including reports
and acknowledgments. The integration repository's `docs/epp.md` describes
the deployment limits, mission selection and regression tests.

### Protected LTP in the linear mission

Compile the bridge and BPNode with `BPNODE_ENABLE_LTP=ON` and set
`BPNODE_DEMO_LTP=1`. Select EPP as well for EPI 1. Supply the active
`BPNODE_DEMO_LTP_UPSTREAM_BIB_KEY_FILE` and
`BPNODE_DEMO_LTP_DOWNSTREAM_BIB_KEY_FILE` paths for signed custody.
Use separate 64-byte keys for adjacent contacts and omit direct EPP keys.
The LTP adapter in `fsw/src/bpnode_ltp.c` authenticates the complete CCS
before segmentation or after reassembly using `BPNode_DemoPacketPolicy`.
A rejection completes receiver admission with failure. This keeps link
reports separate from custody release. See the integration repository's
`docs/ltp-interop.md` for the five-node C and Rust tests (profile LTP4).

### LTP scheduling and custody replies

The optional LTP worker requires `BP_LtpPollBurst` from the matching
integration bridge. It drains up to 32 queued datagrams per call and
returns the first complete block for normal admission. The worker
charges successful admissions to its existing ingress budget. A
successful admission arms up to `BPNODE_LTP_BURST_RECHECKS` (default
12) one-millisecond idle rechecks on that contact. These follow both
data and signed custody blocks. They run outside the lifecycle lock.
An empty first poll has no delay. Set the macro to zero to disable
the extra waits. The lab's periodic wake and BP timers are unchanged.

See `docs/wsl-ltp.md` in the integration repository for one-hop
results and regression coverage. The direct peer mapping is confined
to a disposable benchmark build.

### Protected direct EPP in the linear mission

The optional five-node demo applies the EPP contact direction before BP
ingress. `fsw/src/bpnode_epp.c` invokes `BPNode_DemoPacketPolicy` in
`fsw/src/bpnode_demo.c` to sign upstream or verify downstream type-13
custody signals with the integration BSL bridge. Data takes the existing
endpoint BCB path. This prevents accepting an unsigned release on the
data channel. Compile both projects with `BPNODE_ENABLE_EPP=ON` and set
`BPNODE_DEMO_EPP=1`. Configure `BPNODE_DEMO_EPP_UPSTREAM_BIB_KEY_FILE`
and `BPNODE_DEMO_EPP_DOWNSTREAM_BIB_KEY_FILE` for the neighbors present,
using distinct 64-byte raw keys per hop. Omitting both leaves signed
custody disabled. See `docs/epp-interop.md` in the C integration project
for key placement, compatibility limits and tests (profile EPP2).

## Recognizing pre-restart custody signals

The native demo records newly assigned stream/sequence pairs in the
node's private custody-offers file. A fixed ring holds 4,096 records
of two big-endian 64-bit values followed by a big-endian CRC-32. Writes
use the existing CT lock. The file is diagnostic history and is not
synchronized to stable storage for every offer. Keep it local to the
same instance as custody-sequence. Start a new lab in a fresh directory.

On startup only complete records with a matching CRC and a valid stream
at or below the persisted allocator watermark enter BPLib's retired
history. This history cannot restore ownership or acknowledge a new
offer. SQLite remains authoritative for pending bundles and recovered
bundles are assigned fresh stream IDs. An unavailable file, lost write,
bad checksum or eviction can leave a late signal unrecognized. The CRC
detects accidental damage and does not authenticate the history file.

This change requires a BPLib build with the CT ObserveOffer callback
and retired-pair history. See docs/wsl-custody-replay.md in the integration
repository for regression evidence.

## Durable file delivery and LTP custody scheduling

At EOF, the file sink validates the already loaded first receipt in
the same loop as the remaining parts under file_lock. It skips redundant
existence probes and compares existing segments and video archives in
blocks of up to 1 KiB. Replay still checks every byte, exact length,
stream and close errors. File and directory synchronization remain in
the acceptance path. Missing multipart data may still arrive later,
but EOF requires every part.

After nonempty LTP input and all bounded empty rechecks, the final
empty timeout gives BPLib a chance to submit pending custody signals
for that contact. Only successful submission triggers a shared child
notification. The ordinary timed maintenance path continues to run.
A zero recheck budget disables this optimization. LTP builds require
BPLib with BPLib_CT_FlushIdleLtp (4e2e4b67 or later).

The CLA input tests cover idle, submitted and deferred cases. See
docs/wsl-ltp-admission.md in the integration repository for replay,
durability, retry and single-hop test results.

## Single-part file publication and directory sync ordering

For a single-part demo record, sync the temporary receipt and rename
it, then validate it and stage the output file before syncing the
receipts directory. A filesystem can include the receipt rename in
the output file's journal commit. The explicit receipt directory
barrier still has to succeed before the output rename. The output
directory sync must then succeed before delivery returns success.

All four sync calls remain on a new single-part delivery. Replay
rechecks existing bytes and repeats directory barriers. Multipart
receipts retain the immediate barrier because delivery can succeed
with parts still outstanding. EOF validates from synced receipts.
Other write_file users retain their immediate directory sync.
See docs/wsl-ltp-barriers.md in the integration repository for the
failure injection tests and comparison on WSL.

## Short LTP reply window and source cleanup

A successful LTP send on a contact with a 1 to 1000 ms custody retry
interval records a monotonic timestamp for its active generation. On
an empty receive before an inbound burst, the input worker may yield
and recheck at 1 ms intervals for up to BPNODE_LTP_REPLY_RECHECKS
slices (default 25). New sends cannot refill that cycle's budget.
Set the budget to zero to disable these waits. A pause clears the
timestamp and a stopped or replaced receiver cannot inherit the hint.
No LTP report authorizes a BP custody release.

LTP-enabled builds install a shared worker notification on committed
custody drain, including for other CLAs in the same instance. Maintenance
still checks the storage counters and uses the existing bounded cleanup.
This requires BPLib 18c3a894 or a compatible version with NotifyDrained.
Rebuild the library and its consumers together. The input worker tests
exercise the bounded wait and idle behavior. See docs/wsl-ltp-drain.md
in the integration repository for the contact and storage tests.

## LTP receive readiness and late custody signals

The Linux LTP input worker now waits for socket readability between
blocks and after a recent successful send. Rebuild LTP-enabled missions
with the integration adapter that exports BP_LtpWatch. It supplies a
pollable descriptor without extending the lifetime of the UDP binding.
The wait runs outside the lifecycle lock. Generation and pause checks
guard the return to the receive loop.

BPNODE_LTP_BURST_RECHECKS (default 12) and BPNODE_LTP_REPLY_RECHECKS
(default 25) now budget milliseconds. An early wake consumes at least
one unit. Active-send eligibility lasts three reply budgets (75 ms by
default) for the short custody timers above. Each invocation still has
only one reply budget. A missing watch falls back to one-millisecond
yields. No idle wait is added for contacts without recent traffic.

See docs/wsl-ltp-cpu.md in the integration project for the worker,
delayed-signal and paired throughput measurements.

## Direct custody drain notifications

In LTP-enabled missions, request an additional OSAL condition variable
for maintenance before child startup. Committed drain notifications
target maintenance alone. Normal scheduler, demo and custody submission
wakes use BPNode_WakeWorkers so maintenance continues to see every
regular tick. If the extra object is unavailable, all workers share the
original notification. The task wait now reads the count while holding
the wait lock, preserving error and timeout behavior. BPNode_NotifWait
remains available to existing callers.

Rebuild all BPNode objects together for the new application data layout.
The app, task and notification suites exercise routing, fallback, count
capture and timeouts. See docs/wsl-ltp-tail.md in the integration tree
for the paired latency and CPU comparison.

## Preserve the reply wait after a burst

An inbound custody signal can start its own receive burst. On idle,
try the normal custody flush once and then spend any remaining reply
budget if a recent send still qualifies. Neither a send nor a burst
refills that budget. With default settings and one-millisecond stub
wakes, the regression consumes one reply unit, twelve burst units and
the remaining 24 reply units. It submits one flush notification.

## Overlap LTP output sync and receipt processing

For new single-part demo deliveries, one lazy pthread syncs the staged
output while the caller writes and verifies the retained receipt. The
delivery lock serializes jobs. Only the delivery thread closes the file,
and only after the worker signals completion, including on receipt errors.
The receipt directory must sync before publication and the output
directory before success. A failed helper start falls back to an inline
file sync. Existing outputs, replay, multipart assembly and EOF retain
the common validation path.

The first implementation started a thread per record. Reuse avoids
repeated creation, duplication and join costs. App exit blocks late
starts and joins the helper. The integration delivery regression injects
sync and thread failures, checks replay and exercises repeated shutdown.

The LTP demo keeps serial synchronization by default. Build with
`BPNODE_LTP_OVERLAP_SYNC=ON` alongside the demo and LTP options to
test the worker. Overlap can increase directory sync latency, and the
WSL trial showed lower aggregate Rust-to-C goodput despite a small
median improvement. Check both measures on the target storage.

## Stage both files for the optional LTP worker

Write and flush both temporary siblings before requesting either file
sync. Open both exclusively after unlinking a stale temporary name.
A staging failure reaches neither the worker nor a final rename.
The caller still waits for an active worker on all errors. Both file
and directory syncs remain mandatory. The XFS results support keeping
this option off by default. The change improved throughput against
serial delivery in the pooled run but lost slightly against the old
worker in a direct comparison.

## Start LTP output writeback before staging its receipt

26 December 2026 · Apache-2.0. Supersedes the staging order above for
the optional single-part path. Use exclusive unbuffered writes to new
temporary inodes and start the output data barrier as soon as the
output bytes are ready. The caller prepares, syncs, installs and
rereads the receipt, then syncs its directory. Always wait for the
worker before closing its descriptor, including receipt failures.
Both files use fdatasync. The caller performs the same barrier when
the helper is unavailable. Install without replacement and require
the output directory barrier before success. A crash can leave a
valid receipt with missing output. Existing replay and EOF checks
still reconcile those files. Use private single-writer directories.

Keep BPNODE_LTP_OVERLAP_SYNC opt-in. In three matched 4 MiB trials on
AlmaLinux XFS median encrypted throughput moved from 7.489 to 7.856
Mbps with overlapping ranges. See the integration repository's
[report and fault tests](https://github.com/banderson777/bpsec-bplib-integration/blob/main/docs/alma-delivery.md).

## Bounded packet reception on Linux

With BPNODE_ENABLE_EPP, a scheduled CLA input turn waits up to 10 ms for
an active EPP socket outside the channel lock. A separate readiness watch
allows contact closure to release the UDP port while the worker waits.
The worker rejects stale wakeups and still observes the ingress bit limit.
BPNODE_EPP_RX_BUDGET selects 1 through 32 packets per turn (default 4).
Explicit BPNODE_WORKER_SLEEP_MS keeps the paced one-packet path.

With BPNODE_ENABLE_LTP, BPNODE_LTP_RX_BUDGET selects 1 through 32 datagrams
per receive poll (default 32). Append _<contact number> to override it per
contact. A poll returns after one bundle admission even with unused budget.
Session windows, control priority and retransmission deadlines remain separate.

Build with the matching bplib_epp_cla and bplib_ltp_cla integration sources.
Run the epp, ltp, ltp_reply and bpnode_ingress regressions. See the
[AlmaLinux measurements](https://github.com/banderson777/bpsec-bplib-integration/blob/main/docs/alma-matched.md)
for the adapter benchmark and its limits. These additions are Apache-2.0.

## Direct SPP contacts

`BPNODE_ENABLE_SPP=ON` includes the managed SPP codec and the existing
direct packet workers. Set `CLAType=BPLib_SPP_CLA`, `SppApid` (0–2046),
`SppType` (0 or 1), both IPv4 addresses and both ports on the contact.
Rebuild the matching BPLib, cFE tables, application and integration
library together. Contact start binds one connected packet service and
starts the sequence at zero. Teardown releases the socket.

The SPP ingress worker reads up to 32 nonblocking datagrams ahead into a
bounded FIFO per active contact. It services queued records without waiting
for socket readiness and still applies the scheduled ingress bit limit.
The slot buffer is volatile. Only the existing durable custody processing
can release an upstream offer.

| Environment setting | Default | Allowed values |
|---|---:|---|
| `BPNODE_SPP_RX_BUDGET` | 8 | 1–32 BP handoffs per scheduled turn |
| `BPNODE_SPP_RX_SLOTS` | 128 | 0–256 records, zero disables read-ahead |
| `BPNODE_SPP_RCVBUF` | 212992 | 0–16777216 bytes, zero keeps the kernel default |

A suffix such as `_0` overrides the node setting on that contact. A supplied
`BPNODE_EPP_RX_BUDGET` remains a fallback for the SPP budget. Explicit
`BPNODE_WORKER_SLEEP_MS` retains one packet per wake without prefetch.
Invalid limits fail contact startup. Each slot costs 17,004 bytes on
x86-64. Linux may cap or double the socket request. See the
[queue measurements and sizing guide](https://github.com/banderson777/bpsec-bplib-integration/blob/main/docs/spp-receive.md).

The [five-node runbook](https://github.com/banderson777/bpsec-bplib-integration/blob/main/docs/spp-flight.md)
covers the Linux provider, signed custody and keyless ION leg. No radio
or link-layer driver is included.
