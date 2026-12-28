#pragma once

/*
 * Bridge C verso il core embedded di mDNSResponder (379.27.1).
 *
 * Il core viene compilato staticamente da sorgenti upstream (mDNSCore + mDNSPosix)
 * e usa una singola istanza persistente per processo. La funzione esegue un browse
 * DNS-SD reale (query PTR multicast) e risolve ogni istanza trovata con query
 * SRV/TXT/A sullo stesso core, senza demone esterno e senza Avahi.
 */

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DANTE_MDNS_MAX_SERVICES 64
#define DANTE_MDNS_MAX_INSTANCE_NAME 256
#define DANTE_MDNS_MAX_SERVICE_TYPE 256
#define DANTE_MDNS_MAX_HOST_NAME 256
#define DANTE_MDNS_MAX_INTERFACE_NAME 64
#define DANTE_MDNS_MAX_TXT_BYTES 2048
#define DANTE_MDNS_ERROR_LEN 256

typedef struct dante_mdns_service {
    char instance_name[DANTE_MDNS_MAX_INSTANCE_NAME];
    char service[DANTE_MDNS_MAX_SERVICE_TYPE];
    char host[DANTE_MDNS_MAX_HOST_NAME];
    char ipv4[16];
    unsigned short port;
    char interface_name[DANTE_MDNS_MAX_INTERFACE_NAME];
    /* TXT rdata grezzo: sequenza di voci <len><bytes> come da RFC 6763. */
    unsigned char txt[DANTE_MDNS_MAX_TXT_BYTES];
    unsigned int txt_len;
} dante_mdns_service;

typedef struct dante_mdns_browse_result {
    int supported;       /* 1 se il core embedded e' stato inizializzato e il browse eseguito */
    int init_status;     /* mStatus restituito da mDNS_Init */
    unsigned int count;  /* numero di servizi risolti in services[] */
    char error[DANTE_MDNS_ERROR_LEN];
    dante_mdns_service services[DANTE_MDNS_MAX_SERVICES];
} dante_mdns_browse_result;

/*
 * Esegue browse + resolve DNS-SD per regtype (es. "_netaudio-arc._udp") nel dominio
 * "local." restando in ascolto fino a timeout_ms. Restituisce 0 in caso di successo
 * (out->supported == 1), -1 in caso di errore (out->error valorizzato).
 */
int dante_mdns_browse(const char *regtype, int timeout_ms, dante_mdns_browse_result *out);

/* Descrizione del backend embedded (stringa statica). */
const char *dante_mdns_bridge_info(void);

#ifdef __cplusplus
}
#endif
