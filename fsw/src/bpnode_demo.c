/* Native five-node video demo. Queue records start with a four-byte tag and
 * a 16-byte session ID, followed by big-endian 32-bit fields:
 * BPD1: segment, part, part count, total segments (0 while streaming),
 *       payload length, then payload bytes.
 * BPE1: final segment count, 0, 0, final segment count, 0.
 * BPE2: one-based video number, first segment, segment count.
 * BPF1: one-based video number; consumed locally at node 1.
 * Segment and part indices start at zero. Only BPF1 bypasses BPLib ingress. */
#define _GNU_SOURCE
#include "bpnode_demo.h"
#include "bpnode_demo_window.h"
#include "bplib_lab_trace.h"
#include "bplib_bsl_security.h"
#include "bplib_ct_db.h"
#include "bplib_bi.h"
#include "bplib_time.h"
#include "bplib_eid.h"
#include <libgen.h>
#include <zlib.h>
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>

static unsigned node, identity, contact_count;
static unsigned packet_source = 10;
#if defined(BPNODE_ENABLE_EPP) || defined(BPNODE_ENABLE_LTP)
static bool signed_packet;
#endif
static bool lunar, four_mocs, source_node, sink_node, measure_load;
/* Indices are native process numbers; addresses are BP node numbers. Each
 * row lists duplex neighbors. The lower-numbered process opens the contact. */
static const unsigned lunar_identity[] = {0, 10, 11, 12, 13, 30, 40, 50, 51, 52, 53};
static const unsigned lunar_peers[][6] = {
    {0}, {5}, {5}, {5}, {6}, {1,2,3,6}, {4,5,7,8,9,10}, {6}, {6}, {6}, {6}
};
static uint64_t plain_destination_node = 50;
static uint64_t protected_destination_node = 50;
static const char *report_directory;
static char node_eid[32];
static uint8_t session[16];
static uint32_t next_record;
static uint32_t acknowledged_files;
static bool feed_done;
static pthread_mutex_t file_lock = PTHREAD_MUTEX_INITIALIZER;
static CFE_ES_TaskId_t link_tasks[6];
static uint64_t sequence_id;

/* Restart diagnostics only. The stream allocator and SQLite remain the
 * authorities for identity and custody. A lost record costs a diagnostic
 * miss, never an admission, release or retry. One process owns this file. */
enum { OFFER_SLOTS = 4096, OFFER_BYTES = 20 };
static int offer_fd = -1;
static unsigned offer_slot;

/* Retain the offer identity for correlating custody responses. */
static void remember_offer(uint64_t stream, uint64_t number)
{
    if (offer_fd < 0) return;
    uint8_t record[OFFER_BYTES];
    for (unsigned i = 0; i < 8; ++i) {
        record[7-i] = (uint8_t)(stream >> (8*i));
        record[15-i] = (uint8_t)(number >> (8*i));
    }
    uint32_t check = crc32(0, record, 16);
    for (unsigned i = 0; i < 4; ++i) record[19-i] = (uint8_t)(check >> (8*i));
    /* No fsync on the transmit path. Torn records fail the CRC on reload. */
    if (pwrite(offer_fd, record, sizeof(record), offer_slot * OFFER_BYTES) != sizeof(record)) {
        fprintf(stderr, "DEMO custody offer history write failed\n");
        close(offer_fd);
        offer_fd = -1;
    }
    offer_slot = (offer_slot + 1) % OFFER_SLOTS;
}

/* A prior process allocated these exact pairs. Never reconstruct a live
 * sequence mapping from them. The recovered bundle gets a fresh offer. */
static void restore_offers(BPLib_CT_Context_t *ct)
{
    struct stat info;
    if (offer_fd >= 0) close(offer_fd);
    offer_fd = open("custody-offers", O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (offer_fd < 0 || fstat(offer_fd, &info) || !S_ISREG(info.st_mode) ||
        info.st_nlink != 1 || info.st_uid != geteuid() || info.st_size > OFFER_SLOTS * OFFER_BYTES) {
        if (offer_fd >= 0) close(offer_fd);
        offer_fd = -1;
        fprintf(stderr, "DEMO custody offer history unavailable\n");
        return;
    }
    offer_slot = (info.st_size / OFFER_BYTES) % OFFER_SLOTS;
    ct->ObserveOffer = remember_offer;
    uint8_t record[OFFER_BYTES];
    for (off_t pos = 0; pos + OFFER_BYTES <= info.st_size; pos += OFFER_BYTES) {
        if (pread(offer_fd, record, sizeof(record), pos) != sizeof(record)) break;
        uint32_t check = 0;
        for (unsigned i = 16; i < OFFER_BYTES; ++i) check = (check << 8) | record[i];
        if (check != crc32(0, record, 16)) continue;
        uint64_t stream = 0, number = 0;
        for (unsigned i = 0; i < 8; ++i) {
            stream = (stream << 8) | record[i];
            number = (number << 8) | record[8+i];
        }
        if (stream && stream <= sequence_id && stream != BPLIB_CT_SEQ_ID_ROLLOVER_VALUE)
            BPLib_CT_RememberRetired(ct, stream, number);
    }
}
static unsigned feed_batch = 8;
static unsigned long custody_window;
static unsigned feed_delay_ms;
static uint64_t next_feed_ms;
static bool dropped_ccs;
static bool tampered_ciphertext;

/* Read a 32-bit field from the serialized record. */
static uint32_t get32(const uint8_t *p);

/** Record native load-test boundaries on the Linux host's monotonic clock.
 * ADU events identify a data segment; rx events identify a BP primary tuple
 * and include the protected bundle's encoded length, excluding TCPCL framing. */
static void load_event(const char *stage, unsigned source, uint64_t creation, uint64_t id, size_t bytes)
{
    if (!measure_load) return;
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now)) return;
    printf("BPLOAD %s %u %llu %llu %zu %llu\n", stage, source, (unsigned long long)creation,
           (unsigned long long)id, bytes, (unsigned long long)now.tv_sec * 1000000000ULL + now.tv_nsec);
}

/** Construct a packed IPN EID for the requested demo node and service. */
static BPLib_EID_t eid(uint64_t number, unsigned service)
{
    BPLib_EID_t value = {0};
    value.Scheme = BPLIB_EID_SCHEME_IPN;
    value.IpnSspFormat = BPLIB_EID_IPN_SSP_FORMAT_TWO_DIGIT;
    value.Node = number; value.Service = service;
    return value;
}
/** Build an inclusive IPN node and service range for contact routing. */
static BPLib_EID_Pattern_t pattern(uint64_t low, uint64_t high, unsigned min_service, unsigned max_service)
{
    BPLib_EID_Pattern_t value = {0};
    value.Scheme = BPLIB_EID_SCHEME_IPN;
    value.IpnSspFormat = BPLIB_EID_IPN_SSP_FORMAT_TWO_DIGIT;
    value.MinNode = low; value.MaxNode = high;
    value.MinService = min_service; value.MaxService = max_service;
    return value;
}
/** Read one complete file into bounded caller storage and report its length. Reject overflow,
 * read errors, and failed close. */
static int read_file(const char *path, void *buffer, size_t capacity, size_t *length)
{
    FILE *file = fopen(path, "rb");
    if (!file) return -1;
    *length = fread(buffer, 1, capacity, file);
    int result = ferror(file) ? -1 : 0;
    /* The EOF probe can itself raise an I/O error after an exact-fit read. */
    if (!result && (fgetc(file) != EOF || ferror(file))) result = -1;
    if (fclose(file)) result = -1;
    return result;
}
/** Sync a directory entry update and close its descriptor; return an error if either step
 * fails. */
static int sync_dir(const char *path)
{
    int fd = open(path, O_RDONLY | O_DIRECTORY);
    if (fd < 0) return -1;
    int result = fsync(fd);
    if (close(fd)) result = -1;
    return result;
}
/** Sync a temporary sibling and rename it. The caller must serialize
 * updates and sync the parent directory before accepting the record. */
static int replace_file(const char *path, const void *data, size_t length)
{
    char temporary[256];
    if (snprintf(temporary, sizeof(temporary), "%s.tmp", path) >= (int)sizeof(temporary)) return -1;
    FILE *file;
    if (!strcmp(path, "pq.source"))
    {
        int fd = open(temporary, O_WRONLY | O_CREAT | O_EXCL, 0600);
        if (fd < 0) return -1;
        file = fdopen(fd, "wb");
        if (!file) { close(fd); return -1; }
    }
    else file = fopen(temporary, "wb");
    if (!file) return -1;
    int result = fwrite(data, 1, length, file) != length || fflush(file) || fsync(fileno(file)) ? -1 : 0;
    if (fclose(file)) result = -1;
    if (!result && rename(temporary, path)) result = -1;
    return result;
}

/** Publish one durable file, including the directory entry. */
static int write_file(const char *path, const void *data, size_t length, const char *directory)
{
    if (replace_file(path, data, length)) return -1;
    return sync_dir(directory);
}

#ifdef BPNODE_PQ
#include "bpnode_pq.h"
#include <openssl/crypto.h>

static bool pq_mode, pq_ready, pq_sent;
static uint8_t pq_packet[PQ_SIZE];

/* The sender must reuse its encapsulation after a restart. The receiver
 * persists only the public package and re-verifies it on every reopen. */
static int install_package(const uint8_t *incoming)
{
    uint8_t state[PQ_SIZE + 96];
    uint8_t *keys = state + PQ_SIZE;
    int rc = -1;
    size_t len;
    if (pq_ready) return incoming && memcmp(incoming, pq_packet, PQ_SIZE) ? -1 : 0;
    if (source_node)
    {
        if (access("pq.source", F_OK) == 0)
        {
            if (read_file("pq.source", state, sizeof(state), &len) || len != sizeof(state) ||
                BPNode_CheckSavedPackage(session, state)) goto done;
        }
        else if (errno != ENOENT || BPNode_Package(1, session, state, keys) ||
                 write_file("pq.source", state, sizeof(state), ".")) goto done;
    }
    else
    {
        if (incoming) memcpy(state, incoming, PQ_SIZE);
        else if (read_file("pq.package", state, PQ_SIZE, &len) || len != PQ_SIZE) goto done;
        if (BPNode_Package(0, session, state, keys) ||
            (incoming && write_file("pq.package", state, PQ_SIZE, "."))) goto done;
    }
    if (BPLib_BSL_SecurityInitExperimental(keys, keys+32)) goto done;
    memcpy(pq_packet, state, PQ_SIZE);
    pq_ready = true;
    printf("BPK1 node=%u installed ML-KEM-768 ML-DSA-65\n", node);
    rc = 0;
done:
    OPENSSL_cleanse(state, sizeof(state));
    return rc;
}
#endif

