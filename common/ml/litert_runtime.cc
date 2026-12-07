#include <ml/litert_runtime.h>

#include <dlfcn.h>
#include <time.h>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <android/log.h>

#include "litert/c/litert_common.h"
#include "litert/c/litert_compiled_model.h"
#include "litert/c/litert_environment.h"
#include "litert/c/litert_model.h"
#include "litert/c/litert_opaque_options.h"
#include "litert/c/litert_options.h"
#include "litert/c/litert_tensor_buffer.h"
#include "litert/c/litert_tensor_buffer_requirements.h"

#define AI_LOG(...) __android_log_print(ANDROID_LOG_INFO, "3DScanAI", __VA_ARGS__)

namespace oc {
    namespace ml {

        namespace {

            // The C API functions used here, resolved with dlsym (no link-time dependency).
            struct Api {
#define LITERT_FN(name) decltype(&::name) name = nullptr;
                LITERT_FN(LiteRtCreateEnvironment)
                LITERT_FN(LiteRtDestroyEnvironment)
                LITERT_FN(LiteRtCreateModelFromFile)
                LITERT_FN(LiteRtDestroyModel)
                LITERT_FN(LiteRtGetModelSignature)
                LITERT_FN(LiteRtGetNumSignatureInputs)
                LITERT_FN(LiteRtGetNumSignatureOutputs)
                LITERT_FN(LiteRtGetSignatureInputTensorByIndex)
                LITERT_FN(LiteRtGetSignatureOutputTensorByIndex)
                LITERT_FN(LiteRtGetRankedTensorType)
                LITERT_FN(LiteRtCreateOptions)
                LITERT_FN(LiteRtDestroyOptions)
                LITERT_FN(LiteRtSetOptionsHardwareAccelerators)
                LITERT_FN(LiteRtCreateOpaqueOptions)
                LITERT_FN(LiteRtAddOpaqueOptions)
                LITERT_FN(LiteRtDestroyOpaqueOptions)
                LITERT_FN(LiteRtCreateCompiledModel)
                LITERT_FN(LiteRtDestroyCompiledModel)
                LITERT_FN(LiteRtGetCompiledModelInputBufferRequirements)
                LITERT_FN(LiteRtGetCompiledModelOutputBufferRequirements)
                LITERT_FN(LiteRtCreateManagedTensorBufferFromRequirements)
                LITERT_FN(LiteRtDestroyTensorBuffer)
                LITERT_FN(LiteRtLockTensorBuffer)
                LITERT_FN(LiteRtUnlockTensorBuffer)
                LITERT_FN(LiteRtRunCompiledModel)
#undef LITERT_FN
                void* handle = nullptr;
                std::string error;
            };

            std::mutex g_api_mutex;
            Api* g_api = nullptr;

