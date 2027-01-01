# A confirmed contact or channel write schedules a fresh inventory snapshot (#826; MeconIface.cpp and SharedOps.h)
F=examples/companion_radio/MeconIface.cpp
T=sim/tests/test_inventory_after_write.py
mutate iw_contact_put_no_snapshot $F 'Status opContPut(OpContext& c) { return inventoryAfterWrite(c, withContacts(c, opContactPut)); }' 'Status opContPut(OpContext& c) { return withContacts(c, opContactPut); }' "$T"
mutate iw_contact_remove_no_snapshot $F 'Status opContRemove(OpContext& c) { return inventoryAfterWrite(c, withContacts(c, opContactRemove)); }' 'Status opContRemove(OpContext& c) { return withContacts(c, opContactRemove); }' "$T"
mutate iw_channel_put_no_snapshot src/helpers/iface/SharedOps.h 'return channelWrite(c, mgmtGuardChannel(c, h, opChannelPut, "channel.put"));' 'return mgmtGuardChannel(c, h, opChannelPut, "channel.put");' "$T"
mutate iw_refused_write_schedules $F '  if (st == ST_OK) self(c)->scheduleStream(SID_INVENTORY, millis());' '  self(c)->scheduleStream(SID_INVENTORY, millis());' "$T"
mutate iw_refused_channel_write_schedules src/helpers/iface/SharedOps.h '    if (st == ST_OK) self(c)->channelWritten();' '    self(c)->channelWritten();' "$T"
mutate iw_rotate_no_snapshot src/helpers/iface/SharedOps.h 'return channelWrite(c, withMgmt(c, opMgmtRotate));' 'return withMgmt(c, opMgmtRotate);' "$T"
mutate iw_unbind_remove_no_snapshot src/helpers/iface/SharedOps.h '    return remove ? channelWrite(c, st) : st;' '    return st;' "$T"
mutate iw_plain_unbind_schedules src/helpers/iface/SharedOps.h '    return remove ? channelWrite(c, st) : st;' '    return channelWrite(c, st);' "$T"
mutate iw_revert_no_snapshot examples/companion_radio/MeconDeploy.cpp '    m->scheduleStream(Iface::SID_INVENTORY, millis());   // the revert changed the channel table: the stream must not keep the old slot (#826)' '' "$T"
