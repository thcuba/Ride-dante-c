/*
 * Bridge embedded mDNSResponder per il discovery Dante (_netaudio-arc._udp).
 *
 * Compilato in C (gnu11) e archiviato in libmdnsresponder_embedded.a insieme agli
 * oggetti upstream mDNSCore/mDNSPosix. Definisce ProgramName (richiesto da
 * mDNSDebug.c/PlatformCommon.c) e possiede l'unica istanza mDNS del processo.
 *
 * Scelta di lifecycle: mDNS_Init() viene eseguito una sola volta e l'istanza resta
 * viva per tutta la durata del processo. mDNSPlatformClose() di mDNSPosix non libera
 * IfChangeRec / il relativo fd netlink registrato in gEventSources, quindi un
 * Init/Close per chiamata accumulerebbe risorse; per questo tra un browse e l'altro
 * vengono fermate solo le query (StopResolve/StopQuery) e l'event loop resta quello
 * del core.
 *
 * Thread-safety: il core mDNS non e' thread-safe; un mutex del bridge serializza
 * l'intero ciclo browse/event-loop. Le callback del core sono invocate in modo
 * sincrono mentre il mutex e' gia' detenuto e non eseguono chiamate API mDNS
 * (registrano solo dati); l'avvio/arresto delle resolve avviene fuori dalle callback.
 */

#include "dante/mdns_embedded_bridge.h"

#include "mDNSEmbeddedAPI.h"
#include "mDNSPosix.h"

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/select.h>
#include <sys/time.h>
#include <time.h>

/* Simbolo richiesto da mDNSDebug.c / PlatformCommon.c (mDNSPlatformWriteLogMsg). */
mDNSexport const char ProgramName[] = "dante_control";

#define DANTE_MDNS_RR_CACHE_SIZE 500
#define DANTE_MDNS_MAX_PENDING 128
#define DANTE_MDNS_MAX_POLL_MS 50

/* Singola istanza del core, inizializzata una volta per processo. */
static mDNS mDNSStorage;
static mDNS_PlatformSupport PlatformStorage;
static CacheEntity gRRCache[DANTE_MDNS_RR_CACHE_SIZE];

static pthread_mutex_t g_bridge_mutex = PTHREAD_MUTEX_INITIALIZER;
/* 0 = non inizializzato, 1 = inizializzato, -1 = inizializzazione fallita. */
static int g_core_initialized = 0;
static mStatus g_core_init_status = mStatus_NoError;

typedef struct dante_pending_resolve {
    int in_use;
    int state; /* 1 = in attesa di avvio resolve, 2 = resolve attiva */
    int removed; /* il PTR e' stato ritirato (goodbye/TTL) */
    int result_index;
    mDNSInterfaceID ifid;
    domainname fullname;
    char instance_name[DANTE_MDNS_MAX_INSTANCE_NAME];
    char service_type[DANTE_MDNS_MAX_SERVICE_TYPE];
    ServiceInfo info;
    ServiceInfoQuery query;
} dante_pending_resolve;

typedef struct dante_result_entry {
    int used;
    dante_mdns_service svc;
} dante_result_entry;

/* Indirizzi stabili: ServiceInfo/ServiceInfoQuery non vengono mai spostati in memoria. */
static dante_pending_resolve g_pending[DANTE_MDNS_MAX_PENDING];
static dante_result_entry g_results[DANTE_MDNS_MAX_SERVICES];
static size_t g_result_count = 0;

static long long bridge_monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

static dante_pending_resolve *bridge_find_pending(const domainname *name)
{
    size_t i;
    for (i = 0; i < DANTE_MDNS_MAX_PENDING; i++) {
        if (g_pending[i].in_use && SameDomainName(&g_pending[i].fullname, name))
            return &g_pending[i];
    }
    return NULL;
}

static dante_pending_resolve *bridge_alloc_pending(void)
{
    size_t i;
    for (i = 0; i < DANTE_MDNS_MAX_PENDING; i++) {
        if (!g_pending[i].in_use)
            return &g_pending[i];
    }
    return NULL;
}

/* Callback query PTR: nessuna chiamata API mDNS, solo registrazione dati. */
static void bridge_browse_callback(mDNS *const m, DNSQuestion *question, const ResourceRecord *const answer, QC_result AddRecord)
{
    domainlabel name;
    domainname type;
    domainname domain;
    char nameC[MAX_DOMAIN_LABEL + 1];
    char typeC[MAX_ESCAPED_DOMAIN_NAME];
    char *end;
    size_t typeLen;
    dante_pending_resolve *slot;

    (void)m;
    (void)question;

    if (!answer || answer->rrtype != kDNSType_PTR)
        return;
    if (!DeconstructServiceName(&answer->rdata->u.name, &name, &type, &domain))
        return;

    slot = bridge_find_pending(&answer->rdata->u.name);
    if (AddRecord == QC_rmv) {
        if (slot) {
            slot->removed = 1;
            if (slot->result_index >= 0)
                g_results[slot->result_index].used = 0;
        }
        return;
    }
    if (slot)
        return; /* gia' in coda o in risoluzione */

    if (!ConvertDomainLabelToCString_unescaped(&name, nameC))
        return;
    end = ConvertDomainNameToCString(&type, typeC);
    if (!end)
        return;
    typeLen = (size_t)(end - typeC);
    while (typeLen > 0 && typeC[typeLen - 1] == '.')
        typeC[--typeLen] = 0;
    if (typeLen == 0)
        return;

    slot = bridge_alloc_pending();
    if (!slot)
        return;
    memset(slot, 0, sizeof(*slot));
    slot->fullname = answer->rdata->u.name;
    slot->ifid = answer->InterfaceID;
    snprintf(slot->instance_name, sizeof(slot->instance_name), "%s", nameC);
    snprintf(slot->service_type, sizeof(slot->service_type), "%s", typeC);
    slot->result_index = -1;
    slot->state = 1;
    slot->in_use = 1;
}

