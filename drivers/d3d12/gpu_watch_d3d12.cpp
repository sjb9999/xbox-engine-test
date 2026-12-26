/**************************************************************************/
/*  gpu_watch_d3d12.cpp                                                   */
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

#include "gpu_watch_d3d12.h"

#include "gpu_watch_platform.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include <chrono>

using Microsoft::WRL::ComPtr;

std::atomic<bool> GpuWatchPlatform::in_front = { true };
void (*GpuWatchPlatform::give_up)(const char *p_report) = nullptr;

void GpuWatchD3D12::_log(const char *p_format, ...) const {
	if (!settings.log) {
		return;
	}
	char line[1024];
	va_list args;
	va_start(args, p_format);
	vsnprintf(line, sizeof(line), p_format, args);
	va_end(args);
	settings.log(line);
}

bool GpuWatchD3D12::open(const Settings &p_settings) {
	settings = p_settings;
	opened = true;

	D3D12_FEATURE_DATA_D3D12_OPTIONS3 options = {};
	if (FAILED(settings.device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS3, &options, sizeof(options))) ||
			!(options.WriteBufferImmediateSupportFlags & D3D12_COMMAND_LIST_SUPPORT_FLAG_DIRECT)) {
		_log("GPU watch: no marks, the GPU can't write them.");
		return false;
	}
	D3D12_HEAP_PROPERTIES heap = {};
	heap.Type = D3D12_HEAP_TYPE_READBACK;
	D3D12_RESOURCE_DESC desc = {};
	desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
	desc.Width = MAX_SLOTS * 2 * sizeof(uint32_t);
	desc.Height = 1;
	desc.DepthOrArraySize = 1;
	desc.MipLevels = 1;
	desc.SampleDesc.Count = 1;
	desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
	void *mapped = nullptr;
	if (FAILED(settings.device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(buffer.ReleaseAndGetAddressOf()))) ||
			FAILED(buffer->Map(0, nullptr, &mapped))) {
		buffer.Reset();
		_log("GPU watch: no marks, there's no buffer for them.");
		return false;
	}
	memset(mapped, 0, MAX_SLOTS * 2 * sizeof(uint32_t));
	marks = (const volatile uint32_t *)mapped;
	return true;
}

void GpuWatchD3D12::close() {
	std::lock_guard<std::timed_mutex> guard(mutex);
	opened = false;
	submissions.clear();
	fences.clear();
	marks = nullptr;
	extra_marks = nullptr;
	extra_mark_count = 0;
	buffer.Reset();
}

void GpuWatchD3D12::set_extra_marks(const volatile uint32_t *p_marks, uint32_t p_count) {
	std::lock_guard<std::timed_mutex> guard(mutex);
	extra_marks = p_marks;
	extra_mark_count = p_count;
}

/* Command lists. */

uint32_t GpuWatchD3D12::list_created() {
	std::lock_guard<std::timed_mutex> guard(mutex);
	if (!marks) {
		return 0;
	}
	if (!free_slots.empty()) {
		const uint32_t slot = free_slots.back();
		free_slots.pop_back();
		return slot;
	}
	return slot_count < MAX_SLOTS ? slot_count++ : 0;
}

void GpuWatchD3D12::list_freed(uint32_t p_slot) {
	if (p_slot) {
		std::lock_guard<std::timed_mutex> guard(mutex);
		free_slots.push_back(p_slot); // Its generations go on, so the next owner's marks aren't taken for old ones.
	}
}

void GpuWatchD3D12::_mark(ID3D12GraphicsCommandList *p_list, uint32_t p_slot, bool p_end) {
	ComPtr<ID3D12GraphicsCommandList2> list_2;
	if (!p_slot || !buffer || FAILED(p_list->QueryInterface(IID_PPV_ARGS(&list_2)))) {
		return;
	}
	D3D12_WRITEBUFFERIMMEDIATE_PARAMETER write = {};
	write.Dest = buffer->GetGPUVirtualAddress() + (p_slot * 2 + (p_end ? 1 : 0)) * sizeof(uint32_t);
	write.Value = generations[p_slot];
	// In: once the GPU gets there. Out: once all before it is done.
	const D3D12_WRITEBUFFERIMMEDIATE_MODE mode = p_end ? D3D12_WRITEBUFFERIMMEDIATE_MODE_MARKER_OUT : D3D12_WRITEBUFFERIMMEDIATE_MODE_MARKER_IN;
	list_2->WriteBufferImmediate(1, &write, &mode);
}

