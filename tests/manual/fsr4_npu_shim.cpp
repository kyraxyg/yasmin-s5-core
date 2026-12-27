// libyasmin_npu.so: opens FSR 4's network with ONNX Runtime's QNN provider for Fsr4Npu. Built by
// hand against ONNX Runtime's headers; neither those nor Qualcomm's libraries are in this project.
// The folder holds network.onnx (int8 [1,540,960,16] "input" and "output", best already compiled
// for the device) and the runtime's libraries.
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <onnxruntime_cxx_api.h>
#include <string>
#include <unordered_map>

namespace {
constexpr size_t  Size    = 960 * 540 * 16;
constexpr int64_t Shape[] = {1, 540, 960, 16};

struct Network {
	Ort::Env     env {ORT_LOGGING_LEVEL_WARNING, "yasmin_npu"};
	Ort::Session session {nullptr};
};
} // namespace

extern "C" __attribute__((visibility("default"))) void* yasmin_npu_open(const char* folder, char* error,
                                                                         size_t error_size) {
	const std::string root = folder;
	setenv("ADSP_LIBRARY_PATH", (root + ";/vendor/dsp/cdsp").c_str(), 1);
	// QNN looks these up by name, which finds libraries that are already loaded.
	for (const char* name: {"libQnnSystem.so", "libQnnHtpV79Stub.so", "libQnnHtp.so"}) {
		if (dlopen((root + "/" + name).c_str(), RTLD_NOW | RTLD_GLOBAL) == nullptr) {
			std::snprintf(error, error_size, "%s", dlerror());
			return nullptr;
		}
	}
	auto* network = new Network;
	try {
		Ort::SessionOptions options;
		options.SetIntraOpNumThreads(1);
		options.AddConfigEntry("session.disable_cpu_ep_fallback", "1");
		const char* mode = std::getenv("KYTY_FSR4_NPU_MODE");
		options.AppendExecutionProvider(
		    "QNN", std::unordered_map<std::string, std::string> {
		               {"backend_path", root + "/libQnnHtp.so"},
		               {"htp_performance_mode", mode != nullptr ? mode : "burst"},
		               {"offload_graph_io_quantization", "0"}});
		network->session = Ort::Session(network->env, (root + "/network.onnx").c_str(), options);
		return network;
	} catch (const Ort::Exception& e) {
		std::snprintf(error, error_size, "%s", e.what());
	}
	delete network;
	return nullptr;
}

extern "C" __attribute__((visibility("default"))) int yasmin_npu_run(void* handle, const int8_t* input,
                                                                      int8_t* output) {
	try {
		const auto  memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
		auto        from   = Ort::Value::CreateTensor<int8_t>(memory, const_cast<int8_t*>(input), Size, Shape, 4);
		auto        to     = Ort::Value::CreateTensor<int8_t>(memory, output, Size, Shape, 4);
		const char *in_name = "input", *out_name = "output";
		static_cast<Network*>(handle)->session.Run(Ort::RunOptions {}, &in_name, &from, 1, &out_name, &to, 1);
		return 0;
	} catch (const Ort::Exception&) {
		return 1;
	}
}

extern "C" __attribute__((visibility("default"))) void yasmin_npu_close(void* handle) {
	delete static_cast<Network*>(handle);
}
