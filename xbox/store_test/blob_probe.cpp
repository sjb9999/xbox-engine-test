// Whether a pipeline's cached blob is accepted by another process, for several ways of describing the same pipeline.
// blob_probe write <directory>, then blob_probe read <directory>.

#include <windows.h>

#include <directx/d3dx12.h>

#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <stdio.h>

#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;

static ComPtr<ID3D12Device2> device;
static ComPtr<ID3D12InfoQueue> messages;
static ComPtr<ID3D12RootSignature> root;
static std::string directory;
static bool reading = false;
static int refused = 0;

static void show_messages() {
	if (!messages) {
		return;
	}
	for (UINT64 i = 0; i < messages->GetNumStoredMessages(); i++) {
		SIZE_T size = 0;
		messages->GetMessage(i, nullptr, &size);
		std::vector<char> bytes(size);
		D3D12_MESSAGE *message = (D3D12_MESSAGE *)bytes.data();
		if (SUCCEEDED(messages->GetMessage(i, message, &size))) {
			printf("      %.600s\n", message->pDescription);
		}
	}
	messages->ClearStoredMessages();
}

static ComPtr<ID3DBlob> compile(const char *p_source, const char *p_entry, const char *p_target) {
	ComPtr<ID3DBlob> code;
	ComPtr<ID3DBlob> errors;
	if (FAILED(D3DCompile(p_source, strlen(p_source), nullptr, nullptr, nullptr, p_entry, p_target, 0, 0, &code, &errors))) {
		printf("%s\n", errors ? (const char *)errors->GetBufferPointer() : "?");
		exit(2);
	}
	return code;
}

template <typename Stream>
static HRESULT create(Stream &p_stream, ID3D12PipelineState **r_pipeline) {
	D3D12_PIPELINE_STATE_STREAM_DESC desc = { sizeof(Stream), &p_stream };
	return device->CreatePipelineState(&desc, IID_PPV_ARGS(r_pipeline));
}

template <typename Stream>
static void probe(const char *p_name, Stream &p_stream, D3D12_CACHED_PIPELINE_STATE *p_cached, bool p_used_by_driver) {
	const std::string path = directory + "\\" + p_name + ".blob";
	*p_cached = {};
	ComPtr<ID3D12PipelineState> pipeline;
	HRESULT res = create(p_stream, &pipeline);
	ComPtr<ID3DBlob> blob;
	const HRESULT blob_res = pipeline ? pipeline->GetCachedBlob(&blob) : E_FAIL;
	printf("  %-28s made 0x%08lx, blob 0x%08lx, %zu bytes\n", p_name, (unsigned long)res, (unsigned long)blob_res, blob ? blob->GetBufferSize() : 0);
	show_messages();
	if (!blob) {
		return;
	}
	const unsigned char *bytes = (const unsigned char *)blob->GetBufferPointer();
	if (!reading) {
		FILE *file = nullptr;
		fopen_s(&file, path.c_str(), "wb");
		fwrite(bytes, 1, blob->GetBufferSize(), file);
		fclose(file);
		*p_cached = { blob->GetBufferPointer(), blob->GetBufferSize() };
		ComPtr<ID3D12PipelineState> again;
		res = create(p_stream, &again);
		printf("      again, same process: 0x%08lx\n", (unsigned long)res);
		show_messages();
		return;
	}
	std::vector<unsigned char> kept(1 << 20);
	FILE *file = nullptr;
	fopen_s(&file, path.c_str(), "rb");
	kept.resize(file ? fread(kept.data(), 1, kept.size(), file) : 0);
	if (file) {
		fclose(file);
	}
	int different = 0;
	for (size_t i = 0; i < kept.size() && i < blob->GetBufferSize(); i++) {
		if (kept[i] != bytes[i]) {
			if (different++ < 24) {
				printf("%s%zu:%02x/%02x", different == 1 ? "      differs at " : " ", i, kept[i], bytes[i]);
			}
		}
	}
	printf("%s      %d bytes differ from this process's own, of %zu/%zu\n", different ? "\n" : "", different, kept.size(), blob->GetBufferSize());
	*p_cached = { kept.data(), kept.size() };
	ComPtr<ID3D12PipelineState> again;
	res = create(p_stream, &again);
	printf("      ANOTHER PROCESS'S: 0x%08lx\n", (unsigned long)res);
	if (FAILED(res) && p_used_by_driver) {
		refused++;
	}
	show_messages();
}