/** Archive one locally addressed report as a full BPv7 wire bundle. Status reports
 * are gzip-compressed at rest. CRS bundles retain their native wire encoding.
 * Publish only complete files and keep each reception, including retransmissions.
 */
static int archive_report(const void *data, size_t length, BPLib_ARP_AdminRecordTypeCode_t type)
{
    char temporary[PATH_MAX];
    char published[PATH_MAX];
    const bool status_report = type == BPLib_CT_BsrRecordTypeCode;
    int count = snprintf(temporary, sizeof(temporary), "%s/.report-XXXXXX", report_directory);
    if (count < 0 || (size_t)count >= sizeof(temporary)) return -1;

    int fd = mkstemp(temporary);
    if (fd < 0) return -1;
    const char *suffix = status_report ? "bsr.cbor.gz" : "crs.cbor";
    count = snprintf(published, sizeof(published), "%s/report-%s.%s",
                     report_directory, temporary + strlen(temporary) - 6, suffix);
    int result = -1;
    if (count >= 0 && (size_t)count < sizeof(published))
    {
        if (status_report)
        {
            int writer = dup(fd);
            if (writer >= 0)
            {
                gzFile stream = gzdopen(writer, "wb");
                if (stream)
                {
                    result = gzwrite(stream, data, (unsigned)length) == (int)length ? 0 : -1;
                    if (gzclose(stream) != Z_OK) result = -1;
                }
                else close(writer);
            }
        }
        else
        {
            int writer = dup(fd);
            if (writer >= 0)
            {
                FILE *stream = fdopen(writer, "wb");
                if (stream)
                {
                    result = fwrite(data, 1, length, stream) == length ? 0 : -1;
                    if (fclose(stream)) result = -1;
                }
                else close(writer);
            }
        }
    }
    if (!result && fsync(fd)) result = -1;
    if (close(fd)) result = -1;
    /* Link rather than overwrite if a completed report already has this name. */
    if (!result && link(temporary, published)) result = -1;
    if (unlink(temporary)) result = -1;
    if (!result) result = sync_dir(report_directory);
    return result;
}

/** Durably advance the source sequence counter before returning a new custody ID; fail rather
 * than wrapping. */
static BPLib_Status_t allocate_sequence(uint64_t *id)
{
    uint8_t encoded[8];
    if (sequence_id == UINT64_MAX) return BPLIB_ERROR;
    uint64_t next = sequence_id + 1;
    if (next == BPLIB_CT_SEQ_ID_ROLLOVER_VALUE) next++;
    for (unsigned i = 0; i < 8; ++i) encoded[7 - i] = (uint8_t)(next >> (i * 8));
    /* Reserve before publishing the identifier to a contact. A crash can waste
     * an identifier but cannot cause an old CCS to match a new transmission. */
    if (write_file("custody-sequence", encoded, sizeof(encoded), ".")) return BPLIB_ERROR;
    *id = sequence_id = next;
    return BPLIB_SUCCESS;
}

/** Restore the sequence counter and rebuild in-memory custody tracking from persisted rows
 * before link workers start. */
static int recover_custody(void)
{
    BPLib_Instance_t *instance = &BPNode_AppData.BplibInst;
    uint8_t encoded[8]; size_t length;
    if (!access("custody-sequence", F_OK))
    {
        if (read_file("custody-sequence", encoded, sizeof(encoded), &length) || length != sizeof(encoded)) return -1;
        for (unsigned i = 0; i < 8; ++i) sequence_id = (sequence_id << 8) | encoded[i];
    }
    else if (errno != ENOENT) return -1;
    /* Select the historical CCS codec for one packed ipn:N.0 peer only.
     * This is wire compatibility, not peer authentication. */
    const char *legacy = getenv("BPNODE_DEMO_LEGACY_CCS_PEER");
    instance->Ct.LegacyCcsPeer = 0;
    if (legacy)
    {
        if (!*legacy || strspn(legacy, "0123456789") != strlen(legacy)) return -1;
        errno = 0;
        instance->Ct.LegacyCcsPeer = strtoull(legacy, NULL, 10);
        if (errno || !instance->Ct.LegacyCcsPeer) return -1;
    }
    instance->Ct.AllocateSequenceId = allocate_sequence;
    restore_offers(&instance->Ct);
    sqlite3_stmt *query = NULL;
    if (sqlite3_prepare_v2(instance->BundleStorage.db,
            "SELECT bundle_id FROM bundle_data WHERE is_custodial=1 AND egress_attempted=0",
            -1, &query, NULL) != SQLITE_OK) return -1;
    int result;
    while ((result = sqlite3_step(query)) == SQLITE_ROW)
    {
        uint32_t id = (uint32_t)sqlite3_column_int64(query, 0);
        BPLib_CT_DbEntry_t *entry = NULL;
        if (BPLib_CT_InitEntry(instance, id) != BPLIB_SUCCESS ||
            BPLib_CT_GetEntryFromCtdbWithId(&instance->Ct, id, &entry) != BPLIB_SUCCESS)
        { result = SQLITE_ERROR; break; }
        entry->State = BPLib_CT_InCustody;
        instance->Ct.BundleCountInCustody++;
    }
    sqlite3_finalize(query);
    if (result != SQLITE_DONE) return -1;
    if (sqlite3_exec(instance->BundleStorage.db,
            "UPDATE bundle_data SET retransmit_timestamp=0 WHERE is_custodial=1 AND egress_attempted=0",
            NULL, NULL, NULL) != SQLITE_OK) return -1;
    printf("DEMO node=%u recovered %u custody records\n", node, (unsigned)instance->Ct.BundleCountInCustody);
    return 0;
}

/** Parse an optional decimal allocator and pack it with the lab destination node. */
static int read_destination_node(const char *name, uint64_t *destination)
{
    const char *value = getenv(name);
    if (!value) { *destination = 50; return 0; }
    if (!*value || strspn(value, "0123456789") != strlen(value)) return -1;
    errno = 0;
    unsigned long long allocator = strtoull(value, NULL, 10);
    if (errno || allocator > UINT32_MAX) return -1;
    *destination = ((uint64_t)allocator << 32) | 50;
    return 0;
}

/** Read the node identity and demo environment, set topology and endpoint configuration, and
 * reject an invalid runtime before startup. */
