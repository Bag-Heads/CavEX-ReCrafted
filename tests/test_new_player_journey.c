#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "game/new_player_journey.h"
#include "game/hw_run.h"
#include "game/new_player_recovery.h"

static void recovery_polling(void) {
	struct npj_recovery_poll poll = {0};
	const char* missing = "__npj_poll_missing_fixture__";
	assert(npj_recovery_poll(&poll, missing, 100) == 0);
	assert(poll.polled && poll.last_ms == 100);
	/* Cache a sentinel: the next 60 frames must not touch SD again. */
	poll.result = 1;
	for(uint32_t ms = 100; ms < 1100; ms += 16) {
		assert(npj_recovery_poll(&poll, missing, ms) == 1);
		assert(poll.last_ms == 100);
	}
	assert(npj_recovery_poll(&poll, missing, 1100) == 0);
	assert(poll.last_ms == 1100);
	poll.last_ms = UINT32_MAX - 499;
	poll.result = 1;
	assert(npj_recovery_poll(&poll, missing, 499) == 1);
	assert(npj_recovery_poll(&poll, missing, 500) == 0);
}

/* Stub UI consumes controller outputs; no production private activation entry. */
static void journey(bool no_jar, bool cancel, bool power, bool new_world,
	enum npj_dupe dupe, bool recovery) {
	struct npj_state s;
	npj_init(&s, true, (struct npj_options){new_world, power, cancel ? 50 : -1, 60,
		no_jar ? NPJ_JAR_ABSENT : NPJ_JAR_PRESENT, dupe, recovery, NULL});
	struct npj_obs o = {.screen = NPJ_TITLE_SCREEN, .title_ready = true,
		.import_available = !no_jar, .no_jar_message = no_jar, .import_focused = false,
		.title_button = NPJ_CLICK, .world_button = NPJ_CLICK,
		.backdrop_ready = true, .applied = true};
	unsigned steps = 0, walks = 0, digs = 0, places = 0, requests = 0;
	bool saved = false, snap = false;
	for(o.ms = 100; o.ms < 240000 && s.phase < NPJ_DONE; o.ms += 100) {
		npj_tick(&s, &o);
		assert(s.phase != NPJ_FAIL);
		if(s.out.step) { assert(s.out.ok); steps++; }
		walks += s.out.walk; digs += s.out.dig; places += s.out.place;
		if(s.out.snapshot) snap = true;
		if(s.out.dupe_request) {
			assert(dupe && s.phase == NPJ_CHECKS);
			o.dupe_ready = true; o.dupe_results = 1; o.dupe_uses = 2;
		}
		if(recovery && o.loaded) { o.recovery_notice = true; o.recovery_bytes = true; }
		/* r20 packs: Import is the button UNDER the list, reached with DOWN. */
		if(s.out.button == NPJ_DOWN && o.screen == NPJ_PACKS_SCREEN) o.import_focused = true;
		if(s.out.button == NPJ_DOWN) {
			if(o.screen == NPJ_PAUSE_SCREEN) o.exit_focused = true;
		}
		if(s.out.button == NPJ_CLICK) {
			if(o.screen == NPJ_TITLE_SCREEN) {
				if(s.phase == NPJ_PACKS) o.screen = NPJ_PACKS_SCREEN;
				else { o.screen = NPJ_GAME_SCREEN; o.loaded = true; }
				o.title_ready = false;
			} else if(o.screen == NPJ_PACKS_SCREEN) o.screen = NPJ_IMPORT_SCREEN;
			else if(o.screen == NPJ_IMPORT_SCREEN && s.phase == NPJ_APPLY)
				o.screen = NPJ_PACKS_SCREEN;
			else if(o.screen == NPJ_IMPORT_SCREEN) o.import_state = NPJ_IMPORT_CANCELLED;
			else if(o.screen == NPJ_PAUSE_SCREEN) { o.exit_pending = true; saved = true; }
		}
		if(o.screen == NPJ_IMPORT_SCREEN && s.imported) {
			o.percent = 50;
			if(!cancel) o.import_state = NPJ_IMPORT_DONE;
		}
		if(s.out.button == NPJ_CLOSE) { o.screen = NPJ_TITLE_SCREEN; o.title_ready = true; }
		if(s.out.dig) o.broken = true;
		if(s.out.place) o.placed = true;
		if(s.out.button == NPJ_HOME) o.screen = NPJ_PAUSE_SCREEN;
		if(s.phase == NPJ_SAVING && saved) {
			o.loaded = false; o.screen = NPJ_TITLE_SCREEN; o.title_ready = true;
		}
		if(s.phase == NPJ_VERIFY) { assert(snap && saved); o.verified = true; }
		if(s.out.power_request) { requests++; o.power_ready = true; }
	}
	assert(s.phase == NPJ_DONE && steps == (power ? 10u : 9u) + (dupe || recovery ? 1u : 0u));
	assert(walks >= 190 && digs && places && snap && saved && requests == (power ? 1u : 0u));
}
static void apply_at_title(void) {
	for(int skip=0; skip<3; skip++) {
		struct npj_state s;
		npj_init(&s,true,(struct npj_options){.jar=NPJ_JAR_PRESENT,
			.cancel_at=-1,.play_seconds=60});
		s.phase=NPJ_APPLY;
		s.no_jar=skip==1; s.cancel_sent=skip==2;
		/* Title readiness alone cannot bypass the pack-apply check. */
		struct npj_obs o={.ms=1000,.screen=NPJ_TITLE_SCREEN,.backdrop_ready=true};
		npj_tick(&s,&o); assert(s.phase==NPJ_APPLY && !s.out.button);
		o.screen=NPJ_PACKS_SCREEN; o.busy=true; o.applied=!skip;
		npj_tick(&s,&o); assert(s.phase==NPJ_APPLY && !s.out.button && !s.apply_checked);
		o.busy=false; o.backdrop_ready=false;
		npj_tick(&s,&o);
		assert(s.phase==NPJ_APPLY && s.out.button==NPJ_CLOSE && s.apply_checked && !s.out.step);
		o.ms=1400; o.screen=NPJ_TITLE_SCREEN;
		npj_tick(&s,&o); assert(s.phase==NPJ_APPLY && !s.out.button && !s.out.step);
		struct npj_state failed=s;
		o.backdrop_failed=true;
		npj_tick(&failed,&o);
		assert(failed.phase==NPJ_FAIL && !strcmp(failed.failure,"backdrop_failed"));
		o.backdrop_failed=false;
		failed=s; o.ms=300001;
		npj_tick(&failed,&o);
		assert(failed.phase==NPJ_FAIL && !strcmp(failed.failure,"phase_deadline"));
		o.ms=1800; o.backdrop_ready=true;
		npj_tick(&s,&o);
		assert(s.phase==NPJ_WORLD && s.out.ok && !s.out.button);
		assert(!strcmp(s.out.reason,skip ? "active_pack_retained" : "imported_pack_and_backdrop_ready"));
	}
	/* A missing Apply is refused even while its backdrop is still queued. */
	struct npj_state s;
	npj_init(&s,true,(struct npj_options){.jar=NPJ_JAR_PRESENT,.cancel_at=-1,.play_seconds=60});
	s.phase=NPJ_APPLY;
	struct npj_obs o={.ms=1000,.screen=NPJ_PACKS_SCREEN};
	npj_tick(&s,&o);
	assert(s.phase==NPJ_FAIL && !strcmp(s.failure,"imported_pack_not_applied") && !s.out.button);
}
static void failures(void) {
	struct npj_state s;
	struct npj_obs o = {0};
	npj_init(&s, false, (struct npj_options){0});
	npj_tick(&s, &o); assert(!s.out.button && !s.out.step);
	for(int p = NPJ_TITLE; p <= NPJ_CHECKS; p++) {
		npj_init(&s, true, (struct npj_options){false, false, -1, 60, NPJ_JAR_PRESENT, 0, false, NULL});
		s.phase = p; o.ms = 700001;
		npj_tick(&s, &o);
		assert(s.phase == NPJ_FAIL && s.failure && !s.out.button);
	}
	npj_init(&s, true, (struct npj_options){false, false, 50, 60, NPJ_JAR_PRESENT, 0, false, NULL});
	s.phase = NPJ_IMPORT; s.imported = true;
	o = (struct npj_obs){.ms=1000, .screen=NPJ_IMPORT_SCREEN, .import_state=NPJ_IMPORT_DONE};
	npj_tick(&s, &o); assert(s.phase == NPJ_FAIL && !strcmp(s.failure,"cancel_threshold_missed"));
	npj_init(&s, true, (struct npj_options){false, false, -1, 60, NPJ_JAR_PRESENT, 0, false, NULL});
	s.phase = NPJ_IMPORT; s.imported = true; o.import_state = NPJ_IMPORT_FAILED;
	npj_tick(&s, &o); assert(s.phase == NPJ_FAIL);
	s.phase = NPJ_APPLY; o = (struct npj_obs){.ms=2000, .screen=NPJ_PACKS_SCREEN, .backdrop_ready=true};
	npj_tick(&s, &o); assert(s.phase == NPJ_FAIL && !s.out.ok);
	s.phase = NPJ_VERIFY; o.verify_failed = true;
	npj_tick(&s, &o); assert(s.phase == NPJ_FAIL);
	/* Threshold is never sent early or repeatedly. */
	npj_init(&s, true, (struct npj_options){false, false, 50, 60, NPJ_JAR_PRESENT, 0, false, NULL});
	s.phase = NPJ_IMPORT; s.imported = true;
	o = (struct npj_obs){.ms=1000, .screen=NPJ_IMPORT_SCREEN, .percent=49};
	npj_tick(&s, &o); assert(!s.out.button && !s.cancel_sent);
	o.ms = 1400; o.percent = 50;
	npj_tick(&s, &o); assert(s.out.button == NPJ_CLICK && s.cancel_sent && s.out.cancel_dispatched);
	o.ms = 1800; npj_tick(&s, &o); assert(!s.out.button && !s.out.cancel_dispatched);
	/* A very fast real save can reach title before the next driver frame. */
	s.phase = NPJ_PAUSE; s.phase_ms = o.ms; s.quit_sent = true;
	o = (struct npj_obs){.ms=2000, .title_ready=true};
	npj_tick(&s, &o); assert(s.phase == NPJ_REOPEN && !strcmp(s.out.step,"save_quit"));
}
static void rig_checks(void) {
	for(int kind = NPJ_DUPE_PAINTING; kind <= NPJ_DUPE_RECORD; kind++) {
		for(int fault = 0; fault < 6; fault++) {
			struct npj_state s;
			npj_init(&s, true, (struct npj_options){.jar=NPJ_JAR_ABSENT,
				.cancel_at=-1, .play_seconds=60, .dupe_check=kind});
			s.phase=NPJ_CHECKS;
			struct npj_obs o={.ms=1000, .loaded=true, .screen=NPJ_GAME_SCREEN,
				.dupe_ready=true, .dupe_results=1, .dupe_uses=2};
			if(fault==1) { o.dupe_id=321; o.dupe_count=255; }
			if(fault==2) o.dupe_results=2;
			if(fault==3) o.dupe_results=0;
			if(fault==4) o.dupe_uses=1;
			if(fault==5) o.checks_failed=true;
			npj_tick(&s,&o);
			assert(s.phase == (fault ? NPJ_FAIL : NPJ_PLAY));
		}
	}
	struct npj_state s;
	npj_init(&s,true,(struct npj_options){.jar=NPJ_JAR_ABSENT,.cancel_at=-1,
		.play_seconds=60,.expect_recovery=true});
	s.phase=NPJ_CHECKS;
	struct npj_obs o={.ms=1000,.loaded=true,.screen=NPJ_GAME_SCREEN,.recovery_bytes=true};
	npj_tick(&s,&o); assert(s.phase==NPJ_CHECKS && !s.out.step);
	o.recovery_notice=true; o.recovery_bytes=false;
	npj_tick(&s,&o); assert(s.phase==NPJ_CHECKS && s.recovery_seen);
	o.recovery_notice=false; o.recovery_bytes=true;
	npj_tick(&s,&o); assert(s.phase==NPJ_PLAY && s.out.ok);
	/* Same requested check cannot mutate even its output when unarmed. */
	s.armed=false; s.phase=NPJ_CHECKS; o.checks_failed=true;
	npj_tick(&s,&o); assert(s.phase==NPJ_CHECKS && !s.out.dupe_request && !s.out.step);
}
static void jar_and_title_rules(void) {
	struct npj_state s;
	struct npj_obs o = {.ms=1000, .screen=NPJ_PACKS_SCREEN};
	/* Missing row can never prove the absent-jar instructions were drawn. */
	npj_init(&s, true, (struct npj_options){false, false, -1, 60, NPJ_JAR_ABSENT, 0, false, NULL});
	s.phase = NPJ_IMPORT;
	npj_tick(&s, &o); assert(s.phase == NPJ_IMPORT && !s.out.step && !s.out.button);
	o.ms = 120001; npj_tick(&s, &o); assert(s.phase == NPJ_IMPORT);
	o.ms = 600001; npj_tick(&s, &o); assert(s.phase == NPJ_FAIL);
	for(int cancel=-1; cancel<=50; cancel+=51) {
		npj_init(&s, true, (struct npj_options){false, false, cancel, 60, NPJ_JAR_PRESENT, 0, false, NULL});
		s.phase = NPJ_IMPORT; o.ms=1000; o.no_jar_message=true;
		npj_tick(&s, &o);
		assert(s.phase == NPJ_FAIL && !strcmp(s.failure, "required_import_row_missing"));
	}
	npj_init(&s, true, (struct npj_options){false, false, 50, 60, NPJ_JAR_ABSENT, 0, false, NULL});
	npj_tick(&s, &o); assert(s.phase == NPJ_FAIL && !s.out.button);
	npj_init(&s, true, (struct npj_options){false, false, -1, 60, NPJ_JAR_UNSPECIFIED, 0, false, NULL});
	npj_tick(&s, &o); assert(s.phase == NPJ_FAIL);
	npj_init(&s, true, (struct npj_options){false, false, -1, 60, NPJ_JAR_ABSENT, 0, false, NULL});
	s.phase = NPJ_IMPORT; o.import_available=true;
	npj_tick(&s, &o); assert(s.phase == NPJ_FAIL && !s.out.button);
	/* A cancelled terminal without our cancel dispatch is a refusal. */
	npj_init(&s, true, (struct npj_options){false, false, 50, 60, NPJ_JAR_PRESENT, 0, false, NULL});
	s.phase=NPJ_IMPORT; s.imported=true;
	o=(struct npj_obs){.ms=1000, .screen=NPJ_IMPORT_SCREEN, .import_state=NPJ_IMPORT_CANCELLED};
	npj_tick(&s, &o); assert(s.phase == NPJ_FAIL && !strcmp(s.failure,"cancel_not_sent_by_driver"));
	/* Title waiting is neutral; only the known credits surface receives A. */
	for(int screen=NPJ_OTHER_SCREEN; screen<=NPJ_CREDITS_SCREEN; screen++) {
		npj_init(&s, true, (struct npj_options){false,false,-1,60,NPJ_JAR_PRESENT, 0, false, NULL});
		o=(struct npj_obs){.ms=1000, .screen=screen, .title_ready=true};
		npj_tick(&s, &o);
		if(screen == NPJ_CREDITS_SCREEN) assert(s.out.button == NPJ_CLICK);
		else assert(!s.out.button);
		if(screen != NPJ_CREDITS_SCREEN && screen != NPJ_TITLE_SCREEN) assert(s.phase==NPJ_FAIL);
	}
	const char* dialogs[]={"boot_error_dialog", "storage_dialog", "screen_confirm"};
	for(unsigned i=0; i<sizeof dialogs/sizeof *dialogs; i++) {
		npj_init(&s, true, (struct npj_options){false,false,-1,60,NPJ_JAR_PRESENT, 0, false, NULL});
		o=(struct npj_obs){.ms=1000, .screen=NPJ_CREDITS_SCREEN, .unexpected_screen=dialogs[i]};
		npj_tick(&s, &o); assert(s.phase==NPJ_FAIL && !s.out.button && !strcmp(s.failure,dialogs[i]));
	}
	npj_init(&s, true, (struct npj_options){false,false,-1,60,NPJ_JAR_PRESENT, 0, false, NULL});
	o=(struct npj_obs){.ms=1000, .screen=NPJ_TITLE_SCREEN};
	npj_tick(&s, &o); assert(s.phase==NPJ_TITLE && !s.out.button);
	o.power_ready=true;
	npj_tick(&s, &o); assert(s.phase==NPJ_FAIL && !strcmp(s.failure,"power_ready_before_journey_done"));
}
static void args(void) {
	struct hw_run_config c; char err[160];
	char* a[] = {"boot", "--cw-tel-host", "pull", "--cw-npj", "world=new", "--cw-npj", "cancel_at=50",
		"--cw-profile", "new_player_journey", "--cw-npj", "power_quit=1",
		"--cw-npj", "play_seconds=60", "--cw-npj", "jar=present"};
	hw_run_config_init(&c);
	assert(!c.enabled && c.npj_cancel_at == -1);
	assert(hw_run_parse_args(&c, sizeof a / sizeof *a, a, err, sizeof err));
	assert(c.enabled && c.npj_new_world && c.npj_power_quit && c.npj_cancel_at == 50
		&& c.npj_jar == NPJ_JAR_PRESENT && c.npj_play_seconds == 60 && !c.autoload_new && c.driver_owns_completion && c.seed == 12345);
	char* missing[] = {"boot", "--cw-tel-host", "pull", "--cw-profile", "new_player_journey"};
	assert(!hw_run_parse_args(&c, 5, missing, err, sizeof err) && !c.enabled);
	char* absent[] = {"boot", "--cw-tel-host", "pull", "--cw-profile", "new_player_journey", "--cw-npj", "jar=absent", "--cw-npj", "cancel_at=0"};
	assert(!hw_run_parse_args(&c, 9, absent, err, sizeof err) && !c.enabled);
	assert(hw_run_parse_args(&c, 7, absent, err, sizeof err) && c.npj_jar == NPJ_JAR_ABSENT);
	absent[6]="jar=invalid";
	assert(!hw_run_parse_args(&c, 7, absent, err, sizeof err) && !c.enabled);
	char* bad[] = {"boot", "--cw-npj", "cancel_at=100", "--cw-profile", "new_player_journey"};
	assert(!hw_run_parse_args(&c, 5, bad, err, sizeof err) && !c.enabled);
	char* other[] = {"boot", "--cw-profile", "far_idle_2m", "--cw-npj", "world=new"};
	assert(!hw_run_parse_args(&c, 5, other, err, sizeof err) && !c.enabled);
	char* rig[] = {"boot", "--cw-tel-host", "pull", "--cw-profile", "new_player_journey",
		"--cw-npj", "jar=absent", "--cw-npj", "dupe_check=painting", "--cw-npj", "expect_recovery=1"};
	assert(hw_run_parse_args(&c,11,rig,err,sizeof err) && c.npj_dupe_check==1 && c.npj_expect_recovery);
	rig[8]="dupe_check=record";
	assert(hw_run_parse_args(&c,11,rig,err,sizeof err) && c.npj_dupe_check==2);
	rig[8]="dupe_check=invalid";
	assert(!hw_run_parse_args(&c,11,rig,err,sizeof err) && !c.enabled);
	rig[8]="dupe_check=painting"; rig[10]="expect_recovery=2";
	assert(!hw_run_parse_args(&c,11,rig,err,sizeof err) && !c.enabled);
}
static void create_focus_and_missing(void) {
	struct npj_state s;
	npj_init(&s, true, (struct npj_options){.new_world=true,
		.jar=NPJ_JAR_ABSENT,.cancel_at=-1,.play_seconds=60});
	s.phase=NPJ_WORLD;
	struct npj_obs o={.ms=1000,.screen=NPJ_CREATE_SCREEN};
	npj_tick(&s,&o);
	assert(s.out.button==NPJ_DOWN && "journey must leave initial Name focus");
	o.ms+=400; o.create_editing=true;
	npj_tick(&s,&o); assert(!s.out.button);
	o.ms+=400; o.create_editing=false; o.create_details=true;
	npj_tick(&s,&o); assert(s.out.button==NPJ_CLOSE);
	o.ms+=400; o.create_details=false; o.world_button=NPJ_PAGE;
	npj_tick(&s,&o); assert(s.out.button==NPJ_PAGE);
	o.ms+=400; s.options.open_world="Fixture 7";
	npj_tick(&s,&o);
	assert(s.phase==NPJ_FAIL && !strcmp(s.failure,"unexpected_create_screen") && !s.out.button);
	for(int reload=0; reload<2; reload++) {
		s.phase=reload ? NPJ_REOPEN : NPJ_WORLD;
		o=(struct npj_obs){.ms=3000,.screen=NPJ_WORLD_SCREEN,
			.world_failure="world_directory_absent"};
		npj_tick(&s,&o);
		assert(s.phase==NPJ_FAIL && !strcmp(s.failure,"world_directory_absent"));
		assert(!s.out.button && !strcmp(s.out.step,reload ? "reload" : "open_world"));
	}
}
static void open_world_args(void) {
	struct hw_run_config c; char err[160];
	char* argv[]={"boot","--cw-tel-host","pull","--cw-profile","new_player_journey",
		"--cw-npj","jar=absent","--cw-npj","world=open:New World 120"};
	assert(hw_run_parse_args(&c,9,argv,err,sizeof err));
	assert(!c.npj_new_world && !strcmp(c.npj_open_world,"New World 120"));
	const char* bad[]={"world=open:","world=open:../x","world=open:a/b",
		"world=open:a\\b","world=open:sd:x","world=open:.hidden","world=open:bad,slot",
		"world=open:bad\"slot","world=open:bad\nslot","world=open:bad.","world=open:bad ",
		"world=open:CavEX Tutorial","world=open:CaveWii Tutorial","world=open:cAvEx TuToRiAl"};
	for(size_t i=0;i<sizeof bad/sizeof bad[0];i++) {
		argv[8]=(char*)bad[i];
		assert(!hw_run_parse_args(&c,9,argv,err,sizeof err) && !c.enabled);
	}
	char long_name[120]="world=open:";
	memset(long_name+11,'x',96); long_name[107]=0;
	argv[8]=long_name;
	assert(!hw_run_parse_args(&c,9,argv,err,sizeof err));
	char* allow[]={"boot","--cw-tel-host","pull","--cw-profile","new_player_journey",
		"--cw-npj","jar=absent","--cw-npj","world=open:CavEX Tutorial",
		"--cw-npj","allow_tutorial=1"};
	assert(hw_run_parse_args(&c,11,allow,err,sizeof err) && c.npj_allow_tutorial);
	allow[10]="allow_tutorial=0";
	assert(!hw_run_parse_args(&c,11,allow,err,sizeof err));
	/* Selection remains last-option-wins in either direction. */
	allow[8]="world=open:Fixture 7"; allow[10]="world=new";
	assert(hw_run_parse_args(&c,11,allow,err,sizeof err) && c.npj_new_world && !c.npj_open_world[0]);
	allow[10]="world=tutorial";
	assert(hw_run_parse_args(&c,11,allow,err,sizeof err) && !c.npj_new_world && !c.npj_open_world[0]);
	allow[8]="world=new"; allow[10]="world=open:Fixture 7";
	assert(hw_run_parse_args(&c,11,allow,err,sizeof err) && !c.npj_new_world && !strcmp(c.npj_open_world,"Fixture 7"));
}
/* screen_texturepacks.c:397-420 restores the current pack, below Import row 0.
 * Its directional handler clamps instead of wrapping (1843-1854). Model that
 * public input contract, including focus on the footer, rather than treating
 * every DOWN as success as the original journey stub did. */
