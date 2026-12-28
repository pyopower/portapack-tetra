# Host checks of the TETRA decoders (same headers as the firmware), for captures on a PC.
#   make            tetra_iq, tetra_sig_host, tea_host and dmo_tx_test (need nothing else)
#   make dmo        dmo_oracle and dmo_host (TETRA DMO receiver checked against libtetra): need libtetra
#                   (https://github.com/sp5wwp/libtetra, tested at 34944fd) in ../ref/libtetra, built in build/, and
#                   for dmo_host the ETSI codec and mbelib-neo as for make etsi
#   make dmo_bench  direct mode with noise and fading added to a signal of libtetra's tetra_dmo_gen
#   make etsi       speech_cmp and tetra_voice_host: need ../tools/get_etsi_codec.sh run once, and mbelib-neo
#                   built in ../mbelib-neo/build (cmake -S ../mbelib-neo -B ../mbelib-neo/build && cmake --build ../mbelib-neo/build)
CXX ?= g++
CC ?= gcc
CXXFLAGS ?= -O2
NEO = ../mbelib-neo
ETSI_O = etsi/cdec_tet.o etsi/sub_cd.o etsi/tetra_op.o

all: tetra_iq tetra_sig_host tea_host dmo_tx_test
TEA = ../firmware-dv/common/tetra_tea.c
etsi: speech_cmp tetra_voice_host
dmo: dmo_oracle dmo_host
LT = ../ref/libtetra

tetra_iq: tetra_iq.cpp
	$(CXX) $(CXXFLAGS) -o $@ $<
tetra_sig_host: tetra_sig_host.cpp $(TEA)
	$(CXX) $(CXXFLAGS) -I../firmware-dv/common -o $@ $^
tea_host: tea_host.cpp $(TEA)
	$(CXX) $(CXXFLAGS) -std=gnu++17 -I../firmware-dv/common -o $@ $^
etsi/%.o: etsi/%.c
	$(CC) -O2 -w -c -o $@ $<
speech_cmp: speech_cmp.cpp $(ETSI_O)
	$(CXX) $(CXXFLAGS) -o $@ $^
tetra_voice_host: tetra_voice_host.cpp $(ETSI_O)
	$(CXX) $(CXXFLAGS) -I$(NEO)/include -I$(NEO)/build/include -o $@ $^ $(NEO)/build/libmbe-neo.a -lm
dmo_tx_test: dmo_tx_test.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 -I../firmware-dv/common -o $@ $< -lm
dmo_bench: dmo_bench.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 -I../firmware-dv/common -o $@ $<
dmo_oracle: dmo_oracle.cpp
	$(CXX) $(CXXFLAGS) -std=gnu++17 -I$(LT)/include -I$(LT)/build/generated -o $@ $< $(LT)/build/libtetra.a -lm
dmo_host: dmo_host.cpp $(ETSI_O)
	$(CXX) $(CXXFLAGS) -std=gnu++17 -I$(LT)/include -I$(LT)/build/generated -I$(NEO)/include -I$(NEO)/build/include \
		-o $@ $^ $(LT)/build/libtetra.a $(NEO)/build/libmbe-neo.a -lm
clean:
	rm -f tetra_iq tetra_sig_host tea_host speech_cmp tetra_voice_host dmo_tx_test dmo_bench dmo_oracle dmo_host etsi/*.o
.PHONY: all etsi clean
