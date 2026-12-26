/**************************************************************************/
/*  pipeline_store_d3d12.h                                                */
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

// Keeps finished D3D12 pipelines between runs, each with its own file (ID3D12PipelineState::GetCachedBlob()).
// Whatever is wrong with a file, or with the driver's answer to it, the pipeline is just compiled as if there was no store.
//
// No engine headers here nor in the .cpp file: xbox/store_test builds the same two files by themselves.

#include <stddef.h>
#include <stdint.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

struct ID3D12Device;
struct ID3D12PipelineState;

class PipelineStoreD3D12 {
public:
	enum Mode {
		MODE_OFF,
		MODE_WRITE_ONE, // Writes a single pipeline, reads none.
		MODE_READ_ONE, // Reads a single one, writes none.
		MODE_WRITE_ALL, // Writes, reads none.
		MODE_READ_ALL, // Reads, writes none.
		MODE_KEEP, // Reads and writes.
	};

	struct Key {
		uint64_t name = 0; // Two unrelated hashes of the whole description...
		uint64_t check = 0; // ... this one with the root signature in it.
		uint64_t root_signature = 0;
	};

	struct Settings {
		std::wstring directory; // With a backslash at the end.
		std::string identity; // Everything that makes a kept pipeline useless when it changes: engine build, driver, system...
		std::string word; // "keep", "nokeep" (both remembered), "keep=write1", "keep=read1", "keep=writeall", "keep=readall" (this run only), or empty.
		ID3D12Device *device = nullptr; // Must outlive the store.
		void (*log)(const char *p_line) = nullptr;
		uint32_t settle_msec = 10000; // How long without reading or writing, and with frames being drawn, until all is considered well.
		uint32_t settle_frames = 120;
		uint32_t max_refused = 64; // By the driver, while it hasn't taken any.
		uint64_t max_bytes = 256 * 1024 * 1024;
	};

private:
	struct Name {
		uint64_t name = 0;
		uint64_t check = 0;
		bool operator==(const Name &p_other) const { return name == p_other.name && check == p_other.check; }
	};
	struct NameHasher {
		size_t operator()(const Name &p_name) const { return size_t(p_name.name ^ (p_name.check * 31)); }
	};
	struct Pending {
		Key key;
		ID3D12PipelineState *pipeline = nullptr; // With a reference of its own.
		uint32_t compile_msec = 0;
	};
	struct State {
		uint64_t identity[2] = {};
		uint32_t keep = 0; // The last of "keep" and "nokeep".
		uint32_t lost = 0; // Starts in a row that went wrong with kept pipelines in use.
		uint32_t unsaved = 0; // Starts in a row that ended while writing.
	};

	Settings settings;
	Mode mode = MODE_OFF;

	// All of the following with the mutex locked.
	std::mutex mutex;
	std::condition_variable wake;
	std::unordered_map<Name, uint64_t, NameHasher> files; // And their sizes. Zero for those waiting to be written.
	std::deque<Pending> pending;
	State state;
	char marker = 0; // What the marker file says: 'r' reading, 'w' writing. Zero if there's none.
	uint32_t ones_left = 0; // For the modes that do a single one.
	uint32_t write_errors = 0;
	uint64_t total_bytes = 0;
	bool quit = false;
	bool busy_writing = false;
	uint64_t frames_seen = 0;
	uint64_t frames_changed_at = 0;

	std::atomic<bool> reading{ false };
	std::atomic<bool> writing{ false };
	std::atomic<uint64_t> last_use{ 0 };
	std::atomic<bool> counts_changed{ false };

	std::atomic<uint32_t> read_count{ 0 };
	std::atomic<uint32_t> read_slow{ 0 };
	std::atomic<uint32_t> refused_count{ 0 };
	std::atomic<uint64_t> read_bytes{ 0 };
	std::atomic<uint64_t> read_usec{ 0 };
	std::atomic<uint64_t> read_max_usec{ 0 };
	std::atomic<uint64_t> saved_msec{ 0 };
	std::atomic<uint32_t> written_count{ 0 };
	std::atomic<uint64_t> written_bytes{ 0 };
	std::atomic<uint64_t> written_usec{ 0 };

	std::thread thread;

	void _log(const char *p_format, ...);
	std::wstring _path(const Name &p_name, const wchar_t *p_extension) const;

	bool _state_load();
	void _state_save();
	bool _marker_set(char p_marker);
	void _empty(); // Deletes every kept pipeline.
	void _scan();
	void _forget(const Name &p_name);
	void _give_up(const char *p_why, bool p_empty); // No more reading nor writing in this run.
	bool _use(char p_marker);
	void _picture_moves_so_all_is_well();
	bool _read_file(const Key &p_key, std::vector<uint8_t> &r_blob, uint32_t &r_compile_msec);
	bool _write_file(const Pending &p_pending, uint64_t &r_size);
	void _log_counts();

	void _thread_function();

public:
	// Never waits for anything but small file operations. A store that can't work is just off.
	void open(const Settings &p_settings);
	// Finishes what's being written. Pipelines still waiting are written too if it can be done quickly.
	void close();

	bool is_on() const { return reading || writing; }
	Mode get_mode() const { return mode; }

	// To be called from any thread.
	bool load(const Key &p_key, std::vector<uint8_t> &r_blob, uint32_t &r_compile_msec);
	// To be called after each load() that returned true, with the HRESULT of making the pipeline (E_UNEXPECTED if the driver crashed).
	void loaded(const Key &p_key, long p_result, uint64_t p_usec, uint64_t p_bytes, uint32_t p_compile_msec);
	void save(const Key &p_key, ID3D12PipelineState *p_pipeline, uint32_t p_compile_msec);

	// These don't need to know the store, nor whether there's one. They never wait.
	static void presented(); // A picture was shown.
	static void hold(); // Nothing is written for a while from now on (e.g., somebody is playing).
	static void focus_lost(); // The program may be about to be closed.

	PipelineStoreD3D12() {}
	~PipelineStoreD3D12() { close(); }
	PipelineStoreD3D12(const PipelineStoreD3D12 &) = delete;
	PipelineStoreD3D12 &operator=(const PipelineStoreD3D12 &) = delete;
};