CFE_Status_t BPNode_DemoConfigure(void)
{
    const char *value = getenv("BPNODE_DEMO_NODE");
    const char *profile = getenv("BPNODE_DEMO_TOPOLOGY");
    four_mocs = profile && strcmp(profile, "four-mocs") == 0;
    measure_load = four_mocs && getenv("BPNODE_DEMO_MEASURE_LOAD") != NULL;
    lunar = four_mocs || (profile && strcmp(profile, "lunar-four") == 0);
    if ((profile && !lunar) || (lunar && BPLIB_MAX_NUM_CONTACTS < (four_mocs ? 6 : 4)) || !value)
        return CFE_ES_BAD_ARGUMENT;
    if (four_mocs && strcmp(value, "10") == 0) node = 10;
    else if (strlen(value) == 1 && *value >= '1' && *value <= (four_mocs ? '9' : lunar ? '7' : '5'))
        node = (unsigned)(*value - '0');
    else return CFE_ES_BAD_ARGUMENT;
    identity = lunar ? lunar_identity[node] : node * 10;
    source_node = lunar ? node <= 4 : node == 1;
    sink_node = lunar ? node >= 7 : node == 5;
    /* Earth stations, the simulated cloud and MOCs are ground roles. */
    if (!BPNode_DemoParseWindow(getenv("BPNODE_DEMO_SOURCE_CUSTODY_WINDOW"),
                                node >= (lunar ? 6u : 3u), &custody_window))
    {
        fprintf(stderr, "Invalid BPNODE_DEMO_SOURCE_CUSTODY_WINDOW (expected 0..%lu or max)\n", (unsigned long)ULONG_MAX);
        return CFE_ES_BAD_ARGUMENT;
    }
    printf("DEMO node=%u source_custody_window=%lu\n", node, custody_window);
    contact_count = (source_node || sink_node) ? 1 : 2;
    if (lunar)
    {
        contact_count = 0;
        unsigned slots = !four_mocs && node == 6 ? 3 : 6;
        while (contact_count < slots && lunar_peers[node][contact_count]) ++contact_count;
    }
    if (read_destination_node("BPNODE_DEMO_PLAIN_DEST_ALLOCATOR", &plain_destination_node) ||
        read_destination_node("BPNODE_DEMO_PROTECTED_DEST_ALLOCATOR", &protected_destination_node))
        return CFE_ES_BAD_ARGUMENT;
    if (four_mocs && (source_node || sink_node))
        protected_destination_node = source_node ? 49 + node : identity;
    const char *save_reports = getenv("BPNODE_DEMO_SAVE_REPORTS");
    if (save_reports && strcmp(save_reports, "0") && strcmp(save_reports, "1")) return CFE_ES_BAD_ARGUMENT;
    report_directory = NULL;
    if (save_reports ? !strcmp(save_reports, "1") : sink_node)
    {
        report_directory = getenv("BPNODE_DEMO_REPORT_DIR");
        if (!report_directory) report_directory = "bundle-reports";
        struct stat directory;
        char resolved[PATH_MAX];
        if ((mkdir(report_directory, 0700) && errno != EEXIST) ||
            stat(report_directory, &directory) || !S_ISDIR(directory.st_mode) ||
            !realpath(report_directory, resolved) || sync_dir(dirname(resolved)))
            return CFE_ES_BAD_ARGUMENT;
    }
    snprintf(node_eid, sizeof(node_eid), "ipn:%u.0", identity);
    const char *integrity_path = getenv("BPNODE_DEMO_BIB_KEY_FILE");
    /* RFC 9172 §3.9. Select before reading keys. Never substitute one
     * service when a mission requests a different combination. */
    const char *security = getenv("BPNODE_DEMO_SECURITY_PROFILE");
    bool bib_only = security && !strcmp(security, "bib");
    bool combined = security && !strcmp(security, "experimental-combined");
    if ((security && !combined && !bib_only && strcmp(security, "bcb")) ||
        (getenv("BPNODE_DEMO_PQ") && !combined) ||
        ((source_node || sink_node) && !getenv("BPNODE_DEMO_PQ") &&
         ((integrity_path != NULL) != (bib_only || combined) || (lunar && !combined))))
        return CFE_ES_BAD_ARGUMENT;
    size_t length;
    if (read_file("session", session, sizeof(session), &length) || length != sizeof(session)) return CFE_ES_BAD_ARGUMENT;
    /* Configure authenticated return traffic separately from payload
     * BPSec. Supplying even one hop key requests this profile. */
    const char *spp = getenv("BPNODE_DEMO_SPP");
    const char *kind = getenv("BPNODE_DEMO_SPP_TYPE");
    const char *next_peer = getenv("BPNODE_DEMO_SPP_NEXT_CUSTODIAN");
    if (!spp && (kind || next_peer || getenv("BPNODE_DEMO_SPP_UPSTREAM_BIB_KEY_FILE") ||
                 getenv("BPNODE_DEMO_SPP_DOWNSTREAM_BIB_KEY_FILE"))) return CFE_ES_BAD_ARGUMENT;
    if (spp)
    {
#ifndef BPNODE_ENABLE_SPP
        return CFE_ES_BAD_ARGUMENT;
#else
        if (!*spp || spp[strspn(spp, "0123456789")] || strtoul(spp, NULL, 10) > 2046 ||
            !kind || (strcmp(kind, "0") && strcmp(kind, "1")) ||
            getenv("BPNODE_DEMO_EPP") || getenv("BPNODE_DEMO_LTP") ||
            getenv("BPNODE_DEMO_EPP_UPSTREAM_BIB_KEY_FILE") ||
            getenv("BPNODE_DEMO_EPP_DOWNSTREAM_BIB_KEY_FILE") ||
            (next_peer && (!*next_peer || next_peer[strspn(next_peer, "0123456789")] ||
                           strtoul(next_peer, NULL, 10) > 50))) return CFE_ES_BAD_ARGUMENT;
#endif
    }
    const char *up = getenv(spp ? "BPNODE_DEMO_SPP_UPSTREAM_BIB_KEY_FILE" : "BPNODE_DEMO_EPP_UPSTREAM_BIB_KEY_FILE");
    const char *down = getenv(spp ? "BPNODE_DEMO_SPP_DOWNSTREAM_BIB_KEY_FILE" : "BPNODE_DEMO_EPP_DOWNSTREAM_BIB_KEY_FILE");
    if (spp && !up && !down) return CFE_ES_BAD_ARGUMENT;
    const char *ltp_up = getenv("BPNODE_DEMO_LTP_UPSTREAM_BIB_KEY_FILE");
    const char *ltp_down = getenv("BPNODE_DEMO_LTP_DOWNSTREAM_BIB_KEY_FILE");
    /* LTP over EPI 1 still uses LTP keys. Reject ambiguous or incomplete
     * settings instead of falling back to the unsigned lab profile. */
    if (ltp_up || ltp_down)
    {
        if (!getenv("BPNODE_DEMO_LTP") || up || down) return CFE_ES_BAD_ARGUMENT;
        up = ltp_up;
        down = ltp_down;
    }
    else if ((up || down) && getenv("BPNODE_DEMO_LTP")) return CFE_ES_BAD_ARGUMENT;
    const char *numeric = getenv("BPNODE_FLOW_PATH");
    const char *preset = getenv("BPNODE_ROVER_FLOW");
    if (numeric && preset) return CFE_ES_BAD_ARGUMENT;
    const char *flow = numeric ? numeric : preset;
    unsigned previous = 0, ingress = 0;
    if (flow && (!getenv("BPNODE_DEMO_LTP") || (!ltp_up && !ltp_down) ||
                 getenv("BPNODE_DEMO_EPP") || getenv("BPNODE_DEMO_REPORT_TO") ||
                 plain_destination_node != 50)) return CFE_ES_BAD_ARGUMENT;
    if (up || down)
    {
#if !defined(BPNODE_ENABLE_EPP) && !defined(BPNODE_ENABLE_LTP)
        return CFE_ES_BAD_ARGUMENT;
#else
        if ((!spp && !getenv("BPNODE_DEMO_EPP") && !getenv("BPNODE_DEMO_LTP")) ||
            lunar || combined || bib_only || integrity_path || getenv("BPNODE_DEMO_PQ") ||
            getenv("BPNODE_DEMO_PLAIN_SINK") || getenv("BPNODE_DEMO_OMIT_BCB") ||
            getenv("BPNODE_DEMO_LEGACY_CCS_PEER") || protected_destination_node != 50)
            return CFE_ES_BAD_ARGUMENT;
        if (flow)
        {
            BPLib_FlowPath path;
            if ((numeric ? BPLib_BSL_FlowPath : BPLib_BSL_RoverPath)(flow, node, &path)) return CFE_ES_BAD_ARGUMENT;
            identity = path.local;
            previous = path.previous;
            ingress = path.ingress;
            packet_source = path.source;
            plain_destination_node = protected_destination_node = path.destination;
            snprintf(node_eid, sizeof(node_eid), "ipn:%u.0", identity);
            printf("%s flow=%s local=%u source=%u destination=%u previous=%u next=%u\n",
                   numeric ? "FLOW" : "ROVER", flow, identity, packet_source, path.destination, previous, path.next);
        }
        uint8_t payload[32], prior_key[64], next[64];
        bool endpoint = source_node || sink_node;
        int failed = (endpoint && (read_file("video.key", payload, 32, &length) || length != 32)) ||
            (up && (read_file(up, prior_key, 64, &length) || length != 64)) ||
            (down && (read_file(down, next, 64, &length) || length != 64)) ||
            (flow ? (numeric ? BPLib_BSL_FlowInit : BPLib_BSL_RoverInit)(flow, node, endpoint ? payload : NULL,
                                         up ? prior_key : NULL, down ? next : NULL)
                  : BPLib_BSL_EppInit(identity, endpoint ? payload : NULL,
                                       up ? prior_key : NULL, down ? next : NULL));
        explicit_bzero(payload, sizeof(payload));
        explicit_bzero(prior_key, sizeof(prior_key));
        explicit_bzero(next, sizeof(next));
        if (failed) return CFE_ES_BAD_ARGUMENT;
        if (next_peer && BPLib_BSL_NextCustodian((unsigned)strtoul(next_peer, NULL, 10)))
            return CFE_ES_BAD_ARGUMENT;
        signed_packet = true;
        printf("DEMO %s authenticated custody enabled at node=%u\n", getenv("BPNODE_DEMO_LTP") ? "LTP" : getenv("BPNODE_DEMO_SPP") ? "SPP" : "EPP", node);
#endif
    }
    else if (getenv("BPNODE_DEMO_PQ"))
    {
#ifndef BPNODE_PQ
        return CFE_ES_BAD_ARGUMENT;
#else
        if (lunar || protected_destination_node != 50 || getenv("BPNODE_DEMO_PLAIN_SINK") ||
            getenv("BPNODE_DEMO_OMIT_BCB")) return CFE_ES_BAD_ARGUMENT;
        pq_mode = source_node || sink_node;
        if (pq_mode && access(source_node ? "pq.source" : "pq.package", F_OK) == 0 &&
            install_package(NULL)) return CFE_ES_BAD_ARGUMENT;
#endif
    }
    else if (source_node || sink_node)
    {
        uint8_t key[32];
        if (!bib_only && (read_file("video.key", key, sizeof(key), &length) || length != sizeof(key))) return CFE_ES_BAD_ARGUMENT;
        uint8_t integrity_key[64] = {0};
        int status = 0;
        if (integrity_path && (read_file(integrity_path, integrity_key, sizeof(integrity_key), &length) ||
            length != sizeof(integrity_key))) status = -1;
        if (!status && four_mocs)
            status = BPLib_BSL_SecurityInitLunarPair(key, integrity_path ? integrity_key : NULL,
                                                     source_node ? node : node - 6);
        else if (!status && lunar) status = BPLib_BSL_SecurityInitLunar(key, integrity_path ? integrity_key : NULL,
                                                               source_node ? identity : 0);
        else if (!status) status = BPLib_BSL_SecurityInitProfile(bib_only ? NULL : key, integrity_path ? integrity_key : NULL,
                                                         (uint32_t)(protected_destination_node >> 32), combined);
        memset(integrity_key, 0, sizeof(integrity_key));
        memset(key, 0, sizeof(key));
        if (status) return CFE_ES_BAD_ARGUMENT;
    }
    /* Lab tables are configured once during TABLEP initialization, before NC
     * publishes them to workers. This mode does not accept live table updates. */
    BPLib_NC_ConfigPtrs_t *config = &BPNode_AppData.ConfigPtrs;
    config->MibPnConfigPtr->InstanceEID = eid(identity, 0);
    for (unsigned i = 0; i < BPLIB_MAX_NUM_CHANNELS; ++i)
    {
        config->ChanConfigPtr->Configs[i].AddAutomatically = (i == 0 && (source_node || sink_node));
        config->ChanConfigPtr->Configs[i].LocalServiceNumber = i + 1;
    }
    BPLib_PI_Config_t *channel = &config->ChanConfigPtr->Configs[0];
    channel->DestEID = eid(protected_destination_node, 1);
    channel->ReportToEID = eid(source_node ? identity : packet_source, 0);
    /* RFC 9171 section 4.3.1 defines Report-to independently of the destination.
     * The lab permits reports at the source or the ground collector. */
    const char *report_to = getenv("BPNODE_DEMO_REPORT_TO");
    if (report_to)
    {
        if (strcmp(report_to, "ipn:50.0")) return CFE_ES_BAD_ARGUMENT;
        channel->ReportToEID = eid(50, 0);
    }
    channel->CustodyTransferBlkConfig.IncludeBlock = true;
    if (source_node && combined)
    {
        /* Originate Age, CTEB, BIB and two BCBs. Leave room for a
         * transit station to add its own Previous Node block. */
        channel->PrevNodeBlkConfig.IncludeBlock = false;
        channel->HopCountBlkConfig.IncludeBlock = false;
    }
    channel->AduWrapping = true;
    channel->AduUnwrapping = false;
    /* The RFC 9171 section 4.3.1 lifetime is a duration in milliseconds.
     * Seven days is the lab default for intermittent contacts. */
    unsigned long lifetime = 7UL * 24 * 60 * 60 * 1000;
    const char *lifetime_setting = getenv("BPNODE_DEMO_BUNDLE_LIFETIME_MS");
    if (lifetime_setting)
    {
        char *end;
        errno = 0;
        lifetime = strtoul(lifetime_setting, &end, 10);
        if (errno || !*lifetime_setting || *end || lifetime == 0 ||
            lifetime > BPLIB_MAX_LIFETIME_ALLOWED)
            return CFE_ES_BAD_ARGUMENT;
    }
    channel->Lifetime = (uint32_t)lifetime;
    BPLib_EID_Pattern_t all = pattern(10, four_mocs ? 53 : 50, 0, 1);
    for (size_t i = 0; i < sizeof(config->AuthConfigPtr->AuthSrcEIDs)/sizeof(all); ++i)
        config->AuthConfigPtr->AuthSrcEIDs[i] = all;
    for (size_t i = 0; i < sizeof(config->CustodyConfigPtr->AuthCustodySrc)/sizeof(all); ++i)
        config->CustodyConfigPtr->AuthCustodySrc[i] = pattern(packet_source, lunar ? 13 : packet_source, 1, 1);
    for (size_t i = 0; i < sizeof(config->CustodianConfigPtr->AuthCustodians)/sizeof(all); ++i)
        config->CustodianConfigPtr->AuthCustodians[i] = pattern(10, four_mocs ? 53 : 50, 0, 0);
    for (size_t i = 0; i < sizeof(config->MibPsConfigPtr->Sources)/sizeof(config->MibPsConfigPtr->Sources[0]); ++i)
    {
        config->MibPsConfigPtr->Sources[i].SrcEIDs[0] = all;
        config->MibPsConfigPtr->Sources[i].Configs[0] = (uint32_t)lifetime;
    }
    config->StorConfigPtr->StorageSet[0].SrcEIDs[0] = all;
    config->StorConfigPtr->StorageSet[0].StorageSize = 256 * 1024 * 1024;
    /* Use half the native lab's 64-slot egress depth per bulk wake.
     * Preserve explicit budgets and the paced and lunar profiles. */
    const char *budget = getenv("BPNODE_DEMO_FEED_BATCH");
    if (!budget && !lunar && !getenv("BPNODE_DEMO_FEED_DELAY_MS")) budget = "32";
    if (!BPNode_DemoParseBatch(budget, &feed_batch))
    {
        fprintf(stderr, "Invalid BPNODE_DEMO_FEED_BATCH (expected 1..%u)\n", (unsigned int)UINT_MAX);
        return CFE_ES_BAD_ARGUMENT;
    }
    printf("DEMO node=%u feed_batch=%u\n", node, feed_batch);
    const char *delay = getenv("BPNODE_DEMO_FEED_DELAY_MS");
    if (delay)
    {
        char *end;
        unsigned long parsed = strtoul(delay, &end, 10);
        if (!*delay || *end || parsed > 60000) return CFE_ES_BAD_ARGUMENT;
        feed_delay_ms = (unsigned)parsed;
    }
    unsigned base = 4600;
    const char *port_base = getenv("BPNODE_DEMO_PORT_BASE");
    if (port_base)
    {
        char *end;
        unsigned long parsed = strtoul(port_base, &end, 10);
        if (*end || parsed < 1024 || parsed > (four_mocs ? 65526u : lunar ? 65529u : 65530u)) return CFE_ES_BAD_ARGUMENT;
        base = (unsigned)parsed;
    }
    /* Optional rover radio gateway. Incoming ports remain at the local
     * base. Only the outgoing contact is redirected to the scheduler. */
    const char *radio = getenv("BPNODE_ROVER_CONTACT_BASE");
    const char *retry = getenv("BPNODE_ROVER_CUSTODY_MS");
    unsigned radio_base = 0, retry_ms = 0;
    if (radio || retry)
    {
        if (!flow || !radio || !retry || !*radio || !*retry ||
            radio[strspn(radio, "0123456789")] || retry[strspn(retry, "0123456789")])
            return CFE_ES_BAD_ARGUMENT;
        unsigned long port = strtoul(radio, NULL, 10);
        unsigned long ms = strtoul(retry, NULL, 10);
        if (port < 1024 || port > 65520 || (port < base + 16 && base < port + 16) ||
            !ms || ms > 60000) return CFE_ES_BAD_ARGUMENT;
        radio_base = (unsigned)port;
        retry_ms = (unsigned)ms;
        printf("ROVER contact_base=%u custody_ms=%u\n", radio_base, retry_ms);
    }
    /* LTP is an explicit selection. Never silently run the TCP lab instead. */
    if (getenv("BPNODE_DEMO_LTP"))
    {
#ifndef BPNODE_ENABLE_LTP
        return CFE_ES_BAD_ARGUMENT;
#else
        if (lunar || base > 65520 || strcmp(getenv("BPNODE_DEMO_LTP"), "1")) return CFE_ES_BAD_ARGUMENT;
        printf("DEMO LTP/UDP enabled on all active contacts\n");
#endif
    }
    if (getenv("BPNODE_DEMO_EPP"))
    {
#ifndef BPNODE_ENABLE_EPP
        return CFE_ES_BAD_ARGUMENT;
#else
        if (lunar || base > 65520 || strcmp(getenv("BPNODE_DEMO_EPP"), "1")) return CFE_ES_BAD_ARGUMENT;
        printf("DEMO EPP enabled for %s\n", getenv("BPNODE_DEMO_LTP") ? "LTP segments" : "BP bundles");
#endif
    }
    for (unsigned contact = 0; contact < (lunar ? BPLIB_MAX_NUM_CONTACTS : 2); ++contact)
    {
        BPLib_CLA_ContactsSet_t *entry = &config->ContactsConfigPtr->ContactSet[contact];
        memset(entry, 0, sizeof(*entry));
        entry->CLAType = BPLib_TCP_CLA;
        /* A 64-bundle window can take several wakeups to cross a contact.
         * Allow downstream custody processing before sending it again. */
        entry->RetransmitTimeout = 30000;
        entry->CSTimeTrigger = 1000;
        entry->CSSizeTrigger = BPLIB_MINIMUM_ENCODED_CCS_LEN + 10;
        entry->IngressBitsPerCycle = entry->EgressBitsPerCycle = 20000000;
        if (lunar)
        {
            /* BPNode initializes a CLA worker for every table slot. Leave
             * unused TCP slots dormant without creating a PSP network device. */
            if (contact >= contact_count) continue;
            unsigned peer = lunar_peers[node][contact];
            /* Each edge has a unique listener. Ground fans out on offsets
             * 6..9; the other lunar links use the sending process number. */
            unsigned sender = peer < node ? peer : node;
            unsigned receiver = peer < node ? node : peer;
            unsigned port = base + (sender == 6 ? receiver - 1 : sender);
            if (peer < node)
            {
                strcpy(entry->ClaInAddr, "127.0.0.1");
                entry->ClaInPort = port;
                entry->DestEIDs[0] = pattern(lunar_identity[peer], lunar_identity[peer], 0, 0);
            }
            else
            {
                strcpy(entry->ClaOutAddr, "127.0.0.1");
                entry->ClaOutPort = port;
                unsigned first = 50, last = 50;
                if (four_mocs && source_node) first = last = 49 + node;
                if (four_mocs && node == 5) last = 52;
                if (four_mocs && node == 6) first = last = lunar_identity[peer];
                entry->DestEIDs[0] = pattern(first, last, 0, 1);
            }
        }
        else if (flow)
        {
            /* Each worker owns a directed port pair per neighbor. */
            if (previous && contact == 0)
            {
                entry->ClaInPort = base + ingress;
                entry->DestEIDs[0] = pattern(previous, previous, 0, 0);
            }
            else
            {
                entry->ClaOutPort = base + node + 1;
                entry->DestEIDs[0] = pattern(protected_destination_node, protected_destination_node, 0, 1);
            }
        }
        else if (contact == 0 && node > 1)
        {
            strcpy(entry->ClaInAddr, "127.0.0.1"); entry->ClaInPort = base + node;
            /* Each hop sends its custody report back to its immediate peer. */
            entry->DestEIDs[0] = pattern((node - 1) * 10, (node - 1) * 10, 0, 0);
        }
        else
        {
            strcpy(entry->ClaOutAddr, "127.0.0.1"); entry->ClaOutPort = base + node + 1;
            entry->DestEIDs[0] = pattern(50, 50, 0, 1);
            if (protected_destination_node != 50 && protected_destination_node != plain_destination_node)
                entry->DestEIDs[plain_destination_node == 50 ? 1 : 2] = pattern(protected_destination_node, protected_destination_node, 1, 1);
            if (plain_destination_node != 50)
                entry->DestEIDs[1] = pattern(plain_destination_node, plain_destination_node, 1, 1);
        }
#if defined(BPNODE_ENABLE_LTP) || defined(BPNODE_ENABLE_EPP)
        /* Each link uses separate UDP ports for data and returning BP custody
         * signals. LTP report/ACK traffic goes to the sending socket itself. */
        if ((spp || getenv("BPNODE_DEMO_LTP") || getenv("BPNODE_DEMO_EPP")) && contact < contact_count)
        {
            entry->CLAType = getenv("BPNODE_DEMO_LTP") ? BPLib_LTP_CLA : BPLib_EPP_CLA;
            strcpy(entry->ClaInAddr, "127.0.0.1");
            strcpy(entry->ClaOutAddr, "127.0.0.1");
            if (spp)
            {
                if (base > 65520) return CFE_ES_BAD_ARGUMENT;
                entry->CLAType = BPLib_SPP_CLA;
                entry->SppApid = (uint16_t)strtoul(spp, NULL, 10);
                entry->SppType = (uint8_t)(kind[0] - '0');
                entry->RetransmitTimeout = 1000;
                printf("DEMO SPP contact=%u apid=%u type=%u\n", contact, entry->SppApid, entry->SppType);
            }
            if (entry->ClaInPort) entry->ClaOutPort = entry->ClaInPort + 10;
            else entry->ClaInPort = entry->ClaOutPort + 10;
            if (radio_base)
            {
                entry->ClaOutPort = radio_base + (entry->ClaOutPort - base);
                entry->RetransmitTimeout = retry_ms;
            }
        }
#endif
    }
    printf("DEMO node=%u eid=%s configured; payload key=%s\n", node, node_eid,
           (source_node || sink_node) ? "loaded" : "absent");
    if (getenv("BPNODE_DEMO_DROP_CCS"))
        printf("DEMO node=%u one-shot CCS drop hook enabled\n", node);
    return CFE_SUCCESS;
}
/** Return a borrowed process-local string for the configured node's EID. */
const char *BPNode_DemoNodeEid(void) { return node_eid; }