            Api* GetApi(std::string* error) {
                std::lock_guard<std::mutex> lock(g_api_mutex);
                if (g_api) {
                    if (!g_api->handle && error) *error = g_api->error;
                    return g_api->handle ? g_api : nullptr;
                }
                g_api = new Api();
                g_api->handle = dlopen("libLiteRt.so", RTLD_NOW | RTLD_LOCAL);
                if (!g_api->handle) {
                    const char* e = dlerror();
                    g_api->error = std::string("dlopen libLiteRt.so: ") + (e ? e : "?");
                } else {
                    bool ok = true;
#define LITERT_SYM(name) \
                    g_api->name = reinterpret_cast<decltype(g_api->name)>(dlsym(g_api->handle, #name)); \
                    if (!g_api->name) { ok = false; g_api->error = "missing symbol " #name; }
                    LITERT_SYM(LiteRtCreateEnvironment)
                    LITERT_SYM(LiteRtDestroyEnvironment)
                    LITERT_SYM(LiteRtCreateModelFromFile)
                    LITERT_SYM(LiteRtDestroyModel)
                    LITERT_SYM(LiteRtGetModelSignature)
                    LITERT_SYM(LiteRtGetNumSignatureInputs)
                    LITERT_SYM(LiteRtGetNumSignatureOutputs)
                    LITERT_SYM(LiteRtGetSignatureInputTensorByIndex)
                    LITERT_SYM(LiteRtGetSignatureOutputTensorByIndex)
                    LITERT_SYM(LiteRtGetRankedTensorType)
                    LITERT_SYM(LiteRtCreateOptions)
                    LITERT_SYM(LiteRtDestroyOptions)
                    LITERT_SYM(LiteRtSetOptionsHardwareAccelerators)
                    LITERT_SYM(LiteRtCreateOpaqueOptions)
                    LITERT_SYM(LiteRtAddOpaqueOptions)
                    LITERT_SYM(LiteRtDestroyOpaqueOptions)
                    LITERT_SYM(LiteRtCreateCompiledModel)
                    LITERT_SYM(LiteRtDestroyCompiledModel)
                    LITERT_SYM(LiteRtGetCompiledModelInputBufferRequirements)
                    LITERT_SYM(LiteRtGetCompiledModelOutputBufferRequirements)
                    LITERT_SYM(LiteRtCreateManagedTensorBufferFromRequirements)
                    LITERT_SYM(LiteRtDestroyTensorBuffer)
                    LITERT_SYM(LiteRtLockTensorBuffer)
                    LITERT_SYM(LiteRtUnlockTensorBuffer)
                    LITERT_SYM(LiteRtRunCompiledModel)
#undef LITERT_SYM
                    if (!ok) {
                        dlclose(g_api->handle);
                        g_api->handle = nullptr;
                    } else {
                        AI_LOG("LiteRT runtime loaded");
                    }
                }
                if (!g_api->handle && error) *error = g_api->error;
                return g_api->handle ? g_api : nullptr;
            }

            // Payload of an opaque options entry: LiteRT encodes them as "key = value\n" lines
            // (litert/core/litert_options_encoder.h); identifiers from litert/c/options/*.cc.
            // Payload format and identifiers checked against LiteRT v2.4.1: litert/c/options/
            // litert_gpu_options.cc ("gpu_options", key "precision", LiteRtDelegatePrecision 1 FP16 /
            // 2 FP32, read by runtime/accelerators/gpu/ml_drift_delegate_create.cc through
            // LrtCreateGpuOptionsFromToml) and litert_cpu_options.cc ("cpu_options", "num_threads").
            // On the S20 FE FP16 runs DA V2 Small 518x294 in 100 ms and FP32 in 219 ms, so the
            // precision is applied (tools/ml/README.md).
            LiteRtOpaqueOptions MakeOpaque(Api* api, const char* identifier, const std::string& toml) {
                char* payload = (char*)malloc(toml.size() + 1);
                memcpy(payload, toml.c_str(), toml.size() + 1);
                LiteRtOpaqueOptions opaque = nullptr;
                if (api->LiteRtCreateOpaqueOptions(identifier, payload, [](void* p) { free(p); }, &opaque) !=
                    kLiteRtStatusOk) {
                    free(payload);
                    return nullptr;
                }
                return opaque;
            }

            double NowMs() {
                struct timespec t;
                clock_gettime(CLOCK_MONOTONIC, &t);
                return t.tv_sec * 1e3 + t.tv_nsec * 1e-6;
            }
        }

        bool LiteRtAvailable(std::string* error) {
            return GetApi(error) != nullptr;
        }

        std::unique_ptr<Model> Model::Load(const std::string& path, Accelerator accelerator,
                                                       Precision precision, int cpu_threads,
                                                       std::string* error) {
            Api* api = GetApi(error);
            if (!api) return nullptr;
            auto fail = [&](const std::string& what, int status) {
                if (error) *error = what + " failed (" + std::to_string(status) + ")";
                return std::unique_ptr<Model>();
            };
            std::unique_ptr<Model> out(new Model());
            LiteRtStatus s = api->LiteRtCreateEnvironment(0, nullptr, (LiteRtEnvironment*)&out->env_);
            if (s != kLiteRtStatusOk) return fail("LiteRtCreateEnvironment", s);
            s = api->LiteRtCreateModelFromFile((LiteRtEnvironment)out->env_, path.c_str(), (::LiteRtModel*)&out->model_);
            if (s != kLiteRtStatusOk) return fail("LiteRtCreateModelFromFile " + path, s);

            LiteRtOptions options = nullptr;
            s = api->LiteRtCreateOptions(&options);
            if (s != kLiteRtStatusOk) return fail("LiteRtCreateOptions", s);
            api->LiteRtSetOptionsHardwareAccelerators(options, accelerator == Accelerator::GPU ?
                    (kLiteRtHwAcceleratorGpu | kLiteRtHwAcceleratorCpu) : kLiteRtHwAcceleratorCpu);
            std::string applied = accelerator == Accelerator::GPU ? "GPU (CPU for unsupported ops)" : "CPU";
            auto add = [&](const char* identifier, const std::string& toml) {
                LiteRtOpaqueOptions opaque = MakeOpaque(api, identifier, toml);
                if (!opaque) {
                    applied += std::string(", ") + identifier + " NOT set";
                    return;
                }
                if (api->LiteRtAddOpaqueOptions(options, opaque) != kLiteRtStatusOk) {
                    api->LiteRtDestroyOpaqueOptions(opaque);   // not owned by options then
                    applied += std::string(", ") + identifier + " NOT added";
                    return;
                }
                std::string line = toml;
                while (!line.empty() && line.back() == '\n') line.pop_back();
                applied += std::string(", ") + identifier + " {" + line + "}";
            };
            if (accelerator == Accelerator::GPU && precision != Precision::DEFAULT) {
                // LiteRtDelegatePrecision: 1 FP16, 2 FP32
                add("gpu_options", std::string("precision = ") + (precision == Precision::FP16 ? "1" : "2") + "\n");
            }
            if (cpu_threads > 0)
                add("cpu_options", "num_threads = " + std::to_string(cpu_threads) + "\n");
            AI_LOG("LiteRT options: %s (the backend LiteRT picks is logged under tag tflite: "
                   "\"Replacing N out of N node(s) with delegate (LITERT_CL|LITERT_OPENGL)\")", applied.c_str());
            s = api->LiteRtCreateCompiledModel((LiteRtEnvironment)out->env_, (::LiteRtModel)out->model_, options,
                                              (LiteRtCompiledModel*)&out->compiled_);
            api->LiteRtDestroyOptions(options);
            if (s != kLiteRtStatusOk) return fail("LiteRtCreateCompiledModel", s);

            LiteRtSignature signature = nullptr;
            s = api->LiteRtGetModelSignature((::LiteRtModel)out->model_, 0, &signature);
            if (s != kLiteRtStatusOk) return fail("LiteRtGetModelSignature", s);
            LiteRtParamIndex num_in = 0, num_out = 0;
            api->LiteRtGetNumSignatureInputs(signature, &num_in);
            api->LiteRtGetNumSignatureOutputs(signature, &num_out);
            for (int pass = 0; pass < 2; pass++) {
                LiteRtParamIndex count = pass == 0 ? num_in : num_out;
                std::vector<Tensor>& list = pass == 0 ? out->inputs_ : out->outputs_;
                for (LiteRtParamIndex i = 0; i < count; i++) {
                    LiteRtTensor tensor = nullptr;
                    s = pass == 0 ? api->LiteRtGetSignatureInputTensorByIndex(signature, i, &tensor)
                                  : api->LiteRtGetSignatureOutputTensorByIndex(signature, i, &tensor);
                    if (s != kLiteRtStatusOk) return fail("signature tensor", s);
                    LiteRtRankedTensorType type;
                    s = api->LiteRtGetRankedTensorType(tensor, &type);
                    if (s != kLiteRtStatusOk) return fail("LiteRtGetRankedTensorType", s);
                    if (type.element_type != kLiteRtElementTypeFloat32) return fail("tensor type not float32", type.element_type);
                    Tensor t;
                    for (unsigned r = 0; r < type.layout.rank; r++) t.shape.dims.push_back(type.layout.dimensions[r]);
                    LiteRtTensorBufferRequirements req = nullptr;
                    s = pass == 0 ? api->LiteRtGetCompiledModelInputBufferRequirements((LiteRtCompiledModel)out->compiled_, 0, i, &req)
                                  : api->LiteRtGetCompiledModelOutputBufferRequirements((LiteRtCompiledModel)out->compiled_, 0, i, &req);
                    if (s != kLiteRtStatusOk) return fail("buffer requirements", s);
                    LiteRtTensorBuffer buffer = nullptr;
                    s = api->LiteRtCreateManagedTensorBufferFromRequirements((LiteRtEnvironment)out->env_, &type, req, &buffer);
                    if (s != kLiteRtStatusOk) return fail("LiteRtCreateManagedTensorBufferFromRequirements", s);
                    t.buffer = buffer;
                    t.data = new float[t.shape.Elements()]();
                    list.push_back(t);
                }
            }
            return out;
        }

        bool Model::Run(std::string* error, double* ms) {
            Api* api = GetApi(error);
            if (!api) return false;
            double t0 = NowMs();
            for (Tensor& t : inputs_) {
                void* host = nullptr;
                LiteRtStatus s = api->LiteRtLockTensorBuffer((LiteRtTensorBuffer)t.buffer, &host,
                                                             kLiteRtTensorBufferLockModeWrite);
                if (s != kLiteRtStatusOk || !host) {
                    if (error) *error = "lock input (" + std::to_string(s) + ")";
                    return false;
                }
                memcpy(host, t.data, t.shape.Elements() * sizeof(float));
                api->LiteRtUnlockTensorBuffer((LiteRtTensorBuffer)t.buffer);
            }
            std::vector<LiteRtTensorBuffer> in, out;
            for (Tensor& t : inputs_) in.push_back((LiteRtTensorBuffer)t.buffer);
            for (Tensor& t : outputs_) out.push_back((LiteRtTensorBuffer)t.buffer);
            LiteRtStatus s = api->LiteRtRunCompiledModel((LiteRtCompiledModel)compiled_, 0, in.size(), in.data(),
                                                         out.size(), out.data());
            if (s != kLiteRtStatusOk) {
                if (error) *error = "LiteRtRunCompiledModel (" + std::to_string(s) + ")";
                return false;
            }
            for (Tensor& t : outputs_) {
                void* host = nullptr;
                s = api->LiteRtLockTensorBuffer((LiteRtTensorBuffer)t.buffer, &host, kLiteRtTensorBufferLockModeRead);
                if (s != kLiteRtStatusOk || !host) {
                    if (error) *error = "lock output (" + std::to_string(s) + ")";
                    return false;
                }
                memcpy(t.data, host, t.shape.Elements() * sizeof(float));
                api->LiteRtUnlockTensorBuffer((LiteRtTensorBuffer)t.buffer);
            }
            if (ms) *ms = NowMs() - t0;
            return true;
        }

        Model::~Model() {
            Api* api = GetApi(nullptr);
            if (!api) return;
            for (std::vector<Tensor>* list : {&inputs_, &outputs_}) {
                for (Tensor& t : *list) {
                    if (t.buffer) api->LiteRtDestroyTensorBuffer((LiteRtTensorBuffer)t.buffer);
                    delete[] t.data;
                }
            }
            if (compiled_) api->LiteRtDestroyCompiledModel((LiteRtCompiledModel)compiled_);
            if (model_) api->LiteRtDestroyModel((::LiteRtModel)model_);
            if (env_) api->LiteRtDestroyEnvironment((LiteRtEnvironment)env_);
        }
    }
}
