// Tests drivers/d3d12/pipeline_store_d3d12 by itself, on Windows' software adapter (WARP).
// Everything that can go wrong with a kept pipeline must end with it compiled again.

#include "../../drivers/d3d12/pipeline_store_d3d12.h"

#include <windows.h>

#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <stdio.h>

#include <atomic>
#include <map>
#include <string>
#include <thread>
#include <vector>

using Microsoft::WRL::ComPtr;

static int failures = 0;
#define CHECK(m_what)                                           \
	do {                                                        \
		if (!(m_what)) {                                        \
			failures++;                                         \
			printf("  FAILED, line %d: %s\n", __LINE__, #m_what); \
		}                                                       \
	} while (0)

static std::mutex log_mutex;
static std::string all_log;
static void log_line(const char *p_line) {
	std::lock_guard<std::mutex> lock(log_mutex);
	all_log += std::string(p_line) + "\n";
	printf("    %s\n", p_line);
}
static bool logged(const char *p_text) {
	std::lock_guard<std::mutex> lock(log_mutex);
	return all_log.find(p_text) != std::string::npos;
}

struct Gpu {
	ComPtr<IDXGIFactory4> factory;
	ComPtr<ID3D12Device2> device;
	ComPtr<ID3D12RootSignature> root;
	bool start() {
		ComPtr<IDXGIAdapter> warp;
		if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))) || FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)))) {
			return false;
		}
		if (FAILED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
			return false;
		}
		D3D12_ROOT_PARAMETER parameter = {};
		parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
		D3D12_ROOT_SIGNATURE_DESC desc = {};
		desc.NumParameters = 1;
		desc.pParameters = &parameter;
		ComPtr<ID3DBlob> blob;
		return SUCCEEDED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, nullptr)) &&
				SUCCEEDED(device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)));
	}
};

static const int COUNT = 24;
static std::vector<ComPtr<ID3DBlob>> shaders;

static void compile_shaders() {
	for (int i = 0; i < COUNT; i++) {
		std::string source = "RWByteAddressBuffer b : register(u0);\n[numthreads(8,1,1)] void main(uint3 id : SV_DispatchThreadID) {\n float x = id.x + " + std::to_string(i) + ";\n";
		for (int j = 0; j < 40 + i; j++) {
			source += " x = sin(x * " + std::to_string(j + 1) + ".5) + sqrt(abs(x));\n";
		}
		source += " b.Store(id.x * 4, asuint(x));\n}\n";
		ComPtr<ID3DBlob> code;
		ComPtr<ID3DBlob> errors;
		if (FAILED(D3DCompile(source.data(), source.size(), nullptr, nullptr, nullptr, "main", "cs_5_0", 0, 0, &code, &errors))) {
			printf("%s\n", errors ? (const char *)errors->GetBufferPointer() : "?");
			exit(2);
		}
		shaders.push_back(code);
	}
}

struct alignas(void *) Stream {
	struct alignas(void *) {
		D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE;
		ID3D12RootSignature *value = nullptr;
	} root;
	struct alignas(void *) {
		D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS;
		D3D12_SHADER_BYTECODE value = {};
	} shader;
	struct alignas(void *) {
		D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type = D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO;
		D3D12_CACHED_PIPELINE_STATE value = {};
	} cached;
};

struct Tally {
	std::atomic<int> read{ 0 };
	std::atomic<int> compiled{ 0 };
	std::atomic<int> failed{ 0 };
};

static PipelineStoreD3D12::Key key_of(int p_index) {
	PipelineStoreD3D12::Key key;
	key.name = 0x1000000000000000ull + p_index;
	key.check = 0xfedcba9876543210ull - p_index;
	key.root_signature = 77;
	return key;
}