struct SmallStream {
	CD3DX12_PIPELINE_STATE_STREAM_ROOT_SIGNATURE pRootSignature;
	CD3DX12_PIPELINE_STATE_STREAM_CS CS;
	CD3DX12_PIPELINE_STATE_STREAM_CACHED_PSO CachedPSO;
};

int main(int argc, char **argv) {
	setvbuf(stdout, nullptr, _IONBF, 0);
	reading = std::string(argv[1]) == "read";
	directory = argv[2];
	ComPtr<ID3D12Debug> debug;
	if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
		debug->EnableDebugLayer();
	}
	ComPtr<IDXGIFactory4> factory;
	ComPtr<IDXGIAdapter> warp;
	CreateDXGIFactory1(IID_PPV_ARGS(&factory));
	factory->EnumWarpAdapter(IID_PPV_ARGS(&warp));
	if (FAILED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device)))) {
		return 2;
	}
	device.As(&messages);
	printf("%s, debug layer: %s\n", argv[1], messages ? "yes" : "no");

	D3D12_ROOT_PARAMETER parameter = {};
	parameter.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
	D3D12_ROOT_SIGNATURE_DESC root_desc = {};
	root_desc.NumParameters = 1;
	root_desc.pParameters = &parameter;
	root_desc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;
	ComPtr<ID3DBlob> root_blob;
	D3D12SerializeRootSignature(&root_desc, D3D_ROOT_SIGNATURE_VERSION_1, &root_blob, nullptr);
	device->CreateRootSignature(0, root_blob->GetBufferPointer(), root_blob->GetBufferSize(), IID_PPV_ARGS(&root));

	ComPtr<ID3DBlob> cs = compile("RWByteAddressBuffer b : register(u0); [numthreads(8,1,1)] void main(uint3 id : SV_DispatchThreadID) { b.Store(id.x * 4, asuint(sin((float)id.x))); }", "main", "cs_5_0");
	const char *drawing = "float4 vs(uint id : SV_VertexID) : SV_Position { return float4(id & 1, id >> 1, 0, 1); } float4 ps(float4 p : SV_Position) : SV_Target { return p * 0.5; }";
	ComPtr<ID3DBlob> vs = compile(drawing, "vs", "vs_5_0");
	ComPtr<ID3DBlob> ps = compile(drawing, "ps", "ps_5_0");
	const D3D12_SHADER_BYTECODE cs_code = { cs->GetBufferPointer(), cs->GetBufferSize() };

	{
		SmallStream stream = {};
		stream.pRootSignature = root.Get();
		stream.CS = cs_code;
		probe("compute-small", stream, &stream.CachedPSO, true); // As the driver does it.
	}
	{
		CD3DX12_PIPELINE_STATE_STREAM stream = {}; // As the driver did it. Always refused.
		stream.pRootSignature = root.Get();
		stream.CS = cs_code;
		probe("compute-full", stream, &stream.CachedPSO, false);
	}
	{
		CD3DX12_PIPELINE_STATE_STREAM1 stream = {}; // As the driver does it.
		stream.pRootSignature = root.Get();
		stream.VS = D3D12_SHADER_BYTECODE{ vs->GetBufferPointer(), vs->GetBufferSize() };
		stream.PS = D3D12_SHADER_BYTECODE{ ps->GetBufferPointer(), ps->GetBufferSize() };
		stream.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
		(&stream.RTVFormats)->NumRenderTargets = 1;
		(&stream.RTVFormats)->RTFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
		(&stream.DepthStencilState)->DepthEnable = FALSE;
		(&stream.SampleDesc)->Count = 1;
		stream.SampleMask = UINT_MAX;
		probe("graphics-full", stream, &stream.CachedPSO, true);
	}
	return refused ? 1 : 0;
}
