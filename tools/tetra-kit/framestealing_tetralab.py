"""TetraLab (app/src/main/cpp): frame stealing, igual que en tetra-kit, con el callback de voz."""
import runpy, sys

def ed(p, pairs):
    s = open(p).read()
    for a, b in pairs:
        if s.count(a) != 1:
            raise SystemExit("%s: %d coincidencias de %r" % (p, s.count(a), a[:90]))
        s = s.replace(a, b)
    open(p, "w").write(s)

# ---- decoder/mac (mismo código que tetra-kit)
ed("decoder/mac/mac.h", [
    ("        uint8_t m_secondSlotStolenFlag;                                         ///< 1 if second slot is stolen\n",
     "        uint8_t m_secondSlotStolenFlag;                                         ///< 1 if second slot is stolen\n"
     "        uint8_t m_frameStealing = 0;                                            ///< frame stealing of the TCH_S sent to U-plane: 0 none, 1 first half slot stolen, 2 both\n"),
])
ed("decoder/mac/mac.cc", [
    ("""        // BKN1 block - always SCH/HD (CP channel)
        bkn1 = vectorExtract  (data, 14, 216);
        bkn1 = descramble(bkn1, 216, m_tetraCell->getScramblingCode());         // descramble
""", """        // BKN1 block - always SCH/HD (CP channel)
        bkn1 = vectorExtract  (data, 14, 216);
        bkn1 = descramble(bkn1, 216, m_tetraCell->getScramblingCode());         // descramble
        std::vector<uint8_t> bkn1Raw = bkn1;                                    // kept for the speech frame sent on frame stealing
"""),
    ("""        // BKN2 block - SCH/HD or BNCH
        bkn2 = vectorExtract(data, 282, 216);
        bkn2 = descramble(bkn2, 216, m_tetraCell->getScramblingCode());         // descramble
""", """        // BKN2 block - SCH/HD or BNCH
        bkn2 = vectorExtract(data, 282, 216);
        bkn2 = descramble(bkn2, 216, m_tetraCell->getScramblingCode());         // descramble
        std::vector<uint8_t> bkn2Raw = bkn2;                                    // second half slot may still carry speech (TCH/S)
"""),
    ("""            else                                                                // second slot not stolen, so it is still traffic mode
            {
                // do nothing, TCH/4.2 and 2.8 not taken into account
            }
""", """            else                                                                // second slot not stolen, so it is still traffic mode
            {
                // TCH/4.2 and 2.8 are still not taken into account
            }

            // Frame stealing: send the speech frame anyway, so the codec decodes the speech left in the
            // second half slot and conceals the stolen one(s) instead of the call losing 60 ms.
            m_frameStealing = m_secondSlotStolenFlag ? 2 : 1;
            serviceUpperMac(Pdu(vectorAppend(bkn1Raw, bkn2Raw)), TCH_S);
            m_frameStealing = 0;
"""),
    ("            m_uPlane->service(pdu, TCH_S, m_tetraTime, m_macAddress, m_macState, m_usageMarkerEncryptionMode[(uint8_t)m_macState.downlinkUsageMarker]);\n",
     "            m_uPlane->service(pdu, TCH_S, m_tetraTime, m_macAddress, m_macState, m_usageMarkerEncryptionMode[(uint8_t)m_macState.downlinkUsageMarker], m_frameStealing);\n"),
])

# ---- decoder/uplane: firma + callback
uh = open("decoder/uplane/uplane.h").read()
uh = uh.replace("void service(Pdu pdu, const MacLogicalChannel macLogicalChannel, TetraTime tetraTime, MacAddress macAddress, MacState macState, uint8_t encryptionMode);",
                "void service(Pdu pdu, const MacLogicalChannel macLogicalChannel, TetraTime tetraTime, MacAddress macAddress, MacState macState, uint8_t encryptionMode, uint8_t frameStealing = 0);", 1)
