# The nRF52 apply loader joined with main for a USB install (tools/mecon_loader_image.py): a loader past its 20 KB, a main
# elsewhere or into the record page, or a main that is not self-described is refused, and the gap is 0xFF. And the library
# lock (tools/lib_lock.py): an environment with no entry still fails, while one locked with no libraries passes.
T=tools/tests/test_mecon_loader_image.py
F=tools/mecon_loader_image.py
mutate ldrimg_loader_length_unchecked $F '    if lb + len(loader) > MAIN_BASE:' '    if False:' "$T"
mutate ldrimg_loader_one_byte_over $F '    if lb + len(loader) > MAIN_BASE:' '    if lb + len(loader) > MAIN_BASE + 1:' "$T"
mutate ldrimg_loader_base_unchecked $F '    if lb != LOADER_BASE:' '    if False:' "$T"
mutate ldrimg_main_base_unchecked $F '    if mb != MAIN_BASE:' '    if False:' "$T"
mutate ldrimg_record_page_unchecked $F '    if mb + len(main) > RECORD_PAGE:' '    if False:' "$T"
mutate ldrimg_record_page_off_by_one $F '    if mb + len(main) > RECORD_PAGE:' '    if mb + len(main) >= RECORD_PAGE:' "$T"
mutate ldrimg_main_not_described $F '    if not self_described(main):' '    if False:' "$T"
mutate ldrimg_trailer_hash_unchecked $F '            and sha == hashlib.sha256(image[:length]).digest())' '            )' "$T"
mutate ldrimg_gap_zero $F '    gap = b"\xFF" * (MAIN_BASE - LOADER_BASE - len(loader))' '    gap = b"\x00" * (MAIN_BASE - LOADER_BASE - len(loader))' "$T"
mutate ldrimg_written_on_refusal $F '        text, (ln, mn) = join(loader_hex, main_hex)
    except (JoinError, mi.ImageError) as e:
        sys.stderr.write("mecon_loader_image: %s\n" % e)
        return 1' '        text, (ln, mn) = join(loader_hex, main_hex)
    except (JoinError, mi.ImageError) as e:
        sys.stderr.write("mecon_loader_image: %s\n" % e)
        open(argv[4], "w").close()
        return 1' "$T"
mutate liblock_unlisted_env_passes tools/lib_lock.py '    if env not in envs:   # an entry with no libraries is a lock too: a build with no framework links none' '    if False:' tools/tests/test_lib_lock.py
mutate liblock_empty_entry_fails tools/lib_lock.py '    if env not in envs:   # an entry with no libraries is a lock too: a build with no framework links none' '    if not want:' tools/tests/test_lib_lock.py
