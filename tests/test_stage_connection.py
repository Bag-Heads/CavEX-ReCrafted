"""Run the real Stage accept/listener lifecycle against native fake IOS sockets.

The fake models the documented IOS listener-after-close defect, not the still
unknown cause of the P4 uptime-dependent mid-FETCH resets. No network is used.
"""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = Path(sys.argv[2]) if len(sys.argv) > 2 else ROOT / "tools/wii_stage_server/source/main.c"
source = SOURCE.read_text(encoding="utf-8")


def function(name):
    match = re.search(r"^static int " + name + r"\([^;]*?\)\s*\{", source, re.M)
    assert match, name
    end, depth = match.end(), 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[match.start():end]


program = r'''
#include <assert.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>
#include "stage_diag.h"
typedef unsigned short u16;
typedef unsigned socklen_t;
struct in_addr { uint32_t s_addr; };
struct sockaddr { int unused; };
struct sockaddr_in { int sin_family; u16 sin_port; struct in_addr sin_addr; };
enum { AF_INET, SOCK_STREAM, IPPROTO_IP, SOL_SOCKET, SO_REUSEADDR, WPAD_BUTTON_HOME=1 };
#define INADDR_ANY 0u
static const char* g_localip="192.168.1.2";
static int g_port=39019, g_listen_sock=-1, g_conn_authed;
static struct cw_stage_diag g_stage_diag = { .active = -1 };
static uint64_t g_stage_start_ticks;
static uint64_t gettime(void) { return 1000; }
static int handles[10000], poisoned[10000], nextfd, live, highwater;
static int sessions, limit, active_client, listener, fail_at, fail_kind, attempts;
static int fail_close_kind, close_failure_used;
static uint32_t cw_stage_uptime_ms(void) { return (uint32_t)(sessions * 100u); }
static int idle_poll, home;
static int parse_ipv4(const char* p,unsigned int* out) { (void)p; *out=0xffffff00u; return 1; }
static u16 htons(u16 x) { return x; }
static uint32_t ntohl(uint32_t x) { return x; }
static const char* inet_ntoa(struct in_addr x) { (void)x; return "peer"; }
static void boot_trace(const char* fmt,...) { (void)fmt; }
static int cw_stage_ip_in_subnet(uint32_t p,uint32_t l,uint32_t m) {
    (void)p; (void)l; (void)m; return sessions % 4 != 2;
}
static int net_socket(int a,int b,int c) {
    (void)a; (void)b; (void)c;
    attempts++;
    if(attempts==fail_at && fail_kind==1) return -1;
    assert(nextfd<10000 && live==0);
    listener=++nextfd; handles[listener]=1;
    live++; if(live>highwater) highwater=live;
    return listener;
}
static int net_setsockopt(int s,int l,int o,const void* v,unsigned n) {
    (void)l; (void)o; (void)v; (void)n; assert(handles[s]==1); return 0;
}
static int net_bind(int s,const struct sockaddr* a,unsigned n) {
    (void)a; (void)n; assert(handles[s]==1);
    return attempts==fail_at && fail_kind==2 ? -1 : 0;
}
static int net_listen(int s,int backlog) {
    assert(handles[s]==1 && backlog==4);
    return attempts==fail_at && fail_kind==3 ? -1 : 0;
}
static int cw_set_nonblock(int s) {
    assert(handles[s]);
    if(handles[s]==1) return !(attempts==fail_at && fail_kind==4);
    return sessions % 4 != 1;
}
static int SYS_MainLoop(void) { return sessions<limit; }
static void WPAD_ScanPads(void) {}
static unsigned WPAD_ButtonsDown(int p) { (void)p; return home ? WPAD_BUTTON_HOME : 0; }
static void VIDEO_WaitVSync(void) {}
static int net_accept(int s,struct sockaddr* a,socklen_t* n) {
    struct sockaddr_in* peer=(struct sockaddr_in*)a;
    assert(s==listener && handles[s]==1 && *n==sizeof(*peer));
    /* IOS requires retiring the listener after ANY accepted client closes. */
    assert(!poisoned[s] && "accepted close must recreate IOS listener");
    if(!idle_poll) { idle_poll=1; return -1; }
    idle_poll=0;
    memset(peer,0,sizeof(*peer));
    assert(nextfd<10000 && live==1 && active_client==0);
    active_client=++nextfd; handles[active_client]=2;
    sessions++; live++; if(live>highwater) highwater=live;
    return active_client;
}
static int net_close(int s) {
    assert(s>0 && handles[s]);
    int result=(sessions==1 && fail_close_kind==handles[s] && !close_failure_used)
               ? -42 : 0;
    if(result<0) close_failure_used=1;
    if(handles[s]==2) {
        assert(active_client==s && handles[listener]==1);
        active_client=0; poisoned[listener]=1;
    } else {
        assert(active_client==0 && "close client before its listener");
    }
    handles[s]=0; live--; return result;
}
static void send_status(int s,const char* status,const char* reason,unsigned long bytes) {
    (void)status; (void)reason; (void)bytes; assert(s==active_client);
}
static int stage_file(int s) {
    assert(s==active_client && g_conn_authed==0);
    return sessions%4==0 ? 2 : 1;
}
/* Production printf is suppressed to keep 2048-session output bounded. */
static int quiet_printf(const char* fmt,...) { (void)fmt; return 0; }
#define printf quiet_printf
'''
if "static int cw_stage_open_listener(" in source:
    program += function("cw_stage_open_listener") + "\n"
