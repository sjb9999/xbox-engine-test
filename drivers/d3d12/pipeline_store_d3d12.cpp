/**************************************************************************/
/*  pipeline_store_d3d12.cpp                                              */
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

#include "pipeline_store_d3d12.h"

#ifdef PIPELINE_STORE_TEST
#include <windows.h>

#include <d3d12.h>
#else
#include <drivers/d3d12/godot_d3dx12.h>
#endif

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#include <algorithm>

static const uint32_t FILE_MAGIC = 0x4f535044; // "DPSO"
static const uint32_t FILE_VERSION = 1;
static const uint64_t MAX_BLOB_SIZE = 64 * 1024 * 1024;
static const uint64_t HOLD_MSEC = 15000;
static const uint32_t MAX_LOST = 2;
static const uint32_t MAX_UNSAVED = 3;
static const uint32_t SLOW_USEC = 250000;

struct FileHeader {
	uint32_t magic;
	uint32_t version;
	uint64_t identity[2];
	uint64_t name;
	uint64_t check;
	uint64_t root_signature;
	uint64_t size;
	uint32_t header_size;
	uint32_t compile_msec;
	uint64_t checksum; // Of all the above, with zero here, and the blob.
};
static_assert(sizeof(FileHeader) == 72, "No padding, since all of its bytes are written.");

static std::mutex open_store_mutex;
static PipelineStoreD3D12 *open_store = nullptr;
static std::atomic<uint64_t> frames_presented{ 0 };
static std::atomic<uint64_t> hold_until{ 0 };

static uint64_t _hash(const void *p_data, size_t p_size, uint64_t p_hash) {
	const uint8_t *data = (const uint8_t *)p_data;
	uint64_t hash = p_hash ^ (uint64_t(p_size) * 0x9e3779b97f4a7c15ull);
	while (p_size > 0) {
		uint64_t word = 0;
		const size_t bytes = p_size < 8 ? p_size : 8;
		memcpy(&word, data, bytes);
		hash = (hash ^ word) * 0xff51afd7ed558ccdull;
		hash ^= hash >> 32;
		data += bytes;
		p_size -= bytes;
	}
	return hash;
}

static uint64_t _checksum(const FileHeader &p_header, const void *p_blob) {
	FileHeader header = p_header;
	header.checksum = 0;
	return _hash(p_blob, size_t(header.size), _hash(&header, sizeof(header), 14695981039346656037ull));
}

static bool _is_device_lost(HRESULT p_result) {
	return p_result == DXGI_ERROR_DEVICE_REMOVED || p_result == DXGI_ERROR_DEVICE_HUNG || p_result == DXGI_ERROR_DEVICE_RESET || p_result == DXGI_ERROR_DRIVER_INTERNAL_ERROR;
}

static uint64_t _ticks_usec() {
	LARGE_INTEGER frequency = {};
	LARGE_INTEGER counter = {};
	QueryPerformanceFrequency(&frequency);
	QueryPerformanceCounter(&counter);
	return uint64_t(double(counter.QuadPart) * 1000000.0 / double(frequency.QuadPart));
}

// Drivers have been seen crashing on pipelines. (No C++ objects may be in a function with __try.)
static HRESULT _get_blob_guarded(ID3D12PipelineState *p_pipeline, ID3DBlob **r_blob) {
	__try {
		return p_pipeline->GetCachedBlob(r_blob);
	} __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
		*r_blob = nullptr;
		return E_UNEXPECTED;
	}
}

static bool _write_whole(HANDLE p_file, const void *p_data, uint64_t p_size) {
	const uint8_t *data = (const uint8_t *)p_data;
	while (p_size > 0) {
		const DWORD part = DWORD(p_size < (1u << 20) ? p_size : (1u << 20));
		DWORD done = 0;
		if (!WriteFile(p_file, data, part, &done, nullptr) || done != part) {
			return false;
		}
		data += part;
		p_size -= part;
	}
	return true;
}

static bool _read_whole(HANDLE p_file, void *r_data, uint64_t p_size) {
	uint8_t *data = (uint8_t *)r_data;
	while (p_size > 0) {
		const DWORD part = DWORD(p_size < (1u << 26) ? p_size : (1u << 26));
		DWORD done = 0;
		if (!ReadFile(p_file, data, part, &done, nullptr) || done != part) {
			return false;
		}
		data += part;
		p_size -= part;
	}
	return true;
}