/** Supply one scheduler wake in the native lab, which runs without SCH_LAB.
 * Feed first so workers can service the newly admitted records on this wake. */
static void wake_demo_workers(void)
{
    BPNode_DemoTick();
    BPNode_WakeWorkers();
}

/** Drive one configured neighbor contact and its bidirectional bundle queues from a cFS child
 * task. */
static void link_loop(unsigned contact)
{
    BPLib_Instance_t *instance = &BPNode_AppData.BplibInst;
    const char *disabled = getenv("BPNODE_DEMO_DISABLE_CONTACT");
    if (disabled && strlen(disabled) == 1 && disabled[0] == '0' + contact)
    {
        printf("DEMO node=%u contact=%u disabled by fault injection\n", node, contact);
        for (;;) OS_TaskDelay(200);
    }
    BPLib_Status_t setup_status = BPLib_CLA_ContactSetup(instance, contact);
    printf("DEMO node=%u contact=%u setup=%d\n", node, contact, setup_status);
    if (setup_status != BPLIB_SUCCESS) goto failed;
    for (;;)
    {
        if (contact == 0)
        {
            wake_demo_workers();
        }
        BPLib_CLA_ContactRunState_t state;
        if (BPLib_CLA_GetContactRunState(contact, &state) != BPLIB_SUCCESS) goto failed;
        if (state == BPLIB_CLA_STARTED)
        {
            /* A busy contact must not delay the next scheduler wakeup for
             * the other contact or storage workers. Check it on the next tick. */
            BPLib_TCPCLA_t *cla = &BPNode_AppData.ClaInData[contact].TcpCla;
            if (instance->ContCtxt[contact].Config.CLAType == BPLib_TCP_CLA &&
                pthread_mutex_trylock(&cla->IoLock) == 0)
            {
                bool closed = cla->SocketFd == BPLIB_INVALID_SOCKET;
                pthread_mutex_unlock(&cla->IoLock);
                if (closed) (void)BPLib_CLA_ContactStop(instance, contact);
            }
        }
        else
        {
            BPLib_Status_t start_status = BPLib_CLA_ContactStart(instance, contact);
            if (start_status == BPLIB_SUCCESS)
                printf("DEMO node=%u contact=%u started\n", node, contact);
            else
                printf("DEMO node=%u contact=%u start=%d state=%d\n", node, contact, start_status, state);
        }
        /* Keep contact checks at 200 ms. Bulk five-node transfers can miss
         * a worker wake while a sender commits its custody deadline. Service
         * those queues every 25 ms without increasing contact polling or
         * changing the paced and lunar schedules. Only contact zero wakes. */
        unsigned interval = 200;
        if (contact == 0 && (!lunar || four_mocs))
            interval = (lunar || feed_delay_ms) ? 100 : 25;

        for (unsigned elapsed = interval; elapsed < 200; elapsed += interval)
        {
            OS_TaskDelay(interval);
            wake_demo_workers();
        }
        OS_TaskDelay(interval);
    }
failed:
    fprintf(stderr, "DEMO node=%u contact=%u setup failed\n", node, contact);
    CFE_ES_ExitChildTask();
}
/** Run the link worker for contact slot zero through the cFS no-argument task entry point. */
static void link_zero(void) { link_loop(0); }
/** Run the link worker for contact slot one through the cFS no-argument task entry point. */
static void link_one(void) { link_loop(1); }
/** Drive the third duplex neighbor in the lunar relay profile. */
static void link_two(void) { link_loop(2); }
/** Drive the fourth duplex neighbor in the lunar relay profile. */
static void link_three(void) { link_loop(3); }
/** Drive the fifth ground-station contact for dedicated MOC forwarding. */
static void link_four(void) { link_loop(4); }
/** Drive the sixth ground-station contact for dedicated MOC forwarding. */
static void link_five(void) { link_loop(5); }

