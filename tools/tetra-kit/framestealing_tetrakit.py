"""tetra-kit: frame stealing (NDB_SF en tráfico). El decodificador ya no tira la media ráfaga de voz que
queda tras un robo; la manda al recorder con "frame stealing" = 1 (1.ª mitad robada) o 2 (las dos), y el
recorder usa el modo FS del códec ETSI o rellena 60 ms con ocultación de trama mala."""

def ed(p, pairs):
    s = open(p).read()
    for a, b in pairs:
        if s.count(a) != 1:
            raise SystemExit("%s: %d coincidencias de %r" % (p, s.count(a), a[:90]))
        s = s.replace(a, b)
    open(p, "w").write(s)

# ---------------- decoder: Mac
ed("decoder/mac/mac.h", [
    ("        uint8_t m_secondSlotStolenFlag;                                         ///< 1 if second slot is stolen\n",
     "        uint8_t m_secondSlotStolenFlag;                                         ///< 1 if second slot is stolen\n"
     "        uint8_t m_frameStealing = 0;                                            ///< frame stealing of the TCH_S sent to U-plane: 0 none, 1 first half slot stolen, 2 both\n"),
])
ed("decoder/mac/mac.cc", [
    # copias crudas (solo desaleatorizadas) de las dos mitades, antes de tratarlas como señalización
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

            // Frame stealing (EN 300 395-2 / EN 300 392-2 8.3.1): send the speech frame anyway, so the
            // codec decodes the speech left in the second half slot and conceals the stolen one(s)
            // instead of the call losing 60 ms with no trace.
            m_frameStealing = m_secondSlotStolenFlag ? 2 : 1;
            m_log->print(LogLevel::NONE, "FRAME STEALING: TN/FN/MN = %2d/%2d/%2d    fs=%u dl_usage_marker=%d\\n", m_tetraTime.tn, m_tetraTime.fn, m_tetraTime.mn, m_frameStealing, m_macState.downlinkUsageMarker);
            serviceUpperMac(Pdu(vectorAppend(bkn1Raw, bkn2Raw)), TCH_S);
            m_frameStealing = 0;
"""),
    ("            m_uPlane->service(pdu, TCH_S, m_tetraTime, m_macAddress, m_macState, m_usageMarkerEncryptionMode[(uint8_t)m_macState.downlinkUsageMarker]);\n",
     "            m_uPlane->service(pdu, TCH_S, m_tetraTime, m_macAddress, m_macState, m_usageMarkerEncryptionMode[(uint8_t)m_macState.downlinkUsageMarker], m_frameStealing);\n"),
])

# ---------------- decoder: U-plane
ed("decoder/uplane/uplane.h", [
    ("        void service(Pdu pdu, const MacLogicalChannel macLogicalChannel, TetraTime tetraTime, MacAddress macAddress, MacState macState, uint8_t encryptionMode);",
     "        void service(Pdu pdu, const MacLogicalChannel macLogicalChannel, TetraTime tetraTime, MacAddress macAddress, MacState macState, uint8_t encryptionMode, uint8_t frameStealing = 0);"),
])
ed("decoder/uplane/uplane.cc", [
    ("void UPlane::service(Pdu pdu, const MacLogicalChannel macLogicalChannel, TetraTime tetraTime, MacAddress macAddress, MacState macState, uint8_t encryptionMode)",
     "void UPlane::service(Pdu pdu, const MacLogicalChannel macLogicalChannel, TetraTime tetraTime, MacAddress macAddress, MacState macState, uint8_t encryptionMode, uint8_t frameStealing)"),
    ('            m_report->add("encryption mode",  encryptionMode);                                    // current encryption mode\n',
     '            m_report->add("encryption mode",  encryptionMode);                                    // current encryption mode\n'
     '            m_report->add("frame stealing", frameStealing);                                       // 0 none, 1 first half slot stolen, 2 both half slots stolen\n'),
])

# ---------------- recorder
ed("recorder/audio/audio_decoder.h", [
    ("    int process_frame(const int16_t * input_frame, int16_t * raw_output, const int16_t frame_stealing_flag);",
     "    int process_frame(const int16_t * input_frame, int16_t * raw_output, const int16_t frame_stealing_flag);\n"
     "    void conceal_frames(int16_t * raw_output);                                                                                     // both half slots stolen: 2 bad frames, raw output 480 * int16_t"),
])
ac = open("recorder/audio/audio_decoder.cc").read()
i = ac.index("/**\n * @brief Process TETRA channel frame (contains 2 speech frames) and output .cod data")
ac = ac[:i] + """/**
 * @brief Both half slots of a traffic slot were stolen for signalling: no speech bits at all.
 *        Run the speech decoder on two bad frames (BFI = 1), so the call keeps its timing and the
 *        codec conceals the 60 ms (EN 300 395-2 clause 4.2.3.2) instead of the audio jumping.
 *
 */
void audio_decoder::conceal_frames(int16_t * raw_output)
{
    int16_t speech_frame[138] = {0};
    int16_t data[240] = {0};

    speech_frame[0] = 1;                                                        // BFI
    for (int half = 0; half < 2; half++)
    {
        sdec->process_speech_frame(speech_frame, data);
        for (int idx = 0; idx < 240; idx++)
        {
            raw_output[half * 240 + idx] = data[idx];
        }
    }
    g_first_pass_flag = 0;
}

""" + ac[i:]
open("recorder/audio/audio_decoder.cc", "w").write(ac)

ed("recorder/call_identifier.h", [
    ("    void push_traffic_raw(const char * data, uint32_t len);",
     "    void push_traffic_raw(const char * data, uint32_t len, uint8_t frame_stealing = 0);"),
])
ed("recorder/call_identifier.cc", [
    ("void call_identifier_t::push_traffic_raw(const char * data, uint32_t len)",
     "void call_identifier_t::push_traffic_raw(const char * data, uint32_t len, uint8_t frame_stealing)"),
    ("""    // TODO for now, there is no stealing frame handling (always 0)
    if (audio->process_frame((int16_t *)data, raw_output, 0))                   // check if raw output is valid
    {""", """    // frame stealing: 0 = full speech slot, 1 = first half slot stolen (the codec decodes the
    // speech of the second half and conceals the first), 2 = both stolen (conceal both)
    int valid;
    if (frame_stealing >= 2)
    {
        audio->conceal_frames(raw_output);
        valid = 1;
    }
    else
    {
        valid = audio->process_frame((int16_t *)data, raw_output, frame_stealing);
    }

    if (valid)                                                                  // check if raw output is valid
    {"""),
])
ed("recorder/cid.cc", [
    ("static void cid_send_traffic_to_cid_by_usage_marker(uint8_t usage_marker, const char * data, uint32_t len)",
     "static void cid_send_traffic_to_cid_by_usage_marker(uint8_t usage_marker, const char * data, uint32_t len, uint8_t frame_stealing)"),
    ("            cid_list[index]->push_traffic_raw(data, len);                       // push traffic to this cid and generate .raw files with internal TETRA codec",
     "            cid_list[index]->push_traffic_raw(data, len, frame_stealing);       // push traffic to this cid and generate .raw files with internal TETRA codec"),
    ("""        b_valid = b_valid && jparser->read("frame",  &frame);                     // zlib + B64 frame
""", """        b_valid = b_valid && jparser->read("frame",  &frame);                     // zlib + B64 frame
        uint8_t frame_stealing = 0;
        if (b_valid && !jparser->read("frame stealing", &frame_stealing))       // optional, older decoders do not send it
        {
            frame_stealing = 0;
        }
"""),
    ("                cid_send_traffic_to_cid_by_usage_marker(downlink_usage_marker, buf_zlib_out, zlib_uncomp_size); // process it",
     "                cid_send_traffic_to_cid_by_usage_marker(downlink_usage_marker, buf_zlib_out, zlib_uncomp_size, frame_stealing); // process it"),
])
print("ok")
