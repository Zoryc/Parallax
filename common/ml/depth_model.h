#ifndef ML_DEPTH_MODEL_H
#define ML_DEPTH_MODEL_H

#include <memory>
#include <string>
#include <vector>
#include <ml/litert_runtime.h>

namespace oc {
    namespace ml {

        // What a model's output means. The alignment (depth_align.h) depends on it.
        enum class DepthKind {
            DISPARITY,      // relative inverse depth: 1/z = s * out + t   (Depth Anything V2)
            DEPTH,          // relative depth:          z = s * out + t    (Depth Anything 3)
            METRIC_PROMPT   // 0..1 in the prompt's min/max metric range    (Prompt Depth Anything)
        };

        // One model file and how to use it; the Java side keeps the same fields with the download
        // metadata (ml/ModelInfo.java), so the model can be switched without code changes.
        struct DepthModelSpec {
            std::string name;          // e.g. "depth-anything-v2-small"
            std::string version;       // e.g. "518x294-fp32-1"
            std::string path;          // the .tflite file
            DepthKind kind = DepthKind::DISPARITY;
            int width = 0, height = 0;                 // image input (portrait, NCHW, ImageNet-normalised)
            int prompt_width = 0, prompt_height = 0;   // METRIC_PROMPT only
            Precision precision = Precision::FP16;
        };

        // Runs one depth model on a colour frame. Not thread-safe; create and use on one thread.
        class DepthEstimator {
        public:
            static std::unique_ptr<DepthEstimator> Load(const DepthModelSpec& spec, std::string* error);

            // rgba: w x h pixels, top row first (bottom row first with bottom_up, as Image loads
            // JPEGs). prompt (METRIC_PROMPT): prompt_height x prompt_width
            // values already normalised to 0..1. out gets height x width values of the model output.
            bool Run(const unsigned char* rgba, int w, int h, bool bottom_up, const float* prompt,
                     std::vector<float>& out, std::string* error, double* ms = nullptr);

            const DepthModelSpec& Spec() const { return spec_; }

        private:
            DepthModelSpec spec_;
            std::unique_ptr<Model> model_;
        };

        // Resize (tent filter, Pillow's BILINEAR) of an RGBA image to the model input: NCHW float,
        // RGB / 255, ImageNet mean and standard deviation, top row first.
        void PrepareImage(const unsigned char* rgba, int w, int h, bool bottom_up, int ow, int oh, float* nchw);
    }
}

#endif
