#ifndef ML_AI_REBUILD_H
#define ML_AI_REBUILD_H

#include <atomic>
#include <string>
#include <ml/depth_model.h>

namespace oc {
    class Reconstruction;

    namespace ml {

        struct AiRebuildOptions {
            DepthModelSpec model;
            float min_depth = 0.3f;     // AI points closer or farther than this are not used (m)
            float max_depth = 4.0f;
            float weight = 0.3f;        // Tango3DR confidence of AI points; ARCore's are 0.5 (filled) to 1
            int neighbours = 2;         // frames before and after whose ARCore points stabilise a fit
            int grid_w = 90, grid_h = 160;   // AI samples per frame (the 160 x 90 raw depth grid, portrait)
        };

        struct AiRebuildStats {
            int frames = 0, fitted = 0, rejected_fit = 0, failed = 0;
            long long ai_points = 0, arcore_points = 0;
            double inference_ms = 0, total_s = 0;
        };

        // Post-scan "Enhance with AI depth": rebuilds r->scan from the scan's dataset like
        // Reconstruction::Undo(false, false), with AI depth filling the gaps of ARCore's depth.
        // For every dataset frame: run the model on <n>.jpg; fit its output to the frame's
        // confident ARCore points (and those of `neighbours` frames on each side, transformed
        // into this frame); if the fit is good, add AI points where ARCore had no confident depth;
        // fuse ARCore + AI points with the frame's pose into a fresh Tango3DR context. The dataset
        // is not changed. Progress goes to the event line ("AIDEPTH i/n"). Returns false (error set)
        // on failure or when cancel becomes true; the caller then keeps the ARCore-only model.
        bool AiRebuild(Reconstruction* r, const AiRebuildOptions& options, std::atomic<bool>* cancel,
                       AiRebuildStats* stats, std::string* error);
    }
}

#endif
