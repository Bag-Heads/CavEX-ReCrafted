/*
	Multiplayer setup screen (screen_multiplayer_setup.c): the PURE, gstate/
	disk-free logic only -- config.c's config_read_server_list/
	config_write_server_list (migration + the config round-trip) against
	temp `struct config` objects built directly with parson, the screen's
	own CAVEWII_CLIENT_INTERFACE_TEST array-mutation hooks (add/edit/delete
	+ username validation) which operate on the screen's file-scope
	`servers[]` array only, and (v3, 2026-08-31 later-Minecraft-style
	upgrade) the pure 0xFF/string16 live-ping response parser + the
	latency->signal-bar mapping, both hand-fed a wire buffer built by this
	file's own build_ping_frame() -- no live socket anywhere in this test.
	None of it ever touches gstate.config_user or writes "config.json" --
	see the maintainer instruction this test honors (screen_multiplayer_
	setup.c's own header comment + config.h's config_read_server_list doc
	comment).
*/

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "game/gui/screen.h"
#include "parson/parson.h"
#include "platform/net_socket.h"
#include "platform/thread.h"
#include "platform/time.h"
#include "platform/wii/net_socket_trace.h"

#include <stdlib.h>

static struct config make_config(const char* json_text) {
	struct config c;
	c.root = json_parse_string(json_text);
	assert(c.root);
	c.ephemeral_key_count = 0;
	return c;
}

/* ---- MP-ENDPOINT-SERVERS: --cw-mp-endpoint vs a stale card list -------- */

static char* c67_slurp(const char* path, size_t* len) {
	FILE* f = fopen(path, "rb");
	assert(f);
	fseek(f, 0, SEEK_END);
	long n = ftell(f);
	fseek(f, 0, SEEK_SET);
	char* buf = malloc((size_t)n + 1);
	assert(buf && fread(buf, 1, (size_t)n, f) == (size_t)n);
	fclose(f);
	buf[n] = '\0';
	*len = (size_t)n;
	return buf;
}

static void c67_cleanup(const char* path) {
	char bak[256];
	snprintf(bak, sizeof(bak), "%s.cw-backup", path);
	remove(path);
	remove(bak);
}

/* What a run does to gstate.config_user at boot (main.c's hw_run block). The
 * RED build (-DC67_RED_BASE) reproduces the pre-fix block: an ephemeral
 * mp.server only, the card's mp.servers left in place. */
static void c67_inject(struct config* c, const char* endpoint,
					   const char* nonce) {
#ifdef C67_RED_BASE
	assert(config_set_string(c, "mp.server", endpoint));
	config_mark_ephemeral(c, "mp.server");
	assert(config_set_string(c, "mp.username", nonce));
	config_mark_ephemeral(c, "mp.username");
#else
	assert(config_inject_ephemeral_mp_server(c, endpoint));
	assert(config_hold_ephemeral(c, "mp.username"));
	assert(config_set_string(c, "mp.username", nonce));
	config_mark_ephemeral(c, "mp.username");
#endif
}

/* The rejoin's Title > Multiplayer > Join: the screen loads the list, the
 * selection lands on row 0, and mps_activate writes mp.server/mp.username
 * from it and saves. Returns the address the connect screen will dial. */
static void c67_join(struct config* c, const char* path, char* dialled,
					 size_t cap) {
	struct config_mp_server list[CONFIG_MP_SERVER_LIST_MAX];
	size_t n = 0;
	assert(config_read_server_list(c, list, CONFIG_MP_SERVER_LIST_MAX, &n));
	assert(n >= 1);
	const char* user = config_read_string(c, "mp.username", "");
	char name[64];
	snprintf(name, sizeof(name), "%s", user);
	assert(config_set_string(c, "mp.server", list[0].address));
	assert(config_set_string(c, "mp.username", name));
	assert(config_save(c, path));
	snprintf(dialled, cap, "%s", config_read_string(c, "mp.server", ""));
}

static const char* const k_c67_card
	= "{\"mp\":{\"server\":\"192.168.4.33:25565\",\"username\":\"Keeper\","
	  "\"servers\":[{\"name\":\"Default\",\"address\":\"192.168.4.33:25565\"},"
	  "{\"name\":\"Home\",\"address\":\"10.0.0.2:25565\"}]},"
	  "\"video\":{\"fov\":70}}";

static void c67_write_card(const char* path) {
	struct config w = make_config(k_c67_card);
	c67_cleanup(path);
	assert(config_save(&w, path)); /* the card's bytes, in config_save's form */
	config_destroy(&w);
}

static void test_c67_endpoint_rejoin_dials_endpoint_and_card_unchanged(void) {
	const char* path = "c67_card_config.json";
	c67_write_card(path);
	size_t card_len = 0;
	char* card = c67_slurp(path, &card_len);

	struct config c;
	assert(config_create(&c, path));
	c67_inject(&c, "192.168.4.27:25566", "nonce42");

	/* gen 1 (the boot connect screen) reads mp.server */
	assert(strcmp(config_read_string(&c, "mp.server", ""), "192.168.4.27:25566")
		   == 0);
	/* the rejoin's Join, twice (a second leave/rejoin must not drift) */
	char dialled[160];
	for(int k = 0; k < 2; k++) {
		c67_join(&c, path, dialled, sizeof(dialled));
		if(strcmp(dialled, "192.168.4.27:25566") != 0) {
			printf("  !! rejoin %d dialled %s, not the run endpoint\n", k + 1,
				   dialled);
			assert(0 && "rejoin must dial the --cw-mp-endpoint");
		}
	}
	size_t after_len = 0;
	char* after = c67_slurp(path, &after_len);
	if(after_len != card_len || memcmp(after, card, card_len) != 0) {
		printf("  !! config.json changed by the run:\n--- before\n%s\n--- after\n%s\n",
			   card, after);
		assert(0 && "config.json bytes must be unchanged after the run");
	}
	free(after);
	free(card);
	config_destroy(&c);
	c67_cleanup(path);
	puts("  C67: endpoint + stale card list -> rejoin dials the endpoint; "
		 "config.json bytes unchanged after two Join saves");
}

static void test_c67_no_endpoint_unchanged_behaviour(void) {
	const char* path = "c67_card_config2.json";
	c67_write_card(path);
	struct config c;
	assert(config_create(&c, path));
	assert(c.ephemeral_key_count == 0);
	char dialled[160];
	c67_join(&c, path, dialled, sizeof(dialled));
	/* a normal player's Join dials and persists the selected row, as before */
	assert(strcmp(dialled, "192.168.4.33:25565") == 0);
	config_destroy(&c);
	struct config r;
	assert(config_create(&r, path));
	assert(strcmp(config_read_string(&r, "mp.server", ""), "192.168.4.33:25565")
		   == 0);
	assert(strcmp(config_read_string(&r, "mp.username", ""), "Keeper") == 0);
	struct config_mp_server list[4];
	size_t n = 0;
	assert(config_read_server_list(&r, list, 4, &n) && n == 2);
	assert(strcmp(list[1].address, "10.0.0.2:25565") == 0);
	config_destroy(&r);
	c67_cleanup(path);
	puts("  C67: no endpoint -> Join dials and persists the card's own row "
		 "(unchanged)");
}

#ifndef C67_RED_BASE
static void test_c67_hold_absent_key_stays_absent(void) {
	const char* path = "c67_card_config3.json";
	struct config w = make_config("{\"video\":{\"fov\":70},\"mp\":{\"username\":\"U\"}}");
	c67_cleanup(path);
	assert(config_save(&w, path));
	config_destroy(&w);
	size_t card_len = 0;
	char* card = c67_slurp(path, &card_len);
	struct config c;
	assert(config_create(&c, path));
	assert(config_inject_ephemeral_mp_server(&c, "h:1"));
	assert(config_inject_ephemeral_mp_server(&c, "h:1")); /* idempotent */
	char dialled[160];
	c67_join(&c, path, dialled, sizeof(dialled));
	assert(strcmp(dialled, "h:1") == 0);
	size_t after_len = 0;
	char* after = c67_slurp(path, &after_len);
	assert(after_len == card_len && memcmp(after, card, card_len) == 0);
	free(after);
	free(card);
	/* a key already marked WITHOUT a hold cannot be held afterwards */
	config_mark_ephemeral(&c, "autoload");
	assert(!config_hold_ephemeral(&c, "autoload"));
	config_destroy(&c);
	c67_cleanup(path);
	puts("  C67: held keys that were absent stay absent; hold after mark refused");
}
#endif

/* ---- config.c: config_read_server_list / config_write_server_list ------ */