void GpuWatchD3D12::list_begun(ID3D12GraphicsCommandList *p_list, uint32_t p_slot) {
	if (p_slot) {
		generations[p_slot]++;
		_mark(p_list, p_slot, false);
	}
}

void GpuWatchD3D12::list_ending(ID3D12GraphicsCommandList *p_list, uint32_t p_slot) {
	_mark(p_list, p_slot, true);
}

bool GpuWatchD3D12::_is_list_started(const List &p_list) const {
	return marks && p_list.slot && int32_t(marks[p_list.slot * 2] - p_list.generation) >= 0;
}

bool GpuWatchD3D12::_is_list_finished(const List &p_list) const {
	return marks && p_list.slot && int32_t(marks[p_list.slot * 2 + 1] - p_list.generation) >= 0;
}

// By its marks. Without any, it's never said to be.
bool GpuWatchD3D12::_is_finished(const Submission &p_submission) const {
	for (const List &list : p_submission.lists) {
		if (!_is_list_finished(list)) {
			return false;
		}
	}
	return true;
}

/* Fences. */

void GpuWatchD3D12::fence_created(ID3D12Fence *p_fence, bool p_semaphore) {
	std::lock_guard<std::timed_mutex> guard(mutex);
	Fence fence;
	fence.fence = p_fence;
	fence.number = ++fence_count;
	fence.semaphore = p_semaphore;
	fences.push_back(fence);
}

void GpuWatchD3D12::fence_freed(ID3D12Fence *p_fence) {
	std::lock_guard<std::timed_mutex> guard(mutex);
	for (size_t i = 0; i < fences.size(); i++) {
		if (fences[i].fence == p_fence) {
			fences.erase(fences.begin() + i);
			return;
		}
	}
}

std::string GpuWatchD3D12::_describe(ID3D12Fence *p_fence) const {
	for (const Fence &fence : fences) {
		if (fence.fence == p_fence) {
			return (fence.semaphore ? "semaphore " : "fence ") + std::to_string(fence.number);
		}
	}
	return "a freed fence";
}

/* The queue. */

void GpuWatchD3D12::submitted(const std::vector<Point> &p_waits, const std::vector<uint32_t> &p_slots, const std::vector<Point> &p_signals) {
	if (!opened) {
		return;
	}
	// What's finished isn't needed anymore. By its signals, for they're the last of it.
	while (!submissions.empty()) {
		const Submission &oldest = submissions.front();
		bool done = !oldest.signals.empty() || _is_finished(oldest);
		for (const HeldPoint &signal : oldest.signals) {
			done = done && signal.fence->GetCompletedValue() >= signal.value;
		}
		if (!done) {
			break;
		}
		submissions.pop_front();
	}
	if (submissions.empty()) {
		forgot = false;
	} else if (submissions.size() >= MAX_SUBMISSIONS) {
		submissions.pop_front();
		forgot = true;
	}

	submissions.emplace_back();
	Submission &submission = submissions.back();
	submission.number = ++submission_count;
	for (const Point &wait : p_waits) {
		submission.waits.push_back({ wait.fence, wait.value });
	}
	for (const uint32_t slot : p_slots) {
		submission.lists.push_back({ slot, generations[slot].load() });
	}
	for (const Point &signal : p_signals) {
		submission.signals.push_back({ signal.fence, signal.value });
		for (Fence &fence : fences) {
			if (fence.fence == signal.fence) {
				fence.wanted = signal.value;
			}
		}
	}
}

/* When it takes too long. */

// Changes whenever the GPU has got any further. Locked.
uint64_t GpuWatchD3D12::_progress() {
	uint64_t hash = 14695981039346656037ull;
	const auto add = [&hash](uint64_t p_value) {
		hash = (hash ^ p_value) * 1099511628211ull;
	};
	for (uint32_t i = 2; marks && i < slot_count * 2; i++) {
		add(marks[i]);
	}
	for (uint32_t i = 0; extra_marks && i < extra_mark_count; i++) {
		add(extra_marks[i]);
	}
	for (const Fence &fence : fences) {
		add(fence.number);
		add(fence.fence->GetCompletedValue());
	}
	return hash;
}