static void import_from_existing_pack(void) {
	for(unsigned initial = 0; initial < 4; initial++) for(int strip = 0; strip < 2; strip++) {
		struct npj_state s;
		npj_init(&s, true, (struct npj_options){.jar=NPJ_JAR_PRESENT, .cancel_at=-1, .play_seconds=60});
		s.phase = NPJ_IMPORT;
		/* DESIGN-BUILD 11-22 lane 3 (r20 packs, screen_texturepacks.c): the
		 * pack rows are 0..3 here and "Import Beta 1.7.3..." is the left
		 * BUTTON under them. DOWN moves one row and, past the last row, onto
		 * the button, where further DOWNs stay; UP on the button returns to
		 * the list, UP on row 0 stays. So only DOWN ever reaches Import.
		 * `footer` = the highlight is on that button (strip != 0: the walk
		 * starts there). */
		unsigned row = initial;
		bool footer = strip != 0, started = false;
		struct npj_obs o = {.screen=NPJ_PACKS_SCREEN, .import_available=true};
		for(o.ms=100; o.ms<5000 && !started; o.ms+=100) {
			o.import_focused = footer;
			npj_tick(&s, &o);
			assert(s.phase != NPJ_FAIL);
			if(s.out.button == NPJ_UP) { if(footer) footer=false; else if(row > 0) row--; }
			if(s.out.button == NPJ_DOWN) { if(!footer) { if(row < 3) row++; else footer=true; } }
			if(s.out.button == NPJ_CLICK) {
				assert(footer);
				o.screen = NPJ_IMPORT_SCREEN;
			}
			if(s.out.step && !strcmp(s.out.step, "start_import")) {
				assert(s.out.ok && !strcmp(s.out.reason, "progress_screen"));
				started = true;
			}
		}
		assert(started && s.imported);
	}
}
int main(void) {
	apply_at_title();
	import_from_existing_pack();
	open_world_args();
	create_focus_and_missing();
	for(int n=0;n<2;n++) for(int p=0;p<2;p++) {
		journey(false,false,p,n,0,false); journey(true,false,p,n,0,false); journey(false,true,p,n,0,false);
	}
	journey(true,false,false,false,NPJ_DUPE_PAINTING,false);
	journey(true,false,false,false,NPJ_DUPE_RECORD,false);
	journey(true,false,false,false,0,true);
	failures(); jar_and_title_rules(); rig_checks(); args(); recovery_polling(); puts("PASS new_player_journey: 15 UI-stub journeys; dupe/recovery and jar/cancel/title/power refusals; inertness, deadlines, args; recovery polling <=1 Hz");
	return 0;
}