// The same steps as the driver's.
static void make(Gpu &p_gpu, PipelineStoreD3D12 &p_store, int p_index, int p_shader, Tally &r_tally) {
	Stream stream;
	stream.root.value = p_gpu.root.Get();
	stream.shader.value = { shaders[p_shader]->GetBufferPointer(), shaders[p_shader]->GetBufferSize() };
	D3D12_PIPELINE_STATE_STREAM_DESC desc = { sizeof(stream), &stream };
	ComPtr<ID3D12PipelineState> pipeline;
	const PipelineStoreD3D12::Key key = key_of(p_index);
	std::vector<uint8_t> kept;
	uint32_t compile_msec = 0;
	if (p_store.load(key, kept, compile_msec)) {
		stream.cached.value = { kept.data(), kept.size() };
		const HRESULT res = p_gpu.device->CreatePipelineState(&desc, IID_PPV_ARGS(&pipeline));
		stream.cached.value = {};
		p_store.loaded(key, res, 1000, kept.size(), compile_msec);
		if (SUCCEEDED(res)) {
			r_tally.read++;
			return;
		}
		pipeline.Reset();
	}
	const HRESULT res = p_gpu.device->CreatePipelineState(&desc, IID_PPV_ARGS(&pipeline));
	if (FAILED(res)) {
		r_tally.failed++;
		return;
	}
	r_tally.compiled++;
	p_store.save(key, pipeline.Get(), 100);
}

static void make_all(Gpu &p_gpu, PipelineStoreD3D12 &p_store, Tally &r_tally, int p_shift = 0) {
	std::atomic<int> next{ 0 };
	std::vector<std::thread> threads;
	for (int t = 0; t < 8; t++) {
		threads.emplace_back([&]() {
			for (int i = next++; i < COUNT; i = next++) {
				make(p_gpu, p_store, i, (i + p_shift) % COUNT, r_tally);
			}
		});
	}
	for (std::thread &thread : threads) {
		thread.join();
	}
}

static std::wstring directory;

static PipelineStoreD3D12::Settings settings_of(Gpu &p_gpu, const char *p_word, const char *p_identity = "one") {
	PipelineStoreD3D12::Settings settings;
	settings.directory = directory;
	settings.identity = p_identity;
	settings.word = p_word;
	settings.device = p_gpu.device.Get();
	settings.log = log_line;
	settings.settle_msec = 300;
	settings.settle_frames = 5;
	settings.max_refused = 8;
	return settings;
}

static std::vector<std::wstring> list(const wchar_t *p_pattern) {
	std::vector<std::wstring> names;
	WIN32_FIND_DATAW data = {};
	HANDLE find = FindFirstFileW((directory + p_pattern).c_str(), &data);
	if (find != INVALID_HANDLE_VALUE) {
		do {
			names.push_back(directory + data.cFileName);
		} while (FindNextFileW(find, &data));
		FindClose(find);
	}
	return names;
}

static void write_file(const std::wstring &p_path, const std::vector<char> &p_bytes) {
	FILE *file = nullptr;
	if (_wfopen_s(&file, p_path.c_str(), L"wb") == 0) {
		fwrite(p_bytes.data(), 1, p_bytes.size(), file);
		fclose(file);
	}
}

static std::vector<char> read_file(const std::wstring &p_path) {
	std::vector<char> bytes;
	FILE *file = nullptr;
	if (_wfopen_s(&file, p_path.c_str(), L"rb") == 0) {
		char part[4096];
		size_t got;
		while ((got = fread(part, 1, sizeof(part), file)) > 0) {
			bytes.insert(bytes.end(), part, part + got);
		}
		fclose(file);
	}
	return bytes;
}

static void marker(const char *p_text) {
	write_file(directory + L"starting.txt", std::vector<char>(p_text, p_text + strlen(p_text)));
}

static bool has_marker() {
	return !list(L"starting.txt").empty();
}

static void show_pictures(int p_msec) {
	for (int t = 0; t < p_msec; t += 10) {
		PipelineStoreD3D12::presented();
		Sleep(10);
	}
}

static void test(const char *p_name) {
	printf("\n%s\n", p_name);
	std::lock_guard<std::mutex> lock(log_mutex);
	all_log.clear();
}

