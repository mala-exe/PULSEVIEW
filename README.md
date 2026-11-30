# AURA

Mixer spaziale VST3 con effetti: un solo plugin, fino a 12 suoni mostrati come aloni in una stanza.

## Collegamento in FL Studio
1. Mettere AURA su una traccia libera del mixer.
2. Per ogni suono: selezionare la sua traccia, clic destro sull'invio verso AURA, **Sidechain to this track**.
3. Togliere a quei suoni l'invio al Master.
4. Wrapper (ingranaggio) > Processing > **Auto map inputs**. Poi Play.

## Comandi
- Trascinare un alone: sinistra/destra = pan, su/giu' = piu' brillante o piu' caldo. Rotellina = distanza. Doppio clic = torna al centro.
- MAKE SPACE + DEPTH: abbassa le frequenze in conflitto del suono con priorita' minore (a parita', quello con ingresso piu' alto).
- AUTO ARRANGE: dispone i suoni in base alle frequenze e al nome (808, KICK, SNARE, VOCAL restano al centro), mette un low cut dove sotto non c'e' nulla e accende MAKE SPACE. Premere Play prima. UNDO AUTO annulla.
- Per ogni suono: volume, low cut, mute, solo. Doppio clic su uno slider per azzerarlo.
- FREQUENCIES: chi occupa quali zone; in rosso quanto viene tolto al suono selezionato.
- ROOM = grandezza del riverbero, MONO = controllo in mono.
- Effetti per ogni suono: Orbit, Breathe, Trail, Underwater, Old Radio, Ghost.

Build: scheda Actions, scaricare `AURA-VST3` e copiare `AURA.vst3` in `C:\Program Files\Common Files\VST3`.
