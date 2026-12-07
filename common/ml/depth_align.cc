#include <ml/depth_align.h>

#include <algorithm>
#include <cmath>

namespace oc {
    namespace ml {

        // a sample is an inlier when the fitted depth is within 5 % of ARCore's
        const float kInlierError = 0.05f;

        namespace {
            const int kMinSamples = 300;        // confident ARCore pixels needed to fit a frame
            const float kMinInlierShare = 0.5f; // share of samples within kInlierError
            const float kMaxMedianError = 0.06f;
            const float kHuberDelta = 0.05f;    // relative residual where Huber turns linear
            const int kIterations = 10;

            float Median(std::vector<float> v) {
                if (v.empty()) return 1;
                std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
                return v[v.size() / 2];
            }
        }

        float DepthFit::Metric(DepthKind kind, float r, float prompt_min, float prompt_max) const {
            switch (kind) {
                case DepthKind::DISPARITY: {
                    float inv = scale * r + shift;
                    return inv > 1e-4f ? 1.0f / inv : -1.0f;
                }
                case DepthKind::DEPTH:
                    return scale * r + shift;
                case DepthKind::METRIC_PROMPT:
                    return scale * (r * (prompt_max - prompt_min) + prompt_min) + shift;
            }
            return -1;
        }

        DepthFit FitDepth(DepthKind kind, const std::vector<AlignSample>& samples,
                          float prompt_min, float prompt_max, bool refine) {
            DepthFit fit;
            fit.samples = (int)samples.size();
            if ((int)samples.size() < kMinSamples)
                return fit;
            const bool fitting = (kind != DepthKind::METRIC_PROMPT) || refine;
            if (fitting) {
                // model value a and target t of the affine model t = s * a + b
                std::vector<float> a, t, w;
                a.reserve(samples.size()); t.reserve(samples.size()); w.reserve(samples.size());
                for (const AlignSample& s : samples) {
                    // a NaN/Inf from the model would poison every sum: leave such samples out
                    if (!std::isfinite(s.r) || !std::isfinite(s.z) || s.z <= 0) continue;
                    a.push_back(kind == DepthKind::METRIC_PROMPT ? s.r * (prompt_max - prompt_min) + prompt_min : s.r);
                    t.push_back(kind == DepthKind::DISPARITY ? 1.0f / s.z : s.z);
                    w.push_back(s.weight);
                }
                if ((int)a.size() < kMinSamples)
                    return fit;
                double sc = 1, sh = 0;
                std::vector<float> robust(a.size(), 1.0f);
                for (int it = 0; it < kIterations; it++) {
                    // weighted normal equations of [a 1] [s b]^T = t
                    double saa = 0, sa = 0, s1 = 0, sat = 0, st = 0;
                    for (size_t i = 0; i < a.size(); i++) {
                        double ww = (double)w[i] * robust[i];
                        saa += ww * a[i] * a[i];
                        sa += ww * a[i];
                        s1 += ww;
                        sat += ww * a[i] * t[i];
                        st += ww * t[i];
                    }
                    double det = saa * s1 - sa * sa;
                    if (std::fabs(det) < 1e-12 || s1 <= 0)
                        return fit;
                    sc = (sat * s1 - sa * st) / det;
                    sh = (saa * st - sa * sat) / det;
                    if (!std::isfinite(sc) || !std::isfinite(sh))
                        return fit;
                    for (size_t i = 0; i < a.size(); i++) {
                        double r = std::fabs((sc * a[i] + sh - t[i]) / std::max(1e-6f, std::fabs(t[i])));
                        robust[i] = r <= kHuberDelta ? 1.0f : (float)(kHuberDelta / r);
                    }
                }
                if (kind == DepthKind::DISPARITY && sc <= 0)
                    return fit;   // inverted depth: not a usable fit
                fit.scale = (float)sc;
                fit.shift = (float)sh;
            }
            std::vector<float> err;
            err.reserve(samples.size());
            int inliers = 0;
            for (const AlignSample& s : samples) {
                float zp = fit.Metric(kind, s.r, prompt_min, prompt_max);
                float e = (zp > 0 && std::isfinite(zp) && s.z > 0) ? std::fabs(zp - s.z) / s.z : 1.0f;
                err.push_back(e);
                if (e < kInlierError) inliers++;
            }
            fit.inliers = inliers;
            fit.median_error = Median(err);
            fit.ok = true;
            return fit;
        }

        bool FitAcceptable(const DepthFit& fit) {
            return fit.ok && (fit.samples >= kMinSamples) &&
                   (fit.inliers >= kMinInlierShare * fit.samples) && (fit.median_error <= kMaxMedianError);
        }
    }
}