// Up to 255 bytes of a small text file, empty if there's none.
static std::string _read_text(const std::wstring &p_path) {
	HANDLE file = CreateFileW(p_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		return std::string();
	}
	char text[256] = {};
	DWORD done = 0;
	if (!ReadFile(file, text, sizeof(text) - 1, &done, nullptr)) {
		done = 0;
	}
	CloseHandle(file);
	return std::string(text, done);
}

static bool _write_text(const std::wstring &p_path, const char *p_text, bool p_flush) {
	HANDLE file = CreateFileW(p_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		return false;
	}
	const bool ok = _write_whole(file, p_text, strlen(p_text)) && (!p_flush || FlushFileBuffers(file));
	CloseHandle(file);
	return ok;
}

static bool _file_exists(const std::wstring &p_path) {
	WIN32_FILE_ATTRIBUTE_DATA data = {};
	return GetFileAttributesExW(p_path.c_str(), GetFileExInfoStandard, &data) != 0;
}

/* FILES */

void PipelineStoreD3D12::_log(const char *p_format, ...) {
	if (!settings.log) {
		return;
	}
	char line[512];
	va_list args;
	va_start(args, p_format);
	vsnprintf(line, sizeof(line), p_format, args);
	va_end(args);
	settings.log(line);
}

std::wstring PipelineStoreD3D12::_path(const Name &p_name, const wchar_t *p_extension) const {
	wchar_t name[40];
	swprintf(name, 40, L"%016llx%016llx", (unsigned long long)p_name.name, (unsigned long long)p_name.check);
	return settings.directory + name + p_extension;
}

bool PipelineStoreD3D12::_state_load() {
	const std::string text = _read_text(settings.directory + L"state.txt");
	unsigned long long identity[2] = {};
	unsigned int keep = 0;
	unsigned int lost = 0;
	unsigned int unsaved = 0;
	if (sscanf_s(text.c_str(), "pipelines 1 %llx %llx %u %u %u end", &identity[0], &identity[1], &keep, &lost, &unsaved) != 5) {
		return false;
	}
	state.identity[0] = identity[0];
	state.identity[1] = identity[1];
	state.keep = keep;
	state.lost = lost;
	state.unsaved = unsaved;
	return true;
}

void PipelineStoreD3D12::_state_save() {
	char text[200];
	snprintf(text, sizeof(text), "pipelines 1 %llx %llx %u %u %u end\r\n", (unsigned long long)state.identity[0], (unsigned long long)state.identity[1], state.keep, state.lost, state.unsaved);
	const std::wstring path = settings.directory + L"state.txt";
	const std::wstring temporary = settings.directory + L"state.new";
	if (!_write_text(temporary, text, true) || !MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
		_log("Pipeline store: its state couldn't be saved (error %lu).", GetLastError());
	}
}

bool PipelineStoreD3D12::_marker_set(char p_marker) {
	const std::wstring path = settings.directory + L"starting.txt";
	if (p_marker == 0) {
		DeleteFileW(path.c_str());
		marker = 0;
		return true;
	}
	const char text[2] = { p_marker, 0 };
	if (!_write_text(path, text, p_marker == 'r')) {
		return false;
	}
	marker = p_marker;
	return true;
}

void PipelineStoreD3D12::_empty() {
	for (const wchar_t *pattern : { L"*.pso", L"*.tmp" }) {
		WIN32_FIND_DATAW data = {};
		HANDLE find = FindFirstFileExW((settings.directory + pattern).c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, 0);
		if (find == INVALID_HANDLE_VALUE) {
			continue;
		}
		do {
			DeleteFileW((settings.directory + data.cFileName).c_str());
		} while (FindNextFileW(find, &data));
		FindClose(find);
	}
	files.clear();
	total_bytes = 0;
}

