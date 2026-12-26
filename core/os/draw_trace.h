/**************************************************************************/
/*  draw_trace.h                                                          */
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

#pragma once

#include "core/string/ustring.h"
#include "core/typedefs.h"

// Says in the log what the rendering thread was waiting for whenever a picture takes too long.
// Only for the one thread that calls start(): on any other, a Scope is just the check of a flag.
class DrawTrace {
public:
	enum Kind {
		KIND_PIPELINE, // Making pipelines itself.
		KIND_SHADER, // Making shaders itself.
		KIND_TASK, // Waiting for other threads' tasks (or doing them, if they weren't started).
		KIND_UPLOAD, // Waiting for others that are uploading.
		KIND_MEMORY, // Getting memory for textures and buffers.
		KIND_GPU,
		KIND_PRESENT,
		KIND_DRAW, // What's left of drawing.
		KIND_OTHER, // What's left of all other commands.
		KIND_MAX,
	};

	// What's inside of another scope counts as part of it, except in those of drawing.
	class Scope {
		uint64_t started = 0;
		Kind kind = KIND_MAX;

	public:
		String what; // Only to be filled in if it's active.

		bool is_active() const { return kind != KIND_MAX; }
		Scope(Kind p_kind) {
			if (unlikely(tracing) && !inside) {
				_begin(p_kind);
			}
		}
		~Scope() {
			if (unlikely(kind != KIND_MAX)) {
				_end();
			}
		}
		Scope(const Scope &) = delete;
		Scope &operator=(const Scope &) = delete;

	private:
		void _begin(Kind p_kind);
		void _end();
	};

	static void start(uint64_t p_threshold_usec);
	// Around everything the thread does between two waits for more to do.
	static void work_begin();
	static void work_end();
	static void draw_begin();
	static void draw_end(); // A picture is done: logged if it took too long.

private:
	static thread_local bool tracing;
	static thread_local bool inside;
};