// One start of the program: makes every pipeline, and ends by itself.
static void run(Gpu &p_gpu, const char *p_word, Tally &r_tally, const char *p_identity = "one", int p_shift = 0) {
	PipelineStoreD3D12 store;
	store.open(settings_of(p_gpu, p_word, p_identity));
	make_all(p_gpu, store, r_tally, p_shift);
	show_pictures(700);
	store.close();
}

int main() {
	setvbuf(stdout, nullptr, _IONBF, 0);
	wchar_t temp[MAX_PATH + 1] = {};
	GetTempPathW(MAX_PATH, temp);
	directory = std::wstring(temp) + L"store_test_" + std::to_wstring(GetCurrentProcessId()) + L"\\";
	compile_shaders();
	Gpu gpu;
	if (!gpu.start()) {
		printf("No software adapter\n");
		return 2;
	}

	test("Off when nobody asked");
	{
		Tally tally;
		run(gpu, "", tally);
		CHECK(tally.compiled == COUNT && list(L"*").empty());
	}

	test("Writes one, reads one");
	{
		Tally tally;
		run(gpu, "keep=write1", tally);
		CHECK(tally.compiled == COUNT && list(L"*.pso").size() == 1);
		Tally tally2;
		run(gpu, "keep=read1", tally2);
		CHECK(tally2.read == 1 && tally2.compiled == COUNT - 1 && list(L"*.pso").size() == 1 && !has_marker());
	}

	test("Writes all, reads all");
	{
		Tally tally;
		run(gpu, "keep=writeall", tally);
		CHECK(tally.compiled == COUNT && list(L"*.pso").size() == COUNT && list(L"*.tmp").empty());
		Tally tally2;
		run(gpu, "keep=readall", tally2);
		CHECK(tally2.read == COUNT && tally2.compiled == 0 && !has_marker());
		Tally tally3;
		run(gpu, "", tally3);
		CHECK(tally3.read == 0); // The stepwise words aren't remembered.
	}

	test("Keep is remembered");
	{
		Tally tally;
		run(gpu, "keep", tally);
		CHECK(tally.read == COUNT);
		Tally tally2;
		run(gpu, "", tally2);
		CHECK(tally2.read == COUNT && tally2.failed == 0);
	}

	test("Damaged files");
	{
		std::vector<std::wstring> files = list(L"*.pso");
		std::vector<char> bytes = read_file(files[0]);
		bytes[bytes.size() / 2] ^= 1;
		write_file(files[0], bytes);
		bytes = read_file(files[1]);
		bytes.resize(bytes.size() - 1);
		write_file(files[1], bytes);
		write_file(files[2], {});
		write_file(files[3], read_file(files[4])); // One in the place of another.
		bytes = read_file(files[5]);
		bytes[20] ^= 1; // In the header.
		write_file(files[5], bytes);
		write_file(files[6], std::vector<char>(30, 'x'));
		write_file(directory + L"half.tmp", std::vector<char>(100, 'x'));
		Tally tally;
		run(gpu, "", tally);
		CHECK(tally.read == COUNT - 6 && tally.compiled == 6 && tally.failed == 0);
		CHECK(list(L"*.pso").size() == COUNT && list(L"*.tmp").empty());
		Tally tally2;
		run(gpu, "", tally2);
		CHECK(tally2.read == COUNT);
	}

	test("Refused by the driver");
	{
		Tally tally;
		run(gpu, "", tally, "one", 1); // Every key is now another shader's.
		CHECK(tally.compiled == COUNT && tally.failed == 0);
		CHECK(logged("the driver takes none"));
		Tally tally2;
		run(gpu, "", tally2, "one", 1);
		Tally tally3;
		run(gpu, "", tally3, "one", 1);
		CHECK(tally3.read == COUNT);
	}

	test("Another version empties it");
	{
		Tally tally;
		run(gpu, "", tally, "two");
		CHECK(tally.compiled == COUNT && logged("emptied") && list(L"*.pso").size() == COUNT);
	}

	test("The last start ended badly, twice");
	{
		marker("r");
		Tally tally;
		run(gpu, "", tally, "two");
		CHECK(tally.compiled == COUNT && list(L"*.pso").empty() && !has_marker());
		Tally tally2;
		run(gpu, "", tally2, "two");
		CHECK(tally2.compiled == COUNT && list(L"*.pso").size() == COUNT);
		marker(""); // Cut off while it was written.
		Tally tally3;
		run(gpu, "", tally3, "two");
		Tally tally4;
		run(gpu, "", tally4, "two");
		CHECK(tally4.compiled == COUNT && list(L"*.pso").empty() && logged("It stays off"));
		Tally tally5;
		run(gpu, "nokeep", tally5, "two");
		run(gpu, "keep", tally5, "two");
		CHECK(list(L"*.pso").size() == COUNT);
	}

	test("A good start in between forgives");
	{
		marker("r");
		Tally tally;
		run(gpu, "", tally, "two"); // Emptied.
		run(gpu, "", tally, "two"); // Written.
		run(gpu, "", tally, "two"); // Read, and well.
		CHECK(tally.read == COUNT);
		marker("r");
		run(gpu, "", tally, "two");
		run(gpu, "", tally, "two");
		CHECK(list(L"*.pso").size() == COUNT);
	}

	test("Ended while writing, three times");
	{
		Tally tally;
		run(gpu, "nokeep", tally, "two");
		run(gpu, "keep", tally, "two");
		for (int i = 0; i < 3; i++) {
			CHECK(list(L"*.pso").size() == COUNT);
			marker("w");
			PipelineStoreD3D12 store;
			store.open(settings_of(gpu, "", "two"));
			CHECK(store.is_on() == (i < 2));
			store.close();
		}
		run(gpu, "nokeep", tally, "two");
		CHECK(list(L"*.pso").empty());
	}

	test("The marker stays until the picture has moved for a while");
	{
		Tally tally;
		run(gpu, "keep", tally, "two");
		PipelineStoreD3D12 store;
		store.open(settings_of(gpu, "", "two"));
		CHECK(!has_marker());
		make_all(gpu, store, tally);
		CHECK(has_marker());
		Sleep(800);
		CHECK(has_marker());
		show_pictures(700);
		CHECK(!has_marker());
		store.close();
	}

	test("Nothing is written while somebody plays, but at once if the focus is lost");
	{
		Tally tally;
		run(gpu, "nokeep", tally, "two");
		PipelineStoreD3D12 store;
		store.open(settings_of(gpu, "keep", "two"));
		PipelineStoreD3D12::hold();
		make_all(gpu, store, tally);
		show_pictures(500);
		CHECK(list(L"*.pso").empty());
		PipelineStoreD3D12::focus_lost();
		show_pictures(1000);
		CHECK(list(L"*.pso").size() == COUNT);
		store.close();
	}

	test("Too big");
	{
		PipelineStoreD3D12::Settings settings = settings_of(gpu, "", "two");
		settings.max_bytes = read_file(list(L"*.pso")[0]).size() * (COUNT / 2);
		PipelineStoreD3D12 store;
		store.open(settings);
		store.close();
		const size_t left = list(L"*.pso").size();
		CHECK(left > 0 && left < COUNT / 2 + 2);
	}

	test("The device is lost");
	{
		Tally tally;
		run(gpu, "", tally, "two");
		CHECK(list(L"*.pso").size() == COUNT);
		PipelineStoreD3D12 store;
		store.open(settings_of(gpu, "", "two"));
		make_all(gpu, store, tally);
		ComPtr<ID3D12Device5> device5;
		if (SUCCEEDED(gpu.device.As(&device5))) {
			device5->RemoveDevice();
			show_pictures(300);
			CHECK(logged("the device was lost") && !store.is_on() && list(L"*.pso").empty());
		}
		store.close();
	}

	for (const std::wstring &path : list(L"*.*")) {
		DeleteFileW(path.c_str());
	}
	RemoveDirectoryW(directory.c_str());
	printf("\n%s, %d failures\n", failures ? "FAILED" : "All well", failures);
	return failures ? 1 : 0;
}
