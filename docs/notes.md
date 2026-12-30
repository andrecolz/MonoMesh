# Note e tastiere BLE

Apri **NOTE** dal menu delle applicazioni. Scorri verso l’alto dal bordo inferiore per aprire il menu app o verso il basso dal bordo superiore per il menu rapido. La barra di navigazione e la maniglia seguono le impostazioni di sistema. La rotazione usa tre letture concordi del BMI270. Durante la rotazione il cursore rimane sullo stesso offset UTF-8. La rotazione automatica vale per tutte le app e per entrambi i menu. In Settings → System → Auto-rotate puoi disattivarla per fissare lo schermo in verticale. In Mic il segno sul bordo indica sempre la posizione del pulsante fisico Btn Down. In orizzontale il menu delle app usa tre colonne e il menu rapido una riga.

In entrambi gli orientamenti orizzontali, un clic breve su Btn Up passa alla pagina successiva e su Btn Down torna alla precedente. Le pressioni prolungate e la funzione di registrazione di Btn Down in Mic rimangono invariate.

Nel menu app le frecce aggiornano solo le due caselle interessate. Nelle liste di nodi, chat, registrazioni e sveglie si aggiornano solo le strisce del cursore quando la pagina resta la stessa.

## Comandi

| Azione | Tastiera | Touch |
| --- | --- | --- |
| Crea | Spazio nella lista | + |
| Apri | Frecce e Invio | Titolo |
| Elimina | Canc nella lista, poi Invio | Cestino e conferma |
| Alterna titolo e corpo | Tab | Tocca il campo |
| Seleziona | Shift con frecce, Home, End o cambio pagina. Ctrl+A seleziona il campo | Trascina nel corpo e rilascia dopo almeno 600 ms |
| Cambia pagina | Page Up e Page Down | Scorri rapidamente |
| Salva ed esci | Esc | Exit oppure scorri verso il centro da un bordo laterale |
| Salva senza uscire | Ctrl+S | Automatico |
| Dimensione | Ctrl con + o −, anche dal tastierino numerico, su quattro livelli | A+ o A− |
| Copia, taglia, incolla | Ctrl+C, Ctrl+X, Ctrl+V | |
| Parola precedente o successiva | Ctrl+← o Ctrl+→, con Shift per selezionare | |
| Simboli | Layout italiano, AltGr e operatori del tastierino | SYM e ABC |

Con una tastiera BLE connessa, i comandi touch di Note scompaiono e lo spazio viene riassegnato al documento. Senza tastiera BLE, **Keyboard** apre o chiude la tastiera touch. Usa Shift per punteggiatura e maiuscole, àèì per gli accenti, A+ e A− per la dimensione del testo. Se il salvataggio fallisce, annulla l'uscita e riprova dopo aver ripristinato la scheda. Scarta abbandona le modifiche rimaste in RAM.

Gli appunti rimangono in RAM tra note durante la sessione. Incollando nel titolo, i ritorni a capo diventano spazi. Lo spazio digitato dopo l’ultima cella di una riga viene conservato nel file e assorbito visivamente dal ritorno a capo.

## Tastiera di sistema

- Windows o Super apre e chiude il menu app. Usa frecce o Tab per scegliere, Invio per aprire ed Esc per chiudere. Completa o chiudi prima eventuali finestre di immissione o conferma.
- Usa i tasti luminosità HID Consumer Control, con Fn se richiesto dalla tastiera. F1 e F2 riducono e aumentano la luminosità di dieci punti. Alcune tastiere gestiscono Fn internamente.
- Nel menu rapido usa Tab o le frecce e poi Invio. Lo spegnimento richiede un tocco.
- Nelle liste di chat, nodi, sveglie e impostazioni usa ↑ e ↓, Invio ed Esc. Pagina su e giù cambiano pagina. In una conversazione inizia a scrivere o premi Invio per comporre. Nel campo di testo Invio conferma o invia. Esc annulla.
- Nei campi di sistema usa frecce, Home, End, Ctrl+frecce, Backspace e Canc. Nella selezione dell’ora ↑ e ↓ regolano le ore, ← e → i minuti. Nella data regolano giorno e mese, Shift con ← e → cambia l’anno.
- La mappa usa le frecce per spostarsi e + e − per lo zoom. La calcolatrice accetta cifre, operatori e Invio. In ADS-B Invio aggiorna la pagina. Alcune azioni e conferme restano touch.

### Tastiera nelle altre app

