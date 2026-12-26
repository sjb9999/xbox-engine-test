/**************************************************************************/
/*  gpu_watch_d3d12.h                                                     */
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

// Knows how far the GPU is with what was sent to a queue, and what to do when it doesn't get any further.
//
// The GPU writes a mark at the start and at the end of each command list. So when a fence isn't reached in seconds, it's
// known whether a list is still running, or all lists before a signal are done and only the signal never came.
// In the second case the signal can be given by the processor and everything goes on. In all others there's nothing
// left but to start again, once nothing at all has moved for long enough.
//
// No engine headers here nor in the .cpp file, but for D3D12 itself: xbox/store_test builds the same two files by themselves.

#include <stddef.h>
#include <stdint.h>

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

#ifdef GPU_WATCH_TEST
#include <windows.h>

#include <d3d12.h>
#else
#include <drivers/d3d12/godot_d3dx12.h>
#endif
#include <wrl/client.h>

class GpuWatchD3D12 {
public:
	struct Settings {
		ID3D12Device *device = nullptr;
		void (*log)(const char *p_line) = nullptr;
		void (*details)(void *p_userdata) = nullptr; // Logs more about where the GPU is.
		void *details_userdata = nullptr;
		bool rescue = false; // Give a signal that never came.
		void (*give_up)(const char *p_report) = nullptr; // Nothing moves anymore. Called once, by the thread that waits.
		uint32_t step_msec = 500;
		uint32_t notice_msec = 3000; // Without any progress, until it's logged and a signal may be given.
		uint32_t give_up_msec = 12000; // Without any progress. Five times as long while the app isn't in front.
	};

	struct Point {
		ID3D12Fence *fence = nullptr;
		uint64_t value = 0;
	};

private:
	static const uint32_t MAX_SLOTS = 512; // Of command lists, the first one isn't used.
	static const size_t MAX_SUBMISSIONS = 1024;

	struct HeldPoint {
		Microsoft::WRL::ComPtr<ID3D12Fence> fence;
		uint64_t value = 0;
	};
	struct List {
		uint32_t slot = 0;
		uint32_t generation = 0;
	};
	struct Submission {
		uint64_t number = 0;
		std::vector<HeldPoint> waits;
		std::vector<List> lists;
		std::vector<HeldPoint> signals;
	};
	struct Fence {
		ID3D12Fence *fence = nullptr;
		uint32_t number = 0;
		uint64_t wanted = 0;
		bool semaphore = false;
	};

	Settings settings;
	Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
	const volatile uint32_t *marks = nullptr; // Two of each slot: started, finished.
	const volatile uint32_t *extra_marks = nullptr;
	uint32_t extra_mark_count = 0;
	bool opened = false;

	// Held while something is queued too, so that a signal given here can't get mixed up with a later one.
	std::timed_mutex mutex;
	std::deque<Submission> submissions; // Those not known to be finished, and what came after them.
	uint64_t submission_count = 0;
	bool forgot = false; // Too many: the oldest aren't known anymore.
	std::vector<Fence> fences;
	uint32_t fence_count = 0;
	std::vector<uint32_t> free_slots;
	uint32_t slot_count = 1;
	std::atomic<uint32_t> generations[MAX_SLOTS] = {};

	std::atomic<bool> gave_up = { false };

	void _log(const char *p_format, ...) const;
	bool _is_list_finished(const List &p_list) const;
	bool _is_list_started(const List &p_list) const;
	bool _is_finished(const Submission &p_submission) const;
	uint64_t _progress();
	std::string _describe(ID3D12Fence *p_fence) const;
	void _report(std::string &r_report);
	void _mark(ID3D12GraphicsCommandList *p_list, uint32_t p_slot, bool p_end);

	enum Remedy {
		REMEDY_NONE,
		REMEDY_SIGNAL, // Everything before the signal is done, but it didn't come.
		REMEDY_REPEAT, // Everything a list waits for is there, but it doesn't start.
	};
	Remedy _find_remedy(HeldPoint &r_point, uint64_t &r_submission) const;
	void _rescue(HeldPoint &r_seen, bool &r_repeated, std::string &r_report);

public:
	bool open(const Settings &p_settings);
	bool is_open() const { return opened; }
	bool has_marks() const { return marks != nullptr; }
	void close(); // The GPU must be done with everything.
	// Other numbers the GPU writes while it gets on.
	void set_extra_marks(const volatile uint32_t *p_marks, uint32_t p_count);

	uint32_t list_created(); // Returns its slot, 0 if it has none.
	void list_freed(uint32_t p_slot);
	void list_begun(ID3D12GraphicsCommandList *p_list, uint32_t p_slot);
	void list_ending(ID3D12GraphicsCommandList *p_list, uint32_t p_slot);

	void fence_created(ID3D12Fence *p_fence, bool p_semaphore);
	void fence_freed(ID3D12Fence *p_fence);

	// Around everything that's queued: waits, lists, signals. Not around Present(), which may take its time.
	void lock() { mutex.lock(); }
	void unlock() { mutex.unlock(); }
	void submitted(const std::vector<Point> &p_waits, const std::vector<uint32_t> &p_slots, const std::vector<Point> &p_signals); // Locked.

	// Until the fence has the value. False if it can't be waited for.
	bool wait(ID3D12Fence *p_fence, uint64_t p_value, HANDLE p_event);
};
