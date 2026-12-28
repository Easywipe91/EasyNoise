# EasyNoise

**[Deutsch](#deutsch) · [English](#english)**

KI-Rauschunterdrückung für das Mikrofon – als OBS-Plugin und als
Windows-Programm für Discord, Spiele & Co. Läuft lokal auf der CPU, mit
[DeepFilterNet3](https://github.com/Rikorose/DeepFilterNet).

AI noise suppression for your microphone – as an OBS plugin and as a Windows
app for Discord, games & co. Runs locally on the CPU, powered by
[DeepFilterNet3](https://github.com/Rikorose/DeepFilterNet).

![EasyNoise.exe](docs/screenshot-app.png)

| Klang / Sound | Stimme / Voice | Mini-Fenster / tray |
| --- | --- | --- |
| ![Klang](docs/screenshot-sound.png) | ![Stimme](docs/screenshot-voice.png) | ![Mini](docs/screenshot-mini.png) |

![Stream-Deck-Tasten / Stream Deck keys](docs/streamdeck-keys.png)

---

## Deutsch

EasyNoise entfernt Hintergrundgeräusche wie Tastatur, Lüfter oder Straßenlärm
aus dem Mikrofonsignal. Es gibt zwei Varianten:

- **OBS-Filter** (Plugin) für den Ton in OBS Studio
- **EasyNoise.exe** (Windows-Programm) für alles andere: Discord, Spiele,
  Teams, Browser ...

Beide laufen komplett lokal auf der CPU (unabhängig von der Grafikkarte), das
Modell steckt in der Datei, es wird nichts nachgeladen.

### Download

Alles liegt unter **[Releases](https://github.com/Easywipe91/EasyNoise/releases/latest)**:

| Datei | Wofür |
| --- | --- |
| `EasyNoise-Setup.exe` | Installer für das Windows-Programm (mit Deinstaller, optional Autostart und Stream-Deck-Plugin) |
| `EasyNoise.exe` | Das Windows-Programm ohne Installation |
| `easynoise-obs-plugin.zip` | Das OBS-Plugin |

Voraussetzung: Windows 10/11 (64 Bit); für das Plugin OBS Studio 31.1.1 oder neuer.

### OBS-Plugin

**Installation:** OBS beenden, die ZIP entpacken und den Ordner `easynoise`
nach `C:\ProgramData\obs-studio\plugins\` kopieren (Ordner `plugins` notfalls
anlegen; `C:\ProgramData` ist versteckt – Pfad einfach in die Adresszeile des
Explorers einfügen). Danach muss es
`C:\ProgramData\obs-studio\plugins\easynoise\bin\64bit\easynoise.dll` geben.

**Benutzung:** Im Audiomixer bei der Mikrofonquelle auf die drei Punkte →
**Filter** → **+** → **EasyNoise KI-Rauschunterdrückung**. Andere
Rauschfilter auf derselben Quelle ausschalten.

| Einstellung | Wirkung |
| --- | --- |
| Maximale Rauschminderung | Wie stark Geräusche höchstens abgesenkt werden. 100 dB entfernt so viel wie möglich, weniger lässt etwas Raumklang übrig. |
| Restgeräusche stärker unterdrücken | Dämpft leise Reste zwischen den Wörtern zusätzlich. |
| Stimm-Equalizer | Hochpass (80 Hz) und vier Regler von −12 bis +12 dB: Fülle 180 Hz, Mulm 400 Hz, Präsenz 3,5 kHz, Brillanz 8 kHz. |

Der Filter verzögert den Ton um etwa 30 ms; OBS gleicht das aus, Bild und Ton
bleiben synchron. Kann der Filter nicht starten, wird der Ton unverändert
durchgereicht (Grund in der OBS-Logdatei, Zeilen mit `[easynoise]`).

### Windows-Programm: EasyNoise.exe

Reinigt das Mikrofon mit demselben KI-Filter und schickt das Ergebnis an ein
Ausgabegerät, das andere Programme als Mikrofon nutzen.

**Wichtig:** Windows kennt kein Mikrofon, in das ein Programm hineinschreiben
kann. Dafür braucht es einmalig ein *virtuelles Audiokabel* (signierter
Treiber, z. B. VB-Cable). EasyNoise kann so einen Treiber nicht mitbringen,
weil Windows nur von Microsoft freigegebene Treiber lädt.

**Einrichtung**

1. `EasyNoise-Setup.exe` ausführen (nur für den eigenen Benutzer, kein
   Administrator nötig).
2. **Mikrofon** wählen; bei Interfaces mit mehreren Eingängen unter
   **Mikrofon-Kanal** den richtigen Eingang.
3. **Ausgabe:** das Wiedergabegerät des virtuellen Kabels („Cable Input“) –
   nicht die Lautsprecher.
4. In Discord als Mikrofon das Gegenstück („Cable Output“) wählen und Discords
   eigene Rauschunterdrückung ausschalten.

**Funktionen**

- **Rauschunterdrückung** mit einstellbarer Stärke und Nachfilter.
- **Stimm-Equalizer** wie im OBS-Plugin.
- **Lautstärke-Regelung:** *Noise Gate* (Sprechpausen ganz stumm),
  *Kompressor* (gleicht laut und leise aus, mit „Lauter machen“) oder
  wahlweise *Automatische Lautstärke* (bringt leises und lautes Sprechen
  von selbst auf eine Ziel-Lautstärke, hält in Pausen still) und
  *Limiter* (verhindert Übersteuern, standardmäßig an).
- **Stimmverzerrer:** Tonhöhe ±12 Halbtöne (Monster bis Micky Maus) plus
  Effekte Roboter, Funk/Radio, Halle, Echo, Vocoder, Chor und Geist –
  kombinierbar. Fertige Stimmen (Monster, Tief, Hoch, Roboter, Funk, Halle,
  Echo, Vocoder, Chor, Geist) gibt es im Tray-Menü und als eigene
  Stream-Deck-Tasten mit passendem Bild.
- **Stummschalten** per Knopf, Tray-Menü, globalem **Hotkey** (funktioniert
  auch im Spiel) oder **Push-to-Talk** (Taste gedrückt halten). Stumm wird
  im Tray-Symbol rot angezeigt.
- **Presets:** Standard, Natürlich, Warm, Klar, Podcast – plus eigene (Namen
  eintippen → *Speichern*).
- **Mithören:** deine Stimme live und gefiltert auf dem Kopfhörer (Gerät
  wählbar, auch im Tray-Menü).
- **Niedrige Latenz** (Einstellungen): kleinerer Puffer, weniger
  Verzögerung. Verzögerung und CPU-Last stehen in der Übersicht.
- **Vorher / Nachher:** 5 Sekunden aufnehmen und Original und gefilterte
  Fassung (mit den aktuellen Einstellungen) über die Lautsprecher vergleichen.
- **Tray-Menü** (Rechtsklick): Stumm, Rauschunterdrückung, Equalizer,
  Kompressor, Stimmverzerrer, Preset wechseln, Beenden.
- **Stream-Deck-Plugin** (wählbar im Installer, wenn die Stream-Deck-Software
  installiert ist): Tasten für *Stummschalten*, *Push-to-Talk*,
  *Zensur-Piep* (gedrückt halten: Piepton statt deiner Stimme),
  *Rauschfilter*, *Stimmverzerrer*, je eine Taste pro
  *Stimme*, *Stimme höher/tiefer* (zeigt die Tonhöhe an) und *Nächstes Preset*, mit eigenen Symbolen, die den
  aktuellen Zustand zeigen. Läuft EasyNoise nicht, startet die Taste es.
  EasyNoise installiert das Plugin selbst und hält es nach Updates aktuell
  (abschaltbar) – ohne Stream Deck zu beenden; neue Tasten erscheinen nach
  dem nächsten Start von Stream Deck.
- **Schneller Autostart:** „Mit Windows starten“ nutzt eine Aufgabe der
  Windows-Aufgabenplanung (ohne Administratorrechte) und startet dadurch
  gleich beim Anmelden statt verzögert.
- **Updates direkt aus der App:** sucht beim Start und alle 12 Stunden nach
  einer neuen Version (abschaltbar) oder per Knopf. Das Update wird per
  SHA-256 geprüft; läuft eine neue Version dreimal nicht stabil an, geht
  EasyNoise automatisch auf die vorige zurück.
- **Deinstallieren:** Windows-Einstellungen → Apps → EasyNoise (entfernt
  auch das Stream-Deck-Plugin; Einstellungen auf Wunsch).

**Oberfläche:** Seitenleiste mit Übersicht, Klang (Regler wie am Mischpult),
Stimme, Stumm & Hotkeys, Presets und Einstellungen. Ein Klick aufs
Tray-Symbol öffnet ein Mini-Fenster mit Stumm, Schaltern, Stimmen und Preset;
Doppelklick öffnet das große Fenster. Dark Mode folgt der
Windows-Einstellung, umstellbar auf Dunkel oder Hell. Das Fenster lässt sich
schließen, das Programm läuft im Tray weiter.
Einstellungen, Presets und Logdateien liegen in `%APPDATA%\EasyNoise`.

**Gut zu wissen:** Die Verzögerung liegt bei etwa 80–100 ms. Mikrofon und
Ausgabe laufen mit eigenen Uhren, EasyNoise gleicht die Abweichung unhörbar
aus. Fällt ein Gerät weg, steht der Grund im Fenster und es wird automatisch
neu versucht. Das Programm ist nicht signiert; SmartScreen kann beim ersten
Start warnen („Weitere Informationen“ → „Trotzdem ausführen“). Meldet der
Microsoft Defender die Datei (Namen mit „!ml“ sind Fehlalarme der
KI-Erkennung): unter *Windows-Sicherheit → Schutzverlauf* wiederherstellen
und unter <https://www.microsoft.com/wdsi/filesubmission> als Fehlalarm melden.
Jede Release-Datei hat eine Prüfsumme und wird nur von GitHub Actions gebaut.

---

## English

EasyNoise removes background noise such as keyboards, fans or traffic from
your microphone. It comes in two flavours:

- **OBS filter** (plugin) for audio inside OBS Studio
- **EasyNoise.exe** (Windows app) for everything else: Discord, games, Teams,
  browsers ...

Both run fully locally on the CPU (no particular graphics card needed); the
model is built in, nothing is downloaded at runtime.

### Download

Everything is on the **[Releases](https://github.com/Easywipe91/EasyNoise/releases/latest)** page:

| File | Purpose |
| --- | --- |
| `EasyNoise-Setup.exe` | Installer for the Windows app (with uninstaller, optional autostart and Stream Deck plugin) |
| `EasyNoise.exe` | The Windows app without installation |
| `easynoise-obs-plugin.zip` | The OBS plugin |

Requires Windows 10/11 (64-bit); the plugin needs OBS Studio 31.1.1 or newer.

### OBS plugin

**Install:** close OBS, unzip and copy the `easynoise` folder to
`C:\ProgramData\obs-studio\plugins\` (create `plugins` if needed;
`C:\ProgramData` is hidden – paste the path into Explorer's address bar).
Afterwards `C:\ProgramData\obs-studio\plugins\easynoise\bin\64bit\easynoise.dll`
must exist.

**Use:** in the audio mixer click the three dots of your microphone →
**Filters** → **+** → **EasyNoise AI Noise Suppression**. Turn off other noise
filters on the same source.

| Setting | Effect |
| --- | --- |
| Maximum noise reduction | How far noise is lowered at most. 100 dB removes as much as possible, less keeps some room sound. |
| Stronger suppression of residual noise | Additionally damps quiet leftovers between words. |
| Voice equalizer | High-pass (80 Hz) and four controls from −12 to +12 dB: body 180 Hz, mud 400 Hz, presence 3.5 kHz, air 8 kHz. |

The filter delays audio by about 30 ms; OBS compensates, so picture and sound
stay in sync. If the filter cannot start, audio passes through unchanged (see
the OBS log, lines starting with `[easynoise]`).

### Windows app: EasyNoise.exe

Cleans your microphone with the same AI filter and sends the result to an
output device that other programs use as their microphone.

**Important:** Windows has no microphone a program can write into. You need a
*virtual audio cable* once (a signed driver, e.g. VB-Cable). EasyNoise cannot
ship such a driver because Windows only loads drivers approved by Microsoft.

**Setup**

1. Run `EasyNoise-Setup.exe` (per user, no administrator needed).
2. Pick your **microphone**; on interfaces with several inputs choose the
   right one under **Microphone channel**.
3. **Output:** the playback side of the virtual cable ("Cable Input") – not
   your speakers.
4. In Discord select the other side ("Cable Output") as microphone and turn
   off Discord's own noise suppression.

**Features**

- **Noise suppression** with adjustable strength and post filter.
- **Voice equalizer** as in the OBS plugin.
- **Level control:** *noise gate* (silent pauses), *compressor* (evens out
  loud and quiet speech, with make-up gain) or alternatively *automatic
  level* (brings quiet and loud speech to a target level by itself, holds
  still in pauses) and *limiter* (prevents clipping, on by default).
- **Voice changer:** pitch ±12 semitones (monster to chipmunk) plus robot,
  radio, hall, echo, vocoder, choir and ghost effects – combinable.
  Ready-made voices (monster, deep, high, robot, radio, hall, echo, vocoder,
  choir, ghost) are in the tray menu and on their own Stream Deck keys with
  matching pictures.
- **Mute** via button, tray menu, global **hotkey** (works in games too) or
  **push-to-talk** (hold a key). Muted shows as a red tray icon.
- **Presets:** Standard, Natural, Warm, Clear, Podcast – plus your own (type a
  name → *Save*).
- **Listen to yourself:** your voice live and filtered on headphones (device
  selectable, also in the tray menu).
- **Low latency** (settings): smaller buffer, less delay. Delay and CPU load
  are shown on the overview.
- **Before / after:** record 5 seconds and compare the original with the
  filtered version (current settings) on your speakers.
- **Tray menu** (right click): mute, noise suppression, equalizer,
  compressor, voice changer, switch preset, exit.
- **Stream Deck plugin** (optional in the installer when the Stream Deck
  software is installed): keys for *Mute*, *Push-to-Talk*, *Censor beep*
  (hold: a beep instead of your voice), *Noise filter*,
  *Voice changer*, one key per *voice*, *Pitch up/down* (shows the pitch) and *Next preset*, with icons that show the current state. If EasyNoise is not
  running, pressing a key starts it. EasyNoise installs the plugin itself
  and keeps it up to date after updates (can be turned off) – without
  closing Stream Deck; new keys appear after Stream Deck's next start.
- **Fast autostart:** "Start with Windows" uses a Task Scheduler task (no
  administrator rights) and therefore starts right at sign-in instead of
  delayed.
- **In-app updates:** checks on start and every 12 hours (can be turned off)
  or on demand. Updates are verified with SHA-256; if a new version fails to
  start three times, EasyNoise rolls back automatically.
- **Uninstall:** Windows Settings → Apps → EasyNoise (also removes the Stream
  Deck plugin; settings optional).

**Interface:** sidebar with overview, sound (mixing-desk style sliders),
voice, mute & hotkeys, presets and settings. A click on the tray icon opens a
mini window with mute, switches, voices and preset; a double click opens the
main window. Dark mode follows Windows, can be set to dark or light. Closing
the window keeps the app running in the tray. Settings, presets and
logs live in `%APPDATA%\EasyNoise`.

**Good to know:** latency is about 80–100 ms. Microphone and output run on
separate clocks; EasyNoise compensates inaudibly. If a device disappears, the
reason is shown and it retries automatically. The app is not code-signed, so
SmartScreen may warn on first start ("More info" → "Run anyway"). If
Microsoft Defender flags the file (names ending in "!ml" are false positives
of its machine-learning detection), restore it under *Windows Security →
Protection history* and report it at
<https://www.microsoft.com/wdsi/filesubmission>. Every release file has a
checksum and is built only by GitHub Actions.

---

## Building / Bauen

GitHub Actions builds, tests and publishes a release on every push to `main`
(`.github/workflows/build.yaml`). Locally on Windows you need Visual Studio
2022, CMake ≥ 3.28 and Rust (stable, MSVC):

```
cmake --preset windows-x64
cmake --build --preset windows-x64 --config RelWithDebInfo
cmake --install build_x64 --prefix release --config RelWithDebInfo
```

| Path | Content |
| --- | --- |
| `src/` | OBS filter, voice equalizer, plugin entry |
| `app/` | EasyNoise.exe: audio chain (`en_core.c`), voice changer (`en_voicefx.c`), gate/compressor/limiter (`en_dynamics.c`), Windows audio, UI, updater, self test |
| `streamdeck/` | Stream Deck plugin (`EasyNoiseDeck.exe`, manifest, images) |
| `installer/` | Inno Setup script |
| `deepfilter/` | Rust library exposing DeepFilterNet through a small C interface |
| `tests/` | Tests |

Every CI build runs the real model (`easynoise-engine-test`), loads the
packaged plugin into libobs (`easynoise-obs-test`), checks the equalizer, runs
`EasyNoise.exe --selftest` through the full app pipeline and drives the Stream
Deck plugin against a stand-in Stream Deck and the running app. Platform
independent tests (exact sample checks, clock drift, dynamics, protocol
parsing) run with `tests/run.sh /path/to/obs-studio` (gcc/clang with
sanitizers).

## License / Lizenz

GPL-2.0-or-later (see `LICENSE`), like OBS Studio. Based on the
[obs-plugintemplate](https://github.com/obsproject/obs-plugintemplate).
DeepFilterNet by Hendrik Schröter is MIT/Apache-2.0; its license text ships
with the plugin under `data/licenses/`.
