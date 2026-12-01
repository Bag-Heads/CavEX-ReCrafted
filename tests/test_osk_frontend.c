/* Frontend OSK: real mutator, geometry and canonical menu activation. No GL.
 * Link the canonical shared engine test pools; the text device queue is
 * wrapped for deterministic keyboard ownership and duplicate-input checks.
 * Legacy profiles have their independent unchanged test_osk_env/sign/chat guards. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "game/gui/widget_osk.h"
#include "graphics/gui_util.h"
#include "platform/input_owner.h"

static char queue[128];
static size_t head, tail;
static bool typing, mouse_click;
bool __wrap_input_text_active(void) { return typing; }
bool __wrap_input_text_mouse_pressed(enum input_button b) {
	return b == IB_GUI_CLICK && mouse_click;
}
bool __wrap_input_text_poll(char* out) {
	if(head == tail) return false;
	*out = queue[head++]; return true;
}
static void push(const char* s) {
	assert(strlen(s) < sizeof(queue));
	strcpy(queue, s); head = 0; tail = strlen(s);
}
static struct input_player_frame owner;
static enum osk_event step(struct osk_frontend* o, int button, bool ptr,
		float x, float y, bool keyboard, bool done) {
	memset(owner.down, 0, sizeof(owner.down));
	memset(owner.pressed, 0, sizeof(owner.pressed));
	if(button >= 0) owner.down[button] = owner.pressed[button] = true;
	return osk_frontend_update_owned(o,640,480,&owner,keyboard,ptr,x,y,true,done);
}
static void neutral(struct osk_frontend* o) {
	(void)step(o,-1,false,0,0,false,true);
}
static void reset(struct osk_frontend* o,char* b,size_t cap,int max) {
	owner=(struct input_player_frame){.connected=true,.category=INPUT_CAT_NUNCHUK};
	typing=mouse_click=false; head=tail=0;
	osk_frontend_reset(o,b,cap,max,0,false); neutral(o);
}
static void mutation(void) {
	char b[9]="abcd"; struct osk_frontend o;
	reset(&o,b,sizeof(b),6);
	o.caret=2;
	assert(osk_frontend_feed_char(&o,'X')==OSK_EV_CHANGED);
	assert(!strcmp(b,"abXcd")&&o.caret==3);
	assert(osk_frontend_feed_char(&o,'\b')==OSK_EV_CHANGED);
	assert(!strcmp(b,"abcd")&&o.caret==2);
	o.caret=0;
	assert(osk_frontend_feed_char(&o,'\b')==OSK_EV_NONE);
	assert(osk_frontend_feed_char(&o,'!')==OSK_EV_CHANGED);
	assert(!strcmp(b,"!abcd"));
	assert(osk_frontend_feed_char(&o,'?')==OSK_EV_CHANGED);
	assert(!strcmp(b,"!?abcd"));
	assert(osk_frontend_feed_char(&o,'z')==OSK_EV_NONE);
	assert(!strcmp(b,"!?abcd")&&o.caret==2);
	assert(osk_frontend_feed_char(&o,'\t')==OSK_EV_NEXT);
	assert(osk_frontend_feed_char(&o,'\r')==OSK_EV_DONE);
	assert(osk_frontend_feed_char(&o,27)==OSK_EV_CANCEL);
	assert(osk_frontend_feed_char(&o,1)==OSK_EV_NONE);
	assert(osk_frontend_feed_char(&o,(char)255)==OSK_EV_NONE);
	char tiny[3]="ab";
	osk_frontend_bind(&o,tiny,sizeof(tiny),0); o.caret=1;
	assert(osk_frontend_feed_char(&o,'c')==OSK_EV_NONE);
	assert(!strcmp(tiny,"ab")&&o.caret==1);
	assert(osk_frontend_feed_char(&o,'\b')==OSK_EV_CHANGED);
	assert(!strcmp(tiny,"b")&&o.caret==0);
	assert(osk_frontend_feed_char(&o,'c')==OSK_EV_CHANGED);
	assert(!strcmp(tiny,"cb"));
	/* The opt-in adaptation cannot alter legacy append/backspace semantics. */
	struct osk_state old; char plain[8]="abcd";
	osk_reset(&old,plain,sizeof(plain),0);
	assert(osk_feed_char(&old,'X')==OSK_EV_CHANGED&&!strcmp(plain,"abcdX"));
}
static void geometry_and_coverage(void) {
	struct osk_frontend o; char b[16]=""; reset(&o,b,sizeof(b),0);
	struct gutil_button_bounds r;
	assert(osk_frontend_key_bounds(&o,640,480,OSK_FRONT_CHAR_FIRST,&r));
	/* UI card 03: the shared keyboard (widget_osk.h osk_kb_*) -- 10 columns
	 * at 56 + 4c + floor(492c/10), 28-px rows from y156; Done | Back under
	 * it on columns 0..4 / 5..9; the hint row is card 01's locked row. */
	assert(r.x==56&&r.y==188&&r.width==49&&r.height==28);
	assert(osk_frontend_key_bounds(&o,802,480,OSK_FRONT_DONE,&r));
	assert(r.x==81+56&&r.y==340&&r.width==262&&r.height==40);
	assert(osk_frontend_key_bounds(&o,1280,960,OSK_FRONT_CANCEL,&r));
	assert(r.x==644&&r.y==680&&r.width==524&&r.height==80);
	assert(osk_frontend_key_bounds(&o,640,480,OSK_FRONT_LEFT,&r));
	assert(r.x==268&&r.y==284&&r.width==50&&r.height==28);
	assert(!osk_frontend_key_bounds(&o,640,480,OSK_FRONT_PREV,&r));
	assert(!osk_frontend_key_bounds(&o,640,480,OSK_FRONT_NEXT,&r));
	bool reachable[127]={0}; reachable[' ']=true;
	for(int layout=0;layout<3;layout++) for(int upper=0;upper<2;upper++) {
		o.layout=layout; o.upper=upper;
		for(int i=0;i<30;i++) {
			char ch=osk_frontend_char(&o,i); if(!ch)continue;
			reachable[(unsigned char)ch]=true;
			assert(osk_frontend_key_bounds(&o,640,480,OSK_FRONT_CHAR_FIRST+i,&r));
			assert(r.x>=56&&r.x+r.width<=584&&r.y>=188&&r.y+r.height<=280);
			assert(gutil_button_hit(&r,r.x,r.y));
			assert(!gutil_button_hit(&r,r.x+r.width,r.y));
			assert(!gutil_button_hit(&r,r.x,r.y+r.height));
		}
	}
	for(int ch=32;ch<=126;ch++)assert(reachable[ch]);
	o.layout=1;o.address=true;
	assert(osk_frontend_char(&o,3)=='.'&&osk_frontend_char(&o,7)==':');
	assert(!osk_frontend_enabled(&o,OSK_FRONT_SPACE,true));
	assert(!osk_frontend_enabled(&o,OSK_FRONT_CASE,true));
	assert(osk_frontend_key_bounds(&o,640,480,OSK_FRONT_CHAR_FIRST,&r));
	assert(r.x==56&&r.y==188&&r.width==49&&r.height==28);
}
static void owner_and_events(void) {
	char b[32]=""; struct osk_frontend o; reset(&o,b,sizeof(b),31);
	assert(step(&o,IB_GUI_CLICK,false,0,0,false,true)==OSK_EV_CHANGED);
	assert(!strcmp(b,"q"));
	/* Repeated pressed bits while held cannot repeat an insertion. */
	assert(step(&o,IB_GUI_CLICK,false,0,0,false,true)==OSK_EV_NONE);
	assert(!strcmp(b,"q"));
	neutral(&o);
	owner.connected=false;
	assert(step(&o,IB_GUI_CLICK,false,0,0,false,true)==OSK_EV_NONE);
	owner.connected=true;
	assert(step(&o,IB_GUI_CLICK,false,0,0,false,true)==OSK_EV_NONE);
	neutral(&o);
	assert(step(&o,IB_GUI_CLICK,false,0,0,false,true)==OSK_EV_CHANGED);
	assert(!strcmp(b,"qq"));
	neutral(&o);
	assert(step(&o,IB_GUI_PAGE,false,0,0,false,true)==OSK_EV_NONE&&o.layout==1);
	neutral(&o); step(&o,IB_GUI_PAGE,false,0,0,false,true); assert(o.layout==2);
	neutral(&o); step(&o,IB_GUI_PAGE,false,0,0,false,true); assert(o.layout==2);
	neutral(&o); step(&o,IB_GUI_PREVIOUS,false,0,0,false,true); assert(o.layout==1);
	neutral(&o);
	owner.pressed[IB_GUI_PREVIOUS]=owner.down[IB_GUI_PREVIOUS]=true;
	owner.pressed[IB_GUI_QUICK_MOVE]=owner.down[IB_GUI_QUICK_MOVE]=true;
	assert(osk_frontend_update_owned(&o,640,480,&owner,false,false,0,0,true,true)==OSK_EV_NONE);
	assert(o.layout==0); /* Remapped Previous/Done collision must only page. */
	neutral(&o);
	owner.pressed[IB_GUI_PAGE]=owner.down[IB_GUI_PAGE]=true;
	owner.pressed[IB_GUI_QUICK_MOVE]=owner.down[IB_GUI_QUICK_MOVE]=true;
	assert(osk_frontend_update_owned(&o,640,480,&owner,false,false,0,0,true,true)==OSK_EV_NONE);
	assert(o.layout==1);
	neutral(&o);
	assert(step(&o,IB_GUI_QUICK_MOVE,false,0,0,false,false)==OSK_EV_NONE);
	neutral(&o); assert(step(&o,IB_GUI_QUICK_MOVE,false,0,0,false,true)==OSK_EV_DONE);
	neutral(&o); assert(step(&o,IB_INVENTORY,false,0,0,false,true)==OSK_EV_CANCEL);
	neutral(&o);
	/* Simultaneous navigation and activate consumes the activation. */
	owner.pressed[IB_GUI_DOWN]=owner.down[IB_GUI_DOWN]=true;
	owner.pressed[IB_GUI_CLICK]=owner.down[IB_GUI_CLICK]=true;
	assert(osk_frontend_update_owned(&o,640,480,&owner,false,false,0,0,true,true)==OSK_EV_NONE);
	assert(!strcmp(b,"qq"));
	/* The pointer cannot activate an unrelated default through empty space. */
	reset(&o,b,sizeof(b),31);
	assert(step(&o,IB_GUI_CLICK,true,630,470,false,true)==OSK_EV_NONE);
	/* Rendered key rectangles are the pointer rectangles, including scaling. */
	/* Release with IR still valid, then MOVE it. Reacquiring a lost pointer
	 * deliberately does not steal focus in the canonical arbitration helper. */
	step(&o,-1,true,630,470,false,true);
	step(&o,-1,true,130,200,false,true); /* "w" on the shared keyboard (UI card 03) */
	assert(o.target==OSK_FRONT_CHAR_FIRST+1);
	assert(step(&o,IB_GUI_CLICK,true,130,200,false,true)==OSK_EV_CHANGED);
	assert(!strcmp(b,"qqw"));
	neutral(&o);
	o.target=OSK_FRONT_DONE; o.origin=GUTIL_MENU_ORIGIN_DIRECTIONAL;
	/* UI card 03 r2 (the maintainer's pointer rule, Sol R-UI03a P1-1): with
	 * the pointer ON screen over no key, A never fires the D-pad's Done; with
	 * the pointer off screen for a full frame, D-pad + A does. */
	step(&o,-1,true,320,50,false,true);
	assert(step(&o,IB_GUI_CLICK,true,320,50,false,true)==OSK_EV_NONE);
	neutral(&o);
	assert(step(&o,IB_GUI_CLICK,false,0,0,false,true)==OSK_EV_DONE);
	assert(!strcmp(b,"qqw"));
	o.origin=GUTIL_MENU_ORIGIN_POINTER;
	neutral(&o);
	/* A shared Activate/Close report consumes Activate and cannot also cancel. */
	owner.pressed[IB_GUI_CLICK]=owner.down[IB_GUI_CLICK]=true;
	owner.pressed[IB_INVENTORY]=owner.down[IB_INVENTORY]=true;
	assert(osk_frontend_update_owned(&o,640,480,&owner,false,true,630,470,true,true)==OSK_EV_NONE);
	assert(!strcmp(b,"qqw"));
	/* Case survives a layout round trip; caret utility acts at the insertion
	 * point rather than only changing a drawn cursor. */
	neutral(&o); o.target=OSK_FRONT_CASE;
	step(&o,IB_GUI_CLICK,false,0,0,false,true); assert(o.upper);
	neutral(&o); step(&o,IB_GUI_PAGE,false,0,0,false,true);
	neutral(&o); step(&o,IB_GUI_PREVIOUS,false,0,0,false,true);
	assert(o.layout==0&&osk_frontend_char(&o,0)=='Q');
	neutral(&o); o.target=OSK_FRONT_LEFT;
	step(&o,IB_GUI_CLICK,false,0,0,false,true); assert(o.caret==2);
	assert(osk_frontend_feed_char(&o,'X')==OSK_EV_CHANGED&&!strcmp(b,"qqXw"));
}
static void keyboard_and_reveal(void) {
	char b[32]="abcd"; struct osk_frontend o; reset(&o,b,sizeof(b),31);
	o.caret=2; push("X"); typing=true;
	assert(step(&o,IB_GUI_CLICK,false,0,0,true,true)==OSK_EV_CHANGED);
	assert(!strcmp(b,"abXcd")); /* queue + bound click must not type twice */
	neutral(&o); push("\rZ");
	assert(step(&o,-1,false,0,0,true,true)==OSK_EV_DONE);
	assert(head==1&&!strcmp(b,"abXcd"));
	push("Y");
	assert(step(&o,-1,false,0,0,false,true)==OSK_EV_NONE&&head==0);
	owner.connected=false;
	assert(step(&o,-1,false,0,0,true,true)==OSK_EV_NONE&&head==tail);
	o.caret=strlen(b);
	assert(osk_frontend_reveal(&o,16,0)==strlen(b));
	o.caret=0; assert(osk_frontend_reveal(&o,16,100)==0);
}
static void disconnected_keyboard_events(void) {
	char b[32]="base";
	struct osk_frontend o;
	reset(&o,b,sizeof(b),31);
	typing=true;
	assert(step(&o,-1,false,0,0,true,true)==OSK_EV_NONE);
	owner.connected=false;
	push("X\r\033");
	assert(step(&o,-1,false,0,0,true,true)==OSK_EV_NONE);
	assert(head==tail && !strcmp(b,"base"));
	/* Events arriving between the last disconnected poll and reconnect also
	 * belong to the old owner interval, including terminal actions. */
	push("\033\rZ");
	owner.connected=true;
	assert(step(&o,-1,false,0,0,true,true)==OSK_EV_NONE);
	assert(head==tail && !strcmp(b,"base"));
	push("Y");
	assert(step(&o,-1,false,0,0,true,true)==OSK_EV_CHANGED);
	assert(!strcmp(b,"baseY"));
}
static void directional_activation_with_background_pointer(void) {
	char b[32]="";
	struct osk_frontend o;
	reset(&o,b,sizeof(b),31);
	step(&o,-1,true,630,470,false,true);
	step(&o,IB_GUI_RIGHT,true,630,470,false,true);
	step(&o,-1,true,630,470,false,true);
	assert(o.target==OSK_FRONT_CHAR_FIRST+1);
	/* UI card 03 r2 (the maintainer's pointer rule, Sol R-UI03a P1-1): the
	 * pointer is ON screen (over the background), so A types nothing -- not
	 * the D-pad's key; with the pointer off screen D-pad + A types it. */
	assert(step(&o,IB_GUI_CLICK,true,630,470,false,true)==OSK_EV_NONE);
	assert(!strcmp(b,""));
	neutral(&o);
	assert(step(&o,IB_GUI_CLICK,false,0,0,false,true)==OSK_EV_CHANGED);
	assert(!strcmp(b,"w"));
}
static void unbound_pc_keyboard(void) {
	char b[32]="";
	struct osk_frontend o;
	struct input_player_frame scratch;
	/* Start as the real PC caller does, without first admitting a Nunchuk
	 * frame (the generic fixture reset would create an owner transition). */
	typing=mouse_click=false; head=tail=0;
	osk_frontend_reset(&o,b,sizeof(b),31,0,false);
	assert(!input_player_frame(0));
	const struct input_player_frame* frame=osk_frontend_input_frame(&scratch);
	assert(frame==&scratch && frame->connected);
	push("X"); typing=true;
	assert(osk_frontend_update_owned(&o,640,480,frame,true,false,0,0,
		true,true)==OSK_EV_CHANGED);
	assert(!strcmp(b,"X"));
	/* An assigned disconnected keyboard must never inherit the fallback. */
	assert(input_player_bind(0,(struct input_device){INPUT_DEVICE_KEYBOARD,0}));
	frame=osk_frontend_input_frame(&scratch);
	assert(frame==input_player_frame(0) && frame!=&scratch);
	assert(!frame->connected);
	push("Y");
	assert(osk_frontend_update_owned(&o,640,480,frame,true,false,0,0,
		true,true)==OSK_EV_NONE && head==tail);
	input_player_unbind(0);
}
/* DESIGN-BUILD 11-22 wave 2 (bA-astra-join-name.png, "untypable keys
 * darkened"): the key mask. A player name takes letters, digits and '_'. */
