"""Compile the production Stage send and read-only diagnostic functions with fake IOS."""
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "tools/wii_stage_server/source/main.c").read_text(encoding="utf-8")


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
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "stage_diag.h"
struct cw_send_ctx { int sock; uint64_t deadline; };
static struct cw_stage_diag g_stage_diag = { .active = -1 };
static char output[8192];
static size_t output_len;
static int send_result, send_errno;
static int net_send(int sock,const void* data,int len,int flags) {
    (void)data; (void)flags; assert(sock==7 && len>0);
    errno=send_errno; return send_result;
}
static uint64_t cw_client_deadline_from_now(void) { return 123456; }
static uint32_t cw_stage_uptime_ms(void) { return 765432; }
static int send_all(int sock,const char* data,size_t len) {
    assert(sock==7 && output_len+len<sizeof(output));
    memcpy(output+output_len,data,len); output_len+=len; output[output_len]=0;
    return 1;
}
'''
program += function("cw_send_chunk") + "\n" + function("send_diag")
program += r'''
int main(void) {
    struct cw_send_ctx ctx={7,0};
    unsigned char payload[100]={0};
    cw_stage_diag_socket_open(&g_stage_diag); /* listener */
    for(int i=1;i<=20;i++) {
        cw_stage_diag_accept(&g_stage_diag,7,(uint32_t)i*100);
        cw_stage_diag_request(&g_stage_diag,CW_STAGE_REQUEST_FETCH);
        send_result=60; send_errno=0;
        assert(cw_send_chunk(&ctx,payload,100)==60);
        send_result=40;
        assert(cw_send_chunk(&ctx,payload+60,40)==40);
        if(i==20) {
            send_result=0;
            assert(cw_send_chunk(&ctx,(const unsigned char*)"z",1)==0);
            send_result=-EAGAIN; send_errno=77;
            assert(cw_send_chunk(&ctx,(const unsigned char*)"b",1)==-EAGAIN);
            send_result=-EINTR; send_errno=88;
            assert(cw_send_chunk(&ctx,(const unsigned char*)"c",1)==-EINTR);
        }
        cw_stage_diag_close(&g_stage_diag,CW_STAGE_CLOSE_HANDLER,
                            0,(uint32_t)i*100+10);
    }
    assert(g_stage_diag.accepts==20 && g_stage_diag.live_sockets==1);
    assert(g_stage_diag.high_live_sockets==2 && g_stage_diag.active==-1);
    assert(g_stage_diag.entries[3].accept_no==20);
    assert(g_stage_diag.entries[3].bytes_sent==100);
    assert(g_stage_diag.entries[3].first_send_error==-EAGAIN);
    assert(g_stage_diag.entries[3].first_send_offset==100);
    assert(g_stage_diag.entries[3].first_send_errno==77);
    assert(g_stage_diag.entries[3].close_result==0);
    assert(g_stage_diag.entries[3].last_request==CW_STAGE_REQUEST_FETCH);
    assert(g_stage_diag.entries[3].live_at_accept==2);
    assert(g_stage_diag.entries[3].live_at_close==2);
    assert(send_diag(7)==0);
    assert(strstr(output,"\"accepts\":20,\"app_live_sockets\":1")!=NULL);
    assert(strstr(output,"\"uptime_ms\":765432,\"count\":16")!=NULL);
    assert(strstr(output,"\"accept\":4,") == NULL);
    assert(strstr(output,"\"accept\":5,") != NULL);
    assert(strstr(output,"\"accept\":20,") != NULL);
    assert(strstr(output,"\"first_send_error\":-11,") != NULL);
    assert(strstr(output,"\"close_result\":0,") != NULL);
    output_len=0;
    assert(send_diag(7)==0 && g_stage_diag.accepts==20);
    for(unsigned i=0;i<CW_STAGE_DIAG_SLOTS;i++) {
        struct cw_stage_diag_entry* e=&g_stage_diag.entries[i];
        e->accept_no=UINT32_MAX; e->fd=INT_MIN;
        e->bytes_sent=UINT64_MAX; e->first_send_error=INT_MIN;
        e->first_send_offset=UINT64_MAX; e->first_send_errno=INT_MIN;
        e->close_reason=INT_MAX; e->close_result=INT_MIN;
        e->last_request=INT_MAX; e->live_at_accept=UINT_MAX;
        e->live_at_close=UINT_MAX; e->opened_ms=UINT32_MAX;
        e->closed_ms=UINT32_MAX;
    }
    output_len=0;
    assert(send_diag(7)==0); /* worst-width numeric row remains bounded */
    cw_stage_diag_socket_close(&g_stage_diag,0);
    assert(g_stage_diag.live_sockets==0);
    cw_stage_diag_socket_open(&g_stage_diag);
    cw_stage_diag_accept(&g_stage_diag,7,3000);
    cw_stage_diag_close(&g_stage_diag,CW_STAGE_CLOSE_HANDLER,-55,3010);
    cw_stage_diag_socket_close(&g_stage_diag,-66);
    assert(g_stage_diag.live_sockets==2); /* ownership remains unresolved */
    assert(g_stage_diag.client_close_errors==1 && g_stage_diag.listener_close_errors==1);
    assert(g_stage_diag.last_client_close_result==-55);
    assert(g_stage_diag.last_listener_close_result==-66);
    assert(g_stage_diag.first_client_close_error==-55);
    assert(g_stage_diag.first_listener_close_error==-66);
    output_len=0;
    assert(send_diag(7)==0);
    assert(strstr(output,"\"app_live_sockets\":2")!=NULL);
    assert(strstr(output,"\"client_close_errors\":1,\"listener_close_errors\":1")!=NULL);
    puts("PASS Stage actual send/diagnostic functions: 16-slot wrap, first raw error/offset, close, uptime, read-only wire");
    return 0;
}
'''

with tempfile.TemporaryDirectory(prefix="cw-stage-diag-") as temp:
    src, exe = Path(temp) / "diag.c", Path(temp) / "diag.exe"
    src.write_text(program, encoding="utf-8")
    subprocess.run([sys.argv[1], "-std=c99", "-Wall", "-Wextra", "-Werror",
                    "-UNDEBUG", "-I" + str(ROOT / "tools/wii_stage_server/source"),
                    str(src), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
