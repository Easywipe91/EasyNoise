# EasyNoise

KI-Rauschunterdrückung für das Mikrofon, in zwei Varianten:

- **OBS-Filter** (Plugin) für den Ton in OBS Studio
- **EasyNoise.exe** (Windows-Programm) für alles andere: Discord, Spiele,
  Teams, Browser ... (siehe [Außerhalb von OBS](#außerhalb-von-obs-easynoiseexe))

Der Filter entfernt
Hintergrundgeräusche wie Tastatur, Lüfter oder Straßenlärm aus dem
Mikrofonsignal und nutzt dafür das neuronale Netz
[DeepFilterNet3](https://github.com/Rikorose/DeepFilterNet).

- läuft komplett lokal auf der CPU, unabhängig von der Grafikkarte
- kein virtuelles Audiogerät nötig, der Filter sitzt direkt auf der Quelle
- das Modell steckt in der Plugin-Datei, es wird nichts nachgeladen

## Voraussetzungen

- Windows 10/11 (64 Bit)
- OBS Studio 31.1.1 oder neuer

## Installation

1. Auf GitHub im Reiter **Actions** den neuesten erfolgreichen Lauf von
   „Build" öffnen und unten unter **Artifacts** `easynoise-windows-x64`
   herunterladen.
2. OBS beenden.
3. Die ZIP-Datei entpacken und den enthaltenen Ordner `easynoise` nach
   `C:\ProgramData\obs-studio\plugins\` kopieren. Falls der Ordner `plugins`
   noch nicht existiert, anlegen. Danach muss es diese Datei geben:

   ```
   C:\ProgramData\obs-studio\plugins\easynoise\bin\64bit\easynoise.dll
   ```

4. OBS starten.

`C:\ProgramData` ist ein versteckter Ordner. Am einfachsten den Pfad oben in
die Adresszeile des Explorers einfügen.

## Benutzung

1. Im Audiomixer bei der Mikrofonquelle auf die drei Punkte klicken und
   **Filter** wählen.
2. Unten links auf **+** klicken und **EasyNoise KI-Rauschunterdrückung**
   hinzufügen.
3. Andere Rauschfilter auf derselben Quelle ausschalten. Mehrere
   Rauschunterdrückungen hintereinander verschlechtern die Stimme.

### Einstellungen

| Einstellung | Wirkung |
| --- | --- |
| Maximale Rauschminderung | Wie stark Geräusche höchstens abgesenkt werden. 100 dB entfernt so viel wie möglich, niedrigere Werte lassen etwas Raumklang übrig. |
| Restgeräusche stärker unterdrücken | Dämpft leise Reste zwischen den Wörtern zusätzlich. Die Stimme kann etwas dünner klingen. |
| Stimm-Equalizer | Formt den Klang der Stimme nach der Rauschunterdrückung. Standardmäßig aus. |

Der Equalizer hat einen Hochpass und vier Regler von −12 bis +12 dB:

| Regler | Frequenz | Wofür |
| --- | --- | --- |
| Rumpeln entfernen | unter 80 Hz | Stöße am Tisch, Griffgeräusche, Brummen |
| Fülle | 180 Hz | Anheben für eine vollere, wärmere Stimme |
| Mulm | 400 Hz | Leicht absenken, wenn die Stimme dumpf klingt |
| Präsenz | 3,5 kHz | Anheben für mehr Klarheit und Verständlichkeit |
| Brillanz | 8 kHz | Anheben für mehr Glanz, absenken bei spitzen S-Lauten |

Starke Anhebungen machen das Signal lauter. Wenn der Pegel in den roten
Bereich kommt, die Lautstärke der Quelle senken oder dahinter den
OBS-Filter „Limiter" setzen.

### Gut zu wissen

- Der Filter verzögert den Ton um etwa 30 ms. OBS gleicht das über die
  Zeitstempel aus, Bild und Ton bleiben synchron.
- Beim Hinzufügen des Filters und beim Start von OBS wird das Modell geladen.
  Das kann kurz dauern.
- Das Modell arbeitet mit 48 kHz. Bei einer anderen Abtastrate in OBS wird
  automatisch umgerechnet; 48 kHz in den OBS-Audioeinstellungen ist der
  direkte Weg.
- Jeder Kanal wird einzeln gefiltert. Stumme Kanäle kosten kaum Rechenzeit.
- Falls der Filter nicht starten kann, wird der Ton unverändert
  durchgereicht. Der Grund steht dann in der OBS-Logdatei
  (Hilfe → Logdateien), die Zeilen beginnen mit `[easynoise]`.

## Außerhalb von OBS: EasyNoise.exe

Ein kleines Programm mit Tray-Symbol, das das Mikrofon mit demselben
KI-Filter und Equalizer reinigt und das Ergebnis an ein Ausgabegerät schickt.
Andere Programme wählen dann dieses Gerät als Mikrofon.

**Wichtig:** Windows kennt kein Mikrofon, in das ein Programm hineinschreiben
kann. Dafür braucht es einmalig ein *virtuelles Audiokabel* (ein vom Hersteller
signierter Treiber). EasyNoise kann so einen Treiber nicht selbst mitbringen,
weil Windows nur von Microsoft freigegebene Treiber lädt. Die EXE selbst braucht
keine Installation und keine Zusatzpakete; sie funktioniert mit jedem
virtuellen Kabel, das ein Wiedergabegerät („Cable Input“) und ein Mikrofon
(„Cable Output“) mitbringt.

### Updates und Deinstallation

- EasyNoise sucht beim Start und danach alle 12 Stunden auf GitHub nach einer
  neuen Version (abschaltbar). Mit **Nach Updates suchen** geht es von Hand.
  Das Update wird per SHA-256 geprüft, ersetzt die EXE und startet neu. Läuft
  die neue Version dreimal hintereinander nicht stabil an, kehrt EasyNoise
  automatisch zur vorherigen zurück und überspringt diese Version.
- Deinstallieren: Windows-Einstellungen → Apps → EasyNoise. Auf Wunsch werden
  auch die Einstellungen gelöscht.

### Einrichtung

1. Auf GitHub unter **Releases** die neueste `EasyNoise-Setup.exe` laden und
   ausführen (Installation nur für den eigenen Benutzer, kein Administrator
   nötig, Autostart wählbar). Alternativ `EasyNoise.exe` direkt laden und
   starten (Ablageort egal).
2. **Mikrofon** wählen (zum Beispiel die Steinberg-Schnittstelle). Bei
   Geräten mit mehreren Eingängen unter **Mikrofon-Kanal** den Eingang wählen,
   an dem das Mikrofon steckt; die Pegelanzeige zeigt, ob dort etwas ankommt.
3. Als **Ausgabe** das Wiedergabegerät des virtuellen Kabels wählen. Nicht die
   Lautsprecher, sonst hörst du dich selbst.
4. In Discord (oder dem anderen Programm) als Mikrofon das Gegenstück des
   Kabels wählen („Cable Output“). Discords eigene Rauschunterdrückung dort
   ausschalten.

Das Fenster lässt sich schließen, das Programm läuft im Tray weiter (Rechtsklick
auf das Symbol: Öffnen, Rauschunterdrückung an/aus, Beenden). Mit „Mit Windows
starten“ startet es im Hintergrund. Einstellungen und eine Logdatei
(`easynoise.log`, bei Problemen hilfreich) liegen in `%APPDATA%\EasyNoise`.

### Gut zu wissen

- Die Verzögerung liegt bei etwa 80 bis 100 ms (30 ms KI-Filter plus
  Puffer für einen ruhigen Ton), im Gespräch nicht störend.
- Mikrofon und Ausgabegerät laufen mit eigenen Uhren. EasyNoise gleicht die
  winzige Abweichung unhörbar aus, so dass es auch bei langem Betrieb nicht
  knackt.
- Läuft ein Gerät nicht (abgesteckt, von einem anderen Programm exklusiv
  belegt), steht der Grund unten im Fenster, und es wird alle paar Sekunden
  neu versucht.
- Das Programm ist nicht signiert; Windows SmartScreen kann beim ersten Start
  warnen („Weitere Informationen“ → „Trotzdem ausführen“).

## Selbst bauen

Der Build läuft automatisch über GitHub Actions bei jedem Push auf `main`
(`.github/workflows/build.yaml`). Lokal unter Windows werden Visual Studio
2022, CMake ab 3.28 und Rust (stable, MSVC) benötigt:

```
cmake --preset windows-x64
cmake --build --preset windows-x64 --config RelWithDebInfo
cmake --install build_x64 --prefix release --config RelWithDebInfo
```

### Aufbau

| Pfad | Inhalt |
| --- | --- |
| `src/easynoise-filter.c` | Der OBS-Filter: Pufferung, Abtastratenwandlung, Einstellungen |
| `app/` | EasyNoise.exe: Audiokette (`en_core.c`), Windows-Audio (`audio_win.c`), Oberfläche (`main_win.c`), Selbsttest |
| `src/easynoise-eq.c` | Der Stimm-Equalizer |
| `src/plugin-main.c` | Anmeldung des Plugins bei OBS |
| `deepfilter/` | Rust-Bibliothek, die DeepFilterNet über eine kleine C-Schnittstelle bereitstellt |
| `data/locale/` | Texte (Deutsch, Englisch) |
| `tests/` | Tests für die Filterlogik |

### Tests

Bei jedem Build auf GitHub laufen mehrere Testprogramme unter Windows mit:

- `easynoise-engine-test` prüft das echte DeepFilterNet-Modell: Rauschen wird
  entfernt, Sprache bleibt erhalten (gemessen an einer Sprachaufnahme mit und
  ohne Störgeräusch), die Einstellungen wirken, die Verzögerung stimmt und die
  Verarbeitung ist schneller als Echtzeit.
- `easynoise-obs-test` startet libobs ohne Fenster, lädt das fertig gepackte
  Plugin so wie OBS es tut, hängt den Filter an eine Quelle und schickt Ton
  hindurch, bei 48 kHz und 44,1 kHz, auf Deutsch und Englisch.

- `easynoise-eq-test` prüft, dass jeder Equalizer-Regler den Pegel bei den
  richtigen Frequenzen um den eingestellten Wert ändert.
- `EasyNoise.exe --selftest` schickt Rauschen und einen sprachähnlichen Ton
  durch die ganze Audiokette der EXE mit dem echten Modell, prüft Pufferung,
  Uhrenabweichung, Ein/Aus und Equalizer und braucht kein Audiogerät. Außerdem
  prüft der Build, dass die EXE ohne Visual-C++-Laufzeit auskommt.

Zusätzlich gibt es Tests der Pufferlogik, die ohne Windows auskommen. Sie
bauen den echten Filter gegen die OBS-Header und ersetzt DeepFilterNet durch
eine reine Verzögerung. So lässt sich exakt prüfen, dass kein Sample verloren
geht, doppelt vorkommt oder an der falschen Stelle landet und dass Paketgrößen
und Zeitstempel stimmen. Dasselbe gilt für die Audiokette der EXE, zusätzlich
mit abweichenden Uhren von Mikrofon und Ausgabe.

```
tests/run.sh /pfad/zu/obs-studio
```

Benötigt einen C-Compiler mit Address-Sanitizer (gcc oder clang, Linux/macOS)
und den Quelltext von OBS Studio ab 31.1.1.

## Lizenzen

EasyNoise steht unter der GPL-2.0-or-later (siehe `LICENSE`), wie OBS Studio
selbst. Das Projektgerüst stammt aus dem
[obs-plugintemplate](https://github.com/obsproject/obs-plugintemplate).

DeepFilterNet von Hendrik Schröter steht unter MIT/Apache-2.0; der Lizenztext
liegt dem Plugin unter `data/licenses/` bei.
