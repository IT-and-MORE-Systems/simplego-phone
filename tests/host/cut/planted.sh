#!/bin/sh
# Phone 38: does the power cut test find a fault? One fault of a kind that
# was there, or could be, is planted into a copy of one source for each
# rule of test_power_cut.c; the test must report that rule.
#
#   planted.sh OUT       after ./build.sh OUT (same IDF_PATH, FATFS, SODIUM)
#
# Prints one line per fault and PASS or FAIL.
#
# Copyright (C) 2026 Sascha Dämgen, IT & MORE Systems
# SPDX-License-Identifier: AGPL-3.0
HERE="$(cd "$(dirname "$0")/.." && pwd)"
SC="$(cd "$HERE/../.." && pwd)/components/simplego_core"
OUT="${1:?planted.sh OUT}"
D="$OUT/planted"
rm -rf "$D"; mkdir -p "$D"
[ -f "$OUT/cut/inc.txt" ] || { echo "run build.sh $OUT first"; exit 1; }

# planted NAME RULE CASE GROUPS SOURCE SED: RULE 1 to 8, or "line" (a
# situation that must fail), or "read" (test_unreadable must fail), or
# "typed" (test_typed must fail, CASE is one of its names)
planted()
{
    n="$1"; rule="$2"; case="$3"; groups="$4"; src="$5"; how="$6"
    d="$D/$(echo "$n" | tr -c 'a-zA-Z0-9\n' '_')"
    mkdir -p "$d"
    b="$(basename "$src")"
    tr -d '\r' < "$SC/$src.c" > "$d/before.c"
    sed "$how" "$d/before.c" > "$d/$b.c"
    if cmp -s "$d/before.c" "$d/$b.c"; then
        echo "$n: the place was not found in $src.c" > "$d/res"
        return
    fi
    x=; [ "$b" = smp_storage ] && x="-Dsmp_storage_sd_available=smp_storage_sd_of_the_device -Dsmp_storage_sd_again=smp_storage_sd_again_of_the_device"
    main=test_power_cut; [ "$rule" = read ] && main=test_unreadable
    [ "$rule" = typed ] && main=test_typed
    # shellcheck disable=SC2046
    if ! gcc -c -O1 -w $x -include "$HERE/cut/cut_port.h" $(cat "$OUT/cut/inc.txt") "$d/$b.c" -o "$d/$b.o" 2> "$d/log"; then
        echo "$n: does not compile" > "$d/res"
        return
    fi
    objs="$d/$b.o"
    for o in "$OUT"/cut/*.o; do case "$(basename "$o")" in "$b.o") ;; test_*.o) [ "$(basename "$o")" = "$main.o" ] && objs="$objs $o";; *) objs="$objs $o";; esac; done
    # shellcheck disable=SC2086
    gcc $objs "$OUT/zstd.o" "$HERE/sodium_host_stub.c" "$OUT/libsodium_host.a" -o "$d/t" -ladvapi32 2>> "$d/log"
    # a fault may take the harness down with it: that is found, too, but it
    # has to be the rule that is meant
    "$d/t" $groups "$case" > "$d/out" 2>&1
    if [ "$rule" = line ] || [ "$rule" = read ] || [ "$rule" = typed ]; then
        grep -q "^FAIL \|FAIL:" "$d/out" && r=found || r=MISSED
    else
        grep -q "rule $rule:" "$d/out" && r=found || r=MISSED
    fi
    say="$(grep -m1 "rule $rule:\|FAIL:\|^FAIL " "$d/out" | sed 's/^ *//' | cut -c1-90)"
    echo "$r|$rule|$n|$say" > "$d/res"
}

planted "a message that comes again is stored again" 1 text -g1 state/smp_history \
    's/^    if (!id || !len || len > HISTORY_RELAY_ID_MAX) return 0;/    return 0;/' &
planted "the second tick goes out first" 2 text -g1 protocol/smp_agent \
    's/^        \/\/ A_MSG: the chat message body.*/        send_receipt(contact, peer_snd_msg_id, body, body_len);/' &
planted "a changed message is written without its record" 3 editl -g1 state/smp_history \
    '/^static bool redo_make/,/^}/s/bool ok = smp_storage_save_blob_sync.*/bool ok = true;/' &
planted "the two parts of the ratchet are stored one by one" 4 turn -g1 protocol/smp_ratchet \
    '/^static bool journal_write/,/^}/s/bool ok = smp_storage_save_blob_sync.*/bool ok = true;/' &
wait
planted "an own message is sent before it is in the chat" 5 direct -g1 state/smp_outbox \
    's/^        noted = s_ops->note(slot, m);/        noted = true;/' &
planted "the index's helper is not looked at" 6 filemv -g1 state/sg_files \
    's/if (s == 1 && (m != 1/if (s == 5 \&\& (m != 1/' &