static void test_migration_from_legacy_scalar(void) {
	struct config c = make_config("{\"mp\":{\"server\":\"host1:2\"}}");

	struct config_mp_server out[4];
	size_t count = 0;
	assert(config_read_server_list(&c, out, 4, &count));
	assert(count == 1);
	assert(strcmp(out[0].name, "Default") == 0);
	assert(strcmp(out[0].address, "host1:2") == 0);

	/* Self-healed into the live tree: mp.servers now exists. */
	JSON_Array* arr = json_object_dotget_array(json_object(c.root), "mp.servers");
	assert(arr && json_array_get_count(arr) == 1);

	/* The array is now authoritative -- mutating the legacy scalar must NOT
	 * change what a second read returns. */
	json_object_dotset_string(json_object(c.root), "mp.server", "changed:9");
	struct config_mp_server out2[4];
	size_t count2 = 0;
	assert(config_read_server_list(&c, out2, 4, &count2));
	assert(count2 == 1);
	assert(strcmp(out2[0].address, "host1:2") == 0);

	config_destroy(&c);
	puts("  migration: legacy mp.server -> servers[0] \"Default\", self-heals, then wins over the scalar");
}

static void test_no_migration_when_nothing_to_migrate(void) {
	struct config c = make_config("{}");
	struct config_mp_server out[4];
	size_t count = 99;
	assert(config_read_server_list(&c, out, 4, &count));
	assert(count == 0);
	assert(!json_object_dotget_array(json_object(c.root), "mp.servers"));
	config_destroy(&c);
	puts("  migration: absent mp.server -> empty list, no tree mutation");
}

static void test_existing_array_wins_over_legacy_scalar(void) {
	struct config c = make_config(
		"{\"mp\":{\"server\":\"1.2.3.4:1\",\"servers\":"
		"[{\"name\":\"Keep\",\"address\":\"5.6.7.8:2\"}]}}");
	struct config_mp_server out[4];
	size_t count = 0;
	assert(config_read_server_list(&c, out, 4, &count));
	assert(count == 1);
	assert(strcmp(out[0].name, "Keep") == 0);
	assert(strcmp(out[0].address, "5.6.7.8:2") == 0);
	config_destroy(&c);
	puts("  migration: an existing mp.servers array is never overwritten by the legacy scalar");
}

static void test_round_trip_and_scalars_untouched(void) {
	struct config c
		= make_config("{\"mp\":{\"server\":\"keepme:1\",\"username\":\"Keeper\"}}");

	struct config_mp_server list[3] = {
		{.name = "Alpha", .address = "a.example.com:1"},
		{.name = "Beta Server", .address = "b.example.com:25565"},
		{.name = "Gamma", .address = "192.0.2.5:25566"},
	};
	assert(config_write_server_list(&c, list, 3));

	struct config_mp_server out[8];
	size_t count = 0;
	assert(config_read_server_list(&c, out, 8, &count));
	assert(count == 3);
	for(size_t i = 0; i < 3; i++) {
		assert(strcmp(out[i].name, list[i].name) == 0);
		assert(strcmp(out[i].address, list[i].address) == 0);
	}

	/* config_write_server_list must not touch the separate active-target
	 * scalars (config.h's documented contract). */
	assert(strcmp(config_read_string(&c, "mp.server", ""), "keepme:1") == 0);
	assert(strcmp(config_read_string(&c, "mp.username", ""), "Keeper") == 0);

	config_destroy(&c);
	puts("  round trip: write -> read reproduces every entry; mp.server/mp.username untouched");
}

static void test_read_cap_enforced(void) {
	struct config c = make_config("{}");
	struct config_mp_server list[5];
	char nbuf[32], abuf[48];
	for(size_t i = 0; i < 5; i++) {
		snprintf(nbuf, sizeof(nbuf), "Srv%zu", i);
		snprintf(abuf, sizeof(abuf), "host%zu.example.com:1", i);
		snprintf(list[i].name, sizeof(list[i].name), "%s", nbuf);
		snprintf(list[i].address, sizeof(list[i].address), "%s", abuf);
	}
	assert(config_write_server_list(&c, list, 5));

	struct config_mp_server out[3];
	size_t count = 99;
	assert(config_read_server_list(&c, out, 3, &count));
	assert(count == 3); /* clamped to the caller's cap, not the stored 5 */
	config_destroy(&c);
	puts("  read cap: config_read_server_list clamps to the caller-supplied cap");
}

static void test_write_empty_list(void) {
	struct config c = make_config("{}");
	assert(config_write_server_list(&c, NULL, 0));
	struct config_mp_server out[4];
	size_t count = 99;
	assert(config_read_server_list(&c, out, 4, &count));
	assert(count == 0);
	JSON_Array* arr = json_object_dotget_array(json_object(c.root), "mp.servers");
	assert(arr && json_array_get_count(arr) == 0);
	config_destroy(&c);
	puts("  write: an empty list round-trips to an empty (present) mp.servers array");
}

/* Audit finding 3: config_write_server_list must fail ATOMICALLY -- a
 * per-row parson set that fails (invalid UTF-8 is the one reachable
 * failure mode without mocking malloc: json_value_init_string_with_len
 * rejects it, so json_object_set_string returns JSONFailure) must never
 * leave a PARTIAL row (name set, address missing, or vice versa) appended
 * to the array, and must never touch `c`'s live tree at all -- a stray lone
 * 0xFF byte (an invalid UTF-8 lead byte on its own) in either field must
 * make the whole write fail closed with mp.servers left exactly as it was
 * before the call. */
static void test_write_server_list_atomic_on_invalid_utf8(void) {
	struct config c = make_config("{}");

	struct config_mp_server bad_name[1];
	snprintf(bad_name[0].name, sizeof(bad_name[0].name), "\xFF Bad");
	snprintf(bad_name[0].address, sizeof(bad_name[0].address), "ok.example.com:1");
	assert(!config_write_server_list(&c, bad_name, 1));
	assert(!json_object_dotget_array(json_object(c.root), "mp.servers"));

	struct config_mp_server bad_addr[1];
	snprintf(bad_addr[0].name, sizeof(bad_addr[0].name), "Fine");
	/* String-literal concat terminates the \xFF hex escape at the boundary
	 * -- "\xFFbad:1" would otherwise gobble 'b' as a hex digit (GCC warns
	 * "hex escape sequence out of range" and the value is not the single
	 * 0xFF byte this test needs). */
	snprintf(bad_addr[0].address, sizeof(bad_addr[0].address),
			"\xFF" "bad:1");
	assert(!config_write_server_list(&c, bad_addr, 1));
	assert(!json_object_dotget_array(json_object(c.root), "mp.servers"));

	/* A valid write after the failed ones still works -- the failure left
	 * no residue behind to corrupt a later, well-formed call. */
	struct config_mp_server good[1] = {
		{.name = "Fine", .address = "ok.example.com:1"},
	};
	assert(config_write_server_list(&c, good, 1));
	struct config_mp_server out[4];
	size_t count = 0;
	assert(config_read_server_list(&c, out, 4, &count));
	assert(count == 1);
	assert(strcmp(out[0].name, "Fine") == 0);
	assert(strcmp(out[0].address, "ok.example.com:1") == 0);

	config_destroy(&c);
	puts("  write: invalid UTF-8 in a row fails atomically -- no partial "
		 "row, no tree mutation, later valid writes unaffected");
}

static void test_read_truncates_hostile_oversized_field(void) {
	/* Hand-built via parson directly (not through config_write_server_list,
	 * which can never itself produce an oversized field -- struct
	 * config_mp_server's own fixed buffers already bound it): proves the
	 * READ side stays memory-safe against a hostile/hand-edited
	 * config.json. */
	JSON_Value* root = json_value_init_object();
	JSON_Object* obj = json_value_get_object(root);
	JSON_Value* arr_val = json_value_init_array();
	JSON_Array* arr = json_value_get_array(arr_val);
	JSON_Value* row_val = json_value_init_object();
	JSON_Object* row = json_value_get_object(row_val);
	char big[300];
	memset(big, 'x', sizeof(big) - 1);
	big[sizeof(big) - 1] = 0;
	json_object_set_string(row, "name", "Big");
	json_object_set_string(row, "address", big);
	assert(json_array_append_value(arr, row_val) == JSONSuccess);
	assert(json_object_dotset_value(obj, "mp.servers", arr_val) == JSONSuccess);

	struct config c = {.root = root, .ephemeral_key_count = 0};
	struct config_mp_server out[4];
	size_t count = 0;
	assert(config_read_server_list(&c, out, 4, &count));
	assert(count == 1);
	assert(strcmp(out[0].name, "Big") == 0);
	assert(strlen(out[0].address) == CONFIG_MP_SERVER_ADDRESS_CAP - 1);
	assert(out[0].address[CONFIG_MP_SERVER_ADDRESS_CAP - 1 - 1] == 'x');
	config_destroy(&c);
	puts("  read: an oversized hand-edited address field truncates safely, no overflow");
}

/* ---- screen_multiplayer_setup.c: pure array-mutation hooks ------------- */