i = uh.index("typedef void (*VoiceCallback)(")
j = uh.index(";", i)
old = uh[i:j]
assert old.rstrip().endswith(")"), old
uh = uh[:i] + old.rstrip()[:-1] + ", uint8_t frameStealing)" + uh[j:]
open("decoder/uplane/uplane.h", "w").write(uh)
ed("decoder/uplane/uplane.cc", [
    ("void UPlane::service(Pdu pdu, const MacLogicalChannel macLogicalChannel, TetraTime tetraTime, MacAddress macAddress, MacState macState, uint8_t encryptionMode)",
     "void UPlane::service(Pdu pdu, const MacLogicalChannel macLogicalChannel, TetraTime tetraTime, MacAddress macAddress, MacState macState, uint8_t encryptionMode, uint8_t frameStealing)"),
    ("                                (uint8_t)tetraTime.tn, macState.downlinkUsageMarker);",
     "                                (uint8_t)tetraTime.tn, macState.downlinkUsageMarker, frameStealing);"),
])

# ---- native-lib: callback -> TetraAudio
ed("native-lib.cpp", [
    ("void onVoiceCallback(const uint8_t* bits, std::size_t len, uint8_t timeslot, uint32_t usageMarker) {",
     "void onVoiceCallback(const uint8_t* bits, std::size_t len, uint8_t timeslot, uint32_t usageMarker, uint8_t frameStealing) {"),
    ("    if (!g_audio->processVoiceSlot(bitVec, pcm) || pcm.empty()) return;",
     "    if (!g_audio->processVoiceSlot(bitVec, pcm, frameStealing) || pcm.empty()) return;"),
])

# ---- TetraAudio: modo FS del cdecoder de referencia ETSI
ed("TetraAudio.h", [
    ("    bool processVoiceSlot(const std::vector<uint8_t>& bits, std::vector<int16_t>& out_pcm);",
     "    // frame_stealing: 0 full speech slot, 1 first half slot stolen, 2 both half slots stolen\n"
     "    bool processVoiceSlot(const std::vector<uint8_t>& bits, std::vector<int16_t>& out_pcm, uint8_t frame_stealing = 0);"),
])
ed("TetraAudio.cpp", [
    ("bool TetraAudio::processVoiceSlot(const std::vector<uint8_t>& bits, std::vector<int16_t>& out_pcm) {",
     "bool TetraAudio::processVoiceSlot(const std::vector<uint8_t>& bits, std::vector<int16_t>& out_pcm, uint8_t frame_stealing) {"),
    ("""    // 1. De-interleave (block 24x18 = 432).
    Word16 deinterleaved[432];
    Desinterleaving_Speech(soft, deinterleaved);
""", """    // 1. De-interleave. Normal slot: block 24x18 = 432. First half slot stolen (frame stealing):
    //    only the second half (216 bits) carries speech, interleaved as a half slot; the first
    //    half is copied as is, as the ETSI reference channel decoder does.
    Word16 deinterleaved[432];
    if (frame_stealing == 1) {
        Desinterleaving_Signalling(soft + 216, deinterleaved + 216);
        for (int i = 0; i < 216; ++i) deinterleaved[i] = soft[i];
    } else {
        Desinterleaving_Speech(soft, deinterleaved);
    }
"""),
    ("""    Word16 decoded[286];
    Word16 bfi = Channel_Decoding(m_first_pass ? 1 : 0, 0, deinterleaved, decoded);
    m_first_pass = false;
""", """    Word16 decoded[286] = {0};
    Word16 bfi1, bfi2;
    if (frame_stealing >= 2) {
        bfi1 = bfi2 = 1;                       // no speech bits at all: conceal both frames
    } else {
        bfi2 = Channel_Decoding(m_first_pass ? 1 : 0, frame_stealing, deinterleaved, decoded);
        bfi1 = frame_stealing ? 1 : bfi2;      // with FS, frame 1 was stolen
        m_first_pass = false;
    }
"""),
    ("""    // --- Frame 1 ---
    frame[0] = bfi;""", """    // --- Frame 1 ---
    frame[0] = bfi1;"""),
    ("""    // --- Frame 2 ---
    frame[0] = bfi;""", """    // --- Frame 2 ---
    frame[0] = bfi2;"""),
])
print("ok")
