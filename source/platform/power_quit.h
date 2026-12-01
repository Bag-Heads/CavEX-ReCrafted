#ifndef POWER_QUIT_H
#define POWER_QUIT_H

#include <stdbool.h>
#include <stdint.h>

enum power_quit_request {
	POWER_QUIT_RESET = 1,
	POWER_QUIT_CONSOLE = 2,
	POWER_QUIT_REMOTE = 4
};
enum power_quit_destination {
	POWER_QUIT_NONE, POWER_QUIT_LOADER, POWER_QUIT_OFF
};
enum power_quit_outcome {
	POWER_QUIT_IDLE, POWER_QUIT_PENDING, POWER_QUIT_SAVED,
	POWER_QUIT_REFUSED, POWER_QUIT_CANCELLED
};
enum power_quit_action {
	POWER_QUIT_WAIT, POWER_QUIT_CANCEL_IMPORT, POWER_QUIT_BEGIN_EXIT,
	POWER_QUIT_READY, POWER_QUIT_STOPPED, POWER_QUIT_TIMED_OUT
};
struct power_quit {
	enum power_quit_destination destination;
	uint64_t started_ms;
	bool active, exit_started, import_cancelled, ready;
};
struct power_quit_input {
	bool importing, remote, loading, world_loaded;
	enum power_quit_outcome outcome;
};

/* Main owns the transaction. IRQ callbacks only latch request bits. */
void power_quit_request(struct power_quit*, unsigned requests, uint64_t now_ms,
	bool exit_pending);
void power_quit_cancel(struct power_quit*);
enum power_quit_action power_quit_step(struct power_quit*, uint64_t now_ms,
	const struct power_quit_input*);

#endif
