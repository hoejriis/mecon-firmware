# The stream buffers (Issue #751): the data buffer holds the widest health snapshot, the event buffer keeps the room the
# envelope and the signature need around it, and a writer that overflows counts the room it would have needed. An event
# buffer without the signature room does not build: the static_assert beside each role's buffers refuses it.
mutate stream_data_back_to_512 src/helpers/iface/Streams.h 'const size_t STREAM_DATA_BYTES = 640;' 'const size_t STREAM_DATA_BYTES = 512;' unit:test_health_size
mutate sign_room_without_the_tail src/helpers/iface/IfaceEnvelope.h 'const size_t EVENT_SIGN_ROOM = sizeof(",\"usig_boot\":4294967295,\"usig_seq\":4294967295") - 1 + SIG_MEMBER + 1;' 'const size_t EVENT_SIGN_ROOM = SIG_MEMBER + 1;' unit:test_health_size
mutate writer_stops_counting_at_the_overflow src/helpers/iface/IfaceJson.cpp '  _want++;
  if (_fail) return;' '  if (_fail) return;
  _want++;' unit:test_health_size