static void test_server_array_add_edit_delete(void) {
	screen_mps_test_reset_servers();
	assert(screen_mps_test_server_count() == 0);

	assert(screen_mps_test_add_server("Home", "example.com:25566"));
	assert(screen_mps_test_server_count() == 1);
	char name[64], addr[160];
	assert(screen_mps_test_server(0, name, sizeof(name), addr, sizeof(addr)));
	assert(strcmp(name, "Home") == 0);
	assert(strcmp(addr, "example.com:25566") == 0);

	/* Both fields trim (screen_cworld_java_trim, shared with world create/
	 * rename). */
	assert(screen_mps_test_add_server("  Padded Name  ", "  host2:1234  "));
	assert(screen_mps_test_server_count() == 2);
	assert(screen_mps_test_server(1, name, sizeof(name), addr, sizeof(addr)));
	assert(strcmp(name, "Padded Name") == 0);
	assert(strcmp(addr, "host2:1234") == 0);

	/* Empty name (post-trim) rejected; nothing added. */
	assert(!screen_mps_test_add_server("   ", "host3:1"));
	assert(screen_mps_test_server_count() == 2);

	/* mp_address_parse's own documented failure shape (a colon-only string
	 * -- mp_codec.h's comment above mp_address_parse). */
	assert(!screen_mps_test_add_server("Bad", ":"));
	assert(screen_mps_test_server_count() == 2);

	assert(screen_mps_test_edit_server(0, "Home Renamed", "otherhost:9999"));
	assert(screen_mps_test_server(0, name, sizeof(name), addr, sizeof(addr)));
	assert(strcmp(name, "Home Renamed") == 0);
	assert(strcmp(addr, "otherhost:9999") == 0);
	assert(!screen_mps_test_edit_server(99, "x", "y:1"));

	/* Fill to the list cap; one more must fail without changing count. */
	screen_mps_test_reset_servers();
	char nbuf[32], abuf[32];
	for(size_t i = 0; i < CONFIG_MP_SERVER_LIST_MAX; i++) {
		snprintf(nbuf, sizeof(nbuf), "Srv%zu", i);
		snprintf(abuf, sizeof(abuf), "host%zu.example.com:1", i);
		assert(screen_mps_test_add_server(nbuf, abuf));
	}
	assert(screen_mps_test_server_count() == CONFIG_MP_SERVER_LIST_MAX);
	assert(!screen_mps_test_add_server("Overflow", "overflow.example.com:1"));
	assert(screen_mps_test_server_count() == CONFIG_MP_SERVER_LIST_MAX);

	/* Delete shifts the remainder down (mps_array_delete). */
	assert(screen_mps_test_delete_server(0));
	assert(screen_mps_test_server_count() == CONFIG_MP_SERVER_LIST_MAX - 1);
	assert(screen_mps_test_server(0, name, sizeof(name), addr, sizeof(addr)));
	assert(strcmp(name, "Srv1") == 0);
	assert(!screen_mps_test_delete_server(999));

	puts("  screen: server-list add/edit/delete (trim, validate, cap, shift) all pass");
}

static void test_username_valid(void) {
	assert(screen_mps_test_username_valid("Notch"));
	assert(screen_mps_test_username_valid("Tuck_01"));
	assert(screen_mps_test_username_valid("a"));
	assert(!screen_mps_test_username_valid(""));
	assert(!screen_mps_test_username_valid(NULL));
	/* Exactly Beta's 16-code-unit login cap [740c583
	 * Packet1Login.readPacketData] -- with the Beta account alphabet. */
	assert(screen_mps_test_username_valid("SixteenCharName_"));
	assert(!screen_mps_test_username_valid("SixteenCharName!"));
	char too_long[18];
	memset(too_long, 'a', 17);
	too_long[17] = 0;
	assert(!screen_mps_test_username_valid(too_long));
	/* Maintainer rule 2026-09-11: a chosen, distinguishable name -- the
	 * project's own name is reserved in every letter case, and anything
	 * outside [A-Za-z0-9_] (spaces, slashes, colour codes) is refused. */
	assert(!screen_mps_test_username_valid("CaveWii"));
	assert(!screen_mps_test_username_valid("cavewii"));
	assert(!screen_mps_test_username_valid("CAVEWII"));
	assert(screen_mps_test_username_valid("CaveWii2")); /* not the reserved word */
	assert(!screen_mps_test_username_valid("Cave Wii"));
	assert(!screen_mps_test_username_valid("Cave/Wii"));
	assert(!screen_mps_test_username_valid("Notch\xC2\xA7a"));
	puts("  screen: username validation = Packet1 cap + Beta alphabet + no CaveWii");
}

/* The join gate: Join/Quick Connect/Direct Connect all commit through
 * mps_activate, which parks the target and opens the name editor while
 * the name is not chosen; Cancel abandons the parked join. */
static void test_join_gate(void) {
	bool opened = false, parked = false;
	assert(screen_mps_test_join_gate("", &opened, &parked));
	assert(opened && parked);
	assert(screen_mps_test_join_gate_cancel());
	assert(screen_mps_test_join_gate("CaveWii", &opened, &parked));
	assert(opened && parked);
	assert(screen_mps_test_join_gate_cancel());
	/* A chosen name is not gated (the probe refuses to run the real
	 * connect hand-off, which is the point). */
	assert(!screen_mps_test_join_gate("Tuck_01", &opened, &parked));
	puts("  screen: join gate parks the target and opens the name editor");
}

/* Audit finding 1a: Refresh must stay disabled for the whole time a ping
 * sweep is in flight (ping_cursor < server_count), so mashing it can never
 * abandon-and-restart an in-flight probe -- it only re-enables once every
 * row has resolved (ping_cursor == server_count). No thread/socket is ever
 * spun up here: screen_mps_test_set_ping_cursor pokes the file-scope
 * counter directly, matching this file's "no live socket anywhere" rule. */
static void test_refresh_disabled_while_sweep_in_flight(void) {
	screen_mps_test_reset_servers();
	screen_mps_test_set_ping_cursor(0);
	assert(!screen_mps_test_refresh_enabled()); /* no servers: stays off */

	assert(screen_mps_test_add_server("A", "a.example.com:1"));
	assert(screen_mps_test_add_server("B", "b.example.com:1"));

	screen_mps_test_set_ping_cursor(0);
	assert(!screen_mps_test_refresh_enabled()); /* sweep just starting */
	screen_mps_test_set_ping_cursor(1);
	assert(!screen_mps_test_refresh_enabled()); /* row 0 done, row 1 in flight */
	screen_mps_test_set_ping_cursor(2);
	assert(screen_mps_test_refresh_enabled()); /* every row resolved */

	puts("  screen: Refresh stays disabled for the entire in-flight sweep, "
		 "re-enables only once every row has resolved");
}

/* Audit finding 2: the pure TOCTOU-revalidation decision mps_ping_tick's
 * timeout branch consults after re-locking and re-reading the handoff a
 * second time. A revalidated done MUST win even if the (now-irrelevant)
 * recomputed deadline also looks expired; a still-not-done probe abandons
 * only if ITS revalidated deadline is reached, and otherwise waits (the
 * "phase advanced, recompute instead of abandoning" case). */
static void test_ping_toctou_decision(void) {
	assert(screen_mps_test_ping_toctou_decide(true, true) == 1);
	assert(screen_mps_test_ping_toctou_decide(true, false) == 1);
	assert(screen_mps_test_ping_toctou_decide(false, true) == 2);
	assert(screen_mps_test_ping_toctou_decide(false, false) == 0);
	puts("  screen: ping TOCTOU revalidation -- a done-in-the-gap result is "
		 "always consumed, never discarded by a stale deadline; a still-"
		 "live probe with a fresh (not-yet-reached) deadline waits instead "
		 "of being abandoned");
}

/* ---- v3: live-ping 0xFF/string16 parser + latency->bars mapping -------- */

/* Hand-builds a 0xFF + string16 frame from a plain ASCII C string (embed a
 * raw 0xA7 byte via the octal escape \247, matching this codebase's own
 * convention elsewhere -- e.g. this file's "\2477%s" motd-line prefixes).
 * Every code unit is BE and single-byte-valued (0x00XX), exactly how a real
 * server's "MOTD\247online\247max" reply is actually encoded on the wire --
 * the same shape mps_ping_parse_response's own doc comment describes. */
static size_t build_ping_frame(const char* ascii, uint8_t* out,
							   size_t out_cap) {
	size_t len = strlen(ascii);
	assert(3 + len * 2 <= out_cap);
	out[0] = 0xFF;
	out[1] = (uint8_t)((len >> 8) & 0xFF);
	out[2] = (uint8_t)(len & 0xFF);
	for(size_t i = 0; i < len; i++) {
		out[3 + i * 2] = 0;
		out[3 + i * 2 + 1] = (uint8_t)(unsigned char)ascii[i];
	}
	return 3 + len * 2;
}