planted "a note is written without its helper" 6 notec -g1 state/sg_vault \
    's/if (file_put(0, side, SIDE_HEAD + len))/if (true)/' &
planted "an edit that was not stored is acknowledged" 7 editl -g2 protocol/smp_agent \
    's/return keep_at_relay("the message was not stored");/;/' &
wait
planted "what does not decrypt is dropped in silence" line situations -g1 core/smp_chat_rx \
    '/^bool chat_rx_unreadable/,/^}/s/^    count_t c = /    return true; count_t c = /' &
planted "a deleted note's file stays" 8 noted -g1 state/sg_vault \
    's/if (!file_destroy(s_going) || /if (/' &
planted "a copy of the chat stays from before a deletion" 8 delete -g1 state/smp_history \
    '/^static bool redo_make/,/^}/s/^    if (!ok) return false;/    char from[PATH_LEN], to[PATH_LEN]; hist_path(slot, "bin", from); hist_path(slot, "bak", to); if (sg_cardfile_is(to, NULL) == 0) sg_cardfile_copy(from, 0, to);/' &
wait

# an older firmware ran while a change was half made
planted "a longer last message does not know the file's size" line older0 -g1 state/smp_history \
    's/\.size = new_len != old_len ? end : 0 }/.size = tail ? end : 0 }/' &
planted "the file's size alone says who made it grow" line older0 -g1 state/smp_history \
    's/^    if (same) return size <= end ? REDO_APPLY/    if (same || size <= end) return size <= end ? REDO_APPLY/' &
planted "a half made change is dropped" line older4 -g1 state/smp_history \
    's/ \&\& !begun ? REDO_DROP : REDO_MOVE;/ ? REDO_DROP : REDO_MOVE;/' &
planted "a change that was moved is not known as begun" line older0 -g1 state/smp_history \
    's/^    r\.begun = true;//' &
planted "half of the numbers put right stays" line older8 -g1 state/smp_history \
    's/ == 0 ? REDO_THERE : REDO_APPLY;/ == 0 ? REDO_THERE : REDO_DROP;/' &
wait

# what cannot be read is not empty
planted "what does not read is replaced by a default" read "" "" state/smp_storage \
    's/ || unread_get(name) != UNREAD_KEPT) return true;/ || true) return true;/' &
planted "a contact that does not read is left out" read "" "" state/smp_contact_store \
    's/ contact_set_unreadable(i);$/ {}/' &
planted "a mode that does not read is direct" read "" "" net/sg_transport_mode \
    's/\*m = SG_TRANSPORT_TOR_STRICT;/*m = SG_TRANSPORT_DIRECT;/' &
planted "a missing list of timers is an empty one" read "" "" state/smp_timed \
    's/s_scan = s_loaded ? 0 : -1;/s_scan = -1; smp_storage_delete(SCAN_KEY);/' &
wait
planted "a chat whose salt is gone is a former contact's" read "" "" state/smp_history \
    's/int there = salt_from_file(slot, salt);/int there = 0;/' &
planted "a missing key for the chats is made anew at once" read "" "" state/smp_history \
    's/^    if (sg_contact_count() == 0) return true;/    return true;/' &
planted "waiting messages go with a contact that does not read" 5 status -g16 core/smp_own_msg \
    's/^    if (contact_unreadable(slot)) return -1;//' &
planted "a waiting message that does not read is dropped" 5 status -g16 state/smp_outbox \
    's/^    if (err != ESP_OK \&\& err != ESP_ERR_NVS_NOT_FOUND \&\& err != ESP_ERR_INVALID_SIZE.*/    if (false) {/' &
wait

# the card goes and comes back while the device runs
planted "what was known of the first card is written to the next" line situations -g0 state/sg_card \
    's/^        smp_history_card_gone();/        ;/' &
planted "the Vault of the first card stays open" line situations -g0 state/sg_card \
    's/^        sg_files_close();/        ;/' &
planted "a cleared chat is back with its card" line situations -g0 state/smp_history \
    's/^        smp_storage_save_blob_sync(key, salt, sizeof(salt)) != ESP_OK) ok = false;/        smp_storage_delete(key) != ESP_OK) ok = false;/' &
planted "an unfinished change is dropped with another card" line situations -g0 state/smp_history \
    's/^            ok = smp_storage_save_blob_sync(park, b, n) == ESP_OK \&\& redo_done(slot, 0);/            ok = redo_done(slot, r->kind);/' &
planted "a timer that ran out on another card is forgotten" line situations -g0 state/smp_history \
    's/^    timed_card_back();//' &
planted "a file is known by its number and size only" line situations -g0 state/sg_outfile \
    's/j->blob ? src->info.blob != j->blob : src->info.size/src->info.size/' &
