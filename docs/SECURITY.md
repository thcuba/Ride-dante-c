# Sicurezza e validazione

- Nessun inoltro UDP arbitrario: il server applica una strict allowlist di opcode ARC e valida ogni parametro (nomi dispositivo RFC, etichette canale senza `@`, sample rate, encoding, latenze, PIN a 4 cifre, porte `1024-65535`).
- Destinazioni di rete ammesse:
  - **Dante ARC / ConMon unicast:** LAN privata RFC1918 (`10.x`, `172.16-31.x`, `192.168.x`), link-local Dante (`169.254.x.x` escluso `169.254.169.254`) e loopback (`127.0.0.1`).
  - **AES67 / Dante multicast:** solo `239.x.x.x`.
  - IP pubblici, `0.0.0.0`, indirizzi broadcast e endpoint di cloud metadata sono rifiutati con `HTTP 400`.
- Nessuna esecuzione di comandi tramite stringa di shell: gli strumenti di sistema sono invocati solo con `execFile` e argomenti fissi/sanitizzati.
- Gli endpoint di aggiornamento accettano installazioni solo da loopback e verificano URL ufficiali e digest SHA-256 (vedi [UPDATES.md](UPDATES.md)).

## Helper di protocollo

`src/utils/netaudioProtocol.ts` e un modulo puro di decodifica, validazione e pianificazione: non esegue I/O, non apre socket e non invia comandi ai dispositivi. I parser rifiutano input malformati (lunghezze incoerenti, puntatori fuori range, identificativi duplicati o nulli, capacita che cambiano durante la paginazione) restituendo `null` o codici di errore espliciti; `FlowInventory` non modifica lo stato quando una pagina viene rifiutata. Per i dettagli vedi [PROTOCOL_LAYOUTS.md](PROTOCOL_LAYOUTS.md).