program += function("run_server")
program += r'''
#undef printf
static void reset(int count,int failure,int at) {
    memset(handles,0,sizeof(handles)); memset(poisoned,0,sizeof(poisoned));
    nextfd=live=highwater=sessions=active_client=listener=attempts=idle_poll=home=0;
    limit=count; fail_kind=failure; fail_at=at; g_listen_sock=-1;
    fail_close_kind=close_failure_used=0;
    memset(&g_stage_diag,0,sizeof(g_stage_diag)); g_stage_diag.active=-1;
}
int main(void) {
    reset(2048,0,0);
    assert(run_server("255.255.255.0")==0);
    assert(sessions==2048 && live==0 && highwater==2 && g_listen_sock==-1);
    assert(g_stage_diag.accepts==2048 && g_stage_diag.live_sockets==0);
    assert(g_stage_diag.high_live_sockets==2);
    for(int failure=1;failure<=4;failure++) {
        reset(2048,failure,1);
        assert(run_server("255.255.255.0")==1 && live==0 && g_listen_sock==-1);
        reset(2048,failure,32);
        assert(run_server("255.255.255.0")==1 && sessions==31);
        assert(live==0 && highwater<=2 && g_listen_sock==-1);
    }
    reset(2048,0,0); home=1;
    assert(run_server("255.255.255.0")==0 && sessions==0 && live==0);
    reset(1,0,0); fail_close_kind=1;
    assert(run_server("255.255.255.0")==0 && live==0);
    assert(g_stage_diag.listener_close_errors==1 && g_stage_diag.live_sockets==1);
    assert(g_stage_diag.first_listener_close_error==-42);
    assert(g_stage_diag.last_listener_close_result==0); /* final listener */
    reset(1,0,0); fail_close_kind=2;
    assert(run_server("255.255.255.0")==0 && live==0);
    assert(g_stage_diag.client_close_errors==1 && g_stage_diag.live_sockets==1);
    assert(g_stage_diag.first_client_close_error==-42);
    assert(g_stage_diag.entries[0].close_result==-42);
    puts("PASS Stage real accept loop: 2048 sessions, idle/error/refusal closes, HOME, initial/reopen socket/bind/listen/nonblock faults; live sockets <=2 and final 0");
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix="cw-stage-connection-") as temp:
    src, exe = Path(temp) / "connection.c", Path(temp) / "connection.exe"
    src.write_text(program, encoding="utf-8")
    subprocess.run([sys.argv[1], "-std=c99", "-Wall", "-Wextra", "-UNDEBUG",
                    "-I" + str(ROOT / "tools/wii_stage_server/source"),
                    str(src), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