/** Prepare runtime directories, recover stored custody, and start the link workers after
 * application configuration. */
CFE_Status_t BPNode_DemoStart(void)
{
    if (mkdir("receipts", 0700) && errno != EEXIST) return CFE_ES_BAD_ARGUMENT;
    if (mkdir("output", 0700) && errno != EEXIST) return CFE_ES_BAD_ARGUMENT;
    if (sync_dir(".")) return CFE_ES_BAD_ARGUMENT;
    if (getenv("BPNODE_DEMO_STORAGE_FAIL"))
    {
        const char *fault_sql = "CREATE TRIGGER IF NOT EXISTS demo_storage_full "
            "BEFORE INSERT ON bundle_data BEGIN SELECT RAISE(FAIL, 'injected storage full'); END;";
        if (sqlite3_exec(BPNode_AppData.BplibInst.BundleStorage.db, fault_sql, NULL, NULL, NULL) != SQLITE_OK)
            return CFE_ES_BAD_ARGUMENT;
        printf("DEMO node=%u storage-full fault hook enabled\n", node);
    }
    if (recover_custody()) return CFE_ES_BAD_ARGUMENT;
    /* cFE copies each entry point at task creation. Keep this lookup local to
     * startup so delivery-only hosts can link without the cFS task runtime,
     * including when ASan registers every static object in this file. */
    void (*const workers[])(void) = {link_zero, link_one, link_two, link_three, link_four, link_five};
    CFE_Status_t status = CFE_SUCCESS;
    for (unsigned i = 0; i < contact_count && status == CFE_SUCCESS; ++i)
    {
        char name[16];
        snprintf(name, sizeof(name), "DEMO_LINK%u", i);
        status = CFE_ES_CreateChildTask(&link_tasks[i], name, workers[i], 0, 32768, 100 + i, 0);
        printf("DEMO node=%u link%u create=%ld\n", node, i, (long)status);
    }
    return status;
}
/** Confirm a previously observed queue gap after checking producer closure.
 * A producer may publish the final ADU and EOF between scheduler probes. */
static bool final_queue_gap(const char *path)
{
    bool closed = access("input/stream", F_OK) == -1 && errno == ENOENT;
    if (!closed) closed = access("input/eof", F_OK) == 0;
    return closed && access(path, F_OK) == -1 && errno == ENOENT;
}

/* Feed a bounded batch of numbered ADUs on each source scheduler tick.
 * On failure, keep the current index so the next tick can retry it. */