static void test_ping_parse_well_formed(void) {
	uint8_t frame[256];
	size_t n = build_ping_frame("My Server\2475\24720", frame, sizeof(frame));

	char motd[64];
	int32_t online = -99, max = -99;
	assert(screen_mps_test_parse_ping_response(frame, n, motd, sizeof(motd),
											   &online, &max));
	assert(strcmp(motd, "My Server") == 0);
	assert(online == 5);
	assert(max == 20);
	puts("  ping parse: well-formed \"motd\\247online\\247max\" splits "
		 "correctly");
}

static void test_ping_parse_hostile_truncated(void) {
	/* Wrong lead byte: not a kick/disconnect frame at all. */
	uint8_t bad_lead[8] = {0x01, 0x00, 0x01, 0x00, 'x'};
	char motd[64];
	int32_t online, max;
	assert(!screen_mps_test_parse_ping_response(bad_lead, sizeof(bad_lead),
												motd, sizeof(motd), &online,
												&max));

	/* Length field CLAIMS 100 code units but the buffer holds far fewer
	 * bytes than that promises -- must fail closed, not read out of
	 * bounds. */
	uint8_t truncated[10] = {0xFF, 0x00, 100, 'h', 'i'};
	assert(!screen_mps_test_parse_ping_response(
		truncated, sizeof(truncated), motd, sizeof(motd), &online, &max));

	/* Hostile negative length (top bit set on the signed i16 length). */
	uint8_t negative_len[8] = {0xFF, 0x80, 0x00, 0, 0, 0, 0, 0};
	assert(!screen_mps_test_parse_ping_response(
		negative_len, sizeof(negative_len), motd, sizeof(motd), &online,
		&max));

	/* Too short to even hold the 3-byte header. */
	uint8_t too_short[2] = {0xFF, 0x00};
	assert(!screen_mps_test_parse_ping_response(
		too_short, sizeof(too_short), motd, sizeof(motd), &online, &max));

	puts("  ping parse: hostile/truncated frames (bad lead byte, claimed "
		 "length past the buffer, negative length, sub-header size) all "
		 "fail closed");
}

static void test_ping_parse_missing_separators(void) {
	uint8_t frame[256];
	/* A real legacy (pre-ping) Beta kick reply: 0xFF + string16, no \247
	 * separators at all -- still parses, whole string becomes motd, counts
	 * stay unknown (-1) rather than being discarded. */
	size_t n = build_ping_frame("Server is full, try again later", frame,
							   sizeof(frame));
	char motd[64];
	int32_t online = -99, max = -99;
	assert(screen_mps_test_parse_ping_response(frame, n, motd, sizeof(motd),
											   &online, &max));
	assert(strcmp(motd, "Server is full, try again later") == 0);
	assert(online == -1);
	assert(max == -1);

	/* Exactly one separator: still not the 3-field shape -- same
	 * whole-string-as-motd degrade. */
	n = build_ping_frame("Half\247Baked", frame, sizeof(frame));
	assert(screen_mps_test_parse_ping_response(frame, n, motd, sizeof(motd),
											   &online, &max));
	assert(strcmp(motd, "Half\247Baked") == 0);
	assert(online == -1 && max == -1);

	puts("  ping parse: fewer than 2 separators degrades to whole-string "
		 "motd with online/max left unknown");
}

static void test_ping_parse_huge_values(void) {
	uint8_t frame[256];
	/* 12-digit decimal counts overflow int32_t -- must clamp, never wrap
	 * or read garbage. */
	size_t n = build_ping_frame("Big\2479999999999\2478888888888", frame,
							   sizeof(frame));
	char motd[64];
	int32_t online = 0, max = 0;
	assert(screen_mps_test_parse_ping_response(frame, n, motd, sizeof(motd),
											   &online, &max));
	assert(strcmp(motd, "Big") == 0);
	assert(online == INT32_MAX);
	assert(max == INT32_MAX);

	/* Non-numeric count fields report unknown (-1), not a garbage parse. */
	n = build_ping_frame("Weird\247abc\247def", frame, sizeof(frame));
	assert(screen_mps_test_parse_ping_response(frame, n, motd, sizeof(motd),
											   &online, &max));
	assert(online == -1 && max == -1);

	puts("  ping parse: oversized numeric fields clamp to INT32_MAX, "
		 "non-numeric fields report unknown");
}

static void test_ping_bars_thresholds(void) {
	assert(screen_mps_test_ping_bars(-1) == 0);   /* unknown/not probed */
	assert(screen_mps_test_ping_bars(0) == 5);
	assert(screen_mps_test_ping_bars(149) == 5);
	assert(screen_mps_test_ping_bars(150) == 4);
	assert(screen_mps_test_ping_bars(299) == 4);
	assert(screen_mps_test_ping_bars(300) == 3);
	assert(screen_mps_test_ping_bars(599) == 3);
	assert(screen_mps_test_ping_bars(600) == 2);
	assert(screen_mps_test_ping_bars(999) == 2);
	assert(screen_mps_test_ping_bars(1000) == 1);
	assert(screen_mps_test_ping_bars(5000) == 1);
	puts("  ping bars: latency->bar-count thresholds match the spec "
		 "(5/<150, 4/<300, 3/<600, 2/<1000, 1/else)");
}

struct mps_shutdown_gate {
	struct thread_mutex lock;
	struct thread_cond cv;
	bool release;
	bool exited;
};

struct mps_shutdown_obs {
	unsigned joined;
	unsigned abandoned;
};

static void mps_shutdown_dispose_hook(const struct thread* t, bool completed,
									  void* user) {
	(void)t;
	struct mps_shutdown_obs* obs = user;
	if(completed)
		obs->joined++;
	else
		obs->abandoned++;
}

static void* mps_blocked_worker_fn(void* user) {
	struct mps_shutdown_gate* gate = user;
	thread_mutex_lock(&gate->lock);
	while(!gate->release)
		thread_cond_wait(&gate->cv, &gate->lock);
	gate->exited = true;
	thread_cond_broadcast(&gate->cv);
	thread_mutex_unlock(&gate->lock);
	return NULL;
}

static void* mps_quick_worker_fn(void* user) {
	(void)user;
	return NULL;
}

/* Audit 2026-12-04 §1.1: screen_mps_ping_reap_poll(true) at process shutdown
 * must join completed workers (completed=true) and honestly abandon workers
 * still blocked in IOS/DNS (completed=false) after a bounded wait rather than
 * calling thread_dispose(..., true) and hanging Wii LWP_JoinThread. */
static void test_shutdown_reap_does_not_join_blocked_ping(void) {
	screen_mps_ping_reap_poll(true);
	struct mps_shutdown_gate gate = {0};
	assert(thread_mutex_init(&gate.lock));
	assert(thread_cond_init(&gate.cv));

	/* Park blocked FIRST so parking quick (whose park_for_reap polls first)
	 * does not prematurely reap quick before shutdown runs. */
	screen_mps_test_park_worker(mps_blocked_worker_fn, &gate, false);
	screen_mps_test_park_worker(mps_quick_worker_fn, NULL, true);

	struct mps_shutdown_obs obs = {0};
	thread_dispose_test_hook_set(mps_shutdown_dispose_hook, &obs);
	ptime_t t0 = time_get();
	screen_mps_ping_reap_poll(true);
	int32_t elapsed = time_diff_ms(t0, time_get());
	thread_dispose_test_hook_set(NULL, NULL);

	thread_mutex_lock(&gate.lock);
	gate.release = true;
	thread_cond_broadcast(&gate.cv);
	while(!gate.exited)
		thread_cond_wait(&gate.cv, &gate.lock);
	thread_mutex_unlock(&gate.lock);
	thread_cond_destroy(&gate.cv);
	thread_mutex_destroy(&gate.lock);

	assert(elapsed < 2000);
	assert(obs.joined == 1);
	assert(obs.abandoned == 1);
	puts("  shutdown ping reap joins done worker and abandons blocked worker "
		 "(no Wii LWP_JoinThread hang)");
}

/* ---- Code Review 2026-12-11 findings 2, 3, and 8 ------------------------ */

struct mps_fake_clock {
	int64_t ms;
};

static int64_t mps_fake_clock_read(void* user) {
	struct mps_fake_clock* c = user;
	return __atomic_load_n(&c->ms, __ATOMIC_ACQUIRE);
}

static void mps_fake_clock_add(struct mps_fake_clock* c, int64_t delta) {
	__atomic_fetch_add(&c->ms, delta, __ATOMIC_ACQ_REL);
}

/* Finding 2: drive the production sweep across all 16 servers with delayed
 * workers and a fake clock, trigger Refresh mid-sweep, release the workers,
 * and assert zero lost handles (overflow == 0), full reclamation, and
 * restart eligibility preserved. */
