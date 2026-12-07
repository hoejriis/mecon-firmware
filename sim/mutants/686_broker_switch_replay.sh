# The request-id cache and the signed replay protection across a broker switch (#686): neither belongs to the session
T=sim/tests/test_broker_switch_replay.py
mutate switch_drops_the_id_cache examples/companion_radio/MeconIface.cpp '    _mqtt_nonce[0] = 0;   // and so does the session'"'"'s channel nonce' '    _mqtt_nonce[0] = 0;   // and so does the session'"'"'s channel nonce
    if (_cache) { delete _cache; _cache = nullptr; }' "$T::test_the_request_id_cache_answers_a_resend_after_a_failover_and_after_the_return"
mutate switch_replay_not_refused src/helpers/deployment/DepReplay.cpp '  return job_id == w.mark ? RV_DUPLICATE : RV_TOO_OLD;' '  return job_id == w.mark ? RV_DUPLICATE : RV_NEW;' "$T::test_signed_replay_protection_holds_after_a_failover_and_after_the_return"