void BPNode_DemoTick(void)
{
    if (!source_node || feed_done) return;
    if (getenv("BPNODE_DEMO_FEED_GATE") && access("input/release", F_OK)) return;
    if (feed_delay_ms)
    {
        struct timespec now;
        if (clock_gettime(CLOCK_MONOTONIC, &now)) return;
        uint64_t now_ms = (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
        if (now_ms < next_feed_ms) return;
        next_feed_ms = now_ms + feed_delay_ms;
    }
    BPLib_CLA_ContactRunState_t state;
    if (BPLib_CLA_GetContactRunState(0, &state) != BPLIB_SUCCESS || state != BPLIB_CLA_STARTED) return;
#ifdef BPNODE_PQ
    if (pq_mode && !pq_sent)
    {
        if (install_package(NULL) ||
            BPLib_PI_TryIngress(&BPNode_AppData.BplibInst, 0, pq_packet, PQ_SIZE) != BPLIB_SUCCESS)
            return;
        pq_sent = true;
    }
#endif
    /* Leave room for custody signals and retransmissions while the first hop
     * drains. Resume from the same input record on the next scheduler tick. */
    BPLib_Instance_t *instance = &BPNode_AppData.BplibInst;
    pthread_mutex_lock(&instance->Ct.Lock);
    size_t outstanding = instance->Ct.BundleCountInCustody;
    pthread_mutex_unlock(&instance->Ct.Lock);
    unsigned allowance = BPNode_DemoFeedAllowance(feed_batch, outstanding, custody_window);
#ifdef BPLIB_LUNAR_TRACE
    if (measure_load)
        BPLAB("source_gate", "record=%u outstanding=%zu allowance=%u", next_record, outstanding, allowance);
#endif
    for (unsigned batch = 0; batch < allowance; ++batch)
    {
        char path[128]; uint8_t data[8192]; size_t length;
        snprintf(path, sizeof(path), "input/%08u.adu", next_record);
        if (access(path, F_OK))
        {
            if (errno == ENOENT)
            {
                /* A gap ends a finite queue. A streaming producer may still
                 * be preparing the next record unless it has published EOF. */
                if (final_queue_gap(path))
                {
                    feed_done = true;
                    printf("DEMO source queued %u records\n", next_record);
                }
            }
            else fprintf(stderr, "DEMO source input access failed\n");
            return;
        }
        if (read_file(path, data, sizeof(data), &length)) return;
        if (length == 24 && !memcmp(data, "BPF1", 4))
        {
            /* Acknowledge acceptance by node 1, not custody or delivery.
             * Publish the acknowledgement before advancing the queue index. */
            uint32_t file_number = get32(data + 20);
            if (memcmp(data + 4, session, 16) || file_number != acknowledged_files + 1)
            {
                fprintf(stderr, "DEMO source file marker invalid at record=%u\n", next_record);
                return;
            }
            if (write_file("input/file-ack", data + 20, 4, "input")) return;
            acknowledged_files = file_number;
            next_record++;
            printf("DEMO source accepted file=%u\n", file_number);
            continue;
        }
        /* This task also wakes the worker that drains the queue. Never wait
         * for queue space here; the numbered input remains on disk. */
        BPLib_Status_t ingress_status = BPLib_PI_TryIngress(&BPNode_AppData.BplibInst, 0, data, length);
        if (ingress_status != BPLIB_SUCCESS)
        {
            printf("DEMO source ingress=%d record=%u length=%lu\n", ingress_status, next_record, (unsigned long)length);
            return;
        }
        if (measure_load && length >= 40 && !memcmp(data, "BPD1", 4))
            load_event("admit", identity, 0, get32(data + 20), length - 40);
        next_record++;
    }
}

/** Decode one unsigned big-endian field from a validated queue record. */
static uint32_t get32(const uint8_t *p)
{ return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

/* Verify an existing file without a second record-sized stack allocation.
 * The caller checks for trailing data, stream errors and close failures. */
static int compare_published(FILE *file, const uint8_t *expected, size_t length)
{
    uint8_t block[1024];
    while (length)
    {
        size_t n = length < sizeof(block) ? length : sizeof(block);
        if (fread(block, 1, n, file) != n || memcmp(block, expected, n)) return -1;
        expected += n;
        length -= n;
    }
    return 0;
}

/* Shared receipt validation and segment publication for data and EOF replay.
 * Use the caller's scratch buffer rather than nesting another chunk-sized frame. */
static int persist_segment(uint32_t seg, uint32_t count, uint32_t segments,
                           uint8_t *previous, size_t capacity, size_t first_length)
{
    char path[128];
    /* At EOF the caller has already read part zero under file_lock to
     * discover the count. Validate those same bytes in the common loop.
     * Missing parts are errors at EOF, so no preliminary access pass. */
    bool require_all = first_length != 0;
    size_t previous_length = first_length;
    for (uint32_t i = 0; !require_all && count > 1 && i < count; ++i)
    {
        snprintf(path, sizeof(path), "receipts/%06u-%05u.adu", seg, i);
        if (access(path, R_OK)) return errno == ENOENT && !require_all ? 0 : -1;
    }
    char output[128];
    char temporary[sizeof(output) + sizeof(".tmp") - 1];
    snprintf(output, sizeof(output), "output/ground-%06u.ts", seg);
    snprintf(temporary, sizeof(temporary), "%s.tmp", output);
    /* A replay must validate the published bytes without replacing the file.
     * Missing output is rebuilt from the durable authenticated receipts. */
    FILE *file = fopen(output, "rb");
    bool published = file != NULL;
    if (!published)
    {
        if (errno != ENOENT) return -1;
        file = fopen(temporary, "wb");
    }
    if (!file) return -1;
    int result = 0;
    for (uint32_t i = 0; i < count && !result; ++i)
    {
        snprintf(path, sizeof(path), "receipts/%06u-%05u.adu", seg, i);
        if (((i != 0 || !require_all) && read_file(path, previous, capacity, &previous_length)) ||
            previous_length < 40 || previous_length > capacity ||
            memcmp(previous, "BPD1", 4) || memcmp(previous + 4, session, 16) ||
            get32(previous + 20) != seg || get32(previous + 24) != i ||
            get32(previous + 28) != count ||
            (get32(previous + 32) != segments && get32(previous + 32) != 0) ||
            get32(previous + 36) != previous_length - 40) result = -1;
        else if (published)
        {
            result = compare_published(file, previous + 40, previous_length - 40);
        }
        else if (fwrite(previous + 40, 1, previous_length - 40, file) != previous_length - 40) result = -1;
    }
    if (published)
    {
        if (fgetc(file) != EOF || ferror(file)) result = -1;
    }
    else if (fflush(file) || fsync(fileno(file))) result = -1;
    if (fclose(file)) result = -1;
    /* Single-part delivery stages the output before this barrier so the
     * filesystem can commit receipt metadata with the output file sync.
     * Never publish output until the receipt rename is durable. Retry on
     * replay even if the output was already present. EOF syncs up front. */
    if (!require_all && count == 1 && sync_dir("receipts")) result = -1;
    if (!published && !result && rename(temporary, output)) result = -1;
    /* Each data ADU needs a directory barrier before acceptance, even on
     * replay. EOF validates the whole set while holding file_lock and does
     * one shared directory sync after the last validation or reconstruction. */
    if (!result && !require_all) result = sync_dir("output");
    if (!published && !result) printf("DEMO segment=%u persisted\n", seg);
    return result;
}

/* With file_lock held, concatenate a contiguous published segment range.
 * Publish a new archive by rename after syncing the temporary file. On replay,
 * compare the existing archive without rewriting it and retry the directory sync.
 * Return -1 if any segment is unavailable or any validation or I/O fails. */
static int archive_video(uint32_t file_number, uint32_t first_segment, uint32_t count)
{
    char output[128];
    char temporary[sizeof(output) + sizeof(".tmp") - 1];
    uint8_t buffer[8192];
    if (!file_number || !count || first_segment >= 100000 || count > 100000 - first_segment) return -1;
    if (mkdir("output", 0700) && errno != EEXIST) return -1;
    if (mkdir("output/videos", 0700) && errno != EEXIST) return -1;
    if (sync_dir("output")) return -1;
    snprintf(output, sizeof(output), "output/videos/video-%06u.ts", file_number);
    snprintf(temporary, sizeof(temporary), "%s.tmp", output);

    FILE *archive = fopen(output, "rb");
    bool published = true;
    if (archive == NULL)
    {
        /* Only a missing final file permits creation of a new archive. */
        if (errno != ENOENT) return -1;
        published = false;
        archive = fopen(temporary, "wb");
        if (archive == NULL) return -1;
    }

    int result = 0;
    for (uint32_t index = 0; index < count && !result; ++index)
    {
        char segment_path[128];
        snprintf(segment_path, sizeof(segment_path), "output/ground-%06u.ts", first_segment + index);
        FILE *segment = fopen(segment_path, "rb");
        if (!segment)
        {
            result = -1;
            break;
        }
        size_t length;
        while (!result && (length = fread(buffer, 1, sizeof(buffer), segment)) > 0)
        {
            if (published)
            {
                result = compare_published(archive, buffer, length);
            }
            else if (fwrite(buffer, 1, length, archive) != length) result = -1;
        }
        if (ferror(segment)) result = -1;
        if (fclose(segment)) result = -1;
    }
    if (published)
    {
        if (fgetc(archive) != EOF || ferror(archive)) result = -1;
    }
    else if (fflush(archive) || fsync(fileno(archive))) result = -1;
    if (fclose(archive)) result = -1;
    if (!published && !result && rename(temporary, output)) result = -1;
    if (!result) result = sync_dir("output/videos");
    if (!published && !result) printf("DEMO video=%u archived segments=%u\n", file_number, count);
    return result;
}

#ifdef BPNODE_LTP_OVERLAP_SYNC
/* The demo delivers under file_lock. There can be only one outstanding
 * output sync. The helper borrows the descriptor until it signals completion,
 * never accesses payload memory, and never acquires file_lock. */
static struct
{
    pthread_mutex_t lock;
    pthread_cond_t changed;
    pthread_t thread;
    bool started, stop;
    int fd, result;
} output_sync = {.lock = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER, .fd = -1};

/* Synchronize output before reporting durable delivery. */
static void *sync_output_file(void *unused)
{
    (void)unused;
    pthread_mutex_lock(&output_sync.lock);
    for (;;)
    {
        while (output_sync.fd < 0 && !output_sync.stop)
            pthread_cond_wait(&output_sync.changed, &output_sync.lock);
        if (output_sync.stop) break;
        int fd = output_sync.fd;
        pthread_mutex_unlock(&output_sync.lock);
        int result = fdatasync(fd);
        pthread_mutex_lock(&output_sync.lock);
        output_sync.result = result;
        output_sync.fd = -1;
        pthread_cond_signal(&output_sync.changed);
    }
    pthread_mutex_unlock(&output_sync.lock);
    return NULL;
}

/* Start lazily. If no helper is available the caller syncs the file. */
static bool begin_output_sync(int fd)
{
    if (!output_sync.started)
    {
        if (output_sync.stop || pthread_create(&output_sync.thread, NULL, sync_output_file, NULL))
            return false;
        output_sync.started = true;
    }
    pthread_mutex_lock(&output_sync.lock);
    output_sync.fd = fd;
    pthread_cond_signal(&output_sync.changed);
    pthread_mutex_unlock(&output_sync.lock);
    return true;
}

/* Complete pending file synchronization before finalizing output. */
static int finish_output_sync(void)
{
    pthread_mutex_lock(&output_sync.lock);
    while (output_sync.fd >= 0)
        pthread_cond_wait(&output_sync.changed, &output_sync.lock);
    int result = output_sync.result;
    pthread_mutex_unlock(&output_sync.lock);
    return result;
}

/* Serialize shutdown with delivery and prevent late starts. */
void BPNode_DemoStopSync(void)
{
    pthread_mutex_lock(&file_lock);
    pthread_mutex_lock(&output_sync.lock);
    output_sync.stop = true;
    pthread_cond_signal(&output_sync.changed);
    pthread_mutex_unlock(&output_sync.lock);
    if (output_sync.started)
    {
        pthread_join(output_sync.thread, NULL);
        output_sync.started = false;
    }
    pthread_mutex_unlock(&file_lock);
}

/* Apache-2.0 local LTP optimization. Start writeback of the output
 * before staging the receipt. Each temp file is a new inode. Use direct
 * writes so there are no buffered bytes when the sync worker starts. */
static int stage_single(const char *path, char *temporary, size_t capacity,
                        const uint8_t *data, size_t length)
{
    int n = snprintf(temporary, capacity, "%s.tmp", path);
    if (n < 0 || (size_t)n >= capacity) return -1;
    if (unlink(temporary) && errno != ENOENT) return -1;
    int fd = open(temporary, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    while (length)
    {
        ssize_t written = write(fd, data, length);
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) { close(fd); return -1; }
        data += written;
        length -= (size_t)written;
    }
    return fd;
}

/* Link without replacing an output created after the initial existence
 * check. A failed barrier leaves replayable files and no success result.
 * Both files are validated again at EOF by persist_segment. */
static int publish_single(const char *temporary, const char *path)
{
#ifdef RENAME_NOREPLACE
    if (!renameat2(AT_FDCWD, temporary, AT_FDCWD, path, RENAME_NOREPLACE)) return 0;
    if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP) return -1;
#endif
    if (link(temporary, path)) return -1;
    return unlink(temporary);
}

/* First single-part LTP delivery with file_lock held. Never expose output
 * before its file barrier and the durable, validated receipt. The borrowed
 * output descriptor must remain open through worker completion on all exits. */
static int deliver_single(const char *receipt, const char *output, const uint8_t *data,
                          size_t length, uint8_t *previous, size_t capacity)
{
    char temporary[144], pending[144];
    int file = stage_single(output, temporary, sizeof(temporary), data + 40, length - 40);
    if (file < 0) return -1;
    bool started = begin_output_sync(file);
    int record = stage_single(receipt, pending, sizeof(pending), data, length);
    int result = record < 0 ? -1 : fdatasync(record);
    if (record >= 0 && close(record)) result = -1;
    if (!result && publish_single(pending, receipt)) result = -1;
    size_t actual;
    if (!result && (read_file(receipt, previous, capacity, &actual) ||
                    actual != length || memcmp(previous, data, length))) result = -1;
    if (!result && sync_dir("receipts")) result = -1;
    if (started ? finish_output_sync() : fdatasync(file)) result = -1;
    if (close(file)) result = -1;
    if (result || publish_single(temporary, output)) return -1;
    return sync_dir("output");
}

#endif

/* Accept one authenticated, borrowed ADU while file_lock is held.
 * Retain data records for replay and sync any completed output before returning
 * success. An archive request can fail until its segments arrive; run EOF validates
 * every declared segment before publishing completion, including an empty run. */
static int deliver(const uint8_t *data, size_t length)
{
    if (length < 20 || memcmp(data + 4, session, 16)) return -1;
    if (!memcmp(data, "BPE2", 4))
    {
        if (length != 32 || archive_video(get32(data + 20), get32(data + 24), get32(data + 28))) return -1;
        return 0;
    }
    if (length < 40) return -1;
    uint32_t seg = get32(data + 20), part = get32(data + 24), count = get32(data + 28);
    uint32_t segments = get32(data + 32), bytes = get32(data + 36);
    if (bytes != length - 40 || segments > 100000) return -1;
    char path[128];
    uint8_t previous[8192]; size_t previous_length;
    if (!memcmp(data, "BPE1", 4))
    {
        if (seg != segments || part || count || bytes) return -1;
        if (sync_dir("receipts")) return -1;
        /* Readability alone cannot establish completion. Validate every output
         * byte against consistent retained receipts, rebuilding missing output. */
        for (uint32_t i = 0; i < segments; ++i)
        {
            snprintf(path, sizeof(path), "receipts/%06u-%05u.adu", i, 0u);
            if (read_file(path, previous, sizeof(previous), &previous_length) || previous_length < 40)
                return -1;
            uint32_t parts = get32(previous + 28);
            if (!parts || parts > 65536 ||
                persist_segment(i, parts, segments, previous, sizeof(previous), previous_length)) return -1;
        }
        /* Rebuilt files were individually flushed and synced above. Order
         * every rename before publishing or reaccepting the completion marker.
         * A failed barrier must also be retried for existing output. */
        if (segments && sync_dir("output")) return -1;
        if (!access("output/complete", F_OK))
        {
            if (read_file("output/complete", previous, sizeof(previous), &previous_length) ||
                previous_length != length || memcmp(previous, data, length)) return -1;
            /* A previous rename may have succeeded before directory sync failed. */
            return sync_dir("output");
        }
        if (write_file("output/complete", data, length, "output")) return -1;
        printf("DEMO complete: %u authenticated segments persisted\n", segments);
        return 0;
    }
    if (memcmp(data, "BPD1", 4) || seg >= 100000 || (segments && seg >= segments) ||
        !count || count > 65536 || part >= count) return -1;
    snprintf(path, sizeof(path), "receipts/%06u-%05u.adu", seg, part);
    if (!access(path, F_OK))
    {
        if (read_file(path, previous, sizeof(previous), &previous_length) || previous_length != length ||
            memcmp(data, previous, length)) return -1;
    }
#ifdef BPNODE_LTP_OVERLAP_SYNC
    else
    {
        if (errno != ENOENT) return -1;
        if (count == 1 && length <= sizeof(previous) && getenv("BPNODE_DEMO_LTP"))
        {
            char output[128];
            snprintf(output, sizeof(output), "output/ground-%06u.ts", seg);
            struct stat info;
            if (lstat(output, &info) && errno == ENOENT)
                return deliver_single(path, output, data, length, previous, sizeof(previous));
        }
        if (replace_file(path, data, length)) return -1;
    }
#else
    else if (errno != ENOENT || replace_file(path, data, length)) return -1;
#endif
    /* Multipart assembly may return early while parts are missing. Only
     * a single-part segment always reaches the barrier in persist_segment
     * before success, including when retrying an existing receipt. */
    if (count != 1 && sync_dir("receipts")) return -1;
    return persist_segment(seg, count, segments, previous, sizeof(previous), 0);
}

#if defined(BPNODE_ENABLE_EPP) || defined(BPNODE_ENABLE_LTP)
/** Pin direction to the managed contact before inspecting any bytes.
 * Never allow an unsigned CCS to reach BPLib through the upstream
 * data socket. Only the local source and MOC process payload security. */
BPLib_Status_t BPNode_DemoPacketPolicy(uint32 id, bool outgoing, const void *wire, size_t size,
                                   void *output, size_t capacity, size_t *length)
{
    *length = 0;
    if (!signed_packet) return BPLIB_SUCCESS;
    if (id >= contact_count) return BPLIB_CLA_IO_ERROR;
    bool upstream = node > 1 && id == 0;
    if (outgoing == upstream)
    {
        if (BPLib_BSL_EppCcs(outgoing, wire, size, output, capacity, length))
        {
            fprintf(stderr, "DEMO %s rejected %s CCS at node=%u\n", getenv("BPNODE_DEMO_LTP") ? "LTP" : getenv("BPNODE_DEMO_SPP") ? "SPP" : "EPP", outgoing ? "outbound" : "inbound", node);
            return BPLIB_CLA_IO_ERROR;
        }
        printf("DEMO %s %s CCS at node=%u\n", getenv("BPNODE_DEMO_LTP") ? "LTP" : getenv("BPNODE_DEMO_SPP") ? "SPP" : "EPP", outgoing ? "signed" : "verified", node);
        return BPLIB_SUCCESS;
    }
    /* Decode the primary with the same parser used by normal ingress.
     * Reject administrative records and traffic for a different pair. */
    BPLib_Instance_t *inst = &BPNode_AppData.BplibInst;
    BPLib_Bundle_t *bundle = BPLib_MEM_BundleAlloc(&inst->pool, (void *)wire, size);
    if (!bundle) return BPLIB_NO_STOR_ERR;
    BPLib_Status_t result = BPLib_CBOR_DecodeBundle(inst, (void *)wire, size, bundle);
    BPLib_EID_t src = eid(packet_source, 1), dst = eid(protected_destination_node, 1);
    if (result == BPLIB_SUCCESS &&
        ((bundle->blocks.PrimaryBlock.BundleProcFlags & BPLIB_BUNDLE_PROC_ADMIN_RECORD_FLAG) ||
         !BPLib_EID_IsMatch(&bundle->blocks.PrimaryBlock.SrcEID, &src) ||
         !BPLib_EID_IsMatch(&bundle->blocks.PrimaryBlock.DestEID, &dst)))
        result = BPLIB_CLA_IO_ERROR;
    BPLib_MEM_BundleFree(&inst->pool, bundle);
    return result;
}
#endif

/** Run the same pinned-key BIB verifier as the Rust receiver, before archive
 * publication. An anonymous input file avoids pipe deadlock in the cFE task. */
static int verify_report_origin(const void *data, size_t size)
{
    if (!getenv("RUST_BPSEC_REPORT_KEYS")) return 0;
    char *verifier = getenv("BPNODE_DEMO_REPORT_VERIFIER");
    if (!verifier || verifier[0] != '/') return -1;
    FILE *input = tmpfile();
    if (!input) return -1;
    int result = -1;
    if (fwrite(data, 1, size, input) == size && !fseek(input, 0, SEEK_SET))
    {
        posix_spawn_file_actions_t actions;
        if (posix_spawn_file_actions_init(&actions) == 0)
        {
            char number[12];
            snprintf(number, sizeof(number), "%u", identity);
            char *args[] = {verifier, number, NULL};
            pid_t child;
            if (!posix_spawn_file_actions_adddup2(&actions, fileno(input), STDIN_FILENO) &&
                !posix_spawn(&child, verifier, &actions, NULL, args, environ))
            {
                int status;
                pid_t exited;
                do { exited = waitpid(child, &status, 0); } while (exited < 0 && errno == EINTR);
                if (exited == child && WIFEXITED(status) && WEXITSTATUS(status) == 0) result = 0;
            }
            posix_spawn_file_actions_destroy(&actions);
        }
    }
    fclose(input);
    return result;
}

/** Durably archive locally addressed report bundles before TCPCL acknowledges them.
 * The lab uses an indefinite bundle and a definite primary block. Inspect the
 * unsigned flags before allocating a decoder so protected video bypasses this hook. */
BPLib_Status_t BPNode_DemoCommitReport(void *data, size_t size)
{
    const uint8_t *wire = data;
    if (!report_directory) return BPLIB_SUCCESS;
    if (size < 4 || wire[0] != 0x9f || wire[2] != 7 || wire[3] > 27)
        return BPLIB_CLA_IO_ERROR;
    size_t flag_end = wire[3] < 24 ? 3 : 3 + ((size_t)1 << (wire[3] - 24));
    if (flag_end >= size) return BPLIB_CLA_IO_ERROR;
    if (!(wire[flag_end] & BPLIB_BUNDLE_PROC_ADMIN_RECORD_FLAG)) return BPLIB_SUCCESS;

    BPLib_Instance_t *instance = &BPNode_AppData.BplibInst;
    BPLib_Bundle_t *bundle = BPLib_MEM_BundleAlloc(&instance->pool, data, size);
    if (!bundle) return BPLIB_NO_STOR_ERR;
    BPLib_Status_t status = BPLib_CBOR_DecodeBundle(instance, data, size, bundle);
    BPLib_EID_t local = eid(identity, 0);
    if (status == BPLIB_SUCCESS && bundle->blocks.AdminRecordPayload &&
        BPLib_EID_IsMatch(&bundle->blocks.PrimaryBlock.DestEID, &local))
    {
        BPLib_ARP_AdminRecordTypeCode_t type = bundle->blocks.AdminRecordPayload->AdminRecordType;
        if (type == BPLib_CT_BsrRecordTypeCode || type == BPLib_CT_CrsRecordTypeCode || type == BPLib_CT_StandardCrsRecordTypeCode)
        {
            bundle->blocks.PrimaryBlock.MonoTime.Time = BPLib_TIME_GetMonotonicTime();
            status = BPLib_BI_ValidateBundle(bundle);
            if (status == BPLIB_SUCCESS && (verify_report_origin(data, size) || archive_report(data, size, type)))
            {
                fprintf(stderr, "DEMO node=%u could not archive bundle report\n", node);
                status = BPLIB_CLA_IO_ERROR;
            }
        }
    }
    BPLib_MEM_BundleFree(&instance->pool, bundle);
    return status;
}

/** Deliver an explicitly enabled, checksummed two-block bundle for the lab sink.
 * The caller has decoded the complete bundle and still owns its backing storage. */
static BPLib_Status_t deliver_plain_sink(BPLib_Bundle_t *bundle, size_t size)
{
    BPLib_EID_t destination = eid(plain_destination_node, 1);
    if (bundle->blocks.PrimaryBlock.BundleProcFlags != 0 ||
        bundle->blocks.PrimaryBlock.CrcType == BPLib_CRC_Type_None ||
        !BPLib_EID_IsMatch(&bundle->blocks.PrimaryBlock.DestEID, &destination) ||
        bundle->blocks.PayloadHeader.BlockOffsetStart != bundle->blocks.PrimaryBlock.BlockOffsetEnd + 1 ||
        bundle->blocks.PayloadHeader.BlockOffsetEnd + 2 != size)
        return BPLIB_CLA_IO_ERROR;
    bundle->blocks.PrimaryBlock.MonoTime.Time = BPLib_TIME_GetMonotonicTime();
    bundle->blocks.PrimaryBlock.MonoTime.BootEra = BPLib_TIME_GetBootEra();
    BPLib_Status_t status = BPLib_BI_ValidateBundle(bundle);
    uint8_t payload[8192];
    if (status == BPLIB_SUCCESS)
        status = BPLib_MEM_CopyOutFromOffset(bundle, bundle->blocks.PayloadHeader.DataOffsetStart,
                                            bundle->blocks.PayloadHeader.DataSize, payload, sizeof(payload));
    if (status == BPLIB_SUCCESS)
    {
        pthread_mutex_lock(&file_lock);
        if (deliver(payload, bundle->blocks.PayloadHeader.DataSize)) status = BPLIB_CLA_IO_ERROR;
        pthread_mutex_unlock(&file_lock);
    }
    return status;
}

/** Protect source data or authenticate and persist application data at the mission receiver.
 * Locally addressed reports can be archived before normal ingress. Administrative bundles
 * otherwise pass through without video security processing. */
BPLib_Status_t BPNode_DemoWire(bool outgoing, void *data, size_t capacity, size_t *size)
{
    bool trace_ingress = lunar && !source_node && !outgoing;
    if ((outgoing && !source_node) || (!outgoing && !sink_node && !report_directory && !trace_ingress)) return BPLIB_SUCCESS;
    BPLib_Instance_t *instance = &BPNode_AppData.BplibInst;
    BPLib_Bundle_t *bundle;
    BPLib_Status_t status;
    bundle = BPLib_MEM_BundleAlloc(&instance->pool, data, *size);
    if (!bundle) return BPLIB_NO_STOR_ERR;
    status = BPLib_CBOR_DecodeBundle(instance, data, *size, bundle);
    bool admin = status == BPLIB_SUCCESS && (bundle->blocks.PrimaryBlock.BundleProcFlags & BPLIB_BUNDLE_PROC_ADMIN_RECORD_FLAG);
    if (trace_ingress && status == BPLIB_SUCCESS && !admin)
    {
        /* Observe routing from primary blocks without exposing protected payloads. */
        load_event("rx", (unsigned)bundle->blocks.PrimaryBlock.SrcEID.Node,
                   bundle->blocks.PrimaryBlock.Timestamp.CreateTime,
                   bundle->blocks.PrimaryBlock.Timestamp.SequenceNumber, *size);
        char destination[48] = "";
        if (four_mocs) snprintf(destination, sizeof(destination), " destination=%llu",
                                (unsigned long long)bundle->blocks.PrimaryBlock.DestEID.Node);
        printf("DEMO lunar ingress source=%llu time=%llu seq=%llu%s\n",
               (unsigned long long)bundle->blocks.PrimaryBlock.SrcEID.Node,
               (unsigned long long)bundle->blocks.PrimaryBlock.Timestamp.CreateTime,
               (unsigned long long)bundle->blocks.PrimaryBlock.Timestamp.SequenceNumber, destination);
    }
#ifdef BPNODE_PQ
    if (pq_mode && !admin && status == BPLIB_SUCCESS &&
        bundle->blocks.PayloadHeader.DataSize == PQ_SIZE)
    {
        uint8_t packet[PQ_SIZE];
        status = BPLib_MEM_CopyOutFromOffset(bundle, bundle->blocks.PayloadHeader.DataOffsetStart,
                                             PQ_SIZE, packet, sizeof(packet));
        if (status == BPLIB_SUCCESS && !memcmp(packet, "BPK1", 4))
        {
            BPLib_EID_t src = eid(10, 1), dst = eid(50, 1);
            if (!BPLib_EID_IsMatch(&bundle->blocks.PrimaryBlock.SrcEID, &src) ||
                !BPLib_EID_IsMatch(&bundle->blocks.PrimaryBlock.DestEID, &dst) ||
                memcmp(packet+8, session, 16) ||
                (outgoing ? memcmp(packet, pq_packet, PQ_SIZE) : install_package(packet)))
                status = BPLIB_CLA_IO_ERROR;
            BPLib_MEM_BundleFree(&instance->pool, bundle);
            return status;
        }
    }
    if (pq_mode && !admin && !pq_ready)
    {
        BPLib_MEM_BundleFree(&instance->pool, bundle);
        return BPLIB_CLA_IO_ERROR;
    }
#endif
    const char *plain_sink = getenv("BPNODE_DEMO_PLAIN_SINK");
    if (!outgoing && sink_node && status == BPLIB_SUCCESS && !admin &&
        plain_sink && !strcmp(plain_sink, "1") &&
        bundle->blocks.PayloadHeader.BlockOffsetStart == bundle->blocks.PrimaryBlock.BlockOffsetEnd + 1)
    {
        status = deliver_plain_sink(bundle, *size);
        BPLib_MEM_BundleFree(&instance->pool, bundle);
        return status;
    }
    BPLib_MEM_BundleFree(&instance->pool, bundle);
    if ((!outgoing && !sink_node) || (outgoing && status != BPLIB_SUCCESS) || admin) return status;
    if (outgoing && getenv("BPNODE_DEMO_OMIT_BCB"))
    {
        printf("DEMO fault injection: omitted BCB at node=1\n");
        return BPLIB_SUCCESS;
    }
    uint8_t result[BPLIB_MAX_BUNDLE_LEN]; size_t length;
    if (BPLib_BSL_SecurityTransform(outgoing, data, *size, result, sizeof(result), &length) || length > capacity)
    {
        fprintf(stderr, "DEMO security rejected bundle at node=%u\n", node);
        return BPLIB_CLA_IO_ERROR;
    }
    if (outgoing && getenv("BPNODE_DEMO_TAMPER_CIPHERTEXT") && !tampered_ciphertext)
    {
        bundle = BPLib_MEM_BundleAlloc(&instance->pool, result, length);
        if (!bundle) return BPLIB_NO_STOR_ERR;
        status = BPLib_CBOR_DecodeBundle(instance, result, length, bundle);
        if (status != BPLIB_SUCCESS)
        {
            printf("DEMO fault injection: could not decode protected bundle status=%d\n", status);
            BPLib_MEM_BundleFree(&instance->pool, bundle);
            return BPLIB_CLA_IO_ERROR;
        }
        const BPLib_CanBlockHeader_t *payload = &bundle->blocks.PayloadHeader;
        /* The encrypted payload has no CRC. Flip only ciphertext to exercise GCM rejection. */
        if (!payload->DataSize || payload->DataOffsetStart >= length || payload->CrcType != BPLib_CRC_Type_None)
        {
            BPLib_MEM_BundleFree(&instance->pool, bundle);
            return BPLIB_CLA_IO_ERROR;
        }
        result[payload->DataOffsetStart] ^= 1;
        BPLib_MEM_BundleFree(&instance->pool, bundle);
        tampered_ciphertext = true;
        printf("DEMO fault injection: altered ciphertext in CRC-free protected payload at node=1\n");
    }
    if (!outgoing)
    {
        bundle = BPLib_MEM_BundleAlloc(&instance->pool, result, length);
        if (!bundle) return BPLIB_NO_STOR_ERR;
        status = BPLib_CBOR_DecodeBundle(instance, result, length, bundle);
        uint8_t payload[8192];
        if (status == BPLIB_SUCCESS)
            status = BPLib_MEM_CopyOutFromOffset(bundle, bundle->blocks.PayloadHeader.DataOffsetStart,
                                               bundle->blocks.PayloadHeader.DataSize, payload, sizeof(payload));
        if (status == BPLIB_SUCCESS)
        {
            pthread_mutex_lock(&file_lock);
            if (deliver(payload, bundle->blocks.PayloadHeader.DataSize)) status = BPLIB_CLA_IO_ERROR;
            else if (measure_load && bundle->blocks.PayloadHeader.DataSize >= 40 && !memcmp(payload, "BPD1", 4))
                load_event("deliver", (unsigned)bundle->blocks.PrimaryBlock.SrcEID.Node, 0,
                           get32(payload + 20), bundle->blocks.PayloadHeader.DataSize - 40);
            pthread_mutex_unlock(&file_lock);
        }
        BPLib_MEM_BundleFree(&instance->pool, bundle);
        if (status != BPLIB_SUCCESS) return status;
    }
    memcpy(data, result, length); *size = length;
    return BPLIB_SUCCESS;
}

/** Report whether the configured fault injection should suppress this custody signal after
 * decoding it. */
bool BPNode_DemoDropCcs(const void *data, size_t size)
{
    const char *hold_until = getenv("BPNODE_DEMO_HOLD_CCS_UNTIL");
    bool holding = hold_until != NULL && access(hold_until, F_OK) != 0;
    if (!data || !size || (!holding && (dropped_ccs || !getenv("BPNODE_DEMO_DROP_CCS")))) return false;
    BPLib_Instance_t *instance = &BPNode_AppData.BplibInst;
    BPLib_Bundle_t *bundle = BPLib_MEM_BundleAlloc(&instance->pool, (void *)data, size);
    if (!bundle) return false;
    BPLib_Status_t status = BPLib_CBOR_DecodeBundle(instance, data, size, bundle);
    bool is_ccs = status == BPLIB_SUCCESS && (bundle->blocks.PrimaryBlock.BundleProcFlags & 2);
    BPLib_MEM_BundleFree(&instance->pool, bundle);
    if (is_ccs)
    {
        if (holding)
            printf("DEMO fault injection: held CCS at node=%u\n", node);
        else
        {
            dropped_ccs = true;
            printf("DEMO fault injection: dropped one CCS at node=%u\n", node);
        }
        return true;
    }
    return false;
}
