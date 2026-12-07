#include <ml/depth_model.h>

#include <algorithm>
#include <cmath>

namespace oc {
    namespace ml {

        namespace {
            // Separable resampling weights with a tent filter whose support grows with the
            // reduction factor (Pillow's BILINEAR resize, which tools/ml/eval.py uses).
            struct Taps {
                std::vector<int> first, count;
                std::vector<float> weights;   // count[i] weights per output pixel, packed
                int max_count = 0;
            };

            Taps MakeTaps(int in, int out) {
                Taps t;
                const float scale = in / (float)out;
                const float support = std::max(1.0f, scale);
                const int span = (int)std::ceil(support) * 2 + 1;
                t.max_count = span;
                t.first.resize(out);
                t.count.resize(out);
                t.weights.assign((size_t)out * span, 0.0f);
                for (int o = 0; o < out; o++) {
                    const float centre = (o + 0.5f) * scale;
                    int lo = std::max(0, (int)std::floor(centre - support));
                    int hi = std::min(in, (int)std::ceil(centre + support));
                    float sum = 0;
                    int n = 0;
                    for (int i = lo; i < hi && n < span; i++, n++) {
                        float x = std::fabs((i + 0.5f - centre) / support);
                        float w = x < 1.0f ? 1.0f - x : 0.0f;
                        t.weights[(size_t)o * span + n] = w;
                        sum += w;
                    }
                    if (sum > 0)
                        for (int k = 0; k < n; k++) t.weights[(size_t)o * span + k] /= sum;
                    t.first[o] = lo;
                    t.count[o] = n;
                }
                return t;
            }
        }

        void PrepareImage(const unsigned char* rgba, int w, int h, bool bottom_up, int ow, int oh, float* nchw) {
            static const float kMean[3] = {0.485f, 0.456f, 0.406f};
            static const float kStd[3] = {0.229f, 0.224f, 0.225f};
            Taps tx = MakeTaps(w, ow), ty = MakeTaps(h, oh);
            // horizontal pass: h rows x ow columns x 3 channels
            std::vector<float> rows((size_t)h * ow * 3);
            for (int y = 0; y < h; y++) {
                const unsigned char* src = rgba + (size_t)(bottom_up ? h - 1 - y : y) * w * 4;
                float* dst = &rows[(size_t)y * ow * 3];
                for (int x = 0; x < ow; x++) {
                    const float* wt = &tx.weights[(size_t)x * tx.max_count];
                    const unsigned char* p = src + tx.first[x] * 4;
                    float r = 0, g = 0, b = 0;
                    for (int k = 0; k < tx.count[x]; k++, p += 4) {
                        r += wt[k] * p[0];
                        g += wt[k] * p[1];
                        b += wt[k] * p[2];
                    }
                    dst[x * 3 + 0] = r;
                    dst[x * 3 + 1] = g;
                    dst[x * 3 + 2] = b;
                }
            }
            // vertical pass and normalisation into NCHW
            const size_t plane = (size_t)ow * oh;
            for (int y = 0; y < oh; y++) {
                const float* wt = &ty.weights[(size_t)y * ty.max_count];
                for (int x = 0; x < ow; x++) {
                    float c[3] = {0, 0, 0};
                    for (int k = 0; k < ty.count[y]; k++) {
                        const float* p = &rows[((size_t)(ty.first[y] + k) * ow + x) * 3];
                        c[0] += wt[k] * p[0];
                        c[1] += wt[k] * p[1];
                        c[2] += wt[k] * p[2];
                    }
                    for (int ch = 0; ch < 3; ch++) {
                        float v = std::min(255.0f, std::max(0.0f, c[ch]));
                        nchw[ch * plane + (size_t)y * ow + x] = (v / 255.0f - kMean[ch]) / kStd[ch];
                    }
                }
            }
        }

        std::unique_ptr<DepthEstimator> DepthEstimator::Load(const DepthModelSpec& spec, std::string* error) {
            std::unique_ptr<DepthEstimator> out(new DepthEstimator());
            out->spec_ = spec;
            out->model_ = Model::Load(spec.path, Accelerator::GPU, spec.precision, 0, error);
            if (!out->model_) {
                // no usable GPU (or the accelerator failed): the CPU is several times slower but works
                std::string gpu_error = error ? *error : "";
                out->model_ = Model::Load(spec.path, Accelerator::CPU, Precision::DEFAULT, 4, error);
                if (!out->model_) {
                    if (error) *error = "GPU: " + gpu_error + "; CPU: " + *error;
                    return nullptr;
                }
            }
            // the file must have exactly the layout of the spec (a wrong file pushed by hand is
            // refused with its actual shapes in the error, never run with mismatched buffers)
            const Model& m = *out->model_;
            const int inputs = spec.kind == DepthKind::METRIC_PROMPT ? 2 : 1;
            auto shape = [](const TensorShape& s) {
                std::string t = "[";
                for (size_t i = 0; i < s.dims.size(); i++) t += (i ? "," : "") + std::to_string(s.dims[i]);
                return t + "]";
            };
            const std::vector<int> want_in = {1, 3, spec.height, spec.width};
            const std::vector<int> want_out3 = {1, spec.height, spec.width};
            const std::vector<int> want_out4 = {1, 1, spec.height, spec.width};
            const std::vector<int> want_prompt = {1, 1, spec.prompt_height, spec.prompt_width};
            bool ok = (m.NumInputs() == inputs) && (m.NumOutputs() >= 1) && (m.InputShape(0).dims == want_in) &&
                      ((m.OutputShape(0).dims == want_out3) || (m.OutputShape(0).dims == want_out4));
            if (ok && inputs == 2)
                ok = m.InputShape(1).dims == want_prompt;
            if (!ok) {
                std::string got = std::to_string(m.NumInputs()) + " inputs";
                for (int i = 0; i < m.NumInputs(); i++) got += " " + shape(m.InputShape(i));
                got += ", output " + (m.NumOutputs() > 0 ? shape(m.OutputShape(0)) : std::string("none"));
                if (error) *error = "the model file does not match " + spec.name + " " + spec.version +
                                    " (expected input [1,3," + std::to_string(spec.height) + "," +
                                    std::to_string(spec.width) + "]; the file has " + got + ")";
                return nullptr;
            }
            return out;
        }

        bool DepthEstimator::Run(const unsigned char* rgba, int w, int h, bool bottom_up, const float* prompt,
                                 std::vector<float>& out, std::string* error, double* ms) {
            PrepareImage(rgba, w, h, bottom_up, spec_.width, spec_.height, model_->Input(0));
            if (spec_.kind == DepthKind::METRIC_PROMPT) {
                if (!prompt) {
                    if (error) *error = "prompt missing";
                    return false;
                }
                std::copy(prompt, prompt + (size_t)spec_.prompt_width * spec_.prompt_height, model_->Input(1));
            }
            if (!model_->Run(error, ms))
                return false;
            const float* o = model_->Output(0);
            out.assign(o, o + (size_t)spec_.width * spec_.height);
            return true;
        }
    }
}