struct mps_sweep_delay_ctx {
	struct thread_mutex lock;
	struct thread_cond cv;
	struct mps_fake_clock* clock;
	bool release;
	unsigned spawned;
	unsigned in_recv;
	unsigned closed;
};

static intptr_t mps_sweep_connect(const char* host, uint16_t port, char* err,
								  size_t err_cap, void* user) {
	(void)host;
	(void)port;
	(void)err;
	(void)err_cap;
	struct mps_sweep_delay_ctx* ctx = user;
	thread_mutex_lock(&ctx->lock);
	unsigned id = ++ctx->spawned;
	thread_mutex_unlock(&ctx->lock);
	return (intptr_t)id;
}

static int mps_sweep_send(intptr_t sock, const void* data, size_t len,
						  void* user) {
	(void)sock;
	(void)data;
	(void)user;
	return (int)len;
}

static int mps_sweep_wait_release(struct mps_sweep_delay_ctx* ctx) {
	thread_mutex_lock(&ctx->lock);
	ctx->in_recv++;
	thread_cond_broadcast(&ctx->cv);
	while(!ctx->release)
		thread_cond_wait(&ctx->cv, &ctx->lock);
	thread_mutex_unlock(&ctx->lock);
	return 0; /* peer close after release */
}

static int mps_sweep_recv_timeout(intptr_t sock, void* data, size_t len,
								  unsigned timeout_ms, void* user) {
	(void)sock;
	(void)data;
	(void)len;
	(void)timeout_ms;
	return mps_sweep_wait_release((struct mps_sweep_delay_ctx*)user);
}

static void mps_sweep_close(intptr_t sock, void* user) {
	(void)sock;
	struct mps_sweep_delay_ctx* ctx = user;
	thread_mutex_lock(&ctx->lock);
	ctx->closed++;
	thread_cond_broadcast(&ctx->cv);
	thread_mutex_unlock(&ctx->lock);
}

static bool mps_sweep_wait_in_recv_bounded(struct mps_sweep_delay_ctx* ctx,
										   unsigned want_recv, unsigned step,
										   uint32_t timeout_ms, char* diag,
										   size_t diag_cap) {
	ptime_t deadline = time_add_ms(time_get(), timeout_ms);
	for(;;) {
		thread_mutex_lock(&ctx->lock);
		unsigned in_recv = ctx->in_recv;
		unsigned spawned = ctx->spawned;
		unsigned closed = ctx->closed;
		thread_mutex_unlock(&ctx->lock);
		if(in_recv >= want_recv)
			return true;
		if(time_reached(time_get(), deadline)) {
			uint32_t active = 0, reclaimed = 0, overflow = 0;
			size_t cursor = 0;
			bool in_flight = false;
			screen_mps_test_ping_counters(&active, &reclaimed, &overflow,
										  &cursor, &in_flight);
			if(diag && diag_cap > 0) {
				snprintf(diag, diag_cap,
						 "phase=sweep_recv step=%u want_recv=%u in_recv=%u "
						 "spawned=%u closed=%u cursor=%zu in_flight=%d "
						 "active_workers=%u reclaimed=%u overflow=%u",
						 step, want_recv, in_recv, spawned, closed, cursor,
						 (int)in_flight, active, reclaimed, overflow);
			}
			return false;
		}
		thread_msleep(1);
	}
}

static void test_ping_sweep_16_delayed_workers_zero_overflow(void) {
	screen_mps_ping_reap_poll(true);
	screen_mps_test_ping_reset_counters();
	screen_mps_test_reset_servers();
	for(size_t i = 0; i < CONFIG_MP_SERVER_LIST_MAX; i++) {
		char name[32], addr[64];
		snprintf(name, sizeof(name), "Srv%02u", (unsigned)i);
		snprintf(addr, sizeof(addr), "10.0.0.%u:25565", (unsigned)(i + 1));
		assert(screen_mps_test_add_server(name, addr));
	}
	assert(screen_mps_test_server_count() == CONFIG_MP_SERVER_LIST_MAX);

	struct mps_fake_clock clk = {.ms = 1000};
	struct mps_sweep_delay_ctx ctx = {.clock = &clk};
	assert(thread_mutex_init(&ctx.lock));
	assert(thread_cond_init(&ctx.cv));

	struct screen_mps_test_socket_ops ops = {
		.connect = mps_sweep_connect,
		.send = mps_sweep_send,
		.receive_timeout = mps_sweep_recv_timeout,
		.close = mps_sweep_close,
		.user = &ctx,
	};
	struct mps_shutdown_obs disp = {0};
	thread_dispose_test_hook_set(mps_shutdown_dispose_hook, &disp);
	screen_mps_test_set_clock_fn(mps_fake_clock_read, &clk);
	screen_mps_test_set_socket_ops(&ops);
	screen_mps_test_set_ping_net_ready(true);
	screen_mps_test_ping_reset_sweep();

	/* Park up to the reap-slot ceiling by driving the real sweep across 16
	 * rows with workers held inside status receive. */
	for(unsigned step = 0; step < 32; step++) {
		uint32_t active = 0, reclaimed = 0, overflow = 0;
		size_t cursor = 0;
		bool in_flight = false;
		screen_mps_test_ping_tick();
		screen_mps_test_ping_counters(&active, &reclaimed, &overflow, &cursor,
									  &in_flight);
		assert(overflow == 0
			   && "Finding 2: sweep must never overflow ping reap slots");
		if(!in_flight)
			break; /* deferred once all 8 reap slots are occupied */
		/* Wait until this spawned worker enters recv (phase 1), bounded so a
		 * regression that drops or exits the worker early fails with state. */
		unsigned want_recv = step + 1;
		char wait_diag[256] = {0};
		if(!mps_sweep_wait_in_recv_bounded(&ctx, want_recv, step, 5000,
										   wait_diag, sizeof(wait_diag))) {
			fprintf(stderr, "FAIL test_ping_sweep worker wait timeout: %s\n",
					wait_diag);
			thread_mutex_lock(&ctx.lock);
			ctx.release = true;
			thread_cond_broadcast(&ctx.cv);
			thread_mutex_unlock(&ctx.lock);
			assert(false && "sweep worker did not reach recv before deadline");
		}
		/* Advance fake clock past Phase B 1.5 s budget so UI abandons row. */
		mps_fake_clock_add(&clk, 1600);
		screen_mps_test_ping_tick();
		screen_mps_test_ping_counters(&active, &reclaimed, &overflow, &cursor,
									  &in_flight);
		assert(overflow == 0
			   && "Finding 2: abandoning timed-out worker must never overflow");
		assert(!in_flight);
	}

	uint32_t active = 0, reclaimed = 0, overflow = 0;
	size_t cursor = 0;
	bool in_flight = false;
	screen_mps_test_ping_counters(&active, &reclaimed, &overflow, &cursor,
								  &in_flight);
	assert(active == 8 && overflow == 0 && !in_flight && cursor == 8);
	assert(disp.abandoned == 0);

	/* Calling tick repeatedly while full must defer without spawning or
	 * overflowing. */
	for(int i = 0; i < 5; i++)
		screen_mps_test_ping_tick();
	screen_mps_test_ping_counters(&active, &reclaimed, &overflow, &cursor,
								  &in_flight);
	assert(active == 8 && overflow == 0 && !in_flight && cursor == 8);

	/* Trigger Refresh while all 8 reap slots are occupied: still 0 overflow
	 * and still defers spawning row 0 until a slot frees up. */
	screen_mps_test_ping_reset_sweep();
	screen_mps_test_ping_tick();
	screen_mps_test_ping_counters(&active, &reclaimed, &overflow, &cursor,
								  &in_flight);
	assert(active == 8 && overflow == 0 && !in_flight && cursor == 0);

	/* Now release all delayed workers so they finish and get reaped, then
	 * drive the full 16-server sweep to completion. */
	thread_mutex_lock(&ctx.lock);
	ctx.release = true;
	thread_cond_broadcast(&ctx.cv);
	thread_mutex_unlock(&ctx.lock);

	ptime_t wall_deadline = time_add_ms(time_get(), 5000);
	for(;;) {
		screen_mps_test_ping_tick();
		screen_mps_test_ping_counters(&active, &reclaimed, &overflow, &cursor,
									  &in_flight);
		assert(overflow == 0);
		if(cursor == CONFIG_MP_SERVER_LIST_MAX && !in_flight && active == 0)
			break;
		assert(!time_reached(time_get(), wall_deadline));
		thread_msleep(1);
	}

	assert(overflow == 0);
	assert(active == 0);
	assert(reclaimed == 8);
	assert(disp.abandoned == 0);
	assert(disp.joined == ctx.spawned);
	assert(ctx.closed == ctx.spawned);
	assert(screen_mps_ping_reap_poll(false)
		   && "self-restart gate (mps_ping_clean) must remain open");

	screen_mps_test_set_socket_ops(NULL);
	screen_mps_test_set_clock_fn(NULL, NULL);
	thread_dispose_test_hook_set(NULL, NULL);
	thread_cond_destroy(&ctx.cv);
	thread_mutex_destroy(&ctx.lock);
	puts("  Finding 2: 16-server delayed sweep + Refresh defers cleanly with "
		 "0 lost handles, full reclamation, and restart eligibility intact");
}

