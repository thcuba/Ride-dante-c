# Third-party notices — driver WDM (`src/wdm`)

Il driver kernel `dante_vsc_wdm.sys` e' un'opera derivata dal campione Microsoft
**SysVAD** (`audio/sysvad` del repository `microsoft/Windows-driver-samples`),
distribuito sotto **Microsoft Public License (MS-PL)**. La copia completa della
licenza e' in [`LICENSE-MS-PL.txt`](LICENSE-MS-PL.txt).

- Fonte: <https://github.com/microsoft/Windows-driver-samples/tree/main/audio/sysvad>
- Commit usato come base: `bc620750290b6bd463a8168ade5e54255ab9cac7`
- Copyright: Microsoft Corporation (gli header di copyright originali restano nei file).

## Cosa e' stato modificato rispetto a SysVAD

Sono stati importati nel modulo solo i file necessari a un adattatore WaveRT
con un endpoint render (`WaveSpeaker`/`TopologySpeaker`) e uno capture
(`WaveMic`/`TopologyMic`), rimuovendo i percorsi non usati (sideband
Bluetooth/APO, keyword detector, tabelle di formato eccedenti). I file
invariati conservano il testo originale; le modifiche principali sono:

| File | Modifica |
| --- | --- |
| `dante_transport.h`, `dante_transport.cpp` | **Nuovi.** Trasporto RTP/UDP in kernel via WSK (`netio.sys`): socket datagram, thread di invio, callback di ricezione, ring buffer, codec L16/L24, configurazione da registro. Sostituisce il generatore di tono in capture e il salvataggio su disco in render. |
| `adapter.cpp`, `sysvad.h` | Inizializzazione/chiusura globale del trasporto; rimosso il codice di esempio non usato. |
| `EndpointsCommon/minwavertstream.cpp/.h` | Creazione/distruzione del trasporto per flusso, start/stop, riempimento capture in `WriteBytes`, invio render in `ReadBytes`. Rimossa la generazione del tono. |
| `EndpointsCommon/minwavert.cpp` | Adattato il miniport ai soli percorsi usati. |
| `EndpointsCommon/MiniportAudioEngineNode.cpp`, `MiniportStreamAudioEngineNode.cpp` | Rimossi il tono di default e la protezione loopback dell'esempio (ora stub che ritorna `STATUS_SUCCESS`). |
| `common.cpp`, `TabletAudioSample/minipairs.h` | Ridotti i descrittori di formato e i device ai soli endpoint render/capture. |
| `TabletAudioSample/TabletAudioSample.rc` | Ri-brandizzato (`dante_vsc_wdm.sys`); copyright Microsoft originale mantenuto. |
| `dante_vsc_wdm.inf` | Derivato dall'INF SysVAD, adattato a `ROOT\DanteVirtualSoundcard`, nome servizio/file `DanteVSC`/`dante_vsc_wdm.sys`. |

## Obblighi MS-PL

MS-PL (sezione 3) richiede di mantenere le note di copyright, brevetto e
attribuzione presenti nel software originale e di includere una copia completa
della licenza in caso di distribuzione del sorgente; i file oggetto/binari
derivati devono essere distribuiti sotto una licenza compatibile con MS-PL.
MS-PL non concede licenze su nomi, loghi o marchi Microsoft/Audinate.

## Altro

- Il driver non include codice di `teodly/inferno` (licenza copyleft) ne' di
  `bondagit/aes67-linux-daemon` (GPL): sono stati usati solo come riferimento
  concettuale per RTP L16/L24. Il codec e il packetizer del modulo sono scritti
  ex novo e condividono il contratto con `src/core/audio_core.cpp`.
- Il core audio user-mode, la DLL ASIO e i test in `src/core`, `src/asio`,
  `include` e `tests` non derivano da codice di terze parti.
