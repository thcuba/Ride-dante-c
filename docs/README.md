# Documentazione di Dante Control Linux

Questa cartella raccoglie tutta la documentazione estesa del progetto. Il [README principale](../README.md) resta volutamente snello: panoramica, avvio rapido e indice.

## Indice dei documenti

| Documento | Contenuto |
| --- | --- |
| [PROTOCOL_LAYOUTS.md](PROTOCOL_LAYOUTS.md) | Layout ARC/ConMon, profili di protocollo, fallback, dialetto nativo Audinate, parser implementati e affidabilita del controller |
| [INSTALLATION.md](INSTALLATION.md) | Requisiti, avvio e build, installazione automatica Linux, Docker, installer Windows e workflow GitHub Actions |
| [CI_WORKFLOWS.md](CI_WORKFLOWS.md) | Dettaglio dei workflow di CI, build e release e di Dependabot |
| [UPDATES.md](UPDATES.md) | Aggiornamento in-app (pulsante **Aggiorna**), verifica SHA-256, installazione e log |
| [API.md](API.md) | API HTTP del backend (`server.ts`) e riferimenti all'API della scheda virtuale |
| [SECURITY.md](SECURITY.md) | Modello di validazione, allowlist opcode ARC, destinazioni di rete ammesse, esecuzione comandi |
| [PROJECT_STRUCTURE.md](PROJECT_STRUCTURE.md) | Mappa del repository file per file |
| [VIRTUAL_SOUNDCARD.md](VIRTUAL_SOUNDCARD.md) | Scheda virtuale AES67 standalone: RTP, SAP/SDP, bridge ARC/ConMon, integrazione Linux |
| [CPP_BACKEND.md](CPP_BACKEND.md) | Backend C++20 Activator, 10 moduli nativi pinned, comandi di build |
| [CREDITS.md](CREDITS.md) | Crediti e provenienza delle idee esterne, licenze, limiti dichiarati e idee non ancora portate |

## Documentazione di modulo

Oltre a questa cartella, i moduli mantengono la propria documentazione dedicata:

- Backend C++20: [`cpp/README.md`](../cpp/README.md) e [`cpp/THIRD_PARTY_NOTICES.md`](../cpp/THIRD_PARTY_NOTICES.md)
- Scheda virtuale AES67: [`packages/virtual-soundcard/README.md`](../packages/virtual-soundcard/README.md)
- Modulo esterno Windows ASIO 2.3 + WDM/PortCls (sperimentale): [`drivers/windows-dante-vsc/README.md`](../drivers/windows-dante-vsc/README.md) e [`ARCHITETTURA.md`](../drivers/windows-dante-vsc/docs/ARCHITETTURA.md)

## Nota sugli argomenti

- Le idee e gli aspetti tecnici derivati da [NetAudio](CREDITS.md) sono descritti in [CREDITS.md](CREDITS.md) e [PROTOCOL_LAYOUTS.md](PROTOCOL_LAYOUTS.md).
- Il modulo `src/utils/netaudioProtocol.ts` e una libreria pura di decodifica/validazione/pianificazione: **non invia comandi nativi all'hardware** e non sostituisce il dialetto di loopback locale tra controller e scheda virtuale.