/* Finding 3 (+ Finding 2 worker receive bound): exercise every split point of
 * a valid 0xFF+string16 reply, every early-EOF truncation, and complete
 * silence through the REAL production mps_ping_worker. */
struct mps_split_sock_ctx {
	struct mps_fake_clock* clock;
	const uint8_t* payload;
	size_t payload_len;
	size_t split_at; /* 0 = 1-byte chunks, >0 = two chunks [0..split_at) + rest */
	size_t pos;
	bool silent_mode;
	unsigned timeout_calls;
	int64_t connect_latency_ms;
};

static intptr_t mps_split_connect(const char* host, uint16_t port, char* err,
								  size_t err_cap, void* user) {
	(void)host;
	(void)port;
	(void)err;
	(void)err_cap;
	struct mps_split_sock_ctx* ctx = user;
	if(ctx->connect_latency_ms > 0)
		mps_fake_clock_add(ctx->clock, ctx->connect_latency_ms);
	return (intptr_t)1;
}

static int mps_split_send(intptr_t sock, const void* data, size_t len,
						  void* user) {
	(void)sock;
	(void)user;
	assert(len == 1 && ((const uint8_t*)data)[0] == 0xFE);
	return 1;
}

static int mps_split_recv_common(struct mps_split_sock_ctx* ctx, void* data,
								 size_t len) {
	if(ctx->pos >= ctx->payload_len)
		return 0; /* EOF */
	size_t avail = ctx->payload_len - ctx->pos;
	size_t chunk = avail;
	if(ctx->split_at == 0) {
		chunk = 1;
	} else if(ctx->pos < ctx->split_at) {
		chunk = ctx->split_at - ctx->pos;
	}
	if(chunk > len)
		chunk = len;
	memcpy(data, ctx->payload + ctx->pos, chunk);
	ctx->pos += chunk;
	return (int)chunk;
}

static int mps_split_recv_timeout(intptr_t sock, void* data, size_t len,
								  unsigned timeout_ms, void* user) {
	(void)sock;
	struct mps_split_sock_ctx* ctx = user;
	ctx->timeout_calls++;
	if(ctx->silent_mode) {
		mps_fake_clock_add(ctx->clock, (int64_t)(timeout_ms ? timeout_ms : 1));
		return NET_SOCKET_WOULDBLOCK;
	}
	return mps_split_recv_common(ctx, data, len);
}

static void mps_split_close(intptr_t sock, void* user) {
	(void)sock;
	(void)user;
}

static void run_one_worker_probe(struct mps_split_sock_ctx* sctx) {
	screen_mps_test_reset_servers();
	assert(screen_mps_test_add_server("SplitSrv", "127.0.0.1:25565"));
	screen_mps_test_set_ping_net_ready(true);
	screen_mps_test_ping_reset_sweep();
	/* Start the row and spin until the worker finishes (never advancing UI
	 * past deadline unless silent_mode advances fake clock). */
	ptime_t wall_deadline = time_add_ms(time_get(), 5000);
	for(;;) {
		screen_mps_test_ping_tick();
		uint32_t active = 0;
		size_t cursor = 0;
		bool in_flight = false;
		screen_mps_test_ping_counters(&active, NULL, NULL, &cursor, &in_flight);
		if(cursor == 1 && !in_flight && active == 0)
			break;
		assert(!time_reached(time_get(), wall_deadline));
		thread_msleep(1);
	}
	(void)sctx;
}

static void test_ping_worker_split_reads_eof_silence(void) {
	screen_mps_ping_reap_poll(true);
	screen_mps_test_ping_reset_counters();

	uint8_t frame[256];
	size_t flen = build_ping_frame("My Server\2475\24720", frame, sizeof(frame));
	assert(flen > 6);

	struct mps_fake_clock clk = {.ms = 1000};
	struct mps_split_sock_ctx sctx = {0};
	struct screen_mps_test_socket_ops ops = {
		.connect = mps_split_connect,
		.send = mps_split_send,
		.receive_timeout = mps_split_recv_timeout,
		.close = mps_split_close,
		.user = &sctx,
	};
	screen_mps_test_set_clock_fn(mps_fake_clock_read, &clk);
	screen_mps_test_set_socket_ops(&ops);

	/* 1. Every split point 1..flen-1 AND 1-byte-at-a-time (split_at == 0). */
	for(size_t sp = 0; sp < flen; sp++) {
		memset(&sctx, 0, sizeof(sctx));
		sctx.clock = &clk;
		sctx.payload = frame;
		sctx.payload_len = flen;
		sctx.split_at = sp;
		sctx.connect_latency_ms = 12;
		run_one_worker_probe(&sctx);

		int st = 0;
		int32_t lat = -1, online = -1, max = -1;
		bool has_status = false;
		char motd[64] = {0}, status_txt[64] = {0};
		assert(screen_mps_test_row_ping(0, &st, &lat, &has_status, motd,
										sizeof(motd), &online, &max, status_txt,
										sizeof(status_txt), NULL, 0));
		assert(st == 3 /* MPS_PING_REACHABLE */);
		assert(lat == 12);
		assert(has_status
			   && "Finding 3: split status reply must accumulate and parse");
		assert(strcmp(motd, "My Server") == 0);
		assert(online == 5 && max == 20);
		assert(strcmp(status_txt, "5 of 20 players") == 0);
		assert(sctx.timeout_calls > 0);
	}

	/* 2. Early EOF at every truncation length 0..flen-1 preserves TCP
	 * reachability without corrupting status. */
	for(size_t trunc = 0; trunc < flen; trunc++) {
		memset(&sctx, 0, sizeof(sctx));
		sctx.clock = &clk;
		sctx.payload = frame;
		sctx.payload_len = trunc;
		sctx.split_at = trunc > 3 ? 3 : 0;
		sctx.connect_latency_ms = 25;
		run_one_worker_probe(&sctx);

		int st = 0;
		int32_t lat = -1;
		bool has_status = true;
		char status_txt[64] = {0};
		assert(screen_mps_test_row_ping(0, &st, &lat, &has_status, NULL, 0,
										NULL, NULL, status_txt,
										sizeof(status_txt), NULL, 0));
		assert(st == 3 && lat == 25 && !has_status);
		assert(strcmp(status_txt, "25 ms") == 0);
	}

	/* 3. Complete silence: worker must bound its receive by the 1.5 s UI
	 * deadline via net_socket_receive_timeout (never blocking 30 s). */
	int64_t t0 = mps_fake_clock_read(&clk);
	memset(&sctx, 0, sizeof(sctx));
	sctx.clock = &clk;
	sctx.silent_mode = true;
	sctx.connect_latency_ms = 10;
	run_one_worker_probe(&sctx);
	int64_t elapsed_ms = mps_fake_clock_read(&clk) - t0;
	int st = 0;
	int32_t lat = -1;
	bool has_status = true;
	char status_txt[64] = {0};
	assert(screen_mps_test_row_ping(0, &st, &lat, &has_status, NULL, 0, NULL,
									NULL, status_txt, sizeof(status_txt), NULL,
									0));
	assert(st == 3 && lat == 10 && !has_status);
	assert(strcmp(status_txt, "10 ms") == 0);
	assert(sctx.timeout_calls > 0);
	assert(elapsed_ms <= 2000
		   && "Finding 2: silent status receive must stay within 1.5s budget");

	screen_mps_test_set_socket_ops(NULL);
	screen_mps_test_set_clock_fn(NULL, NULL);
	puts("  Finding 3: worker reassembles every split point (1..len-1 & 1B), "
		 "handles early EOF cleanly, and bounds silent receive to 1.5 s");
}

/* Finding 8 (replaces stale tests/test_mp_ping_timeout.py): exercise the
 * production mps_ping_tick() timeout branch directly for BOTH Phase B (status
 * silence preserves completed TCP reachability, caches "<N> ms", clears MOTD)
 * and Phase A (TCP connect timeout marks row unreachable, clears status/MOTD). */
struct mps_timeout_branch_ctx {
	struct thread_mutex lock;
	struct thread_cond cv;
	struct mps_fake_clock* clock;
	bool block_in_connect;
	bool entered;
	bool release;
};