planted "a file that is not there is not tried with its card" line situations -g0 state/sg_outfile \
    's/^        if (rc == SG_XFTP_ERR_SINK .*F_NO_FILE;//' &
planted "a text that went with another card is forgotten" line situations -g0 core/smp_own_msg \
    's/^    if (smp_storage_save_blob_sync(WENT_KEY, w, sizeof(\*w)) != ESP_OK)/    if (0)/' &
wait
planted "a part of a description is not kept" 6 parts -g1 state/sg_filewait \
    's/^    if (len > PART_MAX/    if (true || len > PART_MAX/' &
wait

# an App's records (Apps 19)
planted "an App's record is written over the one that counts" 6 rec -g1 state/sg_app_store \
    's/^    if ((next.no & 1) == (r->no & 1)) next.no++;.*/    next.no = r->no ? r->no + 2 : 1;/' &
planted "the list of them is not stored before the file counts" 6 rec -g1 state/sg_app_store \
    's/^        ok = sg_cardfile_put(path, ct, size);/        list_t *z = (list_t *)l; row_t w = *r; *r = next; list_save(z); *r = w; ok = sg_cardfile_put(path, ct, size);/' &
planted "after a cut the old record can still be read" 6 rec -g1 state/sg_app_store \
    's/^        if (rc == SG_APP_STORE_OK .* look(l, r);//' &
planted "without a card an App's record was never there" read "" "" state/sg_app_store \
    's/^    if (got != 1) return rc;/    if (got != 1) return SG_APP_STORE_NONE;/' &
wait
planted "a file of an older card is taken for the record" read "" "" state/sg_app_store \
    's/^    if (size > SG_SEAL_OVERHEAD + HEAD) {/    if (size <= SG_SEAL_OVERHEAD + HEAD) { *len = 1; rc = 0; } else {/; s/if (got != 1) return rc;/if (got == 0) { *len = 1; return 0; }/' &
planted "a small record that is gone was never there" read "" "" state/sg_app_store \
    's/!= ESP_OK) return SG_APP_STORE_NOT_NOW;/!= ESP_OK) return SG_APP_STORE_NONE;/' &
wait

# Phone 38b: the storing task beside the App Task, and the clock that is set
# late. -p0/2: every second point, that is enough to find these
planted "the outbox has no lock" typed "two go out" -p0/2 state/smp_outbox \
    's/^    xSemaphoreTakeRecursive(.*//;s/^static void unlock(void) .*/static void unlock(void) {}/' &
planted "the index before the record" typed "while one" -p0/2 state/smp_outbox \
    's/^    if (!rec_save(slot, id, m, len)) return OUTBOX_ERR;//;s/^    s_new\[slot\]++;/    if (!rec_save(slot, id, m, len)) return OUTBOX_ERR; s_new[slot]++;/' &
planted "a text goes to the chat that is open now" typed "changed after" -p0/2 core/smp_typed \
    's/outbox_put(m.slot, /outbox_put(smp_get_active_contact(), /' &
planted "a text goes to the next contact of the slot" typed "is deleted" -p0/2 state/smp_outbox \
    's/ || s_ops->contact_gen(slot) != gen//' &
wait
planted "what waited stays for the next contact" typed "is deleted" -p0/2 state/smp_outbox \
    's/return gone \&\& !index;/return true;/;s/index ? s_count\[slot\] : 0/0/' &
planted "a lock does not wait for what was typed" typed "a lock" -p0/2 core/smp_typed \
    '/^void typed_stop/,/^}/s/^    while (typed_step(0)) {}.*//' &
planted "the line gets its time before the record" typed clock "" state/smp_outbox \
    's/^    m->timestamp = ts;$/    { extern int own_msg_time(int, const char *, int64_t); own_msg_time(slot, m->msg_id, ts); } m->timestamp = ts;/' &
planted "a corrected time ends the look for its line" typed clock "" state/smp_outbox \
    's/^    m->session = 0;$//' &
wait
planted "a message that went out before the clock keeps 1970" typed clock "" state/smp_outbox \
    's/^    if (sg_stamp_unset(ts) \&\& !s_ops->later.*//' &
planted "the running time of another start is taken for this one" typed clock "" core/sg_stamp \
    's/start == sg_stamp_start() \&\& //' &
planted "a queued file's line does not get its time" typed files "" state/sg_outfile \
    's/^            j->look_time = true; .*//' &
wait

fails=0
for f in "$D"/*/res; do
    IFS='|' read -r r rule n say < "$f"
    [ "$r" = found ] || fails=$((fails + 1))
    [ -n "$rule" ] || { echo "$r"; continue; }
    printf '%-6s rule %-4s %-52s %s\n' "$r" "$rule" "$n" "$say"
done
[ $fails = 0 ] && echo PASS || echo "FAIL ($fails)"
exit $fails
