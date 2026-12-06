#ifndef ML_LITERT_RUNTIME_H
#define ML_LITERT_RUNTIME_H

#include <memory>
#include <string>
#include <vector>

// Minimal wrapper around the LiteRT 2.x C API (CompiledModel) of libLiteRt.so.
//
// libLiteRt.so (Maven com.google.ai.edge.litert:litert) and its GPU accelerator
// libLiteRtClGlAccelerator.so (litert-gpu) are opened with dlopen() the first time a model is
// loaded, never at start-up: lib3dscanner does not link against them, so with AI depth off no ML
// library is loaded and nothing runs. Not thread-safe: one model is used by one thread at a time.
namespace oc {
    namespace ml {

        enum class Accelerator { CPU, GPU };

        // GPU arithmetic: FP16 (fast), FP32 (exact), or the accelerator's default (FP16 on most GPUs).
        enum class Precision { DEFAULT, FP16, FP32 };

        struct TensorShape {
            std::vector<int> dims;
            size_t Elements() const {
                size_t n = 1;
                for (int d : dims) n *= (size_t)(d > 0 ? d : 1);
                return n;
            }
        };

        class Model {
        public:
            // Loads the runtime (if needed), the .tflite file and compiles it for the accelerator.
            // cpu_threads <= 0 keeps LiteRT's default. Returns nullptr and sets error on failure.
            static std::unique_ptr<Model> Load(const std::string& path, Accelerator accelerator,
                                                     Precision precision, int cpu_threads,
                                                     std::string* error);
            ~Model();

            int NumInputs() const { return (int)inputs_.size(); }
            int NumOutputs() const { return (int)outputs_.size(); }
            const TensorShape& InputShape(int i) const { return inputs_[i].shape; }
            const TensorShape& OutputShape(int i) const { return outputs_[i].shape; }

            // float32 host memory of the input / output tensors (row-major, as in the model)
            float* Input(int i) { return inputs_[i].data; }
            const float* Output(int i) const { return outputs_[i].data; }

            // Runs one inference; ms (optional) gets the wall time of the call.
            bool Run(std::string* error, double* ms = nullptr);

        private:
            struct Tensor {
                TensorShape shape;
                float* data = nullptr;
                void* buffer = nullptr;   // LiteRtTensorBuffer
            };
            Model() = default;
            void* env_ = nullptr;         // LiteRtEnvironment
            void* model_ = nullptr;       // LiteRtModel (C handle)
            void* compiled_ = nullptr;    // LiteRtCompiledModel
            std::vector<Tensor> inputs_, outputs_;
        };

        // True when libLiteRt.so could be opened (opens it if needed); error explains why not.
        bool LiteRtAvailable(std::string* error);
    }
}

#endif