static intptr_t mps_tb_connect(const char* host, uint16_t port, char* err,
							   size_t err_cap, void* user) {
	(void)host;
	(void)port;
	(void)err;
	(void)err_cap;
	struct mps_timeout_branch_ctx* ctx = user;
	if(ctx->block_in_connect) {
		thread_mutex_lock(&ctx->lock);
		ctx->entered = true;
		thread_cond_broadcast(&ctx->cv);
		while(!ctx->release)
			thread_cond_wait(&ctx->cv, &ctx->lock);
		thread_mutex_unlock(&ctx->lock);
		return NET_SOCKET_INVALID;
	}
	mps_fake_clock_add(ctx->clock, 37);
	return (intptr_t)1;
}

static int mps_tb_send(intptr_t sock, const void* data, size_t len,
					   void* user) {
	(void)sock;
	(void)data;
	(void)user;
	return (int)len;
}

static int mps_tb_recv_block(struct mps_timeout_branch_ctx* ctx) {
	thread_mutex_lock(&ctx->lock);
	ctx->entered = true;
	thread_cond_broadcast(&ctx->cv);
	while(!ctx->release)
		thread_cond_wait(&ctx->cv, &ctx->lock);
	thread_mutex_unlock(&ctx->lock);
	return 0;
}

static int mps_tb_recv_timeout(intptr_t sock, void* data, size_t len,
							   unsigned timeout_ms, void* user) {
	(void)sock;
	(void)data;
	(void)len;
	(void)timeout_ms;
	return mps_tb_recv_block((struct mps_timeout_branch_ctx*)user);
}

static void mps_tb_close(intptr_t sock, void* user) {
	(void)sock;
	(void)user;
}

static bool mps_tb_wait_entered_bounded(struct mps_timeout_branch_ctx* ctx,
										const char* phase, uint32_t timeout_ms,
										char* diag, size_t diag_cap) {
	ptime_t deadline = time_add_ms(time_get(), timeout_ms);
	for(;;) {
		thread_mutex_lock(&ctx->lock);
		bool entered = ctx->entered;
		thread_mutex_unlock(&ctx->lock);
		if(entered)
			return true;
		if(time_reached(time_get(), deadline)) {
			uint32_t active = 0, reclaimed = 0, overflow = 0;
			size_t cursor = 0;
			bool in_flight = false;
			screen_mps_test_ping_counters(&active, &reclaimed, &overflow,
										  &cursor, &in_flight);
			if(diag && diag_cap > 0) {
				snprintf(diag, diag_cap,
						 "phase=%s entered=%d cursor=%zu in_flight=%d "
						 "active_workers=%u reclaimed=%u overflow=%u",
						 phase, (int)entered, cursor, (int)in_flight, active,
						 reclaimed, overflow);
			}
			return false;
		}
		thread_msleep(1);
	}
}

static void test_ping_timeout_branch_reachability_and_cache(void) {
	screen_mps_ping_reap_poll(true);
	screen_mps_test_ping_reset_counters();
	screen_mps_test_reset_servers();
	assert(screen_mps_test_add_server("PhaseB", "10.0.0.1:25565"));
	assert(screen_mps_test_add_server("PhaseA", "10.0.0.2:25565"));

	struct mps_fake_clock clk = {.ms = 1000};
	struct mps_timeout_branch_ctx ctx = {.clock = &clk};
	assert(thread_mutex_init(&ctx.lock));
	assert(thread_cond_init(&ctx.cv));

	struct screen_mps_test_socket_ops ops = {
		.connect = mps_tb_connect,
		.send = mps_tb_send,
		.receive_timeout = mps_tb_recv_timeout,
		.close = mps_tb_close,
		.user = &ctx,
	};
	screen_mps_test_set_clock_fn(mps_fake_clock_read, &clk);
	screen_mps_test_set_socket_ops(&ops);
	screen_mps_test_set_ping_net_ready(true);
	screen_mps_test_ping_reset_sweep();

	/* Seed row 0 with a stale MOTD/status before Phase B times out so we prove
	 * the timeout branch overwrites cached status text and clears MOTD. */
	screen_mps_test_set_row_status(0, 10, "Old MOTD", 9, 20);

	/* Row 0: TCP connects in 37 ms, then stalls in status receive past 1.5 s. */
	ctx.block_in_connect = false;
	ctx.entered = false;
	ctx.release = false;
	screen_mps_test_ping_tick(); /* starts row 0 */
	char tb_diag[256] = {0};
	if(!mps_tb_wait_entered_bounded(&ctx, "phase_b_status_recv", 5000, tb_diag,
									sizeof(tb_diag))) {
		fprintf(stderr, "FAIL test_ping_timeout_branch worker wait timeout: %s\n",
				tb_diag);
		thread_mutex_lock(&ctx.lock);
		ctx.release = true;
		thread_cond_broadcast(&ctx.cv);
		thread_mutex_unlock(&ctx.lock);
		assert(false && "Phase B worker did not reach status recv before deadline");
	}
	mps_fake_clock_add(&clk, 1600);
	screen_mps_test_ping_tick(); /* production timeout -> mps_ping_apply_abandon */

	int st = 0;
	int32_t lat = -1;
	bool has_status = true;
	char status_txt[64] = {0}, motd_fit[160] = {0};
	size_t cursor = 0;
	bool in_flight = true;
	screen_mps_test_ping_counters(NULL, NULL, NULL, &cursor, &in_flight);
	assert(!in_flight && cursor == 1);
	assert(screen_mps_test_row_ping(0, &st, &lat, &has_status, NULL, 0, NULL,
									NULL, status_txt, sizeof(status_txt),
									motd_fit, sizeof(motd_fit)));
	assert(st == 3 /* MPS_PING_REACHABLE */ && lat == 37 && !has_status);
	assert(strcmp(status_txt, "37 ms") == 0);
	assert(motd_fit[0] == '\0');

	/* Release row 0's worker and wait for reap before testing row 1. */
	thread_mutex_lock(&ctx.lock);
	ctx.release = true;
	thread_cond_broadcast(&ctx.cv);
	thread_mutex_unlock(&ctx.lock);
	ptime_t wall_deadline = time_add_ms(time_get(), 5000);
	for(;;) {
		screen_mps_ping_reap_poll(false);
		uint32_t active = 0;
		screen_mps_test_ping_counters(&active, NULL, NULL, NULL, NULL);
		if(active == 0)
			break;
		assert(!time_reached(time_get(), wall_deadline));
		thread_msleep(1);
	}

	/* Seed row 1 with stale status/MOTD, then stall in TCP connect past 2.0 s. */
	screen_mps_test_set_row_status(1, 15, "Stale MOTD", 2, 10);
	ctx.block_in_connect = true;
	ctx.entered = false;
	ctx.release = false;
	screen_mps_test_ping_tick(); /* starts row 1 */
	tb_diag[0] = '\0';
	if(!mps_tb_wait_entered_bounded(&ctx, "phase_a_tcp_connect", 5000, tb_diag,
									sizeof(tb_diag))) {
		fprintf(stderr, "FAIL test_ping_timeout_branch worker wait timeout: %s\n",
				tb_diag);
		thread_mutex_lock(&ctx.lock);
		ctx.release = true;
		thread_cond_broadcast(&ctx.cv);
		thread_mutex_unlock(&ctx.lock);
		assert(false && "Phase A worker did not reach connect before deadline");
	}
	mps_fake_clock_add(&clk, 2100);
	screen_mps_test_ping_tick(); /* production Phase A timeout -> abandon */

	screen_mps_test_ping_counters(NULL, NULL, NULL, &cursor, &in_flight);
	assert(!in_flight && cursor == 2);
	assert(screen_mps_test_row_ping(1, &st, &lat, &has_status, NULL, 0, NULL,
									NULL, status_txt, sizeof(status_txt),
									motd_fit, sizeof(motd_fit)));
	assert(st == 2 /* MPS_PING_UNREACHABLE */ && lat == -1 && !has_status);
	assert(status_txt[0] == '\0');
	assert(motd_fit[0] == '\0');

	thread_mutex_lock(&ctx.lock);
	ctx.release = true;
	thread_cond_broadcast(&ctx.cv);
	thread_mutex_unlock(&ctx.lock);
	wall_deadline = time_add_ms(time_get(), 5000);
	for(;;) {
		screen_mps_ping_reap_poll(false);
		uint32_t active = 0, overflow = 0;
		screen_mps_test_ping_counters(&active, NULL, &overflow, NULL, NULL);
		assert(overflow == 0);
		if(active == 0)
			break;
		assert(!time_reached(time_get(), wall_deadline));
		thread_msleep(1);
	}

	screen_mps_test_set_socket_ops(NULL);
	screen_mps_test_set_clock_fn(NULL, NULL);

	/* Self-check: a missing worker signal must terminate at the wall-clock
	 * bound and emit phase/cursor/active_workers diagnostics rather than hang. */
	struct mps_sweep_delay_ctx idle_sweep = {0};
	assert(thread_mutex_init(&idle_sweep.lock));
	assert(thread_cond_init(&idle_sweep.cv));
	tb_diag[0] = '\0';
	assert(!mps_sweep_wait_in_recv_bounded(&idle_sweep, 1, 0, 15, tb_diag,
										   sizeof(tb_diag)));
	assert(strstr(tb_diag, "phase=sweep_recv") != NULL);
	assert(strstr(tb_diag, "cursor=") != NULL);
	assert(strstr(tb_diag, "active_workers=") != NULL);
	thread_cond_destroy(&idle_sweep.cv);
	thread_mutex_destroy(&idle_sweep.lock);

	ctx.entered = false;
	tb_diag[0] = '\0';
	assert(!mps_tb_wait_entered_bounded(&ctx, "phase_b_status_recv", 15,
										tb_diag, sizeof(tb_diag)));
	assert(strstr(tb_diag, "phase=phase_b_status_recv") != NULL);
	assert(strstr(tb_diag, "cursor=") != NULL);
	assert(strstr(tb_diag, "active_workers=") != NULL);

	thread_cond_destroy(&ctx.cv);
	thread_mutex_destroy(&ctx.lock);
	puts("  Finding 8: production timeout branch preserves TCP reachability + "
		 "cached ms + cleared MOTD on Phase B timeout, unreachable on Phase A");
}

