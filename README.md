# SynTalk 1.6.0.8 — dekompilacja i port na x86 oraz x64

To niezależny projekt odtworzenia polskiego syntezatora mowy SynTalk firmy Neurosoft. Na podstawie analizy starej biblioteki x86 i porównań z jej wyjściem powstał silnik w C++20. Działa samodzielnie, w SAPI 5 i w dodatku NVDA. Obie integracje umożliwiają osobną regulację szybkości i wysokości głosu.

W trybie historycznym port odtwarza wymowę, próbki dźwięku i kolejność zdarzeń SynTalk 1.6.0.8. [Wyniki porównań](#zgodność-z-oryginałem) opisują sprawdzone przypadki i znane różnice. Regulowana intonacja to rozszerzenie portu.

Repozytorium zawiera kod, testy i skrypty budowania. Do syntezy i przygotowania pakietów potrzebujesz [banków głosu i słownika](#pochodzenie-składników) z własnej kopii SynTalk. [Wydania na GitHubie](https://github.com/Pates2004/syntalk-1.6-decompilation/releases) zawierają archiwa źródeł.

## Instalacja

Po lokalnym zbudowaniu obu instalatorów i dodatku w katalogu `installfiles` znajdują się trzy pliki.

- **SynTalk-SAPI5-x64-Setup.exe** instaluje głos dla programów 64-bitowych korzystających z SAPI 5.
- **SynTalk-SAPI5-x86-Setup.exe** instaluje głos dla programów 32-bitowych. Można go używać obok wersji x64.
- Plik **SynTalk-*.nvda-addon** instaluje samodzielny syntezator **Neurosoft SynTalk** dla NVDA.

Instalatory EXE wymagają uprawnień administratora. Dołączają .NET Desktop Runtime 10 dla wybranej architektury i instalują brakujące składniki także bez internetu. SynTalk można odinstalować z listy zainstalowanych aplikacji Windows.

W menu Start wybierz **Ustawienia SynTalk SAPI 5 x64** lub **Ustawienia SynTalk SAPI 5 x86**. Na kartach **Głos**, **Przerwy** i **Wymowa** ustawisz m.in. zwiększenie tempa, intonację, odczyt liczb i powtórzeń. Na karcie **Wymowa** możesz też włączyć **Czytaj znaki interpunkcyjne**. Ta opcja stosuje historyczne reguły odczytu znaków SynTalk. **Zapisz i odsłuchaj** zapisuje ustawienia i czyta próbkę. Każda architektura ma własny plik `Settings\speech.json` w katalogu instalacji. Zapis obowiązuje od następnej wypowiedzi.

W NVDA otwórz plik `.nvda-addon`, potwierdź instalację i uruchom NVDA ponownie. Naciśnij **NVDA+Ctrl+S** i wybierz **Neurosoft SynTalk**. Dodatek zawiera pliki głosu oraz bibliotekę syntezy ładowaną bezpośrednio przez NVDA. Do korzystania z niego wystarczy NVDA.

## Tempo i wysokość

Tempo, wysokość, głośność i intonację można zmieniać w ustawieniach mowy NVDA i na szybkim pierścieniu. Wysokość przy 50% odpowiada neutralnej wartości oryginału, a krańce suwaka pokrywają jego zakres. W panelu SAPI 5 wysokość ma zakres od −12 do +16 półtonów. Domyślna intonacja to 0. Wyższe wartości wzmacniają wzrost wysokości na końcu pytań typu „Czy…?” oraz opadanie w oznajmieniach, wykrzyknieniach i pytaniach rozpoczynanych np. przez „gdzie” lub „kiedy”. „Zwiększenie tempa” mnoży tempo przez 1,7 w całym zakresie suwaka. W panelu ustawień głosu są też dodatkowe przerwy od 0 do 1000 ms między słowami, zdaniami i akapitami oraz sposób czytania liczb i powtórzeń. Pusty wiersz oddziela akapity. Inne programy SAPI 5 mogą ustawiać tempo przez `SpVoice.Rate` w zakresie od −10 do +10, a wysokość przez znacznik SAPI XML.

W panelu ustawień głosu NVDA „Odczyt godzin” pozwala wybrać zegar 12- lub 24-godzinny i odczyt potoczny, np. „wpół do dziewiątej”. Ustawienia „Odczyt dat” i „Odczyt godzin” pozwalają też osobno wybrać czytanie liczb i separatorów, np. „osiem dwukropek zero pięć”. Ustawienia formatu działają przy czytaniu pełnych liczb.

Opcja „Krótki format daty Windows” rozpoznaje datę liczbową zgodnie z kolejnością i separatorem ustawionymi w Windows. Obsługuje formaty z kropką, ukośnikiem i łącznikiem, np. `17.10.2026`, `10/17/2026` lub `2026-10-17`. Przy innym formacie ustawionym w systemie syntezator używa domyślnych reguł daty.

„Rytm mowy” pozwala wyraźnie oddzielać kolejne słowa krótką pauzą. Można ją wydłużyć suwakiem dodatkowej przerwy między słowami. Przy odczycie cyfra po cyfrze przecinek dziesiętny jest wymawiany jako „przecinek”.

W ustawieniu „Powtórzenia znaków” możesz wybrać zliczanie, odczyt każdego znaku lub „Czytaj jako zwykły tekst (SynTalk 1.6)”. W trzecim trybie zapis taki jak `uuuuuu` jest przetwarzany jak zwykły wyraz. Działają też reguły literowania skrótów, np. dla `AAAA`.

Nazwy znaków są odczytywane według globalnego poziomu interpunkcji i symboli NVDA. „Czytaj spacje” wypowiada nazwę zwykłej spacji. Twarda spacja w liczbie, np. „1 234”, pozostaje separatorem tysięcy.

„Zachowuj nosowe «ą» i «ę»” przywraca historyczny wariant wymowy, m.in. w słowach „kąt”, „pięć” i „idę”.

W NVDA i panelu SAPI 5 możesz osobno wyłączyć automatyczne literowanie skrótów, rozpoznawanie adresów i słownik wymowy. Wyłączenie słownika pomija rozwinięcia takie jak „np.”. Opcja „Literuj W i Z zależnie od kontekstu” dotyczy samodzielnych wielkich liter i działa przy włączonym literowaniu skrótów. Poziom interpunkcji i symboli NVDA nadal określa, które nazwy znaków odczytuje czytnik.

```xml
<pitch middle="+5">Ten fragment ma wyższy głos.</pitch>
```

Odtworzony silnik SynTalk 1.6 generuje mowę w tempie i wysokości wyjściowej głosu. Sonic reguluje tempo i wysokość dźwięcznych części mowy niezależnie w NVDA oraz w obu wariantach SAPI 5. Przy zmianie wysokości silnik dostosowuje też barwę „s”, „ś”, „sz”, „c”, „ć” i „cz”, korzystając z oryginalnych banków głosu i zachowując czas trwania głosek. NVDA podaje kolejne fragmenty do odtwarzacza `nvwave`.

## Budowanie i test

Do kompilacji samego rdzenia wystarczą CMake 3.20 lub nowszy i kompilator C++20. W Windows użyj narzędzi Visual C++ z obsługą obu architektur. Polecenia PowerShell uruchom w katalogu głównym projektu.

```powershell
cmake -S Syntalk.Native -B build/x64 -A x64
cmake --build build/x64 --config Release
cmake -S Syntalk.Native -B build/x86 -A Win32
cmake --build build/x86 --config Release
```

Do testów i pakowania utwórz katalog `Syntalk.LegacyHost/runtime` i umieść w nim pliki `pln_11.als`, `pln_22.als` i oryginalny `client.exp` z wersji 1.6.0.8. Samym testom możesz wskazać inny katalog przez `-DSYNTALK_RUNTIME_DIR=<ścieżka>` przy konfiguracji CMake. Testy korzystają z oryginalnego słownika. Pakiety budują polski wariant z regułami z `packaging/polish-overrides.txt`.

```powershell
ctest --test-dir build/x64 -C Release --output-on-failure
ctest --test-dir build/x86 -C Release --output-on-failure
```

Na czystej kopii projektu poniższe polecenia przygotują pliki w `installfiles`. Wymagają także dostępu do internetu przy pierwszym pobieraniu zależności.

```powershell
.\Build-Installer.ps1
.\Build-NvdaAddon.ps1
```

Skrypt `Build-Installer.ps1` buduje oba instalatory SAPI 5 przy użyciu SDK .NET 10, Inno Setup 6, CMake, Visual C++ i PowerShella. Sprawdza sumy kontrolne instalatorów .NET i źródeł Sonic. Skrypt `Build-Package.ps1` buduje pliki do testów w centralnym katalogu roboczym.

Dodatek NVDA buduje niezależny skrypt `Build-NvdaAddon.ps1`. Potrzebuje CMake oraz Visual C++ z obsługą x86 i x64.

Gotowy dodatek możesz sprawdzić w Pythonie 3.13 bez uruchamiania NVDA. Test rozpakowuje paczkę do katalogu tymczasowego, sprawdza obie architektury bibliotek i uruchamia syntezę w architekturze interpretera. Poniższe polecenie dotyczy wersji 1.6.132.

```powershell
py -3.13 -B -X utf8 tests/Verify-NvdaBundle.py installfiles/SynTalk-1.6.132.nvda-addon .
```

Test syntezy dla obu architektur uruchamia `tests\SmokeTest-All.ps1` w PowerShellu x64. Test potrzebuje .NET 10 w obu architekturach. Opcjonalny argument `-EventProbeDirectory` wskazuje katalog sond `x64.exe` i `x32.exe` zbudowanych z `tests\Sapi5-Events.cpp` przy użyciu Visual C++ i bibliotek Windows SDK `sapi.lib`, `ole32.lib`, `oleaut32.lib`, `uuid.lib`.

## Port silnika w C++

`Syntalk.Native` odczytuje dane głosu SynTalk 1.6 oraz słownik `client.exp`. Zamienia polski tekst, skróty, liczby, daty i godziny na PCM. Biblioteka działa w architekturze programu SAPI 5 lub NVDA. Testy CMake i CTest porównują obie bazy głosu i próbki zdań z oryginalnym silnikiem po kompilacji z `-A Win32` i `-A x64`.

Silnik rozpoznaje banki głosu SALS, ALOF i SALU po nagłówku pliku. Gotowe paczki zawierają banki SALS z SynTalk 1.6.0.8. Jeśli format banku SALU wyznacza jednostkę dłuższą od zapisanej krzywej, silnik zachowuje czas trwania tej jednostki i wypełnia brakującą część ciszą. Testy ALOF korzystają z plików `.alf` w materiałach Gregory. Opcjonalny test SALU korzysta z dwóch banków zapisanych przez oryginalny silnik. Ich katalog wskazuje parametr CMake `SYNTALK_SALU_REFERENCE_DIR`.

Bibliotekę statyczną `syntalk_voice` można wywołać bez SAPI i NVDA przez `streamPolishPhrase` lub `synthesizePolishPhrase` z nagłówka `Syntalk.Native/PolishSpeech.h`. Wejście to tekst w CP1250, a wynik to próbki mono PCM 16 bitów przy 22 050 Hz. Pierwsza funkcja przekazuje próbki w trakcie syntezy, druga zwraca cały bufor. Domyślnie obie używają kolejki SynTalk 1.6.0.8. Obejmuje ona obsługę `\Pau=0\`, separatorów po zdaniu i zakładek. Aby wybrać syntezę bezpośrednią, ustaw `PolishSpeechOptions::legacyAudioQueue` na `false`.

W C++ wskaźnik `dictionary = nullptr` wyłącza słownik zewnętrzny. Nadal działają wbudowane nazwy znaków, rozpoznawanie adresów i powtórzeń. Do porównań z SynTalk 1.6.0.8 z włączonym słownikiem przekaż `PolishDictionary` z oryginalnego pliku `client.exp`.

Rozwinięcia słownikowe korzystają z bieżących ustawień odczytu liczb, dat, godzin, adresów, emotikonów i powtórzeń. Na przykład wpis rozwijający skrót do `10.12.2024` respektuje ustawienie `convertDates`. W trybie historycznym znaczniki rozwinięcia wskazują pozycję klucza w tekście wejściowym.

Domyślne `PolishSpeechOptions::decimals` w C++ odtwarza odczyt przecinka z SynTalk 1.6.0.8. Oryginał bierze pod uwagę osiem pierwszych cyfr po przecinku i podaje nazwę mianownika do sześciu miejsc. Przy liczniku przekraczającym 999 999 silnik wybiera bezpieczny odczyt pełnej wartości, ponieważ oryginał może wtedy ulec awarii. Ustawienie `PolishDecimalReading::fullPrecision` zachowuje wszystkie cyfry. Z tej opcji korzystają SAPI i NVDA.

W C++ ustawienie `separateDigits = true` włącza historyczny tryb `ConvertNumber=No`. SynTalk nadal rozpoznaje daty, godziny, adresy i powtórzenia. W zapisie `2,42` czyta „dwa oraz cztery dwa”. Aby czytać zapis dosłownie, ustaw też `legacyDigitConversion = false`. Tak działają SAPI i NVDA.

Przy podziale tekstu w `streamPolishPhrase` zachowaj `PolishSpeechState` i `LegacyQueueState` między wywołaniami. W `spokenLength` podaj liczbę bajtów bieżącego fragmentu. Dalszy tekst możesz przekazać jako podgląd. Przy kolejnym wywołaniu podaj te bajty ponownie. Ustaw `continuesUtterance = true`, jeżeli za podglądem pozostał jeszcze tekst. Kolejka historyczna może wstrzymać otwarty plan, ponieważ późniejsze polecenie rytmu wpływa na wcześniejsze słowa. Przy ostatnim wywołaniu przekaż cały pozostały tekst i ustaw `continuesUtterance = false`. Przy odbiorze tekstu bez podglądu możesz też użyć `PolishSpeechStream`.

Opcjonalny odbiornik `sourceMarker` włącza historyczną kolejkę i zwraca pozycje w tekście w chwili ich wystąpienia w strumieniu. Ten sam offset może pojawić się kilka razy, np. przy rozwijaniu liczb. Do podświetlania słów użyj `wordBoundary`, który zwraca początek i długość słowa. Gdy silnik wypowiada długi ciąg częściami, kolejne zakresy obejmują odpowiednie części tekstu.

W `streamPolishPhrase` odbiorniki domyślnie liczą bajty od początku fragmentu. Ustaw `PolishSpeechOptions::absoluteSourceOffsets = true` i zachowaj kolejkę przez całą wypowiedź, żeby otrzymać pozycje także dla słów i nazw nagrań przekazanych we wcześniejszych fragmentach. `PolishSpeechStream` zawsze liczy pozycje od początku wypowiedzi. W interfejsie Windows `SynTalkRenderWithLookaheadV7` flaga `1u << 25` włącza pozycje słów od początku wypowiedzi w jednostkach UTF-16. Przekazuj tę samą kolejkę i tę samą flagę w kolejnych wywołaniach.

W trybie historycznym bez dodatkowej intonacji `unitBoundary` przekazuje identyfikator jednostki głosu, długość w próbkach i informację o akcencie. Działa również w `PolishSpeechStream::feed`. Pauzy mają identyfikatory od 106 do 110. Jednostka o zerowej długości dostaje znacznik tylko wtedy, gdy w tym samym buforze występuje po niej dźwięk. Dla ciszy dodanej przez ustawienia użytkownika identyfikator wynosi 0.

Odbiornik `destinationMarker` udostępnia kolejność zdarzeń oryginalnego wyjścia audio dla domyślnych ustawień C++. Przekazuje zakładki, zmiany parametrów, jednostki głosu i pozycje w całej wypowiedzi. Po ostatniej próbce syntezy wysyła `0x5ffff`. Przy samym nagraniu lub pustej wypowiedzi ten sygnał nie występuje. Aby odtworzyć pełną kolejność przy podziale tekstu, zachowaj jeden `LegacyQueueState` lub użyj `PolishSpeechStream`.

W C++ `SalsVoice::pauseMs` określa długości pauz `p003`, `p010`, `p050` i `p100` w milisekundach. Domyślne wartości to 30, 70, 200 i 500. Aby odtworzyć zmianę z panelu SynTalk 1.6.0.8, ustaw je w banku 22 050 Hz przed syntezą. Polecenie `\Pau=150\` nadal wstawia 150 ms ciszy.

W C++ silnik domyślnie rozpoznaje `\Wav="plik.wav"\` i `\Dlg\` także bez funkcji zwrotnej. Aby odtworzyć nagranie, przekaż `linkedAudio`. Funkcja otrzymuje pozycję i długość nazwy pliku w tekście. Aplikacja dostarcza próbki nagrania do tego samego wyjścia co mowę. W kolejce historycznej wywołanie następuje przed mową z planu zawierającego polecenie. Ustaw `legacyLinkedAudioOrder = false`, aby odtwarzać nagranie w miejscu polecenia, jak w SAPI 5.

Funkcja `settingsDialog` obsługuje `\Dlg\` również w `PolishSpeechStream::feed`. Gdy aplikacja ma samodzielnie włączać te polecenia, ustaw `legacyControlTags = false` i przekaż funkcję tylko dla wybranej operacji.

W C++ `initialVolume` ustawia początkową głośność nowej wypowiedzi lub strumienia. Silnik używa dolnych 16 bitów. Domyślne `65535` daje pełną głośność, a `0` daje cichy dźwięk. Polecenie `\Rst\` przywraca pełny poziom. Gdy przekazujesz własny `PolishSpeechState`, silnik kontynuuje od zapisanego w nim poziomu.

W surowym tekście CP1250 silnik domyślnie pomija znak wysuwu strony `0x0C`. Ustaw `interpretFormFeed = true`, aby oznaczał granicę akapitu. Włączenie pauzy między akapitami lub intonacji również aktywuje tę interpretację. Adaptery Windows używają jej domyślnie.

Przy zachowaniu stanu kolejki silnik wypowiada całe słowo, liczbę lub datę w tym fragmencie, w którym zaczyna się zapis. Podaj w podglądzie pełną końcówkę takiego zapisu i przekaż ją ponownie w następnym fragmencie. Kolejka zapamięta, ile bajtów już przeczytała. W tym trybie stosuj podgląd do 512 bajtów.

Jeżeli tekst dociera bez podglądu, użyj `PolishSpeechStream`. Utwórz go dla jednej wypowiedzi i przekazuj kolejne fragmenty CP1250 przez `feed`. Ostatni fragment oznacz argumentem `final = true`. Możesz też zakończyć wypowiedź pustym fragmentem. Silnik korzysta z historycznej kolejki i przechowuje niedokończony tekst do rozpoznania końca planu lub wypowiedzi. Plan może się skończyć po 2048 krokach parsera także w tekście bez interpunkcji. Strumień czeka na domknięcie poleceń takich jak `Alf`, `Com` i `Ctx`, zanim potraktuje zawartą w nich kropkę jako koniec zdania. Odbiornik znaczników dostaje pozycje względem początku całej wypowiedzi. Banki głosu i słownik muszą być dostępne przez cały czas działania strumienia.

Polecenie `\RmS=1\` przełącza na wewnętrzną tablicę nazw znaków SynTalka. Przykładowo znak `#` w tym trybie brzmi „hasz” również przy własnym wpisie dla tego znaku w słowniku. Polecenie `\RmS=0\` przywraca zwykły odczyt.

Alternatywnie każdy bank może być katalogiem `pln_22` lub `pln_11` w katalogu `runtime`. Ma zawierać komplet oryginalnie nazwanych jednostek z odpowiedniego banku, w postaci SWAV `.spl` albo par AU μ-law mono `.au` i kroków `.stp`. Gdy obecny jest odpowiedni plik `.als`, silnik używa jego. Do prób katalogów jednostek służy parametr CMake `SYNTALK_UNIT_DIRECTORY_REFERENCE_DIR`.

Silnik zlicza powtórzenia wielu znaków, w tym liter, cyfr i par znaków. Odczytuje też typowe adresy WWW i e-mail. Pełny zakres adresów, nietypowa interpunkcja i intonacja oryginału nadal wymagają porównań.

Opcja „Kultowe dzwonienie” w ustawieniach głosu NVDA i na karcie **Wymowa** w panelu SAPI 5 jest domyślnie zaznaczona. Oddzielny ciąg naprzemiennych liter `iy` lub `yi` odtwarza charakterystyczny dźwięk SynTalka 1.6. Po odznaczeniu te litery są czytane pojedynczo jako „i” i „igrek”.

W SAPI 5 klasyczne emotikony takie jak `:-)` i `:-(` mają historyczne nazwy „uśmiechlnik” i „smutecznik”. W NVDA nazwy symboli podaje NVDA zgodnie z poziomem interpunkcji.

Na karcie **Wymowa** w panelu SAPI 5 można wyłączyć nazwy klasycznych emotikonów. Po włączeniu opcji **Otwieraj ustawienia poleceniem Dlg** na karcie **Głos** aplikacje SAPI 5 mogą przekazać w tekście `\Dlg\`, aby po syntezie otworzyć kartę **Wymowa**. Zapisane ustawienia obowiązują od następnej wypowiedzi.

Przy czytaniu pełnych liczb ułamki zapisane po przecinku do dziewięciu miejsc mają nazwę mianownika. Dłuższy ułamek silnik czyta cyfra po cyfrze po słowie „przecinek”.

SynTalk czyta zapisy takie jak `5½` i `5 ½` jako „pięć i pół”. W NVDA nadana przez użytkownika nazwa symbolu zachowuje pierwszeństwo, a samodzielny znak ułamka podlega regułom symboli NVDA.

Twarda spacja i wąska twarda spacja łączą trzycyfrowe grupy, np. „1 234,56”. NVDA może zamienić te znaki na zwykłą spację podczas normalizacji tekstu, więc dodatek rozpoznaje również trzycyfrowe grupy z pojedynczą zwykłą spacją. W trybie „Cyfra po cyfrze” słychać każdą cyfrę.

W tekście przekazanym bezpośrednio do silnika działają dawne znaczniki SynTalk 1.6. `\pau=150\` wstawia 150 ms ciszy i pozwala następnej frazie rozpocząć własny kontur intonacji. `\vol=20000\` zmienia głośność, a `\rst\` przywraca wartości początkowe. `\pit=200\` i `\spd=100\` odtwarzają ten sam historyczny tryb, w którym zmieniają się jednocześnie tempo i wysokość. Niezależne ustawienia NVDA i SAPI 5 działają przez Sonic. `\mrk=42\` daje zdarzenie zakładki w SAPI 5. Zmiany przechodzą między buforami tego samego wywołania syntezy.

`\pau=0\` zachowuje działanie SynTalk 1.6.0.8. Przy pustym buforze może pominąć tekst do kolejnej granicy planu, np. w `\pau=0\ Ala. Ola.` słychać „Ola”. Gdy bieżący bufor zawiera już mowę, zero nie ucina dalszego tekstu.

`\RmS=1\` przełącza na czytanie nazw poszczególnych znaków, a `\RmS=0\` przywraca zwykły odczyt. W NVDA nazwy interpunkcji nadal zależą od poziomu symboli czytnika. `\RmW=1\` oddziela wyrazy krótkimi przerwami, a `\RmW=0\` przywraca płynny odczyt. `\Rst\` resetuje oba tryby.

W SAPI 5 polecenie `\Wav="dzwonek.wav"\` wstawia nagranie w trakcie mowy. Włącz **Odtwarzaj nagrania Wav** na karcie **Głos** i umieść plik w `Settings\Audio` danej instalacji. Podaj samą nazwę pliku. Obsługiwane są WAV PCM 8- i 16-bit oraz AU μ-law mono. Do normalnego odtwarzania użyj nagrania mono 22050 Hz. SynTalk odczytuje próbki bez zmiany częstotliwości, a kanały WAV interpretuje kolejno jako próbki mono. Historyczne pliki ALOF, SWAV, SALS i SALU wstawiają zawartość pierwszego bloku danych jako próbki. Mowa trwa dalej, jeśli nagrania brakuje lub jego format jest nieobsługiwany.

## Zgodność z oryginałem

Wyniki dla [v0.1.3](https://github.com/Pates2004/syntalk-1.6-decompilation/releases/tag/v0.1.3) dotyczą każdej architektury osobno. W pierwszych trzech grupach punktem odniesienia był SynTalk 1.6.0.8. Dwie ostatnie sprawdzają spójność samego portu. Zakresy prób częściowo się pokrywają.

| Porównanie | x86 | x64 |
| --- | ---: | ---: |
| Próbki PCM przy ustawieniach historycznych | 1064/1064 | 1064/1064 |
| PCM, kolejność jednostek głosu i zdarzeń | 326/326 | 326/326 |
| PCM i zdarzenia przy granicy 2048 kroków parsera | 128/128 | 128/128 |
| Podział tekstu wokół poleceń względem pełnej wypowiedzi | 2032/2032 | 2032/2032 |
| Długość i odcisk PCM przy podawaniu po bajcie, z odbiornikiem zdarzeń i bez niego | 632/632 | 632/632 |

Podstawowy test `sals_voice` z [instrukcji budowania](#budowanie-i-test) wystarczy do sprawdzenia rdzenia z własnymi bankami i słownikiem. Aby dodatkowo porównać próbki z oryginałem, ustaw `SYNTALK_REFERENCE_DIR` przy konfiguracji CMake. Test `sals_reference` odczytuje z tego katalogu `OriginalFullUnits.pcm` oraz pary plików `*-unit-plan.txt` i `*-sentence.pcm` dla ośmiu przykładów z funkcji `checkSentencePlans` w [SalsVoiceTest.cpp](tests/SalsVoiceTest.cpp). Pełne serie z tabeli korzystały też z lokalnych narzędzi porównawczych i nagrań wzorcowych.

Wyniki potwierdzają zgodność 1:1 w tych próbach. Przy długich ułamkach port chroni przed awarią oryginału. W SAPI 5 i NVDA osobna regulacja tempa i wysokości, dodatkowa intonacja oraz polski słownik mogą zmieniać wynik syntezy.

Dodatek 1.6.132 sprawdzono z modułami NVDA 2026.3.2 i 2026.3.3 poza działającym czytnikiem. W obu wersjach przeszło 680 prób podziału akapitów, 29 porównań PCM oraz sprawdzenie interpunkcji, intonacji i kultowego dzwonienia. Próby korzystały z bufora PCM zamiast urządzenia audio.

## Pochodzenie składników

- **Port SynTalk** powstał w wyniku dekompilacji i analizy biblioteki x86 firmy Neurosoft. W repozytorium są źródła rdzenia C++20, integracji SAPI 5, panelu ustawień, sterownika NVDA, narzędzia porównawczego i testów.
- **Dane głosu i słownik** pochodzą z instalatora SynTalk 1.6.0.8. Oryginalne biblioteki, banki głosu, słownik i gotowe pakiety pozostają poza repozytorium. Prawa do oryginalnego programu i danych należą do ich właścicieli.
- **Słownik pakietów** przygotowuje lokalnie [Copy-PolishDictionary.ps1](packaging/Copy-PolishDictionary.ps1). Skrypt ogranicza wpisy do polskiej wymowy i dodaje literowanie wybranych skrótów. Jeśli istnieje lokalny plik `Syntalk.Native/polish-dictionary.txt`, korzysta z niego w pierwszej kolejności.
- **Oryginalne biblioteki** `SynTalk.dll` i `SPEECH.DLL` służą do porównań przez [Syntalk.LegacyHost](Syntalk.LegacyHost/Program.cs). Rdzeń, SAPI 5 i dodatek NVDA korzystają z portu C++.
- **Sonic** odpowiada za regulację tempa i wysokości. [Build-Sonic.ps1](packaging/Build-Sonic.ps1) pobiera określoną wersję źródeł i sprawdza ich sumy. Informacje o pochodzeniu i licencji Sonic znajdują się w [THIRD-PARTY-NOTICES.md](THIRD-PARTY-NOTICES.md).
