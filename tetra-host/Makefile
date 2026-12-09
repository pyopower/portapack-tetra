# Host checks of the TETRA decoders (same headers as the firmware), for captures on a PC.
#   make            tetra_iq and tetra_sig_host (need nothing else)
#   make etsi       speech_cmp and tetra_voice_host: need ../tools/get_etsi_codec.sh run once, and mbelib-neo
#                   built in ../mbelib-neo/build (cmake -S ../mbelib-neo -B ../mbelib-neo/build && cmake --build ../mbelib-neo/build)
CXX ?= g++
CC ?= gcc
CXXFLAGS ?= -O2
NEO = ../mbelib-neo
ETSI_O = etsi/cdec_tet.o etsi/sub_cd.o etsi/tetra_op.o

all: tetra_iq tetra_sig_host
etsi: speech_cmp tetra_voice_host

tetra_iq: tetra_iq.cpp
	$(CXX) $(CXXFLAGS) -o $@ $<
tetra_sig_host: tetra_sig_host.cpp
	$(CXX) $(CXXFLAGS) -o $@ $<
etsi/%.o: etsi/%.c
	$(CC) -O2 -w -c -o $@ $<
speech_cmp: speech_cmp.cpp $(ETSI_O)
	$(CXX) $(CXXFLAGS) -o $@ $^
tetra_voice_host: tetra_voice_host.cpp $(ETSI_O)
	$(CXX) $(CXXFLAGS) -I$(NEO)/include -I$(NEO)/build/include -o $@ $^ $(NEO)/build/libmbe-neo.a -lm
clean:
	rm -f tetra_iq tetra_sig_host speech_cmp tetra_voice_host etsi/*.o
.PHONY: all etsi clean
