/**************************************************************************/
/*  draw_trace.cpp                                                        */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

#include "draw_trace.h"

#include "core/os/os.h"
#include "core/string/print_string.h"

thread_local bool DrawTrace::tracing = false;
thread_local bool DrawTrace::inside = false;

static const char *KIND_NAMES[DrawTrace::KIND_MAX] = { "pipelines", "shaders", "tasks", "uploads", "memory", "GPU", "present", "drawing", "other" };

// All of it is only used by the thread that's traced.
struct DrawTraceState {
	static constexpr int LONGEST = 3;

	uint64_t threshold_usec = 0;
	uint64_t work_started = 0;
	uint64_t draw_started = 0;
	uint64_t work_usec = 0;
	uint64_t draw_usec = 0;
	uint64_t in_draw_usec = 0; // Of the scopes.
	uint64_t kind_usec[DrawTrace::KIND_MAX] = {};
	uint32_t kind_count[DrawTrace::KIND_MAX] = {};
	uint64_t longest_usec[LONGEST] = {};
	String longest[LONGEST];
};
static DrawTraceState trace;

void DrawTrace::Scope::_begin(Kind p_kind) {
	kind = p_kind;
	inside = true;
	started = OS::get_singleton()->get_ticks_usec();
}

void DrawTrace::Scope::_end() {
	const uint64_t took = OS::get_singleton()->get_ticks_usec() - started;
	inside = false;
	trace.kind_usec[kind] += took;
	trace.kind_count[kind]++;
	if (trace.draw_started != 0) {
		trace.in_draw_usec += took;
	}
	if (took < 10000) {
		return;
	}
	for (int i = 0; i < DrawTraceState::LONGEST; i++) {
		if (took > trace.longest_usec[i]) {
			for (int j = DrawTraceState::LONGEST - 1; j > i; j--) {
				trace.longest_usec[j] = trace.longest_usec[j - 1];
				trace.longest[j] = trace.longest[j - 1];
			}
			trace.longest_usec[i] = took;
			trace.longest[i] = vformat("%s %s", KIND_NAMES[kind], what);
			break;
		}
	}
}

void DrawTrace::start(uint64_t p_threshold_usec) {
	trace.threshold_usec = p_threshold_usec;
	tracing = true;
}

void DrawTrace::work_begin() {
	if (tracing) {
		trace.work_started = OS::get_singleton()->get_ticks_usec();
	}
}

void DrawTrace::work_end() {
	if (tracing && trace.work_started != 0) {
		trace.work_usec += OS::get_singleton()->get_ticks_usec() - trace.work_started;
		trace.work_started = 0;
	}
}

void DrawTrace::draw_begin() {
	if (tracing) {
		trace.draw_started = OS::get_singleton()->get_ticks_usec();
	}
}

void DrawTrace::draw_end() {
	if (!tracing || trace.draw_started == 0) {
		return;
	}
	const uint64_t now = OS::get_singleton()->get_ticks_usec();
	trace.draw_usec = now - trace.draw_started;
	trace.draw_started = 0;
	if (trace.work_started != 0) {
		trace.work_usec += now - trace.work_started;
		trace.work_started = now;
	}

	if (trace.work_usec >= trace.threshold_usec) {
		uint64_t in_scopes = 0;
		for (int i = 0; i < KIND_DRAW; i++) {
			in_scopes += trace.kind_usec[i];
		}
		trace.kind_usec[KIND_DRAW] = trace.draw_usec - MIN(trace.draw_usec, trace.in_draw_usec);
		const uint64_t explained = in_scopes + trace.kind_usec[KIND_DRAW];
		trace.kind_usec[KIND_OTHER] = trace.work_usec - MIN(trace.work_usec, explained);

		String line = vformat("Rendering thread: a picture took %d ms:", trace.work_usec / 1000);
		for (int i = 0; i < KIND_MAX; i++) {
			if (trace.kind_usec[i] >= 1000) {
				line += vformat(" %s %d", KIND_NAMES[i], trace.kind_usec[i] / 1000);
				if (trace.kind_count[i] > 0) {
					line += vformat(" (%d)", trace.kind_count[i]);
				}
			}
		}
		for (int i = 0; i < DrawTraceState::LONGEST; i++) {
			if (trace.longest_usec[i] > 0) {
				line += vformat("%s %d ms %s", i == 0 ? "; longest" : ",", trace.longest_usec[i] / 1000, trace.longest[i]);
			}
		}
		print_line(line);
	}

	trace.work_usec = 0;
	trace.draw_usec = 0;
	trace.in_draw_usec = 0;
	for (int i = 0; i < KIND_MAX; i++) {
		trace.kind_usec[i] = 0;
		trace.kind_count[i] = 0;
	}
	for (int i = 0; i < DrawTraceState::LONGEST; i++) {
		if (trace.longest_usec[i] > 0) {
			trace.longest_usec[i] = 0;
			trace.longest[i] = String();
		}
	}
}