- In **Settings → System → Bottom bar**, l’opzione **Hide with keyboard** è attiva per impostazione predefinita. Nasconde la barra mentre la tastiera è collegata. Spegnendo Bottom bar puoi configurare **App drawer handle**. Lo swipe dal basso resta disponibile.
- In una schermata a due colonne usa ← e → per cambiare colonna. Per regolare i valori con pulsanti − e + in orizzontale usa Ctrl con ← e →. Nelle liste, ↓ sull’ultima voce passa alla prima della pagina successiva e ↑ sulla prima torna all’ultima della pagina precedente.
- In **Note** e **Mic** il cestino a destra scompare quando colleghi la tastiera. Il nome occupa tutta la riga. Usa Canc per richiedere l’eliminazione.
- In **Sveglie**, seleziona una sveglia con le frecce e premi **T** per attivarla o disattivarla. Invio apre la modifica, Spazio crea una sveglia.
- In **Firmware update**, Invio esegue l’azione visibile. Per installare un aggiornamento serve anche la conferma sul touchscreen.
- In **Mic**, Spazio avvia o ferma la registrazione. Canc apre la finestra di eliminazione con Cancel selezionato. Usa ←, → o Tab e poi Invio. Esc annulla.
- In **Chat**, scrivi direttamente con la tastiera BLE. Compare solo il campo di composizione. Il campo mostra 36 caratteri in verticale o 63 in orizzontale, oltre al cursore, e scorre quando il testo è più lungo. Invio invia il testo ed Esc annulla. Il limite di 222 byte si applica al testo UTF-8, quindi le lettere accentate italiane occupano due byte ciascuna.

## microSD

Ogni file `/monomesh/notes/<id>.txt` contiene titolo, LF e corpo UTF-8. L'ID casuale a 64 bit rimane invariato se cambia il titolo. I limiti sono 240 byte per il titolo e 128 KiB per il corpo. Mantieni i nomi originali e i fine riga LF. Evita modifiche sul computer mentre la nota è aperta.

Il file facoltativo con estensione .pos conserva le posizioni UTF-8 e il campo attivo al salvataggio e all’uscita. I dati di posizione vengono ignorati se il testo è cambiato sul PC o gli offset non sono validi.

Il task di scrittura riceve una copia dopo 1,1 secondi di inattività o 6 secondi di modifiche continue. Controlla la versione precedente, scrive il file .tmp, sincronizza, chiude e rilegge prima della sostituzione. Se manca memoria per avviare il task, la scrittura avviene sul thread dell’interfaccia. In caso di errore il firmware ripete una volta la transazione con gli stessi controlli. La versione precedente resta in .bak e viene ripristinata all'apertura della lista se manca il .txt. Un'interruzione può perdere il testo successivo all'ultimo salvataggio completato. Un guasto fisico o la corruzione del filesystem richiedono un backup esterno.

## Bluetooth

In Settings → Bluetooth attiva Bluetooth LE e premi SCAN. Dopo sei secondi la lista mostra fino a 24 dispositivi BLE più il profilo salvato. Usa le frecce o scorri verticalmente per cambiare pagina. I beacon non sono selezionabili. L’icona a sinistra identifica una tastiera riconosciuta dall’annuncio o durante una connessione precedente.

Tocca un dispositivo per collegarlo. Conferma la richiesta sul dispositivo remoto oppure, se compare un PIN, digitalo sulla tastiera e premi Invio. Il client richiede un collegamento cifrato con associazione permanente e individua i servizi GATT. Il profilo applicativo supportato è HID per tastiera. Il Paper ricorda un solo dispositivo alla volta. Un nuovo collegamento riuscito sostituisce quello salvato. DISCONNECT sospende la riconnessione, RECONNECT la avvia manualmente, FORGET rimuove il profilo. Auto-reconnect controlla i tentativi automatici dopo l’accensione o la perdita del segnale.

Se entrambi i dispositivi mostrano un codice, premi MATCH solo se i numeri coincidono. In caso di errore di autenticazione 0x50 i tentativi automatici si fermano. Se durante la riconnessione automatica viene richiesto un nuovo confronto numerico, il Paper lo rifiuta (0x59). Lo stack può quindi eliminare la chiave locale mentre il PC conserva la propria. Verifica che il dispositivo remoto sia disponibile e usa PAIR AGAIN per riprovare con il profilo salvato.

Il servizio di sistema consegna gli eventi HID a ViewBase::onKey sul loop principale, quando la vista è in primo piano. Il layout italiano è disponibile tramite Keyboard::Key::italian(). Il client usa il protocollo Report, una mappa fino a 512 byte e i descrittori Report Reference. Profili proprietari e dispositivi che ruotano indirizzo senza risoluzione da parte dello stack possono richiedere intervento manuale.

## Collaudo

Compila con `pio run -e m5paper-mono`. Il comando in testa a `tools/tests/test_notes.cpp` esegue i test nativi e i benchmark su Linux. Sul Paper il log Notes riporta tempo di apertura, heap libero, PSRAM libera e ogni 16 aggiornamenti la media tra la ricezione del primo input del gruppo e il primo controllo con pannello libero. Questa misura esclude il trasporto prima della notifica BLE. Per misurare la latenza ottica riprendi tasto e display nello stesso video.

Verifica sulla scheda una nota lunga con accenti, selezione, rotazioni e cambi di dimensione. Controlla il ripristino dopo standby e interruzione di alimentazione con dati di prova. Ripeti con scheda assente e piena. Prova la riconnessione dopo la perdita del segnale e dopo lo standby, poi controlla messaggi LoRa in ingresso e uscita, Wi-Fi, sveglie, mappa, microfono e ADS-B.