// Locked. Only looks at the oldest that isn't finished and at what came before it.
GpuWatchD3D12::Remedy GpuWatchD3D12::_find_remedy(HeldPoint &r_point, uint64_t &r_submission) const {
	if (!marks || forgot) {
		return REMEDY_NONE;
	}
	for (const Submission &submission : submissions) {
		r_submission = submission.number;
		bool signalled = !submission.signals.empty();
		for (const HeldPoint &signal : submission.signals) {
			signalled = signalled && signal.fence->GetCompletedValue() >= signal.value;
		}
		if (signalled) {
			continue;
		}
		if (_is_finished(submission)) {
			for (const HeldPoint &signal : submission.signals) {
				if (signal.fence->GetCompletedValue() < signal.value) {
					r_point = signal;
					return REMEDY_SIGNAL;
				}
			}
			continue;
		}
		if (submission.lists.empty() || !submission.lists[0].slot || _is_list_started(submission.lists[0])) {
			return REMEDY_NONE; // It's at work.
		}
		for (const HeldPoint &wait : submission.waits) {
			if (wait.fence->GetCompletedValue() < wait.value) {
				return REMEDY_NONE; // Of another queue, for all signals of this one before here have come.
			}
		}
		for (const HeldPoint &wait : submission.waits) {
			if (wait.fence->GetCompletedValue() == wait.value) {
				r_point = wait;
				return REMEDY_REPEAT;
			}
		}
		return REMEDY_NONE;
	}
	return REMEDY_NONE;
}

// Locked. Called at each step nothing has moved in. A signal is given only if the same was missing the step before.
void GpuWatchD3D12::_rescue(HeldPoint &r_seen, bool &r_repeated, std::string &r_report) {
	HeldPoint point;
	uint64_t submission = 0;
	const Remedy remedy = _find_remedy(point, submission);
	if (remedy == REMEDY_NONE || (remedy == REMEDY_REPEAT && r_repeated)) {
		r_seen = HeldPoint();
		return;
	}
	if (r_seen.fence.Get() != point.fence.Get() || r_seen.value != point.value) {
		r_seen = point;
		return;
	}
	r_seen = HeldPoint();
	const std::string name = _describe(point.fence.Get());
	const HRESULT result = point.fence->Signal(point.value);
	char text[256];
	if (remedy == REMEDY_SIGNAL) {
		snprintf(text, sizeof(text), "GPU watch: RESCUED. All of submission %llu is done, but its signal of %s to %llu never came. Given by the processor (0x%08lx).",
				(unsigned long long)submission, name.c_str(), (unsigned long long)point.value, (unsigned long)result);
	} else {
		r_repeated = true;
		snprintf(text, sizeof(text), "GPU watch: submission %llu doesn't start, though %s has the %llu it waits for. Signalled once more by the processor (0x%08lx).",
				(unsigned long long)submission, name.c_str(), (unsigned long long)point.value, (unsigned long)result);
	}
	r_report += text;
}

// Locked.
void GpuWatchD3D12::_report(std::string &r_report) {
	char text[256];
	int complete = 0;
	r_report += "GPU watch: fences not reached:";
	for (const Fence &fence : fences) {
		const uint64_t completed = fence.fence->GetCompletedValue();
		if (completed >= fence.wanted) {
			complete++;
			continue;
		}
		snprintf(text, sizeof(text), " %s wanted %llu completed %llu,", _describe(fence.fence).c_str(), (unsigned long long)fence.wanted, (unsigned long long)completed);
		r_report += text;
	}
	snprintf(text, sizeof(text), " %d others are. Reached:", complete);
	r_report += text;
	for (const Fence &fence : fences) {
		if (fence.wanted && fence.fence->GetCompletedValue() >= fence.wanted && r_report.size() < 900) {
			snprintf(text, sizeof(text), " %s %llu,", _describe(fence.fence).c_str(), (unsigned long long)fence.wanted);
			r_report += text;
		}
	}
	int shown = 0;
	for (const Submission &submission : submissions) {
		if (shown++ == 12) {
			r_report += "\n  and more";
			break;
		}
		snprintf(text, sizeof(text), "\n  submission %llu:", (unsigned long long)submission.number);
		r_report += text;
		for (const HeldPoint &wait : submission.waits) {
			snprintf(text, sizeof(text), " waits for %s to be %llu (it's %llu),", _describe(wait.fence.Get()).c_str(), (unsigned long long)wait.value, (unsigned long long)wait.fence->GetCompletedValue());
			r_report += text;
		}
		for (const List &list : submission.lists) {
			snprintf(text, sizeof(text), " list in slot %u %s,", list.slot, !list.slot ? "has no marks" : (_is_list_finished(list) ? "FINISHED" : (_is_list_started(list) ? "RUNNING" : "not started")));
			r_report += text;
		}
		for (const HeldPoint &signal : submission.signals) {
			snprintf(text, sizeof(text), " signals %s to %llu (it's %llu),", _describe(signal.fence.Get()).c_str(), (unsigned long long)signal.value, (unsigned long long)signal.fence->GetCompletedValue());
			r_report += text;
		}
	}
	if (forgot) {
		r_report += "\n  (there were more before these)";
	}
}