/* Finding 7: Wii per-socket atomic trace reservation under overlapping workers
 * (including a deferred ping probe finishing AFTER Join connects and traces). */
struct wii_trace_worker_arg {
	struct wii_net_trace_table* tbl;
	int32_t sock;
	struct thread_mutex* lock;
	struct thread_cond* cv;
	bool* start;
	bool delay_second_half;
	bool* join_done;
	uint32_t recv_mask;
	uint32_t recv_count;
	uint32_t send_count;
};

static void* wii_trace_worker_fn(void* user) {
	struct wii_trace_worker_arg* a = user;
	thread_mutex_lock(a->lock);
	while(!*a->start)
		thread_cond_wait(a->cv, a->lock);
	thread_mutex_unlock(a->lock);

	for(int i = 0; i < 6; i++) {
		if(a->delay_second_half && i == 2) {
			/* Simulate a deferred ping probe finishing AFTER Join completed. */
			thread_mutex_lock(a->lock);
			while(!*a->join_done)
				thread_cond_wait(a->cv, a->lock);
			thread_mutex_unlock(a->lock);
		}
		uint32_t rn = wii_net_trace_reserve_recv(a->tbl, a->sock);
		if(rn > 0u) {
			assert(rn <= WII_NET_TRACE_RECV_MAX);
			uint32_t bit = 1u << (rn - 1u);
			assert((a->recv_mask & bit) == 0u);
			a->recv_mask |= bit;
			a->recv_count++;
		}
		uint32_t sn = wii_net_trace_reserve_send(a->tbl, a->sock);
		if(sn > 0u) {
			assert(sn == 1u);
			a->send_count++;
		}
	}
	return NULL;
}

struct wii_trace_same_sock_arg {
	struct wii_net_trace_table* tbl;
	int32_t sock;
	uint32_t recv_hits[3];
	uint32_t send_hits;
};

static void* wii_trace_same_sock_fn(void* user) {
	struct wii_trace_same_sock_arg* a = user;
	for(int i = 0; i < 32; i++) {
		uint32_t rn = wii_net_trace_reserve_recv(a->tbl, a->sock);
		if(rn > 0u) {
			assert(rn <= WII_NET_TRACE_RECV_MAX);
			a->recv_hits[rn - 1u]++;
		}
		uint32_t sn = wii_net_trace_reserve_send(a->tbl, a->sock);
		if(sn > 0u) {
			assert(sn == 1u);
			a->send_hits++;
		}
	}
	return NULL;
}

static void test_wii_socket_trace_overlapping_workers(void) {
	struct wii_net_trace_table tbl;
	memset(&tbl, 0, sizeof(tbl));

	struct thread_mutex lock;
	struct thread_cond cv;
	assert(thread_mutex_init(&lock));
	assert(thread_cond_init(&cv));
	bool start = false, join_done = false;

	/* 4 ping probe sockets (one delayed until after Join finishes) + 1 Join
	 * gameplay socket overlapping concurrently. */
	struct wii_trace_worker_arg args[5];
	struct thread threads[5];
	for(int i = 0; i < 5; i++) {
		memset(&args[i], 0, sizeof(args[i]));
		args[i].tbl = &tbl;
		args[i].sock = 4 + i;
		args[i].lock = &lock;
		args[i].cv = &cv;
		args[i].start = &start;
		args[i].delay_second_half = (i == 0);
		args[i].join_done = &join_done;
		wii_net_trace_reset_socket(&tbl, args[i].sock);
		assert(thread_create(&threads[i], wii_trace_worker_fn, &args[i], 32));
	}

	thread_mutex_lock(&lock);
	start = true;
	thread_cond_broadcast(&cv);
	thread_mutex_unlock(&lock);

	/* Wait for Join (index 4) and normal probes (1..3) to finish, then release
	 * the deferred probe (index 0) finishing after Join. */
	for(int i = 1; i < 5; i++)
		thread_join(&threads[i]);
	thread_mutex_lock(&lock);
	join_done = true;
	thread_cond_broadcast(&cv);
	thread_mutex_unlock(&lock);
	thread_join(&threads[0]);

	for(int i = 0; i < 5; i++) {
		assert(args[i].send_count == 1u
			   && "each socket must log first_send exactly once");
		assert(args[i].recv_count == 3u && args[i].recv_mask == 0x7u
			   && "each socket must log recv_ret n=1,2,3 exactly once");
	}

	/* Concurrent threads racing on the SAME socket fd must still reserve
	 * unique {1,2,3} for recv and {1} for send with zero duplication. */
	wii_net_trace_reset_socket(&tbl, 7);
	struct wii_trace_same_sock_arg sargs[4];
	struct thread sthreads[4];
	for(int i = 0; i < 4; i++) {
		memset(&sargs[i], 0, sizeof(sargs[i]));
		sargs[i].tbl = &tbl;
		sargs[i].sock = 7;
		assert(thread_create(&sthreads[i], wii_trace_same_sock_fn, &sargs[i],
							 32));
	}
	uint32_t total_r[3] = {0, 0, 0}, total_s = 0;
	for(int i = 0; i < 4; i++) {
		thread_join(&sthreads[i]);
		for(int k = 0; k < 3; k++)
			total_r[k] += sargs[i].recv_hits[k];
		total_s += sargs[i].send_hits;
	}
	assert(total_s == 1u && total_r[0] == 1u && total_r[1] == 1u
		   && total_r[2] == 1u);

	/* Overflow fd (>= WII_NET_TRACE_SLOTS) uses atomic fallback safely. */
	assert(wii_net_trace_reserve_send(&tbl, 99) == 1u);
	assert(wii_net_trace_reserve_send(&tbl, 99) == 0u);
	assert(wii_net_trace_reserve_recv(&tbl, 99) == 1u);
	assert(wii_net_trace_reserve_recv(&tbl, 99) == 2u);
	assert(wii_net_trace_reserve_recv(&tbl, 99) == 3u);
	assert(wii_net_trace_reserve_recv(&tbl, 99) == 0u);

	thread_cond_destroy(&cv);
	thread_mutex_destroy(&lock);
	puts("  Finding 7: Wii per-socket atomic trace reservations isolate "
		 "overlapping probes and Join connection with zero duplication");
}

int main(void) {
	test_c67_endpoint_rejoin_dials_endpoint_and_card_unchanged();
	test_c67_no_endpoint_unchanged_behaviour();
#ifndef C67_RED_BASE
	test_c67_hold_absent_key_stays_absent();
#endif
	test_migration_from_legacy_scalar();
	test_no_migration_when_nothing_to_migrate();
	test_existing_array_wins_over_legacy_scalar();
	test_round_trip_and_scalars_untouched();
	test_read_cap_enforced();
	test_write_empty_list();
	test_write_server_list_atomic_on_invalid_utf8();
	test_read_truncates_hostile_oversized_field();
	test_server_array_add_edit_delete();
	test_username_valid();
	test_join_gate();
	test_refresh_disabled_while_sweep_in_flight();
	test_ping_toctou_decision();
	test_ping_parse_well_formed();
	test_ping_parse_hostile_truncated();
	test_ping_parse_missing_separators();
	test_ping_parse_huge_values();
	test_ping_bars_thresholds();
	test_ping_sweep_16_delayed_workers_zero_overflow();
	test_ping_worker_split_reads_eof_silence();
	test_ping_timeout_branch_reachability_and_cache();
	test_wii_socket_trace_overlapping_workers();
	test_shutdown_reap_does_not_join_blocked_ping();

	printf("test_mp_setup_screen: OK\n");
	return 0;
}
