# Replay locale ADS-B

Il Paper Mono registra finestre da 256 campioni RSSI durante **RSSI 5 MIN**.
Copia localmente il file **`<sessione>-<acquisizione>.rssi`** e, se
disponibili, i file **`<sessione>.csv`** e **`<sessione>.log`** nella stessa
cartella. Il CSV riporta i frame accettati sul Paper Mono; il LOG riporta i
contatori della sessione intera, non soltanto dei cinque minuti RAW.

Da MonoMesh su Linux, con Python 3 e un compilatore C (es. GCC):

```sh
python3 tools/adsb/replay.py /percorso/abc123de-1234adfe.rssi
python3 tools/adsb/replay.py /percorso/abc123de-1234adfe.rssi --json risultato.json
```

Per una prova rapida usa `--mode queued`; `--mode all` analizza tutte le finestre
salvate. Il decoder e i modelli sono compilati dal codice locale in una directory
temporanea. Non vengono installate dipendenze né inviati dati in rete. Il JSON
è facoltativo, può contenere identificativi ICAO e byte integrali dei messaggi e
non sovrascrive un file esistente. `--csv` e `--log` permettono di scegliere
esplicitamente i file compagni.

## Come leggere i risultati

- **In comune** significa stesso ID di cattura e stessi byte, con CRC verificato
  separatamente nel lettore. Due trasmissioni con gli stessi byte ma identificativi
  di cattura diversi restano due frame.
- **Senza riscontro nel CSV live** sono candidati prodotti dal decoder sul PC
  ma assenti dal CSV salvato. Se il CSV manca, è parziale o ha perso scritture,
  non è possibile concludere che la scheda non li avesse decodificati.
- Un risultato con disposizione **filtered** o **queue_full** identifica un
  campione che non è entrato nel decoder sulla scheda. Un risultato **queued**
  senza riscontro può dipendere dalle riprove differite, dai ritardi o dal log.
- **Solo live** riguarda finestre effettivamente riprodotte; finestre non scritte,
  non registrate durante RAW oppure escluse dal passaggio sono riportate a parte.
- Il PC riusa il decoder del firmware, ma completa le riprove fra i campioni e
  non imita le scadenze o l’ordine esatto delle code dell’ESP. Il passaggio **all**
  cambia anche quali finestre entrano nella storia del decoder. Più lavoro sul PC
  non corregge i segnali che non hanno mai innescato l’SX1262; un CRC valido non è
  da solo una conferma esterna. Non vengono allargate le correzioni dei bit.
- L’ora locale non va confusa con i tempi di cattura: `capture_ms`
  è uptime. Se `start_epoch` non è zero, UTC approssimativo =
  `start_epoch + (capture_ms - session_ms)/1000`.
- Anche un file interrotto può essere utile: il tool riporta footer assente,
  righe illeggibili, buchi e duplicati. Blocchi con due registrazioni discordanti
  vengono esclusi. Le perdite di salvataggio RSSI non sono perdite RF misurate.

## Test

```sh
python3 -B -m unittest discover -s tools/adsb
```

`fixture-871.tsv` è il campione a 1090 MHz da [antirez/sx1262-adsb](https://github.com/antirez/sx1262-adsb/blob/3c1c6f36d9482191e26dd9fd949fda4327ce9b5a/docs/1090-block-871.tsv),
rilasciato con la licenza MIT. È una trasmissione di banco, non una registrazione
locale di Andrea.