/* Callback ServiceInfoQuery: SRV + TXT + A disponibili. Nessuna chiamata API mDNS. */
static void bridge_resolve_callback(mDNS *const m, ServiceInfoQuery *query)
{
    dante_pending_resolve *slot;
    ServiceInfo *info;
    char hostC[MAX_ESCAPED_DOMAIN_NAME];
    char ifaceC[DANTE_MDNS_MAX_INTERFACE_NAME];
    char *end;
    char *ifname;
    size_t hostLen;
    size_t idx;
    size_t txtLen;
    unsigned int port;
    dante_mdns_service *svc;

    if (!query || !query->info)
        return;
    slot = (dante_pending_resolve *)query->ServiceInfoQueryContext;
    info = query->info;
    if (!slot || !slot->in_use || slot->removed)
        return;
    if (!query->GotSRV || !query->GotTXT || !query->GotADD)
        return;
    /* Il formato Discovery Dante richiede un indirizzo IPv4. */
    if (info->ip.type != mDNSAddrType_IPv4)
        return;
    port = (unsigned int)mDNSVal16(info->port);
    if (port == 0 || port > 65535u)
        return;

    end = ConvertDomainNameToCString(&query->qAv4.qname, hostC);
    if (!end)
        return;
    hostLen = (size_t)(end - hostC);
    while (hostLen > 0 && hostC[hostLen - 1] == '.')
        hostC[--hostLen] = 0;
    if (hostLen == 0 || hostLen >= DANTE_MDNS_MAX_HOST_NAME)
        return;

    ifaceC[0] = 0;
    ifname = InterfaceNameForID(m, info->InterfaceID);
    if (ifname)
        snprintf(ifaceC, sizeof(ifaceC), "%s", ifname);

    if (slot->result_index < 0) {
        if (g_result_count >= DANTE_MDNS_MAX_SERVICES)
            return;
        idx = g_result_count++;
        memset(&g_results[idx], 0, sizeof(g_results[idx]));
        slot->result_index = (int)idx;
    } else {
        idx = (size_t)slot->result_index;
        if (idx >= DANTE_MDNS_MAX_SERVICES)
            return;
    }
    g_results[idx].used = 1;
    svc = &g_results[idx].svc;
    memset(svc, 0, sizeof(*svc));
    snprintf(svc->instance_name, sizeof(svc->instance_name), "%s", slot->instance_name);
    snprintf(svc->service, sizeof(svc->service), "%s", slot->service_type);
    snprintf(svc->host, sizeof(svc->host), "%s", hostC);
    snprintf(svc->ipv4, sizeof(svc->ipv4), "%u.%u.%u.%u",
             (unsigned int)info->ip.ip.v4.b[0], (unsigned int)info->ip.ip.v4.b[1],
             (unsigned int)info->ip.ip.v4.b[2], (unsigned int)info->ip.ip.v4.b[3]);
    svc->port = (unsigned short)port;
    snprintf(svc->interface_name, sizeof(svc->interface_name), "%s", ifaceC);
    txtLen = (size_t)info->TXTlen;
    if (txtLen > sizeof(svc->txt))
        txtLen = sizeof(svc->txt);
    if (txtLen > 0)
        memcpy(svc->txt, info->TXTinfo, txtLen);
    svc->txt_len = (unsigned int)txtLen;
}

/* Avvia le resolve in coda e ferma quelle ritirate; gira fuori dalle callback. */
static void bridge_drain_pending(mDNS *const m)
{
    size_t i;
    for (i = 0; i < DANTE_MDNS_MAX_PENDING; i++) {
        dante_pending_resolve *slot = &g_pending[i];
        if (!slot->in_use)
            continue;
        if (slot->removed) {
            if (slot->state == 2)
                mDNS_StopResolveService(m, &slot->query);
            memset(slot, 0, sizeof(*slot));
            slot->result_index = -1;
            continue;
        }
        if (slot->state == 1) {
            mStatus status;
            memset(&slot->info, 0, sizeof(slot->info));
            memset(&slot->query, 0, sizeof(slot->query));
            slot->info.name = slot->fullname;
            slot->info.InterfaceID = slot->ifid;
            status = mDNS_StartResolveService(m, &slot->query, &slot->info, bridge_resolve_callback, slot);
            if (status == mStatus_NoError) {
                slot->state = 2;
            } else {
                memset(slot, 0, sizeof(*slot));
                slot->result_index = -1;
            }
        }
    }
}

