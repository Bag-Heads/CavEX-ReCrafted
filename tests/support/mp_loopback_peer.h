/* Copyright (c) 2026 CaveWii_v2 contributors. GPL-3.0-or-later.
 *
 * The loopback socket peer shared by the remote-transport tests: the "server"
 * side of a 127.0.0.1 connection to the real server_remote + mp_codec.
 * Lifted UNCHANGED from tests/test_mp_s0_env.c (DESIGN-BUILD 11-22 R3.3) so
 * tests/test_mp_container_wire.c drives the same fixture: the platform
 * socket block, socket_read_exact / socket_write_fragmented, the big-endian
 * put_i16 / put_i32, peer_login (the protocol 14 handshake + offline login,
 * byte-exact) and make_listener (an ephemeral loopback port).
 * Include after <assert.h>, <errno.h>, <stdio.h>, <string.h> and
 * platform/thread.h. Static functions: each test gets its own copy. */
#ifndef MP_LOOPBACK_PEER_H
#define MP_LOOPBACK_PEER_H

#if defined(__GNUC__)
#define MP_PEER_UNUSED __attribute__((unused))
#else
#define MP_PEER_UNUSED
#endif

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h> /* struct timeval for SO_RCVTIMEO (EOF-ordering peers) */
#include <unistd.h>
#define SOCKET int
#define INVALID_SOCKET (-1)
#define closesocket close
#endif

MP_PEER_UNUSED static bool socket_read_exact(SOCKET socket_value, uint8_t* data, size_t length) {
	size_t have = 0;
	while(have < length) {
		int count = recv(socket_value, (char*)data + have, (int)(length - have), 0);
		if(count <= 0)
			return false;
		have += (size_t)count;
	}
	return true;
}

MP_PEER_UNUSED static bool socket_write_fragmented(SOCKET socket_value, const uint8_t* data,
									size_t length) {
	/* This is the "server" side of every loopback fixture in this file,
	 * where a client close mid-send() must surface as a failed send(),
	 * never kill the test process. On Linux, writing to a
	 * socket the client already closed raises SIGPIPE by default and kills
	 * the whole test process before this can return false -- MSG_NOSIGNAL
	 * (same fix, same reasoning as net_socket_send in
	 * source/platform/pc/net_socket.c) keeps that failure as a normal
	 * return value instead. Windows has no MSG_NOSIGNAL and never raises
	 * SIGPIPE on send(), so it is unaffected by the #ifdef. */
	for(size_t i = 0; i < length; i++) {
#ifdef MSG_NOSIGNAL
		if(send(socket_value, (const char*)data + i, 1, MSG_NOSIGNAL) != 1)
#else
		if(send(socket_value, (const char*)data + i, 1, 0) != 1)
#endif
			return false;
	}
	return true;
}

MP_PEER_UNUSED static void put_i16(uint8_t* p, int16_t value) {
	uint16_t v = (uint16_t)value; p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v;
}
MP_PEER_UNUSED static void put_i32(uint8_t* p, int32_t value) {
	uint32_t v = (uint32_t)value;
	p[0]=(uint8_t)(v>>24); p[1]=(uint8_t)(v>>16); p[2]=(uint8_t)(v>>8); p[3]=(uint8_t)v;
}
MP_PEER_UNUSED static bool peer_login(SOCKET peer) {
	static const uint8_t expected_handshake[]
		= {0x02,0x00,0x04,0x00,'C',0x00,'a',0x00,'v',0x00,'e'};
	static const uint8_t offline_reply[] = {0x02,0x00,0x01,0x00,'-'};
	static const uint8_t expected_login[] = {0x01,0,0,0,0x0E,
		0,4,0,'C',0,'a',0,'v',0,'e', 0,0,0,0,0,0,0,0,0};
	uint8_t input[64];
	return socket_read_exact(peer, input, sizeof(expected_handshake))
		&& memcmp(input, expected_handshake, sizeof(expected_handshake)) == 0
		&& socket_write_fragmented(peer, offline_reply, sizeof(offline_reply))
		&& socket_read_exact(peer, input, sizeof(expected_login))
		&& memcmp(input, expected_login, sizeof(expected_login)) == 0;
}

MP_PEER_UNUSED static SOCKET make_listener(uint16_t* port_out) {
	struct sockaddr_in address;
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	address.sin_port = 0;
	SOCKET listener = INVALID_SOCKET;
	int bind_error = 0;
	/* The fault matrix tears down and recreates loopback peers quickly. Windows
	 * can briefly report its ephemeral allocator busy while a prior socket
	 * finishes closing, even though port zero was requested. Retry only those
	 * transient resource/address results; every other socket error remains a
	 * hard and diagnosed test failure. */
	for(size_t attempt = 0; attempt < 64; attempt++) {
		listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
		assert(listener != INVALID_SOCKET);
		if(bind(listener, (struct sockaddr*)&address, sizeof(address)) == 0)
			break;
#ifdef _WIN32
		bind_error = WSAGetLastError();
		bool transient = bind_error == WSAEADDRINUSE || bind_error == WSAENOBUFS;
#else
		bind_error = errno;
		bool transient = bind_error == EADDRINUSE || bind_error == ENOBUFS;
#endif
		closesocket(listener);
		listener = INVALID_SOCKET;
		if(!transient)
			break;
		thread_msleep(2);
	}
	if(listener == INVALID_SOCKET) {
		fprintf(stderr, "make_listener: bind(port=0) failed: %d\n", bind_error);
		assert(listener != INVALID_SOCKET);
	}
	assert(listen(listener, 1) == 0);
#ifdef _WIN32
	int length = sizeof(address);
#else
	socklen_t length = sizeof(address);
#endif
	assert(getsockname(listener, (struct sockaddr*)&address, &length) == 0);
	*port_out = ntohs(address.sin_port);
	return listener;
}

#endif
