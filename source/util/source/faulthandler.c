/* Copyright (C) 2025 OnionHEN / LightningMods

This program is free software; you can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation; either version 3, or (at your option) any
later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; see the file COPYING. If not, see
<http://www.gnu.org/licenses/>.  */

#include "faulthandler.h"
#include "common_utils.h"

#include <onion/fault_frame.h>
#include <onion/fault_policy.h>
#include <onion/log.h>

#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static onion_fault_state_t g_fault_state = ONION_FAULT_STATE_INIT;


// NOLINTBEGIN(bugprone-signal-handler)

extern void shutdown_ipc(void);
extern void kill_loading_app(void);

static void __attribute__((used)) cleanup_and_throw(void) {
	/* Take and clear the cleanup callback before running it so a secondary
	 * fault inside cleanup cannot infinitely recurse. Never longjmp across
	 * threads or call exit() (static destructors can deadlock on a held lock). */
	onion_fault_cleanup_fn fn = onion_fault_state_take_cleanup(&g_fault_state);
	if (fn != NULL) {
		fn();
	}
	_exit(1);
}

static uintptr_t __attribute__((naked, noinline)) get_cleanup_function(void) {
	__asm__ volatile(
		"lea cleanup_and_throw(%rip), %rax\n"
		"ret\n"
	);
}

void fault_handler_set_enabled(bool enabled) {
	onion_fault_state_set_enabled(&g_fault_state, enabled);
}

bool fault_handler_is_enabled(void) {
	return onion_fault_state_is_enabled(&g_fault_state);
}

static void fault_handler(int sig) {
	/* Disarm on first fault; if disabled or re-entrant, terminate immediately
	 * instead of returning to the faulting instruction (infinite SIGSEGV loop). */
	if (!onion_fault_state_begin_fault(&g_fault_state)) {
		onion_log_emergency("signal handler disabled, exiting on signal %d", sig);
		_exit(onion_fault_exit_code(sig));
	}
	onion_log_emergency("signal %d received", sig);
	onion_print_backtrace(onion_log_emergency);
	/* Must read this frame directly — see onion/fault_frame.h. */
	onion_frame_t *frame = onion_current_frame();
	if (frame != NULL) {
		frame->addr = get_cleanup_function();
		return;
	}
	cleanup_and_throw();
}

// NOLINTEND(bugprone-signal-handler)

void fault_handler_init(void (*cleanup_handler)(void)) {
	onion_fault_state_init(&g_fault_state, cleanup_handler);
	struct sigaction action;
	memset(&action, 0, sizeof(action));
	action.sa_handler = fault_handler;
	sigemptyset(&action.sa_mask);
	int signals[16] = {0};
	const size_t count =
		onion_fault_fatal_signals(signals, sizeof(signals) / sizeof(signals[0]));
	for (size_t i = 0; i < count; ++i) {
		sigaction(signals[i], &action, NULL);
	}
}
