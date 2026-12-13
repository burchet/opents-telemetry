GAME    ?= $(HOME)/speicher/SteamLibrary/steamapps/common/Command & Conquer Tiberian Sun
BOX     ?= distrobox enter arch --
CXX     := x86_64-w64-mingw32-g++
FLAGS   := -std=c++20 -O2 -Wall -Wextra -Ibuild -Isrc -D_WIN32_WINNT=0x0A00
SOURCES := src/proxy.cpp src/telemetry.cpp src/http.cpp build/dashboard.cpp
PORT    ?= 8765
RELEASE := build/opents
PACKAGE := version.dll tui.py report.py README.md LICENSE

all: build deploy

deps:
	$(BOX) sudo pacman -S --needed --noconfirm mingw-w64-gcc llvm python

build: build/version.dll

build/offsets.h: gen_offsets.py | build/.dir
	$(BOX) python3 gen_offsets.py "$(GAME)/Game.exe" "$(GAME)/Game.pdb" $@

build/dashboard.cpp: src/dashboard.html src/pixel.woff embed.py | build/.dir
	python3 embed.py $< $@

build/version.dll: $(SOURCES) src/version.def src/telemetry.h src/json.h src/analysis.h src/recorder.h build/offsets.h
	$(BOX) $(CXX) $(FLAGS) -shared -static -s -o $@ $(SOURCES) src/version.def -lws2_32

build/.dir:
	mkdir -p build && touch $@

deploy: build
	cp build/version.dll "$(GAME)/version.dll"

undeploy:
	rm -f "$(GAME)/version.dll"

# Opens the live dashboard.
serve:
	xdg-open http://localhost:$(PORT)/

# Follows the game in a terminal.
tui:
	python3 tui.py --port $(PORT)

# Reports on the newest recorded match.
report:
	python3 report.py "$$(ls -t "$(GAME)"/Telemetry/*.jsonl | head -1)"

# Starts the game through Steam.
run:
	steam steam://rungameid/2229880

# Plays an AI match in a sandbox.
test: build
	test/sandbox.sh "$(GAME)"

# Downloads the newest OpenTS release.
fetch: | build/.dir
	rm -rf $(RELEASE) && mkdir -p $(RELEASE)
	gh release download -R OpenTS-Developers/OpenTS -p '*-x64.zip' -D $(RELEASE)
	python3 -m zipfile -e $(RELEASE)/*-x64.zip $(RELEASE)
	basename $(RELEASE)/*-x64.zip .zip > $(RELEASE)/name

# Builds against that release and zips it.
package: fetch
	rm -f build/offsets.h build/version.dll
	$(MAKE) build GAME=$(RELEASE) BOX="$(BOX)"
	rm -f build/telemetry-*.zip
	cp tui.py report.py README.md LICENSE build/
	cd build && python3 -m zipfile -c telemetry-$$(cat opents/name).zip $(PACKAGE)

clean:
	rm -rf build

.PHONY: all deps build deploy undeploy serve tui report run test fetch package clean