void PipelineStoreD3D12::_scan() {
	struct Found {
		uint64_t time;
		uint64_t size;
		Name name;
	};
	std::vector<Found> all;
	std::vector<std::wstring> leftovers;

	WIN32_FIND_DATAW data = {};
	HANDLE find = FindFirstFileExW((settings.directory + L"*").c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
	if (find == INVALID_HANDLE_VALUE) {
		return;
	}
	do {
		if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
			continue;
		}
		const size_t length = wcslen(data.cFileName);
		if (length > 4 && wcscmp(data.cFileName + length - 4, L".tmp") == 0) {
			leftovers.push_back(settings.directory + data.cFileName);
			continue;
		}
		unsigned long long name = 0;
		unsigned long long check = 0;
		if (length != 36 || wcscmp(data.cFileName + 32, L".pso") != 0 || swscanf_s(data.cFileName, L"%16llx%16llx", &name, &check) != 2) {
			continue;
		}
		Found found;
		found.time = (uint64_t(data.ftLastWriteTime.dwHighDateTime) << 32) | data.ftLastWriteTime.dwLowDateTime;
		found.size = (uint64_t(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
		found.name.name = name;
		found.name.check = check;
		all.push_back(found);
		total_bytes += found.size;
	} while (FindNextFileW(find, &data));
	FindClose(find);

	for (const std::wstring &path : leftovers) {
		DeleteFileW(path.c_str());
	}

	if (total_bytes > settings.max_bytes) {
		// The oldest go, until there's some room.
		std::sort(all.begin(), all.end(), [](const Found &p_a, const Found &p_b) { return p_a.time > p_b.time; });
		uint32_t deleted = 0;
		while (!all.empty() && total_bytes > settings.max_bytes / 4 * 3) {
			DeleteFileW(_path(all.back().name, L".pso").c_str());
			total_bytes -= all.back().size;
			all.pop_back();
			deleted++;
		}
		_log("Pipeline store: too big, the %u oldest deleted.", deleted);
	}

	for (const Found &found : all) {
		if (found.size > 0) {
			files[found.name] = found.size;
		}
	}
}

void PipelineStoreD3D12::_forget(const Name &p_name) {
	auto it = files.find(p_name);
	if (it == files.end() || it->second == 0) {
		return; // Gone already, or about to be written again.
	}
	total_bytes -= std::min(total_bytes, it->second);
	files.erase(it);
	DeleteFileW(_path(p_name, L".pso").c_str());
}

bool PipelineStoreD3D12::_read_file(const Key &p_key, std::vector<uint8_t> &r_blob, uint32_t &r_compile_msec) {
	Name name;
	name.name = p_key.name;
	name.check = p_key.check;
	HANDLE file = CreateFileW(_path(name, L".pso").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
	if (file == INVALID_HANDLE_VALUE) {
		return false;
	}
	FileHeader header = {};
	LARGE_INTEGER size = {};
	bool ok = GetFileSizeEx(file, &size) && size.QuadPart > LONGLONG(sizeof(header)) && uint64_t(size.QuadPart) <= MAX_BLOB_SIZE + sizeof(header);
	ok = ok && _read_whole(file, &header, sizeof(header));
	ok = ok && header.magic == FILE_MAGIC && header.version == FILE_VERSION && header.header_size == sizeof(header);
	ok = ok && header.identity[0] == state.identity[0] && header.identity[1] == state.identity[1];
	ok = ok && header.name == p_key.name && header.check == p_key.check && header.root_signature == p_key.root_signature;
	ok = ok && header.size == uint64_t(size.QuadPart) - sizeof(header);
	if (ok) {
		r_blob.resize(size_t(header.size));
		ok = _read_whole(file, r_blob.data(), header.size) && _checksum(header, r_blob.data()) == header.checksum;
	}
	CloseHandle(file);
	if (!ok) {
		r_blob.clear();
		return false;
	}
	r_compile_msec = header.compile_msec;
	return true;
}

bool PipelineStoreD3D12::_write_file(const Pending &p_pending, uint64_t &r_size) {
	ID3DBlob *blob = nullptr;
	const HRESULT res = _get_blob_guarded(p_pending.pipeline, &blob);
	if (FAILED(res) || !blob) {
		_log("Pipeline store: the driver gives nothing to keep (0x%08lx).", (unsigned long)res);
		return false;
	}
	const uint64_t size = blob->GetBufferSize();
	if (size == 0 || size > MAX_BLOB_SIZE) {
		_log("Pipeline store: a pipeline of %llu bytes isn't kept.", (unsigned long long)size);
		blob->Release();
		return false;
	}

	FileHeader header = {};
	header.magic = FILE_MAGIC;
	header.version = FILE_VERSION;
	header.identity[0] = state.identity[0];
	header.identity[1] = state.identity[1];
	header.name = p_pending.key.name;
	header.check = p_pending.key.check;
	header.root_signature = p_pending.key.root_signature;
	header.size = size;
	header.header_size = sizeof(header);
	header.compile_msec = p_pending.compile_msec;
	header.checksum = _checksum(header, blob->GetBufferPointer());

	Name name;
	name.name = p_pending.key.name;
	name.check = p_pending.key.check;
	const std::wstring temporary = _path(name, L".tmp");
	bool ok = false;
	DWORD error = 0;
	HANDLE file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file != INVALID_HANDLE_VALUE) {
		ok = _write_whole(file, &header, sizeof(header)) && _write_whole(file, blob->GetBufferPointer(), size);
		error = GetLastError();
		CloseHandle(file);
		if (ok) {
			// Only whole files ever have the final name.
			ok = MoveFileExW(temporary.c_str(), _path(name, L".pso").c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
			error = GetLastError();
		}
		if (!ok) {
			DeleteFileW(temporary.c_str());
		}
	} else {
		error = GetLastError();
	}
	blob->Release();
	if (!ok) {
		_log("Pipeline store: a file couldn't be written (error %lu).", (unsigned long)error);
		return false;
	}
	r_size = size + sizeof(header);
	return true;
}

/* SAFETY */

bool PipelineStoreD3D12::_use(char p_marker) {
	last_use = GetTickCount64();
	if (marker == 'r' || marker == p_marker) {
		return true;
	}
	return _marker_set(p_marker);
}

void PipelineStoreD3D12::_picture_moves_so_all_is_well() {
	if (marker == 0) {
		return;
	}
	const bool was_reading = marker == 'r';
	_marker_set(0);
	if (state.unsaved != 0 || (was_reading && state.lost != 0)) {
		state.unsaved = 0;
		if (was_reading) {
			state.lost = 0;
		}
		_state_save();
	}
}

void PipelineStoreD3D12::_give_up(const char *p_why, bool p_empty) {
	if (!reading && !writing) {
		return;
	}
	reading = false;
	writing = false;
	for (const Pending &waiting : pending) {
		waiting.pipeline->Release();
		files.erase(Name{ waiting.key.name, waiting.key.check });
	}
	pending.clear();
	if (p_empty) {
		_empty();
		state.lost++;
		_state_save();
	}
	_marker_set(0);
	_log("Pipeline store: %s. %s", p_why, p_empty ? "Emptied, and not used anymore in this run." : "Not used anymore in this run.");
}

/* THREAD */

void PipelineStoreD3D12::_log_counts() {
	const double MB = 1024.0 * 1024.0;
	_log("Pipeline store: kept %u read / %u refused / %u written. Read %.1f MB in %.0f ms (longest %.0f, %u over %u), which took %.1f s to compile. Written %.1f MB in %.0f ms. It has %u, %.1f MB.",
			read_count.load(), refused_count.load(), written_count.load(),
			read_bytes.load() / MB, read_usec.load() / 1000.0, read_max_usec.load() / 1000.0, read_slow.load(), SLOW_USEC / 1000, saved_msec.load() / 1000.0,
			written_bytes.load() / MB, written_usec.load() / 1000.0,
			uint32_t(files.size() - pending.size() - (busy_writing ? 1 : 0)), total_bytes / MB);
}

void PipelineStoreD3D12::_thread_function() {
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);

	uint64_t use_seen = 0;
	uint64_t frames_at_use = 0;
	uint64_t next_check = 0;
	uint64_t quit_by = 0;

	std::unique_lock<std::mutex> lock(mutex);
	while (true) {
		uint64_t now = GetTickCount64();
		if (quit && quit_by == 0) {
			quit_by = now + 2000;
		}

		const bool write_now = writing && !pending.empty() && (quit ? now < quit_by : now >= hold_until);
		if (write_now) {
			Pending next = pending.front();
			pending.pop_front();
			Name name;
			name.name = next.key.name;
			name.check = next.key.check;
			if (!_use('w')) {
				next.pipeline->Release();
				files.erase(name);
				_give_up("its marker couldn't be written", false);
				continue;
			}
			busy_writing = true;
			lock.unlock();

			const uint64_t started = _ticks_usec();
			uint64_t size = 0;
			const bool ok = _write_file(next, size);
			const uint64_t took = _ticks_usec() - started;
			next.pipeline->Release();

			lock.lock();
			busy_writing = false;
			last_use = GetTickCount64();
			if (!writing) {
				// The store was given up, and maybe emptied, meanwhile.
				if (ok) {
					DeleteFileW(_path(name, L".pso").c_str());
				}
				files.erase(name);
			} else if (ok) {
				files[name] = size;
				total_bytes += size;
				written_count++;
				written_bytes += size;
				written_usec += took;
				counts_changed = true;
			} else {
				files.erase(name);
				write_errors++;
				if (write_errors >= (written_count == 0 ? 3u : 20u)) {
					writing = false;
					for (const Pending &waiting : pending) {
						waiting.pipeline->Release();
						files.erase(Name{ waiting.key.name, waiting.key.check });
					}
					pending.clear();
					_log("Pipeline store: too many couldn't be written, no more are tried in this run.");
				}
			}
			now = GetTickCount64();
		} else if (quit) {
			break;
		} else {
			wake.wait_for(lock, std::chrono::milliseconds(settings.settle_msec < 5000 ? 20 : 500));
			now = GetTickCount64();
		}

		if (now < next_check) {
			continue;
		}
		next_check = now + (settings.settle_msec < 5000 ? 20 : 500);

		// Whether the device is still there. It isn't asked with the lock on, in case it takes its time.
		if (settings.device && (reading || writing)) {
			lock.unlock();
			const HRESULT removed = settings.device->GetDeviceRemovedReason();
			lock.lock();
			if (FAILED(removed)) {
				char why[80];
				snprintf(why, sizeof(why), "the device was lost (0x%08lx)", (unsigned long)removed);
				// If it hasn't read anything, emptying it is still the safe thing to do.
				_give_up(why, true);
				continue;
			}
		}

		const uint64_t frames = frames_presented;
		if (frames != frames_seen) {
			frames_seen = frames;
			frames_changed_at = now;
		}
		const uint64_t used = last_use;
		if (used != use_seen) {
			use_seen = used;
			frames_at_use = frames;
		} else if (marker != 0 && now - used >= settings.settle_msec && frames - frames_at_use >= settings.settle_frames) {
			const bool was_reading = marker == 'r';
			_picture_moves_so_all_is_well();
			_log("Pipeline store: all well, %s (marker removed).", was_reading ? "the kept pipelines are in use" : "what was made is written");
		}
		if (counts_changed && used == use_seen && now - used >= settings.settle_msec / 4) {
			counts_changed = false;
			_log_counts();
		}
	}

	// Only when quitting. The rest will be compiled again next time.
	for (const Pending &waiting : pending) {
		waiting.pipeline->Release();
		files.erase(Name{ waiting.key.name, waiting.key.check });
	}
	pending.clear();
}

/* PUBLIC */

void PipelineStoreD3D12::open(const Settings &p_settings) {
	const uint64_t started = _ticks_usec();
	settings = p_settings;

	{
		std::lock_guard<std::mutex> open_lock(open_store_mutex);
		if (open_store) {
			return; // Another device of the same program has it.
		}
	}

	const bool had_state = _state_load();
	const std::string &word = settings.word;

	if (word == "nokeep") {
		if (had_state || _file_exists(settings.directory + L"starting.txt")) {
			_empty();
			_marker_set(0);
			state = State();
			_state_save();
		}
		_log("Pipeline store: off and emptied, as asked. It stays off until \"keep\" is asked for.");
		return;
	}

	Mode asked = MODE_OFF;
	if (word == "keep=write1") {
		asked = MODE_WRITE_ONE;
	} else if (word == "keep=read1") {
		asked = MODE_READ_ONE;
	} else if (word == "keep=writeall") {
		asked = MODE_WRITE_ALL;
	} else if (word == "keep=readall") {
		asked = MODE_READ_ALL;
	} else if (word == "keep" || (word.empty() && state.keep == 1)) {
		asked = MODE_KEEP;
	}
	if (asked == MODE_OFF) {
		_log("Pipeline store: off%s.", word.empty() ? "" : ", since the word for it isn't known");
		return;
	}

	if (!CreateDirectoryW(settings.directory.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) {
		_log("Pipeline store: off, its folder couldn't be made (error %lu).", GetLastError());
		return;
	}

	uint64_t identity[2];
	identity[0] = _hash(settings.identity.data(), settings.identity.size(), 14695981039346656037ull);
	identity[1] = _hash(settings.identity.data(), settings.identity.size(), 0x2545f4914f6cdd1dull);
	bool save_state = !had_state;
	if (word == "keep" && state.keep != 1) {
		state.keep = 1;
		save_state = true;
	}
	if (!had_state || identity[0] != state.identity[0] || identity[1] != state.identity[1]) {
		if (state.identity[0] != 0) {
			_log("Pipeline store: emptied, since the engine, the driver or the system isn't the same.");
		}
		_empty();
		_marker_set(0);
		state.identity[0] = identity[0];
		state.identity[1] = identity[1];
		state.lost = 0;
		state.unsaved = 0;
		save_state = true;
	}

	// How the last run ended.
	const bool had_marker = _file_exists(settings.directory + L"starting.txt");
	const std::string last_marker = _read_text(settings.directory + L"starting.txt");
	if (had_marker && (last_marker.empty() || last_marker[0] != 'w')) {
		state.lost++;
		_empty();
		_marker_set(0);
		_state_save();
		_log("Pipeline store: the last run ended before all was well with the kept pipelines, %u in a row. Emptied, and not used in this run.%s", state.lost,
				state.lost >= MAX_LOST ? " It stays off until \"nokeep\" and then \"keep\" are asked for." : "");
		return;
	}
	if (had_marker) {
		_marker_set(0);
		state.unsaved++;
		save_state = true;
		if (state.unsaved >= MAX_UNSAVED) {
			state.lost = MAX_LOST;
		}
		_log("Pipeline store: the last run ended while writing, %u in a row.", state.unsaved);
	}
	if (save_state) {
		_state_save();
	}
	if (state.lost >= MAX_LOST) {
		_log("Pipeline store: off, since it went wrong %u times in a row. It stays off until \"nokeep\" and then \"keep\" are asked for.", state.unsaved >= MAX_UNSAVED ? state.unsaved : state.lost);
		return;
	}

	_scan();
	mode = asked;
	ones_left = 1;
	last_use = GetTickCount64();
	frames_changed_at = GetTickCount64();
	reading = mode == MODE_READ_ONE || mode == MODE_READ_ALL || mode == MODE_KEEP;
	writing = mode == MODE_WRITE_ONE || mode == MODE_WRITE_ALL || mode == MODE_KEEP;
	quit = false;
	_log("Pipeline store: %s. It has %u, %.1f MB. Opened in %.1f ms.",
			mode == MODE_KEEP ? "on" : (mode == MODE_WRITE_ONE ? "writes one, reads none" : (mode == MODE_READ_ONE ? "reads one, writes none" : (mode == MODE_WRITE_ALL ? "writes, reads none" : "reads, writes none"))),
			uint32_t(files.size()), total_bytes / (1024.0 * 1024.0), (_ticks_usec() - started) / 1000.0);

	thread = std::thread(&PipelineStoreD3D12::_thread_function, this);

	std::lock_guard<std::mutex> open_lock(open_store_mutex);
	open_store = this;
}

void PipelineStoreD3D12::close() {
	{
		std::lock_guard<std::mutex> open_lock(open_store_mutex);
		if (open_store == this) {
			open_store = nullptr;
		}
	}
	if (!thread.joinable()) {
		return;
	}
	{
		std::lock_guard<std::mutex> lock(mutex);
		quit = true;
	}
	wake.notify_all();
	thread.join();

	std::lock_guard<std::mutex> lock(mutex);
	if (reading || writing) {
		if (!settings.device || SUCCEEDED(settings.device->GetDeviceRemovedReason())) {
			_picture_moves_so_all_is_well(); // The program is ending by itself.
		}
		_log_counts();
	}
	reading = false;
	writing = false;
}

bool PipelineStoreD3D12::load(const Key &p_key, std::vector<uint8_t> &r_blob, uint32_t &r_compile_msec) {
	if (!reading) {
		return false;
	}
	Name name;
	name.name = p_key.name;
	name.check = p_key.check;
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (!reading) {
			return false;
		}
		auto it = files.find(name);
		if (it == files.end() || it->second == 0) {
			return false;
		}
		if (mode == MODE_READ_ONE) {
			if (ones_left == 0) {
				return false;
			}
			ones_left--;
		}
		if (!_use('r')) {
			// Without the marker, a start that goes wrong would go wrong forever.
			_give_up("its marker couldn't be written", false);
			return false;
		}
	}

	if (!_read_file(p_key, r_blob, r_compile_msec)) {
		refused_count++;
		counts_changed = true;
		std::lock_guard<std::mutex> lock(mutex);
		_forget(name);
		_log("Pipeline store: %016llx is damaged or not what it should be. Deleted, to be compiled.", (unsigned long long)p_key.name);
		return false;
	}
	return true;
}

void PipelineStoreD3D12::loaded(const Key &p_key, long p_result, uint64_t p_usec, uint64_t p_bytes, uint32_t p_compile_msec) {
	last_use = GetTickCount64();
	counts_changed = true;
	if (SUCCEEDED(HRESULT(p_result))) {
		read_count++;
		read_bytes += p_bytes;
		read_usec += p_usec;
		saved_msec += p_compile_msec;
		if (p_usec > SLOW_USEC) {
			read_slow++;
		}
		uint64_t longest = read_max_usec;
		while (p_usec > longest && !read_max_usec.compare_exchange_weak(longest, p_usec)) {
		}
		if (mode == MODE_READ_ONE) {
			_log("Pipeline store: %016llx made from what was kept in %.1f ms, %u ms when it was compiled.", (unsigned long long)p_key.name, p_usec / 1000.0, p_compile_msec);
		}
		return;
	}

	const uint32_t refused = ++refused_count;
	Name name;
	name.name = p_key.name;
	name.check = p_key.check;
	std::lock_guard<std::mutex> lock(mutex);
	_forget(name);
	if (HRESULT(p_result) == E_UNEXPECTED) {
		_give_up("the driver crashed on a kept pipeline", true);
	} else if (_is_device_lost(HRESULT(p_result))) {
		_give_up("the device was lost on a kept pipeline", true);
	} else {
		if (refused <= 5) {
			_log("Pipeline store: %016llx refused by the driver (0x%08lx). Deleted, to be compiled.", (unsigned long long)p_key.name, (unsigned long)p_result);
		}
		if (refused >= settings.max_refused && read_count == 0 && reading) {
			reading = false;
			// So that all of them are written anew.
			for (auto it = files.begin(); it != files.end();) {
				if (it->second == 0) {
					++it; // Not written yet.
					continue;
				}
				DeleteFileW(_path(it->first, L".pso").c_str());
				it = files.erase(it);
			}
			total_bytes = 0;
			_log("Pipeline store: the driver takes none of them. Emptied, and no more are tried in this run.");
		}
	}
}

void PipelineStoreD3D12::save(const Key &p_key, ID3D12PipelineState *p_pipeline, uint32_t p_compile_msec) {
	if (!writing || !p_pipeline) {
		return;
	}
	Name name;
	name.name = p_key.name;
	name.check = p_key.check;
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (!writing || total_bytes >= settings.max_bytes || files.count(name)) {
			return;
		}
		if (mode == MODE_WRITE_ONE) {
			if (ones_left == 0 || p_compile_msec < 50) {
				return;
			}
			ones_left--;
			_log("Pipeline store: %016llx is the one to be written, compiled in %u ms.", (unsigned long long)p_key.name, p_compile_msec);
		}
		files[name] = 0;
		Pending waiting;
		waiting.key = p_key;
		waiting.pipeline = p_pipeline;
		waiting.compile_msec = p_compile_msec;
		p_pipeline->AddRef();
		pending.push_back(waiting);
	}
	wake.notify_one();
}

void PipelineStoreD3D12::presented() {
	frames_presented++;
}

void PipelineStoreD3D12::hold() {
	hold_until = GetTickCount64() + HOLD_MSEC;
}

void PipelineStoreD3D12::focus_lost() {
	std::lock_guard<std::mutex> open_lock(open_store_mutex);
	PipelineStoreD3D12 *store = open_store;
	if (!store) {
		return;
	}
	hold_until = 0; // What's waiting to be written had better be written now.

	std::lock_guard<std::mutex> lock(store->mutex);
	store->wake.notify_all();

	// Somebody who closes a program whose picture moves has nothing against it. A picture that stands still may be why it's closed.
	const uint64_t still_msec = frames_presented != store->frames_seen ? 0 : GetTickCount64() - store->frames_changed_at;
	if (store->marker != 0 && still_msec < 3000) {
		store->_picture_moves_so_all_is_well();
		store->_log("Pipeline store: focus lost while the picture moves, so all is well (marker removed).");
	}
}