bool GpuWatchD3D12::wait(ID3D12Fence *p_fence, uint64_t p_value, HANDLE p_event) {
	uint64_t progress = 0;
	uint32_t total = 0;
	// In steps rather than by the clock: while the app is suspended no time goes by for it.
	uint32_t still = 0;
	uint32_t still_behind = 0;
	uint32_t noticed_at = 0;
	HeldPoint seen;
	bool repeated = false;

	while (true) {
		if (p_fence->GetCompletedValue() >= p_value) {
			break; // Also when the device is lost, all fences are at the end then.
		}
		// The event can still be set from a wait before, so it's the value that counts.
		ResetEvent(p_event);
		if (FAILED(p_fence->SetEventOnCompletion(p_value, p_event))) {
			return false;
		}
		const DWORD result = WaitForSingleObjectEx(p_event, settings.step_msec, FALSE);
		if (result == WAIT_FAILED) {
			return false;
		}
		if (result != WAIT_TIMEOUT) {
			continue;
		}

		total += settings.step_msec;
		std::string report;
		std::string rescue;
		bool give_up = false;
		{
			std::unique_lock<std::timed_mutex> guard(mutex, std::chrono::milliseconds(settings.step_msec));
			if (guard.owns_lock()) {
				const uint64_t now = _progress();
				if (now != progress) {
					progress = now;
					still = 0;
					still_behind = 0;
					seen = HeldPoint();
				}
			}
			// If it's not to be had, somebody is stuck while sending something: that's no progress either.
			if (GpuWatchPlatform::in_front) {
				still += settings.step_msec;
			} else {
				still_behind += settings.step_msec;
			}
			const uint32_t counted = still + still_behind / 5;

			// Again each time it's twice as long, a slow picture isn't worth more.
			if (total >= settings.notice_msec && total >= noticed_at * 2) {
				noticed_at = total;
				char line[256];
				snprintf(line, sizeof(line), "GPU watch: %s waited for over %u ms, wanted %llu completed %llu, nothing moved for %u ms, device 0x%08lx.\n", guard.owns_lock() ? _describe(p_fence).c_str() : "a fence", total,
						(unsigned long long)p_value, (unsigned long long)p_fence->GetCompletedValue(), still + still_behind, (unsigned long)settings.device->GetDeviceRemovedReason());
				report = line;
				if (guard.owns_lock()) {
					_report(report);
				} else {
					report += "GPU watch: another thread is stuck while sending something to the GPU.";
				}
			}
			if (settings.rescue && guard.owns_lock() && still + still_behind >= settings.notice_msec) {
				_rescue(seen, repeated, rescue); // What it does shows as progress at the next step.
			}
			if (settings.give_up && counted >= settings.give_up_msec && !gave_up.exchange(true)) {
				give_up = true;
				char line[256];
				snprintf(line, sizeof(line), "GPU watch: GIVEN UP. Nothing moved for %u ms, device 0x%08lx.\n", still + still_behind, (unsigned long)settings.device->GetDeviceRemovedReason());
				report = line;
				if (guard.owns_lock()) {
					_report(report);
				}
			}
		}
		// Not while it's locked: logging takes time, and the callbacks do what they want.
		if (!report.empty()) {
			size_t start = 0;
			while (start < report.size()) {
				const size_t end = report.find('\n', start);
				_log("%s", report.substr(start, end == std::string::npos ? end : end - start).c_str());
				start = end == std::string::npos ? report.size() : end + 1;
			}
			if (settings.details) {
				settings.details(settings.details_userdata);
			}
		}
		if (!rescue.empty()) {
			_log("%s", rescue.c_str());
		}
		if (give_up) {
			settings.give_up(report.c_str());
		}
	}
	if (noticed_at) {
		_log("GPU watch: the fence waited for came after about %u ms.", total);
	}
	return true;
}