int dante_mdns_browse(const char *regtype, int timeout_ms, dante_mdns_browse_result *out)
{
    mStatus status;
    domainname type;
    domainname domain;
    DNSQuestion question;
    long long deadline;
    size_t i;

    if (!out)
        return -1;
    memset(out, 0, sizeof(*out));
    out->init_status = (int)g_core_init_status;

    if (!regtype || !regtype[0]) {
        snprintf(out->error, sizeof(out->error), "tipo di servizio DNS-SD mancante");
        return -1;
    }

    pthread_mutex_lock(&g_bridge_mutex);

    if (g_core_initialized == 0) {
        status = mDNS_Init(&mDNSStorage, &PlatformStorage, gRRCache, DANTE_MDNS_RR_CACHE_SIZE,
                           mDNS_Init_DontAdvertiseLocalAddresses,
                           mDNS_Init_NoInitCallback, mDNS_Init_NoInitCallbackContext);
        g_core_init_status = status;
        g_core_initialized = (status == mStatus_NoError) ? 1 : -1;
    }
    out->init_status = (int)g_core_init_status;
    if (g_core_initialized != 1) {
        snprintf(out->error, sizeof(out->error),
                 "inizializzazione core mDNSResponder fallita (mStatus=%d)", (int)g_core_init_status);
        pthread_mutex_unlock(&g_bridge_mutex);
        return -1;
    }

    memset(g_pending, 0, sizeof(g_pending));
    for (i = 0; i < DANTE_MDNS_MAX_PENDING; i++)
        g_pending[i].result_index = -1;
    memset(g_results, 0, sizeof(g_results));
    g_result_count = 0;

    memset(&type, 0, sizeof(type));
    memset(&domain, 0, sizeof(domain));
    if (!MakeDomainNameFromDNSNameString(&type, regtype) || type.c[0] == 0) {
        snprintf(out->error, sizeof(out->error), "tipo DNS-SD non valido: %s", regtype);
        pthread_mutex_unlock(&g_bridge_mutex);
        return -1;
    }
    if (!MakeDomainNameFromDNSNameString(&domain, "local.")) {
        snprintf(out->error, sizeof(out->error), "dominio mDNS locale non valido");
        pthread_mutex_unlock(&g_bridge_mutex);
        return -1;
    }

    memset(&question, 0, sizeof(question));
    status = mDNS_StartBrowse(&mDNSStorage, &question, &type, &domain, mDNSInterface_Any, 0,
                              mDNSfalse, mDNSfalse, bridge_browse_callback, NULL);
    if (status != mStatus_NoError) {
        snprintf(out->error, sizeof(out->error), "mDNS_StartBrowse fallito (mStatus=%d)", (int)status);
        pthread_mutex_unlock(&g_bridge_mutex);
        return -1;
    }

    if (timeout_ms < 50)
        timeout_ms = 50;
    if (timeout_ms > 10000)
        timeout_ms = 10000;
    deadline = bridge_monotonic_ms() + (long long)timeout_ms;

    bridge_drain_pending(&mDNSStorage);
    for (;;) {
        struct timeval tv;
        sigset_t signals;
        mDNSBool dispatched = mDNSfalse;
        long long now = bridge_monotonic_ms();
        long long remaining;
        if (now >= deadline)
            break;
        remaining = deadline - now;
        if (remaining > DANTE_MDNS_MAX_POLL_MS)
            remaining = DANTE_MDNS_MAX_POLL_MS;
        tv.tv_sec = (time_t)(remaining / 1000);
        tv.tv_usec = (suseconds_t)((remaining % 1000) * 1000);
        sigemptyset(&signals);
        (void)mDNSPosixRunEventLoopOnce(&mDNSStorage, &tv, &signals, &dispatched);
        bridge_drain_pending(&mDNSStorage);
    }

    for (i = 0; i < DANTE_MDNS_MAX_PENDING; i++) {
        if (g_pending[i].in_use && g_pending[i].state == 2)
            mDNS_StopResolveService(&mDNSStorage, &g_pending[i].query);
    }
    memset(g_pending, 0, sizeof(g_pending));
    for (i = 0; i < DANTE_MDNS_MAX_PENDING; i++)
        g_pending[i].result_index = -1;
    (void)mDNS_StopQuery(&mDNSStorage, &question);

    out->count = 0;
    for (i = 0; i < g_result_count; i++) {
        if (!g_results[i].used)
            continue;
        if (out->count >= DANTE_MDNS_MAX_SERVICES)
            break;
        out->services[out->count++] = g_results[i].svc;
    }
    out->supported = 1;
    pthread_mutex_unlock(&g_bridge_mutex);
    return 0;
}

const char *dante_mdns_bridge_info(void)
{
    return "mDNSResponder 379.27.1 core embedded (mDNSCore + mDNSPosix, istanza persistente)";
}
