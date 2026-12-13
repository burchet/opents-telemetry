# Keep own paths and hosts here.
-include local.mk

GAME    ?= $(HOME)/speicher/SteamLibrary/steamapps/common/Command & Conquer Tiberian Sun
OUT     ?= build
BOX     ?= distrobox enter arch --
CXX     := x86_64-w64-mingw32-g++
FLAGS   := -std=c++20 -O2 -Wall -Wextra -I$(OUT) -Isrc -D_WIN32_WINNT=0x0A00
SOURCES := src/proxy.cpp src/telemetry.cpp src/http.cpp $(OUT)/dashboard.cpp
PORT    ?= 8765
RELEASE := build/opents
PACKAGE := version.dll tui.py report.py README.md LICENSE

all: build deploy

deps:
	$(BOX) sudo pacman -S --needed --noconfirm mingw-w64-gcc llvm python

build: $(OUT)/version.dll

$(OUT)/offsets.h: gen_offsets.py | $(OUT)/.dir
	$(BOX) python3 gen_offsets.py "$(GAME)/Game.exe" "$(GAME)/Game.pdb" $@

$(OUT)/dashboard.cpp: src/dashboard.html embed.py | $(OUT)/.dir
	python3 embed.py $< $@

$(OUT)/version.dll: $(SOURCES) src/version.def src/telemetry.h src/json.h src/analysis.h src/recorder.h $(OUT)/offsets.h
	$(BOX) $(CXX) $(FLAGS) -shared -static -s -o $@ $(SOURCES) src/version.def -lws2_32

$(OUT)/.dir:
	mkdir -p $(OUT) && touch $@

deploy: build
	cp $(OUT)/version.dll "$(GAME)/version.dll"

undeploy:
	rm -f "$(GAME)/version.dll"

# Copies the mod to a Windows PC over SSH.
# Its Game.exe may differ, so build separately.
remote:
	mkdir -p build/remote/game
	scp "$(PC):$(PC_GAME)/Game.exe" "$(PC):$(PC_GAME)/Game.pdb" build/remote/game/
	$(MAKE) build OUT=build/remote GAME=build/remote/game
	scp build/remote/version.dll "$(PC):$(PC_GAME)/version.dll"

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
fetch: | $(OUT)/.dir
	rm -rf $(RELEASE) && mkdir -p $(RELEASE)
	gh release download -R OpenTS-Developers/OpenTS -p '*-x64.zip' -D $(RELEASE)
	python3 -m zipfile -e $(RELEASE)/*-x64.zip $(RELEASE)
	basename $(RELEASE)/*-x64.zip .zip > $(RELEASE)/name

# Builds against that release and zips it.
package: fetch
	rm -f $(OUT)/offsets.h $(OUT)/version.dll
	$(MAKE) build GAME=$(RELEASE) BOX="$(BOX)"
	rm -f build/telemetry-*.zip
	cp tui.py report.py README.md LICENSE build/
	cd build && python3 -m zipfile -c telemetry-$$(cat opents/name).zip $(PACKAGE)

clean:
	rm -rf build

.PHONY: all deps build deploy undeploy remote serve tui report run test fetch package clean
