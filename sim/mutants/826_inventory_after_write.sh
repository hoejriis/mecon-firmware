# A confirmed contact or channel write schedules a fresh inventory snapshot (#826; examples/companion_radio/MeconIface.cpp)
F=examples/companion_radio/MeconIface.cpp
T=sim/tests/test_inventory_after_write.py
mutate iw_contact_put_no_snapshot $F 'Status opContPut(OpContext& c) { return inventoryAfterWrite(c, withContacts(c, opContactPut)); }' 'Status opContPut(OpContext& c) { return withContacts(c, opContactPut); }' "$T"
mutate iw_contact_remove_no_snapshot $F 'Status opContRemove(OpContext& c) { return inventoryAfterWrite(c, withContacts(c, opContactRemove)); }' 'Status opContRemove(OpContext& c) { return withContacts(c, opContactRemove); }' "$T"
mutate iw_channel_put_no_snapshot $F '  return inventoryAfterWrite(c, mgmtGuardChannel(c, h, opChannelPut, "channel.put"));' '  return mgmtGuardChannel(c, h, opChannelPut, "channel.put");' "$T"
mutate iw_refused_write_schedules $F '  if (st == ST_OK) self(c)->scheduleStream(SID_INVENTORY, millis());' '  self(c)->scheduleStream(SID_INVENTORY, millis());' "$T"
