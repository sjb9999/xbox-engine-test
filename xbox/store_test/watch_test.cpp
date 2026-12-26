// Tests drivers/d3d12/gpu_watch_d3d12 by itself, on Windows' software adapter (WARP).
// A signal that never came is given, a GPU that's only slow is left alone, and one that has stopped is given up.

#include "../../drivers/d3d12/gpu_watch_d3d12.h"
#include "../../drivers/d3d12/gpu_watch_platform.h"

#include <windows.h>

#include <dxgi1_6.h>

#include <stdio.h>

#include <memory>
#include <thread>

using Microsoft::WRL::ComPtr;

static int failures = 0;
#define CHECK(m_what)                                             \
	do {                                                          \
		if (!(m_what)) {                                          \
			failures++;                                           \
			printf("  FAILED, line %d: %s\n", __LINE__, #m_what); \
		}                                                         \
	} while (0)

static std::mutex log_mutex;
static std::string all_log;
static void log_line(const char *p_line) {
	std::lock_guard<std::mutex> lock(log_mutex);
	all_log += std::string(p_line) + "\n";
	printf("    %s\n", p_line);
}
static int logged(const char *p_text) {
	std::lock_guard<std::mutex> lock(log_mutex);
	int count = 0;
	for (size_t at = all_log.find(p_text); at != std::string::npos; at = all_log.find(p_text, at + 1)) {
		count++;
	}
	return count;
}
static std::atomic<int> given_up = { 0 };

static ComPtr<ID3D12Device> device;

struct Rig {
	struct Point {
		ComPtr<ID3D12Fence> fence;
		uint64_t value = 0;
	};
	struct List {
		ComPtr<ID3D12CommandAllocator> allocator;
		ComPtr<ID3D12GraphicsCommandList> list;
		uint32_t slot = 0;
	};

	GpuWatchD3D12 watch;
	ComPtr<ID3D12CommandQueue> queue;
	ComPtr<ID3D12Resource> from;
	ComPtr<ID3D12Resource> to;
	HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);

	Rig(bool p_rescue = true) {
		D3D12_COMMAND_QUEUE_DESC desc = {};
		device->CreateCommandQueue(&desc, IID_PPV_ARGS(&queue));
		GpuWatchD3D12::Settings settings;
		settings.device = device.Get();
		settings.log = log_line;
		settings.rescue = p_rescue;
		settings.give_up = [](const char *) { given_up++; };
		settings.step_msec = 50;
		settings.notice_msec = 300;
		settings.give_up_msec = 1500;
		CHECK(watch.open(settings));
		D3D12_HEAP_PROPERTIES heap = {};
		heap.Type = D3D12_HEAP_TYPE_DEFAULT;
		D3D12_RESOURCE_DESC buffer = {};
		buffer.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
		buffer.Width = 1 << 20;
		buffer.Height = buffer.DepthOrArraySize = buffer.MipLevels = 1;
		buffer.SampleDesc.Count = 1;
		buffer.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
		device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&from));
		device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &buffer, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&to));
	}
	~Rig() {
		watch.close();
		CloseHandle(event);
	}

	Point make_fence(bool p_semaphore) {
		Point point;
		device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&point.fence));
		watch.fence_created(point.fence.Get(), p_semaphore);
		return point;
	}
	List make_list() {
		List list;
		device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&list.allocator));
		device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, list.allocator.Get(), nullptr, IID_PPV_ARGS(&list.list));
		list.list->Close();
		list.slot = watch.list_created();
		CHECK(list.slot != 0);
		return list;
	}
	void record(List &p_list) {
		p_list.allocator->Reset();
		p_list.list->Reset(p_list.allocator.Get(), nullptr);
		watch.list_begun(p_list.list.Get(), p_list.slot);
		p_list.list->CopyBufferRegion(to.Get(), 0, from.Get(), 0, 1 << 20);
		watch.list_ending(p_list.list.Get(), p_list.slot);
		CHECK(SUCCEEDED(p_list.list->Close()));
	}
	// p_lost: the signal the watch is told of never gets to the queue. p_block: the queue waits for something nobody knows of first.
	void send(List &p_list, Point *p_wait, Point *p_signal, bool p_lost = false, ID3D12Fence *p_block = nullptr, uint64_t p_block_value = 1) {
		record(p_list);
		watch.lock();
		std::vector<GpuWatchD3D12::Point> waits;
		if (p_block) {
			queue->Wait(p_block, p_block_value);
		}
		if (p_wait) {
			queue->Wait(p_wait->fence.Get(), p_wait->value);
			waits.push_back({ p_wait->fence.Get(), p_wait->value });
		}
		ID3D12CommandList *lists[] = { p_list.list.Get() };
		queue->ExecuteCommandLists(1, lists);
		p_signal->value++;
		if (!p_lost) {
			queue->Signal(p_signal->fence.Get(), p_signal->value);
		}
		watch.submitted(waits, { p_list.slot }, { { p_signal->fence.Get(), p_signal->value } });
		watch.unlock();
	}
	bool wait(Point &p_point) { return watch.wait(p_point.fence.Get(), p_point.value, event); }
};

