# SQRT sampler

## Download

Gli zip pronti da installare (macOS universale Intel + Apple Silicon, Windows 64 bit) sono nella pagina
**Releases** di questa repo. Ogni push su `main` ricompila tutto (tab **Actions**); per una nuova release basta
creare un tag `vX.Y.Z` (es. `git tag v1.0.0 && git push --tags`). Istruzioni di installazione nel file LEGGIMI dentro lo zip.


Campionatore in stile Amiga per JUCE (AU / VST3 / Standalone). L'obiettivo principale è far girare dentro un plugin
un'emulazione il più possibile fedele del chip audio **Paula** (Amiga 500 / 1200), con funzioni nuove costruite
"sopra" il chip, cioè usando gli stessi mezzi che avrebbe avuto un programma Amiga: registri, DMA, interrupt audio,
Copper e un mixer software in chip RAM.

L'interfaccia è in stile Macintosh classico a 1 bit (bianco e nero, font Chicago), come Sqrt machine: vedi
la sezione 6.

**Versione 0.8**: in Chop il **doppio clic** sull'onda aggiunge un chop e il doppio clic su una linea lo elimina
(in Auto, Regular e Manual); sotto i pannelli c'è **GENERATE**, un sequencer di chop a passi che si apre e si chiude
(chiuso di default), si accende e si spegne, genera la sequenza dai chop con una **TEMPERATURE** (quanto è caotica),
randomizza pitch, stretch e reverse per ogni passo, e poi si può modificare a mano. Vedi "Generate" nella sezione 4.

**Versione 0.7**: la modalità *Trigger* si chiama **Chop**; ogni chop ha un inizio e una **fine (END)** trascinabili
(anche in Auto); 1 voce di default; il campione iniziale è un **break di batteria** sintetizzato; caricamenti e
modifiche dei chop arrivano all'undo della DAW (in Live, cmd Z dopo aver sostituito il plugin riporta l'ultima
configurazione, non il campione iniziale); il tasto REVERSE sopra la waveform è stato tolto (resta nel pannello Play).

```
file audio ──► "campionatore Amiga": frequenza = periodo Paula (12 scelte), filtro d'ingresso, 8 bit PCM, bit reduction
                         │  chip RAM (2 MB) con il campione a 8 bit con segno
MIDI ──► "CPU": tick 50 Hz (volume 0..64, periodi ProTracker), Copper (volume per riga video),
         interrupt audio per blocco DMA (loop, slice, segmenti di stretch, buffer dei grani)
                         │  AUDxLC / AUDxLEN / AUDxPER / AUDxVOL
                Paula: 4 canali, macchina a stati del DMA a tempo di colour clock,
                slot DMA per riga, volume PWM, hold di ordine zero (minBLEP)
                         │  per voce: filtro passa-basso stile Akai S950
                mix mono: (sinistra + destra) / 2, come l'uscita RF / composita dell'Amiga
                         │
                stadio d'uscita A500 / A1200: RC passa-basso, filtro "LED", RC passa-alto  ──► out
```

## Struttura

