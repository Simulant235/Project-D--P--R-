# Changelog

## [0.8.0-rc.1]

- Release Candidate: alle Fenster und Meldungen im Launcher-Design (hell/dunkel), alle Knöpfe übersetzt
- Knöpfe, Kacheln, Klapplisten und Popups einheitlich eckig, Knopfleisten unten überall gleich groß und gleich ausgerichtet
- Über-Fenster mit Credits, Link zu Paulina Tesoroni (Icons), Lizenz GPL v3 (LICENSE)
- Kurze Erklärung beim Drüberfahren über jedes Häkchen und jedes Auswahlfeld
- Tab „Spielen“ heißt jetzt „Steuerung“; einheitliche Begriffe („Nicht mehr anzeigen“, „Alles deinstallieren“)
- Feste Latenz (ms) in der Steuerung, Standard 50 ms
- „Spielstände löschen“ unter Deinstallieren
- Rückfrage „Speichern?“ beim Schließen der Einstellungen mit Änderungen
- Fan-Projekt-Hinweis beim ersten Start
- Fehler melden: Bericht-Zip, danach öffnet sich das Mailprogramm (psprecompsupport@ikmail.com); klappt das nicht, Adresse und Text zum Kopieren
- F12 + F1 überspringt den Neubau nach einem Update
- Setup im Launcher-Design, kurzer Text, folgt hell/dunkel von Windows
- Version im Fenstertitel; Zeilenumbruch nur noch an Leerzeichen
- Aufgeräumt: Alpha-Reste in Texten, veraltete Kommentare, toter Code, feste Ghidra/JDK-Pfade im Export-Skript

## [0.7.0-alpha.1]

- Launcher im neuen Design: Icons, Einstellungen mit Tabs (Grafik, Spielen, Launcher, Deinstallieren, Modding)
- Startseite mit drei Kacheln 1st, 2nd, Extend (Icons hell/dunkel); 2nd und Extend gesperrt mit „In Arbeit“
- Hinweise und Warnungen als Fenster im Launcher-Design; „Ausgeblendete Hinweise wieder anzeigen“ unter Einstellungen > Launcher
- Grafik-Auswahl: CPU (Software), Direct3D 11, Direct3D 11 WARP; Vulkan entfernt
- Neuer Tab „Modding“: Hinweis auf geplante Funktionen (Charting, Modell- und Textur-Export für MMD/Blender)
- Knöpfe „Installationsordner öffnen“ und „Spielstand-Ordner öffnen“
- Cheat: Überlebensmodus (Lebensbalken sinkt nicht), Häkchen unter Spielen
- Breitbild 16:9, 21:9, 32:9 (Direct3D 11)
- Wireframe-Anzeige (Direct3D 11)
- Maus im Spiel (links Kreis, rechts Kreuz, Rad hoch/runter), in den Einstellungen einschaltbar
- Tastenbelegung für Tastatur und Controller im Launcher

## [0.6.1-alpha.1]

- Alpha-Testzeit entfernt: kein Ablaufdatum mehr, „Spielen“ wird nicht mehr gesperrt.

## [0.6.0-alpha.1]

- Bilder pro Sekunde wählbar: 30 (Original), 60, 120 und 240 (Einstellungen). Bei 120 und 240 braucht es einen schnellen Prozessor.

## [0.5.0-alpha.1]

- Texturfilter xBRZ (Häkchen in den Einstellungen, nur mit Direct3D 11): glättet die Kanten der Original-Texturen, Stufe folgt der Auflösung (bis 3×: 2×, 4×: 3×, ab 6×: 4×)
- xBRZ von Zenju (GPL 3) in den Credits

## [0.4.0-alpha.1]

- Grafik über die Grafikkarte (Direct3D 11) ist jetzt Standard: schärferes Bild, weniger Last auf dem Prozessor; Software-Renderer bleibt wählbar und springt ein, wenn Direct3D 11 nicht startet
- Interne Auflösung wählbar von 1× (480×272) bis 8× (4K), Standard nach Bildschirmhöhe (1080p: 4×)
- Einstellung "Im Vollbild starten"

## [0.3.1-alpha.1]

- Zufällige Abstürze in Songs (ungültiger Speicherzugriff beim Zeichnen) abgefangen: Textur, Bild- und Tiefenpuffer werden vorher geprüft
- Ton neu: WASAPI mit ca. 10 ms Puffer, Rückstand wird unhörbar abgebaut (kein Knacken mehr), Gerätewechsel (Kopfhörer) wird übernommen
- Einstellung "Exklusiver Ton (andere Programme stumm)": noch weniger Verzögerung, wenn das Gerät 44,1 kHz/16 Bit exklusiv kann, sonst normaler Modus

## [0.3.0-alpha.1]

- Ton über WASAPI statt waveOut (bleibt als Ersatz), Rückstand im Ton wird auf 50 ms gekürzt: insgesamt deutlich weniger Verzögerung

## [0.2.1-alpha.1]

- Absturz beim Schließen des Spiels behoben (Raster-Threads beim Beenden)
- Fehlerbericht: optionale Beschreibung, ohne Benutzernamen in Pfaden, mit Absturzcode, vorherigem Log und erkannter Fassung, bleibt unter 10 MB

## [0.2.0-alpha.1]

- Einstellungen neu aufgebaut: Renderer, Auflösung, Bilder pro Sekunde und xBRZ schon sichtbar, aber noch "(bald)"
- Design des Launchers wählbar (wie Windows, hell, dunkel)
- Schalter "Unbekannte Fassung trotzdem bauen (auf eigenes Risiko)": nur nach Eintippen von RISIKO / RISK, Recompiler mit --ignore-hash

## [0.1.3-alpha.1]

- Spiel startete nicht (Code 12), wenn vorher eine andere Fassung angefangen wurde: alte EBOOT aus PPSSPP wird jetzt entfernt, abgebrochene Installationen hinterlassen keine Reste

## [0.1.2-alpha.1]

- Japanische Originalfassung von 1st (ohne Fan-Patch) wird jetzt erkannt und gebaut

## [0.1.1-alpha.1]

- Setup: Sprache oben rechts wählbar (DE/EN), gilt auch gleich für Launcher und Spiel

## [0.1.0-alpha.1]

Erste Alpha.

- Recompiler MIPS/Allegrex → C, mit FPU/VFPU, Sprungtabellen, Delay Slots (T10-T12)
- Runtime: Speicher, Threads, Systemfunktionen, Dateien aus der ISO, Spielstände (T20, T24)
- Software-Grafik (CPU), Ton über waveOut, Videos mit Ton (T21, T22)
- Controller über SDL3, Tastatur W/A/S/D oder I/J/K/L (T32)
- F3 Leistungsanzeige (FPS, tiefste der letzten 60 s, 1% low, Latenz, CPU, RAM), F4 speichert die letzten 15 s
- Launcher (T41): baut das Spiel aus der eigenen ISO, verschlüsselte ISOs über EBOOT.BIN aus PPSSPP,
  Fehler melden, Deutsch/Englisch, Deinstallieren
- Absturz- und Hängererkennung, Log wird laufend gesichert
- Setup ohne Admin (T41), Updater (T87), Alpha läuft bis 14.12.2026 (T90)
- Hinweis zum Datenschutz beim ersten Start; Lizenztexte von llvm-mingw, MinGW-w64 und CMake im Installationsordner