static void test(const char *p_name) {
	printf("\n%s\n", p_name);
	std::lock_guard<std::mutex> lock(log_mutex);
	all_log.clear();
	given_up = 0;
	GpuWatchPlatform::in_front = true;
}

static LONG WINAPI crashed(EXCEPTION_POINTERS *p_info) {
	printf("  CRASHED: 0x%08lx at %p, module %p\n", (unsigned long)p_info->ExceptionRecord->ExceptionCode, p_info->ExceptionRecord->ExceptionAddress, (void *)GetModuleHandleW(nullptr));
	void *stack[24];
	const int count = CaptureStackBackTrace(0, 24, stack, nullptr);
	for (int i = 0; i < count; i++) {
		HMODULE module = nullptr;
		char name[MAX_PATH] = "?";
		if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)stack[i], &module)) {
			GetModuleFileNameA(module, name, MAX_PATH);
		}
		printf("    %s+0x%llx\n", name, (unsigned long long)((char *)stack[i] - (char *)module));
	}
	return EXCEPTION_EXECUTE_HANDLER;
}

int main() {
	setvbuf(stdout, nullptr, _IONBF, 0);
	SetUnhandledExceptionFilter(crashed);
	ComPtr<IDXGIFactory4> factory;
	ComPtr<IDXGIAdapter> warp;
	if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp))) ||
			FAILED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
		printf("No software adapter\n");
		return 1;
	}

	test("Pictures in two lists, with uploads from two other threads: nothing to say");
	{
		Rig rig;
		Rig::List a = rig.make_list();
		Rig::List b = rig.make_list();
		Rig::Point between = rig.make_fence(true);
		Rig::Point frame = rig.make_fence(false);
		std::vector<std::thread> uploads;
		for (int i = 0; i < 2; i++) {
			uploads.emplace_back([&rig]() {
				Rig::List list = rig.make_list();
				Rig::Point done = rig.make_fence(false);
				HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
				for (int j = 0; j < 500; j++) {
					rig.send(list, nullptr, &done);
					CHECK(rig.watch.wait(done.fence.Get(), done.value, event));
				}
				rig.watch.fence_freed(done.fence.Get());
				rig.watch.list_freed(list.slot);
				CloseHandle(event);
			});
		}
		for (int i = 0; i < 1000; i++) {
			rig.send(a, nullptr, &between);
			rig.send(b, &between, &frame);
			CHECK(rig.wait(frame));
			CHECK(frame.fence->GetCompletedValue() == frame.value);
		}
		for (std::thread &thread : uploads) {
			thread.join();
		}
		CHECK(logged("GPU watch") == 0 && given_up == 0);
	}

	test("The signal between the two lists never comes");
	{
		Rig rig;
		Rig::List a = rig.make_list();
		Rig::List b = rig.make_list();
		Rig::Point between = rig.make_fence(true);
		Rig::Point frame = rig.make_fence(false);
		for (int i = 0; i < 6; i++) {
			rig.send(a, nullptr, &between, i % 2 == 1);
			rig.send(b, &between, &frame);
			CHECK(rig.wait(frame));
			CHECK(frame.fence->GetCompletedValue() == frame.value && between.fence->GetCompletedValue() == between.value);
		}
		CHECK(logged("RESCUED") == 3 && given_up == 0);
	}

	test("The picture's own signal never comes, and an upload is behind it");
	{
		Rig rig;
		Rig::List a = rig.make_list();
		Rig::List upload = rig.make_list();
		Rig::Point frame = rig.make_fence(false);
		Rig::Point done = rig.make_fence(false);
		rig.send(a, nullptr, &frame, true);
		rig.send(upload, nullptr, &done);
		CHECK(rig.wait(done));
		CHECK(rig.wait(frame));
		rig.send(a, nullptr, &frame);
		CHECK(rig.wait(frame) && frame.fence->GetCompletedValue() == 2);
		CHECK(logged("RESCUED") == 1 && given_up == 0);
	}

	test("Two threads wait, two signals are missing");
	{
		Rig rig;
		Rig::List a = rig.make_list();
		Rig::List b = rig.make_list();
		Rig::List c = rig.make_list();
		Rig::Point between = rig.make_fence(true);
		Rig::Point frame = rig.make_fence(false);
		Rig::Point done = rig.make_fence(false);
		rig.send(a, nullptr, &between, true);
		rig.send(c, &between, &done, true);
		rig.send(b, &between, &frame);
		std::thread other([&]() {
			HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
			CHECK(rig.watch.wait(done.fence.Get(), done.value, event));
			CloseHandle(event);
		});
		CHECK(rig.wait(frame));
		other.join();
		CHECK(logged("RESCUED") == 2 && given_up == 0);
	}

	test("The GPU has stopped for a reason nobody knows: no signal is made up, it's given up once, and it may still come");
	{
		Rig rig;
		Rig::List a = rig.make_list();
		Rig::List b = rig.make_list();
		Rig::Point between = rig.make_fence(true);
		Rig::Point frame = rig.make_fence(false);
		ComPtr<ID3D12Fence> unknown;
		device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&unknown));
		rig.send(a, nullptr, &between);
		rig.send(b, &between, &frame, false, unknown.Get());
		std::thread later([&]() {
			Sleep(1100);
			CHECK(given_up == 0);
			CHECK(frame.fence->GetCompletedValue() == 0);
			Sleep(3000);
			CHECK(given_up == 1);
			unknown->Signal(1);
		});
		CHECK(rig.wait(frame));
		later.join();
		CHECK(logged("RESCUED") == 0 && logged("GIVEN UP") == 1 && given_up == 1);
		CHECK(logged("Signalled once more") == 1); // The one between them has come, but the list doesn't start.
		CHECK(between.fence->GetCompletedValue() == 1);
	}

	test("Slow, but it gets on: left alone however long it takes");
	{
		Rig rig;
		ComPtr<ID3D12Fence> unknown;
		device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&unknown));
		std::vector<Rig::List> lists;
		std::vector<Rig::Point> points;
		for (int i = 0; i < 6; i++) {
			lists.push_back(rig.make_list());
			points.push_back(rig.make_fence(false));
			rig.send(lists[i], nullptr, &points[i], false, unknown.Get(), i + 1);
		}
		std::thread slowly([&]() {
			for (int i = 0; i < 6; i++) {
				Sleep(900);
				unknown->Signal(i + 1);
			}
		});
		CHECK(rig.wait(points[5]));
		slowly.join();
		CHECK(given_up == 0 && logged("RESCUED") == 0 && logged("waited for over") > 0);
	}

	test("Not in front: five times as long");
	{
		Rig rig;
		Rig::List a = rig.make_list();
		Rig::Point frame = rig.make_fence(false);
		ComPtr<ID3D12Fence> unknown;
		device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&unknown));
		GpuWatchPlatform::in_front = false;
		rig.send(a, nullptr, &frame, false, unknown.Get());
		std::thread later([&]() {
			Sleep(4500);
			CHECK(given_up == 0);
			Sleep(8000);
			CHECK(given_up == 1);
			unknown->Signal(1);
		});
		CHECK(rig.wait(frame));
		later.join();
	}

	test("Asked not to: it's only logged");
	{
		Rig rig(false);
		Rig::List a = rig.make_list();
		Rig::Point frame = rig.make_fence(false);
		rig.send(a, nullptr, &frame, true);
		std::thread later([&]() {
			Sleep(1200);
			CHECK(frame.fence->GetCompletedValue() == 0);
			frame.fence->Signal(1);
		});
		CHECK(rig.wait(frame));
		later.join();
		CHECK(logged("RESCUED") == 0 && logged("waited for over") > 0);
	}

	test("An event left over from before isn't taken for the fence");
	{
		Rig rig;
		Rig::List a = rig.make_list();
		Rig::Point frame = rig.make_fence(false);
		ComPtr<ID3D12Fence> unknown;
		device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&unknown));
		SetEvent(rig.event);
		rig.send(a, nullptr, &frame, false, unknown.Get());
		std::thread later([&]() {
			Sleep(200);
			unknown->Signal(1);
		});
		CHECK(rig.wait(frame) && frame.fence->GetCompletedValue() == 1);
		later.join();
	}

	test("A list's place used again, and more lists than places");
	{
		Rig rig;
		Rig::Point frame = rig.make_fence(false);
		for (int i = 0; i < 700; i++) {
			Rig::List a = rig.make_list();
			rig.send(a, nullptr, &frame, i == 650);
			CHECK(rig.wait(frame));
			rig.watch.list_freed(a.slot);
		}
		CHECK(logged("RESCUED") == 1 && given_up == 0);
		int with = 0;
		for (int i = 0; i < 600; i++) {
			with += rig.watch.list_created() != 0;
		}
		CHECK(with == 511);
	}

	test("The device is lost: all waits end");
	{
		Rig rig;
		Rig::List a = rig.make_list();
		Rig::Point frame = rig.make_fence(false);
		ComPtr<ID3D12Fence> unknown;
		device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&unknown));
		rig.send(a, nullptr, &frame, false, unknown.Get());
		std::thread later([&]() {
			Sleep(500);
			ComPtr<ID3D12Device5> device5;
			if (SUCCEEDED(device.As(&device5))) {
				device5->RemoveDevice();
			}
		});
		CHECK(rig.wait(frame));
		later.join();
		CHECK(given_up == 0);

		// The software adapter goes on with what it has even now, so nothing may be freed.
		printf("\n%s, %d failures\n", failures ? "FAILED" : "All well", failures);
		TerminateProcess(GetCurrentProcess(), failures ? 1 : 0);
	}
	return 1;
}