static void key_mask(void) {
	static const char name_chars[] =
		"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_";
	struct osk_key_mask m = {{0}};
	osk_key_mask_allow_only(&m, name_chars);
	assert(!osk_key_mask_refuses(&m, 'q') && !osk_key_mask_refuses(&m, '_')
		&& osk_key_mask_refuses(&m, ' ') && osk_key_mask_refuses(&m, '-')
		&& !osk_key_mask_refuses(&m, '') && !osk_key_mask_refuses(NULL, ' ')
		&& "the key mask refuses the wrong characters");
	for(int profile = 0; profile < 2; profile++) {
		char b[20] = ""; struct osk_frontend o;
		reset(&o, b, sizeof(b), 16);
		if(profile) osk_frontend_set_profile(&o, OSK_FRONT_PROFILE_NAME20);
		/* no mask: every key of the page is live */
		assert(osk_frontend_enabled(&o, OSK_FRONT_CHAR_FIRST + 19, true)
			&& osk_frontend_enabled(&o, OSK_FRONT_SPACE, true)
			&& osk_frontend_enabled(&o, OSK_FRONT_BACK, true));
		osk_frontend_set_key_mask(&o, &m);
		/* Letters: - . , / (cells 19, 27, 28, 29), Space and (empty text)
		 * Backspace are dark; the letters are live -- the picture's state. */
		for(int n = 0; n < 30; n++) {
			char ch = osk_frontend_char(&o, n);
			bool want = strchr(name_chars, ch) != NULL;
			assert(osk_frontend_enabled(&o, OSK_FRONT_CHAR_FIRST + n, true) == want
				&& "mask: a letter-page key has the wrong state");
		}
		assert(!osk_frontend_enabled(&o, OSK_FRONT_CHAR_FIRST + 19, true)
			&& !osk_frontend_enabled(&o, OSK_FRONT_CHAR_FIRST + 27, true)
			&& !osk_frontend_enabled(&o, OSK_FRONT_SPACE, true)
			&& !osk_frontend_enabled(&o, OSK_FRONT_BACK, true)
			&& "mask: an untypable key is not dark");
		/* the mutator refuses it too: a PC keystroke cannot differ */
		assert(osk_frontend_feed_char(&o, '-') == OSK_EV_NONE
			&& osk_frontend_feed_char(&o, ' ') == OSK_EV_NONE && !b[0]);
		push(" .a"); typing = true;
		assert(step(&o, -1, false, 0, 0, true, true) == OSK_EV_CHANGED);
		typing = false;
		assert(!strcmp(b, "a") && "mask: a refused keystroke typed");
		assert(osk_frontend_enabled(&o, OSK_FRONT_BACK, true)
			&& "mask: Backspace stays dark with text to delete");
		/* the D-pad steps over the dark keys: from l (cell 18) Right stays
		 * (the row's last live key), and no walk ever rests on a dark key */
		neutral(&o);
		o.target = OSK_FRONT_CHAR_FIRST + 18;
		step(&o, IB_GUI_RIGHT, false, 0, 0, false, true); neutral(&o);
		assert(o.target == OSK_FRONT_CHAR_FIRST + 18
			&& "mask: the D-pad landed on a dark key");
		static const int walk[] = {IB_GUI_DOWN, IB_GUI_RIGHT, IB_GUI_DOWN,
			IB_GUI_RIGHT, IB_GUI_RIGHT, IB_GUI_UP, IB_GUI_LEFT, IB_GUI_DOWN,
			IB_GUI_DOWN, IB_GUI_LEFT, IB_GUI_LEFT, IB_GUI_LEFT, IB_GUI_UP};
		for(size_t k = 0; k < sizeof(walk) / sizeof(walk[0]); k++) {
			step(&o, walk[k], false, 0, 0, false, true); neutral(&o);
			assert(osk_frontend_enabled(&o, o.target, true)
				&& "mask: the highlight rests on a dark key");
		}
		/* the pointer resting on a dark key types nothing and lights nothing */
		struct gutil_button_bounds r;
		assert(osk_frontend_key_bounds(&o, 640, 480, OSK_FRONT_CHAR_FIRST + 19, &r));
		float px = (float)r.x + (float)r.width / 2, py = (float)r.y + (float)r.height / 2;
		int before = o.target;
		step(&o, -1, true, px, py, false, true);
		step(&o, -1, true, px, py, false, true);
		assert(step(&o, IB_GUI_CLICK, true, px, py, false, true) == OSK_EV_NONE
			&& !strcmp(b, "a") && o.target == before
			&& "mask: the pointer typed or lit a dark key");
		neutral(&o);
		/* Symbols: only '_' is live, and the highlight goes to it */
		o.target = OSK_FRONT_CHAR_FIRST;
		step(&o, IB_GUI_PAGE, false, 0, 0, false, true); neutral(&o);
		step(&o, IB_GUI_PAGE, false, 0, 0, false, true); neutral(&o);
		assert(o.layout == 2);
		int live = 0, at = -1;
		for(int n = 0; n < 30; n++)
			if(osk_frontend_enabled(&o, OSK_FRONT_CHAR_FIRST + n, true)) {
				live++; at = n;
			}
		assert(live == 1 && osk_frontend_char(&o, at) == '_'
			&& o.target == OSK_FRONT_CHAR_FIRST + at
			&& "mask: Symbols does not open on its one live key");
		/* B back to empty: Backspace goes dark and loses the highlight */
		step(&o, IB_GUI_PREVIOUS, false, 0, 0, false, true); neutral(&o);
		step(&o, IB_GUI_PREVIOUS, false, 0, 0, false, true); neutral(&o);
		o.target = OSK_FRONT_BACK;
		assert(step(&o, IB_GUI_CLICK, false, 0, 0, false, true) == OSK_EV_CHANGED
			&& !b[0] && !osk_frontend_enabled(&o, OSK_FRONT_BACK, true)
			&& o.target != OSK_FRONT_BACK
			&& osk_frontend_enabled(&o, o.target, true)
			&& "mask: an empty field keeps the highlight on Backspace");
		/* NULL removes the mask; reset() does too */
		osk_frontend_set_key_mask(&o, NULL);
		assert(osk_frontend_enabled(&o, OSK_FRONT_SPACE, true)
			&& osk_frontend_enabled(&o, OSK_FRONT_BACK, true)
			&& osk_frontend_feed_char(&o, '-') == OSK_EV_CHANGED);
		osk_frontend_set_key_mask(&o, &m);
		reset(&o, b, sizeof(b), 16);
		assert(!o.masked && osk_frontend_enabled(&o, OSK_FRONT_SPACE, true)
			&& "reset() kept a caller's key mask");
	}
}
int main(void) {
	key_mask();
	mutation(); geometry_and_coverage(); owner_and_events(); disconnected_keyboard_events(); keyboard_and_reveal();
	directional_activation_with_background_pointer();
	unbound_pc_keyboard();
	puts("frontend OSK: insertion/caps/events, real geometry/ASCII coverage, owner/fresh-edge isolation and reveal PASS");
	return 0;
}