| cartella | contenuto |
|---|---|
| `src/amiga_tables.h` | clock PAL/NTSC, colour clock per riga, slot DMA, limiti dei periodi, tabella dei periodi di ProTracker (16 finetune × 36 note) |
| `src/blep.*` | tabella minBLEP polifase (sinc finestrata → fase minima via cepstrum → gradino) |
| `src/paula.*` | `PaulaChannel` (un canale: registri, DMA, interrupt, PWM) e `AmigaOutputStage` (filtri analogici) |
| `src/amiga_sample.*` | conversione di un file qualsiasi in un campione Amiga a 8 bit, calcolo delle slice |
| `src/s950_filter.h` | filtro per voce stile S950 |
| `src/sampler_engine.*` | il "replayer": voci, tick, envelope, pitch, modalità Normal/Chop, time stretch Hard/Smooth/Grain, mix |
| `src/chop_sequencer.*` | GENERATE: generazione della sequenza (temperature, pitch, stretch, reverse) e sequencer a tempo con la posizione dell'host |
| `plugin/` | wrapper JUCE: parametri e stato (`PluginProcessor`), editor (`PluginEditor`), widget 1 bit (`RetroWidgets`), waveform (`WaveformView`), pannello GENERATE e griglia dei passi (`GenerateView`) |
| `resources/` | font ChicagoFLF (pubblico dominio) |
| `test/engine_test.cpp` | verifiche numeriche del modello (anche mono, voices, one shot, ping-pong, pulizia dello stretch a bassa velocità, note del sequencer, generazione ed eventi di GENERATE) + 5 render dimostrativi in WAV |
| `test/plugin_check.cpp` | prova headless del plugin (audio, stretch live, grani, cursore, chop, inizio ed END dei chop col mouse, undo della DAW, stato, trascinamento di END / LOOP / S, doppio clic che aggiunge ed elimina chop, GENERATE: generazione, trasporto, modifiche nella griglia, undo, snapshot dell'editor) |

Il DSP in `src/` è C++17 puro, senza JUCE: si può testare e riusare da solo.

## 1. Paula: il canale audio a tempo di colour clock

Nella seconda versione il canale è stato riscritto per seguire la **macchina a stati audio** dell'Amiga Hardware
Reference Manual, così come la implementa WinUAE (l'emulatore cycle-exact di riferimento). Il tempo interno non è
più "un campione ogni `periodo`", ma è contato in **colour clock** (CCK, 3 546 895 Hz PAL / 3 579 545 Hz NTSC).

| stato | cosa succede |
|---|---|
| 000 idle | si accende il DMA: richiesta di una parola con ricarica del puntatore da `AUDxLC` |
| 001 prima parola | arriva nello slot DMA del canale: contatore LEN −1, **interrupt audio**, nuova richiesta |
| 101 seconda parola | sovrascrive il registro di holding: **la prima parola dopo l'avvio del DMA non suona mai**. Parte l'uscita, riparte il contatore PWM del volume |
| 010 byte alto | dura `periodo` CCK |
| 011 byte basso | dura `periodo` CCK; alla fine l'holding passa al buffer d'uscita e si chiede la parola successiva |

Comportamenti che ne derivano e che ora sono riprodotti:

- **Slot DMA per riga video**: ogni canale riceve al massimo una parola per riga (227 CCK in PAL, 227.5 in NTSC),
  nel suo slot fisso (orizzontale 0x0F, 0x11, 0x13, 0x15). Una nota parte quindi con 1–2 righe di ritardo
  (64–128 µs), come sul chip.
- **Starvation sotto il periodo ~114**: se il byte basso finisce prima che lo slot abbia consegnato la parola nuova,
  Paula **risuona la parola vecchia**. È per questo che il limite pratico è 113/114: qui il periodo minimo accettato
  è 64 (come i registri reali), e sotto 114 si sente la ripetizione vera, invece di un limite artificiale.
- **Prima parola scartata**: il motore lo compensa come facevano i player (puntatore −1 parola, lunghezza +1), così il
  campione suona intero; ma un `AUDxLEN` scritto "a mano" si comporta come sul chip.
- **Doppio buffer di `AUDxLC`/`AUDxLEN`**: i registri vengono ricaricati quando il contatore LEN si esaurisce; in quel
  momento scatta l'interrupt e la CPU scrive il blocco *successivo*. Loop, campioni oltre 128 KB (catene di blocchi
  da 65535 parole), slice, segmenti di stretch e buffer dei grani usano tutti questo meccanismo.
- **Periodo** letto a ogni campione: un `AUDxPER` nuovo vale dal campione successivo.
- **Volume in PWM, come l'hardware**: in ogni finestra di 64 CCK il DAC emette il campione finché il contatore a 6 bit
  è sotto `AUDxVOL`, poi 0. **Ogni fronte del PWM viene generato** (portante a ~55 kHz, poi band-limitata), e il
  contatore riparte all'inizio dell'uscita. La media misurata a volume 21/64 è 0.2563, esattamente 21/64 × ampiezza.
- **DMA spento**: il canale finisce la parola che sta suonando, poi va in idle e il DAC **tiene l'ultimo valore**.
  Riaccendere il DMA durante la riproduzione riparte dalla parola corrente, come sul chip.
- **Hold di ordine zero, nessuna interpolazione**: ogni byte resta fermo per esattamente `periodo` CCK. È da qui che
  viene il suono Amiga: le immagini della frequenza di campionamento cadono dentro la banda udibile.

### minBLEP invece di "tenere il campione" alla frequenza dell'host

Ogni gradino (cambio di campione e ogni fronte del PWM) viene messo nel suo istante esatto, a frazioni di campione
dell'host, con un gradino a banda limitata a fase minima (16 zero-crossing, 64× sovracampionato). Il risultato è la
scala analogica vera, tagliata solo sopra la Nyquist dell'host, con latenza zero.

Verifiche in `engine_test`:

| prova | risultato | atteso |
|---|---|---|
| frequenza di una nota al periodo 428, ciclo di 32 byte | 258.977 Hz | 258.973 Hz |
| immagine ZOH a 15 538 Hz | −23.53 dB | −23.52 dB |
| immagine ZOH a 17 610 Hz | −24.61 dB | −24.61 dB |
| immagine che si ripiegherebbe a 15.9 kHz | −118.2 dB | (−29.8 dB senza band-limiting) |
| volume PWM 21/64, media | 0.2563 | 0.2563 |
| parole ripetute in 0.1 s: periodo 114 / 113 / 100 | 0 / 7 / 211 | 0 / >0 / molte |
| A500 + LED a 1 kHz e 3.09 kHz | −0.39 / −5.28 dB | −0.39 / −5.33 dB (circuito) |

### Ottimizzazione

Generare ogni fronte del PWM costava caro (sulla macchina Linux il primo prototipo saliva a ~2.6% di un core). La tabella minBLEP è stata
riorganizzata in fasi contigue con interpolazione lineare fra due fasi, così l'aggiunta di un gradino è un ciclo
vettorizzabile; il DSP è compilato con `-O3`. Il rendering procede a eventi (fine campione, slot DMA, fronte PWM),
senza lavoro per i CCK in cui non succede niente. Risultato per 4 canali attivi con PWM, filtro S950 e stadio d'uscita (render dimostrativi di `engine_test`):
**0.7–0.85% di un core** sulla macchina Linux di sviluppo (versione 0.4), **0.85–1.6%** sul MacBook Pro (Intel i7-9750H, versione 0.3).

## 2. Lo stadio d'uscita A500 / A1200

Valori presi dagli schemi (A500 rev 6A, A1200 rev 1D4), gli stessi usati da pt2-clone:

| stadio | A500 | A1200 |
|---|---|---|
| RC passa-basso fisso | 360 Ω, 0.1 µF → 4421 Hz | 680 Ω, 6800 pF → 34.4 kHz |
| filtro "LED" Sallen-Key 2 poli | R1=R2=10 kΩ, C1=6800 pF, C2=3900 pF → 3090.5 Hz, Q 0.660 | uguale |
| RC passa-alto | 1390 Ω, 22.33 µF → 5.13 Hz | 1360 Ω, 22 µF → 5.32 Hz |

Gli RC usano l'invarianza dell'impulso (costante di tempo esatta), il Sallen-Key la bilineare con pre-warping.
Il **LED** si commuta dal vivo: il filtro continua a girare e si sceglie l'uscita, come il JFET dell'hardware.
Sull'A1200 il passa-basso a 34.4 kHz viene applicato solo quando l'host gira a 88.2 kHz o più.

## 3. Il campione: frequenza, bit e codec

La conversione avviene dove avveniva su Amiga, cioè **sul campione in memoria**, prima di Paula.

- **Solo PCM a 8 bit con segno** (il codec Fibonacci è stato tolto).
- **Sampling rate** (*RATE Hz*, un riquadro numerico come BITS e ROOT): 12 scelte, ognuna è una nota di ProTracker,
  quindi un periodo Paula intero (frequenza = clock PAL / periodo). Cambiarla mentre suona non stona più le note:
  il campione nuovo prende il posto del vecchio alla stessa posizione e la voce passa al periodo della sua nota.

  | nota | Hz | periodo |
  |---|---|---|
  | C-1 | 4 144 | 856 |
  | F-1 | 5 542 | 640 |
  | A-1 | 6 982 | 508 |
  | C-2 | 8 287 | 428 |
  | E-2 | 10 463 | 339 |
  | G-2 | 12 445 | 285 |
  | A-2 | 13 964 | 254 |
  | C-3 | 16 574 | 214 |
  | E-3 | 20 864 | 170 |
  | G-3 | 24 803 | 143 (default) |
  | A-3 | 27 928 | 127 |
  | B-3 | 31 388 | 113 |

  Più alta la frequenza, meno note restano sopra la root prima del B-3 (periodo 113): è lo stesso compromesso di allora.
- **Input filter**: *Clean* (sinc finestrata) o *Raw* (nessun anti-alias, come i campionatori economici su porta parallela).
- **Normalize** sempre attivo (non è più una scelta), poi **Bits** 1..8: troncamento in complemento a due (shift aritmetico del 68000, arrotonda verso −∞).
- Come in ProTracker la prima parola del campione è zero. Lunghezza massima 2 MB − 4 KB (tutta la chip RAM di un A1200
  meno lo spazio per il mixer dei grani). La conversione gira sul thread dei messaggi; il thread audio prende il nuovo
  campione in modo lock-free.

## 4. Modalità di riproduzione

### Normal

Il campione suona dalla posizione **Start** con loop opzionale (**Loop start** / **Loop end**), pitch dalla tabella
di ProTracker.

- **Ping-pong**: il loop va avanti e poi indietro. Paula sa leggere la memoria solo in avanti, quindi il motore
  tiene in chip RAM una **copia rovesciata** del campione e, alla fine del loop, l'interrupt punta il blocco DMA
  successivo sulla copia (dalla fine del loop all'inizio), poi di nuovo sull'originale. Nessun salto: si sente
  l'inversione e basta. Funziona finché il campione occupa al massimo metà della chip RAM (circa 1 MB).
- **Reverse** (pannello Play): la nota suona all'indietro, dalla fine fino a
  Start; con il loop acceso il loop gira all'indietro (con il ping-pong parte dalla fine del loop). Usa la stessa copia
  rovesciata in chip RAM, quindi Paula legge sempre in avanti. Vale dalla nota successiva, anche in Chop (il chop
  all'indietro, dalla sua END al suo inizio) e con lo stretch (il cursore scende invece di salire).

### Gate / One shot (pannello Amp Env, "NOTE")

- **Gate**: la nota suona finché il tasto è premuto, poi parte il release.
- **One shot**: il note off viene ignorato e suona **tutto il campione** (in Normal, da Start alla fine) o **tutto il
  chop** (in Chop, fino alla sua END), poi la voce si spegne da sola. Il loop viene ignorato, altrimenti la nota non finirebbe mai.

### Voices

**Voices** 1..4 sceglie quanti canali di Paula possono usare le note (in Smooth al massimo 2, perché ogni nota usa
una coppia di canali). Il default è **1**: un campionatore monofonico, ogni nota nuova ruba la precedente (come i
chop di un break su un campionatore a pad).

### Chop (ex Trigger)

Il campione viene diviso in chop; la nota *Root key* suona il chop 1, la nota sopra il chop 2 e così via, tutti
alla frequenza di campionamento, spostata solo da **PITCH** (semitoni). Ogni chop è un blocco DMA. Tre modi di dividere
(*CHOP MODE*):

- **Auto**: rilevamento dei colpi su finestre di ~4 ms. Un chop parte dove il segnale supera la **Threshold**
  (in dBFS, regolabile da −60 a 0 dB, disegnata sulla waveform come linea tratteggiata e trascinabile). Il colpo
  conta se il segnale era sceso almeno 6 dB sotto la soglia (inviluppo dei picchi con rilascio di 50 ms, così le note
  basse non si spezzano fra un ciclo e l'altro), oppure se sopra la soglia l'energia fa un salto improvviso
  (*Sensitivity*: più alta, salti più piccoli). Distanza minima 60 ms, massimo 64 chop. Le linee trovate si possono
  poi **trascinare** come in Regular (restano in ordine). Cambiare *Threshold* o *Sensitivity* rifà il rilevamento
  da capo (e toglie i chop aggiunti o eliminati a mano).
- **Regular**: 8, 16 o 32 parti uguali. Le linee di inizio dei chop partono equidistanti ma si possono
  trascinare (restano in ordine); cambiare *Steps* le rimette tutte equidistanti. Le posizioni vengono salvate nel
  progetto.
- **Manual**: marker messi a mano sulla waveform (trascinare sposta, clic destro cancella). I marker vengono salvati
  nel progetto.

**Aggiungere ed eliminare chop** (tutti e tre i modi): **doppio clic sull'onda** aggiunge un chop in quel punto (il
chop che viene diviso passa le sue impostazioni Single a quello nuovo, che viene selezionato); **doppio clic su una
linea** elimina quel chop (resta almeno un chop; in Manual il chop 1 parte sempre dall'inizio del campione). Anche il
clic destro su una linea la elimina. Il doppio clic sopra l'onda (nella fascia dei numeri) mostra di nuovo tutto il
campione.

**Fine del chop (END)**: in tutti e tre i modi un chop finisce di default dove inizia il successivo. Il chop
selezionato (clic sull'onda: fascia tratteggiata sopra e sotto, numero in negativo, *CHOP n* nella riga di stato) ha
la bandierina **END** sopra l'onda, appesa a sinistra della sua linea: trascinandola si accorcia il chop (o lo si
allunga oltre l'inizio del successivo, fino alla fine del campione). Una END spostata è in negativo, con una linea
tratteggiata sull'onda (che si può afferrare anche lì); doppio clic sulla bandierina la riporta al chop successivo.
In Gate la nota si ferma alla END, in One shot suona fino alla END; al contrario parte dalla END e scende fino
all'inizio. Le END vengono salvate nel progetto, separate per Auto, Regular e Manual; cambiare *Steps* azzera quelle di
Regular, una nuova soglia quelle di Auto, un campione nuovo tutte.

**Affect** (pannello Chops, prima di *Chop mode*):

- **Group**: come prima, PITCH, REVERSE, STRETCH, SPEED e LENGTH valgono per tutti i chop.
- **Single**: ogni chop ha i suoi PITCH, REVERSE, STRETCH, SPEED e LENGTH. Un clic su un chop nella waveform lo
  seleziona (*CHOP n (SINGLE)* nella riga di stato) e le manopole mostrano e modificano quel chop; gli altri tengono
  i loro valori. I chop nuovi partono dai valori del gruppo;
  tornando a Group le manopole riprendono i valori del gruppo. Tutto viene salvato nel progetto.

### Generate (sequencer dei chop)

Sotto i pannelli, il triangolo **GENERATE** apre e chiude un pannello (chiuso di default; aperto la finestra diventa
più alta). È un sequencer a passi in stile "acid": una riga di passi, ognuno con le sue corsie, una sequenza che si
genera con un tasto e poi si modifica a mano. Accendendolo (**ON**) il plugin passa in Chop se era in Normal, e il
sequencer suona i chop con la stessa catena di sempre (Paula, envelope, stretch, filtro). Le note MIDI continuano a
funzionare insieme.

**Il tempo**: in una DAW il sequencer segue la posizione dell'host e suona solo con il trasporto in play (al loop o a
un salto riparte dal punto giusto: il passo n cade sul beat n × RATE, la sequenza si ripete ogni STEPS passi). Nello
standalone, o se l'host non dà una posizione, gira da solo al tempo dell'host (120 BPM se non c'è).

**La generazione**: a temperatura 0 la sequenza è il campione così com'era. Il plugin stima quanti beat dura il campione
al tempo corrente (arrotondato a una potenza di 2: il break iniziale a 136 BPM = 16 beat = 4 battute), mette ogni chop
sul passo più vicino al suo inizio e lo tiene finché comincia il successivo: suonata, la sequenza rifà il break.
La **TEMPERATURE** aggiunge caos, sempre a partire da quella base:

- ripetizioni (un chop che riparte sul passo dopo: stutter),
- altri chop al posto di quello giusto: vicini quando è bassa, uno qualsiasi quando è alta,
- pause, e colpi in più al posto delle pause.

Poi, per ogni passo che suona: **PITCH** è la probabilità di un altro pitch, entro **RANGE** semitoni (prima ottave,
quinte e quarte, poi intervalli più piccoli); **STRETCH** la probabilità che quel passo suoni in time stretch, alla
velocità **SPEED** (0.50x di default: con il modo e la length del pannello Time Stretch); **REVERSE** la probabilità
che suoni al contrario. **GATE** è quanto dura la nota rispetto al passo (1 = fino al passo successivo).

Le scelte casuali sono fisse per ogni passo e ogni parametro: alzare la temperatura aggiunge cambiamenti senza
rimescolare quelli che c'erano, e girare PITCH non cambia i chop. Il tasto **GENERATE** pesca una sequenza nuova (un
nuovo seme). Finché la sequenza non è stata toccata, cambiare un parametro, i chop o il tempo la rigenera subito.

**Modificare la sequenza** (griglia, una colonna per passo; il passo che suona è in negativo):

- **CHOP**: clic = suona / tieni (il chop prima continua, una linea) / pausa; trascinare in su e in giù (o la rotella)
  sceglie il chop.
- **PITCH**: trascinare in su e in giù (semitoni, −24..+24), doppio clic = 0.
- **STRETCH** e **REVERSE**: clic, oppure trascinare per accendere o spegnere più passi di fila.

Una sequenza modificata ("(edited)" nella riga sopra il pannello) resta com'è finché non si preme GENERATE; ogni
modifica va nell'undo della DAW, e la sequenza viene salvata nel progetto. Aggiungere o eliminare un chop sposta i
numeri dei chop nella sequenza modificata.

## 5. Time stretching attivabile dal vivo

Il time stretch è fatto **con i mezzi di Paula**: l'interrupt audio sceglie il blocco DMA successivo da una "testina"
(il **cursore**) che avanza alla velocità **Speed** (**0x** = fermo, **1x** = velocità originale), mentre l'altezza
resta quella del periodo. Acceso o spento dal vivo con *Stretch on*: accendendo il DMA riparte dalla posizione che sta
suonando, spegnendo il blocco successivo riprende in modo contiguo.

- **Hard (4 voci)**: segmenti DMA tagliati netti, nessuna dissolvenza, il suono dei tracker (offset 9xx). Fa clic ai
  bordi, ed è voluto.
- **Smooth (2 voci)**: ogni voce usa una **coppia di canali** (0+3, 1+2) con segmenti
  sfalsati di mezzo segmento, e dissolvenze scritte nei registri di volume una volta per riga video (15 625 Hz), come
  farebbe il Copper. Volume quantizzato a 64 livelli.
- **Grain (4 voci)**: nuova. Ogni voce suona su un canale un **buffer in chip RAM riempito da un mixer software**, come
  i player Amiga che superavano i 4 canali: a ogni interrupt la "CPU" riempie l'altra metà di un doppio buffer di 128
  byte sommando fino a 16 grani (campione a 8 bit × finestra Hann a 6 bit, somma intera, divisione intera che
  arrotonda verso −∞, clip a 8 bit). Il buffer suona al periodo della nota, quindi il pitch resta quello di Paula.
  Parametri: **Grains** (1..16 grani sovrapposti), **Grain / segment length** (5..500 ms, default 24 ms), **Spray**
  (0..2000 ms di posizione casuale attorno al cursore), **Cursor direction** (avanti, indietro, ping-pong).

### Artefatti a bassa velocità (corretti nella quarta versione)

A speed bassa ogni giunta fra un blocco DMA e il successivo cadeva in un punto qualsiasi della forma d'onda: a 0.1x o
0x lo stesso pezzetto viene ripetuto decine di volte al secondo e ogni salto di fase diventava un "brrr" ronzante.
Adesso la "CPU" fa quello che faceva un musicista con i loop point: **sceglie la giunta a orecchio per ogni blocco**.
All'interrupt, prima di scrivere `AUDxLC`, cerca intorno alla posizione del cursore (entro mezzo segmento, massimo
10 ms) il punto in cui il campione assomiglia di più a quello che sta suonando (correlazione normalizzata):

- **Hard**: il blocco nuovo parte dove la forma d'onda continua quella appena finita;
- **Smooth**: il segmento che entra in dissolvenza viene allineato a quello che sta uscendo sull'altro canale della
  coppia (il motore tiene un calendario dei blocchi DMA per sapere che cosa suona in quel momento);
- **Grain**: ogni grano nuovo viene allineato al grano più forte che sta suonando.

Misura su un tono armonico stabile (rapporto armoniche / rumore sotto 6 kHz, più alto è più pulito):

| modalità | prima, 0.25x / 0.1x / 0x | dopo, 0.25x / 0.1x / 0x | 1x, prima / dopo |
|---|---|---|---|
| Hard | 2.8 / −5.8 / −3.1 dB | 44.8 / 44.1 / 43.6 dB | 49.0 / 49.0 dB |
| Smooth | −11.3 / −8.7 / −2.4 dB | 35.1 / 35.2 / 34.9 dB | 35.3 / 35.2 dB |
| Grain | −11.0 / −17.6 / −10.4 dB | 27.2 / 27.5 / 27.7 dB | 28.9 / 27.7 dB |

Anche il tremolo dell'inviluppo (variazione dell'RMS su finestre di 5 ms) è sparito: in Smooth a 0.25x passa dal
21.8% all'1.1%.

Il segmento resta un blocco DMA tagliato netto (Hard) o una dissolvenza Copper (Smooth): cambia solo *dove* parte.

### Quinta versione: Smooth più vicino all'Amiga, meno artefatti

- **Smooth**: la dissolvenza resta una rampa **lineare** di `AUDxVOL` (64 livelli) scritta dal Copper una volta per
  riga video, come una copper list vera: niente curve calcolate che un programma Amiga non avrebbe usato. Il calendario dei blocchi DMA del canale partner adesso legge lo stato vero di Paula (quanto manca alla fine della
  parola in corso, e il ritardo di una riga quando il DMA riparte): prima la stima dall'interrupt sbagliava fino a
  mezza parola e a 1x si sentiva un filtro a pettine.
- **Ricerca della giunta** (Hard e Smooth) con la differenza media assoluta sui byte a 8 bit (solo sottrazioni e
  somme intere): a parità quasi esatta vince la continuazione naturale (meno salti inutili), e nel silenzio non si
  cerca. La finestra di ricerca è stata poi allargata nella sesta versione (sotto).
- **Grain**: ogni grano nuovo viene allineato al **mix pesato** degli altri grani (non a uno solo), e a velocità 1x
  segue la posizione del grano più forte. Corretto un errore di un byte nella rinascita dei grani che dalla
  quarta versione stonava leggermente il Grain.

Misura (distanza spettrale dal suono originale stirato in modo ideale, dB, più basso è meglio; LENGTH 24 ms):

| caso | quarta versione | quinta versione |
|---|---|---|
| Smooth 1x, voce | 3.3 | 1.8 |
| Smooth 0.5x, batteria | 9.5 | 5.3 |
| Smooth 0.1x, batteria | 17.0 | 8.5 |
| Hard 0.25x, batteria | 9.6 | 6.8 |
| Grain 1x, voce | 6.2 | 3.1 |
| Grain 0.5x, tono | 4.0 | 0.5 |
| Grain 0.1x, voce (smussata) | 2.6 | 1.1 |

Rapporto armoniche / rumore del Grain a 0.5x con 24 ms: da 9.7 a 37.8 dB. Limite rimasto: su un tono puro lo Smooth
a 0.5x resta sui 16 dB, perché Paula può partire solo da una parola intera (2 byte) e la dissolvenza somma due fasi
leggermente diverse.

### Sesta versione: length corte sotto 0.5x

Con LENGTH bassa (5–10 ms) e speed sotto 0.5x si sentivano ronzii e rumore. Il motivo: la ricerca della giunta
arrivava al massimo a mezzo segmento (±2.5 ms con 5 ms), mentre una giunta senza salto ha bisogno di poter scegliere
fra almeno un periodo intero di quello che suona: 15 ms per un C-2, circa 30 ms per un accordo maggiore. Con segmenti
corti la "CPU" non trovava mai il punto giusto e ogni giunta era un salto, 100–200 volte al secondo.

Adesso Hard, Smooth e Grain cercano sempre entro **±20 ms** dalla testina, qualunque sia la LENGTH, confrontando
12 ms di campione (Hard e Smooth). Il segmento resta lungo quanto LENGTH e tagliato netto (Hard) o con la dissolvenza
Copper (Smooth): cambia solo il punto da cui parte, come prima. La ricerca abbandona un candidato appena supera il
migliore trovato, quindi la CPU resta quasi quella di prima (sulla macchina di sviluppo uno Smooth a 5 ms costa 1.7% di un core per voce a 31 kHz).

Misura a 24803 Hz su A1200, media fra 0.5x, 0.25x, 0.1x e 0x con LENGTH 5 e 10 ms (rapporto armoniche / rumore
sotto 6 kHz, più alto è meglio):

| caso | quinta versione | sesta versione |
|---|---|---|
| Hard, nota a 65 Hz | 1.4 dB | 44.1 dB |
| Hard, accordo (Do maggiore) | −7.4 dB | 19.4 dB |
| Smooth, nota a 65 Hz | −5.9 dB | 25.9 dB |
| Smooth, accordo | −6.2 dB | 18.7 dB |
| Grain, nota a 65 Hz | −16.4 dB | 48.2 dB |
| Grain, accordo | −12.9 dB | 16.7 dB |

Su voce, pad e batteria la distanza spettrale dal suono stirato ideale con LENGTH corta scende da 4–15 a 1.5–8 dB;
con LENGTH lunga resta come prima (la batteria peggiora di mezzo dB).

Quello che resta nello Smooth è il **volume PWM di Paula**: durante le dissolvenze i due canali suonano a volume
parziale, e il PWM a 55 kHz si mescola con i gradini del campione (prodotti attorno a 5.8 kHz e più in basso). Con il
volume emulato come semplice moltiplicazione lo Smooth arriva agli stessi 44–48 dB dello Hard, quindi non viene dalle
giunte: è il suono dell'hardware, più evidente sull'A1200 che non ha il passa-basso fisso a 4.4 kHz dell'A500.

**Cursore cliccabile**: con lo stretch attivo (Hard, Smooth o Grain) basta cliccare o trascinare sulla waveform per
spostare il cursore di tutte le voci che suonano; in modalità Normal il clic aggiorna anche *Start*, così le note
successive partono da lì. In Chop il cursore resta dentro il chop della nota.

Cambiare modalità di stretch o di riproduzione ferma le note in corso (cambia il numero di voci).

## 6. L'interfaccia

Stile Macintosh classico a 1 bit, lo stesso di Sqrt machine: inchiostro nero su carta bianca, font Chicago
(ChicagoFLF, pubblico dominio, incluso nel plugin), pannelli con la barra del titolo a righe. La finestra si
ridimensiona mantenendo le proporzioni.

- **Barra in alto**: *LOAD* (oppure trascina un file sulla finestra), nome e dati del campione, e a destra
  *@square_____root*.
- **SAMPLE**: la waveform del campione **già convertito** (quello che c'è davvero in chip RAM: si vedono bit e
  frequenza scelti). Nella barra del titolo i tasti *NORMAL* / *CHOP* e *STRETCH*.
  - **Zoom**: tenendo premuto il tasto sinistro sull'onda, trascinare in giù ingrandisce e in su rimpicciolisce
    attorno al puntatore (muovendo di lato intanto si scorre); anche la rotella ingrandisce e lo scorrimento
    orizzontale sposta la vista. Doppio clic sull'onda mostra di nuovo tutto il campione. Al massimo 32 byte su tutta
    la larghezza: si vedono i gradini dei singoli campioni. Un trascinamento soprattutto di lato fa invece la sua
    funzione normale (start, cursore, linea di chop).
  - Normal: *LOOP* ed *END* stanno sopra l'onda (END appesa a sinistra della sua linea, così non si sovrappone a
    LOOP), la bandierina *S* (start) sta dentro l'onda, in alto. Si afferrano tutte dal riquadro e si trascinano
    senza salti; un clic sull'onda sposta lo start. Con One shot il loop non si usa e le sue bandierine spariscono.
  - Chop: i chop numerati. Le linee (spesse) si trascinano; doppio clic sull'onda aggiunge un chop, doppio clic
    (o clic destro) su una linea lo elimina; in Auto anche la soglia tratteggiata si trascina in su e in giù. Un clic
    su un chop lo seleziona: compare la sua bandierina *END* (trascinabile, doppio clic la rimette a posto); con
    Affect = Single le manopole modificano quel chop. In Chop il doppio clic per vedere tutto il campione si fa sopra
    l'onda, nella fascia dei numeri.
  - Stretch: un clic o un trascinamento sull'onda sposta il **cursore** (barra spessa con la freccia in basso).
  - I blocchi DMA che Paula sta suonando sono **in negativo**, come una selezione; le testine di ogni canale sono
    linee sottili.
  - Grain: la parte letta da ogni grano è in negativo (almeno 3 pixel), con la testina di lettura come linea bianca.
- **RATE Hz** è un riquadro numerico come BITS e ROOT (trascinare in su e in giù, rotella, doppio clic torna a
  24803 Hz); il tooltip dice a quale nota di ProTracker corrisponde ogni frequenza.
- **GENERATE**: il triangolo sotto i pannelli apre e chiude il sequencer (vedi la sezione 4); a destra la riga dice
  se è acceso, passi, rate e temperatura, e cosa c'è sotto il mouse nella griglia. Acceso, il titolo del pannello è in
  negativo.
- **Pannelli**: Amiga, Sample, Pitch, Play, Chops, Amp Env, Time Stretch, S950 Filter. I valori si cambiano
  trascinando in su e in giù (shift = fine), con la rotella, e doppio clic torna al default. I pannelli che non
  servono nella modalità corrente (Play in Chop, Chops in Normal, i controlli dei grani fuori da Grain) sono
  attenuati; il titolo in negativo indica quello attivo.

## 7. Pitch e volume

- Note solo dalla **tabella dei periodi di ProTracker 2.3** con i 16 finetune (−8..+7). Il *Root key* suona il campione
  alla sua nota di campionamento. **PITCH** (−24..+24 semitoni, pannello Pitch) sposta tutto di semitoni interi sulla
  stessa tabella, anche i chop. Sopra il B-3 il periodo resta a 113; sotto il C-1 il periodo raddoppia per ogni
  ottava, così la tastiera continua a scendere (non è più una scelta).
- Il **pitch bend** è fisso a ±2 semitoni, arrotondato a periodi interi e aggiornato al tick: si sente a gradini.
- Il controllo avviene al **tick** fisso a 50 Hz (VBlank PAL), come in ProTracker.
- **Envelope di volume** ADSR in secondi, scritto in `AUDxVOL` come intero 0..64 a ogni tick.
- Polifonia **Voices** 1..4 (2 in Smooth); quando servono più note si ruba la più vecchia.
- **Uscita mono**: i quattro canali sono sommati e divisi per due, come l'uscita RF / composita dell'Amiga, e la
  stessa traccia esce a sinistra e a destra.

## 8. Filtro stile Akai S950

L'S950 filtra ogni voce con un **MF6 di National**: passa-basso a capacità commutate, Butterworth del **6° ordine
(36 dB/ottava)**, cutoff 0..99 e key tracking. Il modello è una cascata di tre biquad con le Q di Butterworth
(0.518, 0.707, 1.932) e cutoff esponenziale da 25 Hz a 20 kHz in 100 passi. A 99 il filtro è escluso.
*Resonance (extra)* non esiste sull'S950: alza la Q della sezione più ripida. *Velocity > cutoff* lavora in passi 0..99.
Limite onesto: la mappa esatta 0..99 → Hz dell'S950 non è documentata, quella usata è una stima.

## Cosa è stato tolto nella seconda versione

Codec Fibonacci, filter envelope (EG2), Stereo separation, Bend range (ora fisso ±2), Glide, Vibrato. Speed va da 0x
a 1x (prima arrivava a 4x). Nella terza versione è stato tolto anche *Video clock*: la macchina è sempre PAL
(clock 3 546 895 Hz, 227 CCK per riga); il motore conserva il modello NTSC, ma non è più una scelta dell'utente.

Nella quinta versione la scritta *PAL MONO* in alto è stata sostituita da *@square_____root*, e lo slider a tacche
del sampling rate è diventato un riquadro numerico come gli altri.

Nella quarta versione: uscita stereo hard-panned (ora mono) e i quattro indicatori AUD in alto, *Pitch mode*
(rimane solo ProTracker), la scelta *Below C-1* (rimane l'estensione verso il basso), *Normalize* (sempre attivo),
*Tick rate* (sempre 50 Hz), la corsia con le finestre Hann dei grani.

## Compilare

Serve CMake ≥ 3.22. JUCE 8.0.4 viene scaricato una volta sola, oppure si riusa una copia locale:

```bash
cmake -S . -B build -DJUCE_DIR=/percorso/di/JUCE -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release -j4
./build/engine_test .                                 # verifiche + 5 WAV dimostrativi
```

Su macOS il build copia AU e VST3 in `~/Library/Audio/Plug-Ins/` (nome *SQRT sampler*, codici `Stpl`/`Sqsm`).
Per un build universale aggiungi `-DCMAKE_OSX_ARCHITECTURES="arm64;x86_64"`.

## Parametri

**Amiga**: Model (A500/A1200, default A1200), LED filter, Voices (1..4, default 1), Output gain.
**Sample**: Sampling rate (12 note, default 24803 Hz), Input filter (Clean/Raw), Bits, Root key, Play mode (Normal/Chop),
Start, Loop, Ping-pong loop, Loop start, Loop end, Reverse.
**Chops**: Affect (Group/Single), Chop mode (Auto/Regular/Manual), Regular steps (8/16/32), Auto threshold
(dB), Auto sensitivity.
**Pitch**: Finetune, Pitch (semitoni; la root key è nel gruppo Sample).
**Volume envelope**: Note length (Gate/One shot), Attack, Decay, Sustain, Release, Velocity.
**Time stretch**: Stretch on, Stretch mode (Hard/Smooth/Grain), Speed (0..1x), Grain / segment length, Grains,
Spray, Cursor direction.
**S950 filter**: Cutoff, Resonance (extra), Key track, Velocity > cutoff.
**Generate**: Generate on, Temperature (0..1, default 0.3), Steps (8/16/32/64, default 64), Rate (1/8, 1/16, 1/32,
default 1/16), Pitch chance (0.2), Pitch range (1..24 semitoni, 12), Stretch chance (0.2), Stretch speed (0.50x),
Reverse chance (0.1), Gate (1.0).

**Sample / chop edits**: non cambia il suono, vedi sotto.

Il campione caricato viene salvato dentro il progetto della DAW (PCM a 16 bit) insieme ai parametri, ai marker manuali,
alle linee Regular e Auto spostate, alle END dei chop, alle impostazioni di ogni chop (Affect = Single) e alla sequenza
di GENERATE (con il suo seme, e se è stata modificata).

### Campione iniziale

Un'istanza nuova parte con un **break di batteria** in stile "Amen" (4 battute a 136 BPM: cassa, rullante con ghost
notes, ride sugli ottavi, un crash nella quarta battuta), **sintetizzato nel codice**, quindi non è la registrazione
originale. Con Chop / Regular / 8 ogni chop è mezza battuta. Per partire con un altro suono (per esempio il vero Amen
break) basta mettere un file `resources/init_break.wav` nei sorgenti e ricompilare: il build lo include e lo usa al
posto di quello sintetizzato.

### Undo e stato nella DAW

Caricare un campione e spostare linee, marker o END non cambia nessun parametro, e una DAW che tiene una sua copia
dello stato fra un cambio di parametro e l'altro (Live) restituirebbe quella vecchia: per esempio sostituendo il
plugin con un altro strumento e premendo cmd Z tornava il campione iniziale. Ora ogni caricamento e ogni modifica dei
chop (a fine trascinamento) fa un passo del parametro **Sample / chop edits**: la DAW prende uno stato aggiornato, e
annullare quel passo (cmd Z) riporta campione e chop com'erano prima. Il plugin ricorda gli ultimi 100 passi (con
l'audio di al massimo 8 campioni diversi). In VST3 il progetto viene anche segnato come modificato. Il parametro non va
automatizzato.


## Riferimenti

- Amiga Hardware Reference Manual, cap. 5 "Audio Hardware" e cap. 6 (slot DMA).
- WinUAE (`audio.cpp`): macchina a stati audio, prima parola scartata, comportamento del DMA.
- pt2-clone di 8bitbubsy: valori RC degli stadi d'uscita, tabella dei periodi di ProTracker.
- National Semiconductor MF6 (filtro dell'Akai S900/S950).
