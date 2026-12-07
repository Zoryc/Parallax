#ifndef ML_DEPTH_ALIGN_H
#define ML_DEPTH_ALIGN_H

#include <vector>
#include <ml/depth_model.h>

namespace oc {
    namespace ml {

        // One metric depth sample (from ARCore) at a model-output position.
        struct AlignSample {
            float r;        // model output at the sample (bilinear)
            float z;        // metric depth along the optical axis, m
            float weight;   // 1 for the frame's own confident pixels, less for neighbouring frames
        };

        // Scale/shift that maps the model output to metric depth.
        struct DepthFit {
            bool ok = false;
            float scale = 1, shift = 0;
            int samples = 0, inliers = 0;     // inliers: relative error < kInlierError
            float median_error = 1;           // median relative depth error over all samples
            float Metric(DepthKind kind, float r, float prompt_min, float prompt_max) const;
        };

        // Robust least squares in the space the model is affine in (inverse depth for DISPARITY,
        // depth for DEPTH): iteratively re-weighted with Huber weights on the relative residual.
        // METRIC_PROMPT outputs are metric already; the fit then only measures the agreement
        // (scale 1, shift 0 in prompt units) unless refine is set.
        DepthFit FitDepth(DepthKind kind, const std::vector<AlignSample>& samples,
                          float prompt_min, float prompt_max, bool refine);

        // Acceptance of a fit (thresholds in depth_align.cc).
        bool FitAcceptable(const DepthFit& fit);

        extern const float kInlierError;
    }
}

#endif
