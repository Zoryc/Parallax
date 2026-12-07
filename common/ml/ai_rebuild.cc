#include <ml/ai_rebuild.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>  // thread/reconstr.h -> editor/selector.h needs it
#include <memory>
#include <sstream>
#include <unordered_map>
#include <time.h>
#include <android/log.h>

#include <data/image.h>
#include <ml/depth_align.h>
#include <thread/errors.h>
#include <thread/reconstr.h>

// adb logcat -s 3DScanAI
#define AI_LOG(...) __android_log_print(ANDROID_LOG_INFO, "3DScanAI", __VA_ARGS__)

namespace oc {
    namespace ml {

        namespace {

            // <n>.pcl points with this weight or more are ARCore raw pixels at confidence >= 128
            // (arcore.cc: weight = confidence / 255); hole-filled and wall points have 0.5.
            const float kConfidentWeight = 128.0f / 255.0f - 1e-4f;
            const float kNeighbourWeight = 0.5f;   // fit weight of a neighbouring frame's point
            const float kEdgeJump = 0.08f;         // relative depth step to a grid neighbour = edge
            const int kMaxGapCells = 20;           // AI only within this many cells of ARCore depth
            const float kRangeMargin = 1.3f;       // AI depth within the fit samples' range x/÷ this
            const float kLocalCell = 135.0f;       // local correction cell (px of the 1080 x 1920 frame)
            const size_t kLocalMinSamples = 5;     // ARCore points needed in a cell

            double NowS() {
                struct timespec t;
                clock_gettime(CLOCK_MONOTONIC, &t);
                return t.tv_sec + t.tv_nsec * 1e-9;
            }

            struct Intrinsics {
                float cx = 0, cy = 0, fx = 0, fy = 0;
                bool ok = false;
            };

            // <n>.tms: "timestamp sharpness cx cy fx fy" (texturize.cc); older datasets have
            // the intrinsics only in state.txt. Read through the Dataset (it waits for the
            // queued writes, step 4).
            Intrinsics ReadIntrinsics(Dataset* dataset, int index, const Intrinsics& fallback) {
                Intrinsics k = fallback;
                double v[6] = {0};
                if (dataset->ReadFrameInfo(index, v) >= 6 && v[4] > 0 && v[5] > 0) {
                    k.cx = (float)v[2];
                    k.cy = (float)v[3];
                    k.fx = (float)v[4];
                    k.fy = (float)v[5];
                    k.ok = true;
                }
                return k;
            }

            float Bilinear(const std::vector<float>& img, int w, int h, float x, float y) {
                x = std::min(std::max(x, 0.0f), w - 1.001f);
                y = std::min(std::max(y, 0.0f), h - 1.001f);
                int x0 = (int)x, y0 = (int)y;
                float fx = x - x0, fy = y - y0;
                const float* p = &img[(size_t)y0 * w + x0];
                return p[0] * (1 - fx) * (1 - fy) + p[1] * fx * (1 - fy) + p[w] * (1 - fx) * fy + p[w + 1] * fx * fy;
            }

            // Dense prompt (Prompt Depth Anything) from points: cell mean, then nearest fill.
            bool MakePrompt(const std::vector<glm::vec3>& uvz, int img_w, int img_h, int pw, int ph,
                            std::vector<float>& prompt, float& lo, float& hi) {
                std::vector<double> sum((size_t)pw * ph, 0);
                std::vector<int> cnt((size_t)pw * ph, 0);
                for (const glm::vec3& p : uvz) {
                    int gx = std::min(pw - 1, std::max(0, (int)(p.x / img_w * pw)));
                    int gy = std::min(ph - 1, std::max(0, (int)(p.y / img_h * ph)));
                    sum[(size_t)gy * pw + gx] += p.z;
                    cnt[(size_t)gy * pw + gx]++;
                }
                prompt.assign((size_t)pw * ph, 0.0f);
                std::deque<int> queue;
                std::vector<char> have((size_t)pw * ph, 0);
                for (size_t i = 0; i < cnt.size(); i++) {
                    if (cnt[i] > 0) {
                        prompt[i] = (float)(sum[i] / cnt[i]);
                        have[i] = 1;
                        queue.push_back((int)i);
                    }
                }
                if (queue.empty())
                    return false;
                while (!queue.empty()) {   // nearest fill (breadth first, 4-neighbours)
                    int i = queue.front();
                    queue.pop_front();
                    int x = i % pw, y = i / pw;
                    const int nb[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
                    for (auto& d : nb) {
                        int nx = x + d[0], ny = y + d[1];
                        if (nx < 0 || ny < 0 || nx >= pw || ny >= ph) continue;
                        int j = ny * pw + nx;
                        if (have[j]) continue;
                        have[j] = 1;
                        prompt[j] = prompt[i];
                        queue.push_back(j);
                    }
                }
                lo = *std::min_element(prompt.begin(), prompt.end());
                hi = *std::max_element(prompt.begin(), prompt.end());
                if (hi - lo < 1e-3f) hi = lo + 1e-3f;
                for (float& v : prompt) v = (v - lo) / (hi - lo);
                return true;
            }

            // Local correction of the globally fitted AI depth (tools/ml/eval.py --local): the median
            // log(ARCore / AI) depth ratio per cell of a coarse grid, empty cells from the nearest
            // filled cell, bilinear between cell centres. On the desk dataset it cut the hold-out
            // error in 540 x 640 px gaps from 3.3 % to 2.3 % (median; docs/TESTING.md).
            class LocalCorrection {
            public:
                LocalCorrection(int img_w, int img_h, float cell) : cell_(cell) {
                    gw_ = std::max(1, (int)std::ceil(img_w / cell));
                    gh_ = std::max(1, (int)std::ceil(img_h / cell));
                    values_.resize((size_t)gw_ * gh_);
                }

                void Add(float u, float v, float log_ratio) {
                    int x = std::min(gw_ - 1, std::max(0, (int)(u / cell_)));
                    int y = std::min(gh_ - 1, std::max(0, (int)(v / cell_)));
                    values_[(size_t)y * gw_ + x].push_back(log_ratio);
                }

                // medians and nearest fill; false if no cell has enough samples
                bool Build(size_t min_samples) {
                    grid_.assign(values_.size(), 0.0f);
                    std::vector<char> have(values_.size(), 0);
                    std::deque<int> queue;
                    for (size_t i = 0; i < values_.size(); i++) {
                        std::vector<float>& v = values_[i];
                        if (v.size() < min_samples) continue;
                        std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
                        grid_[i] = v[v.size() / 2];
                        have[i] = 1;
                        queue.push_back((int)i);
                    }
                    if (queue.empty()) return false;
                    while (!queue.empty()) {
                        int i = queue.front();
                        queue.pop_front();
                        int x = i % gw_, y = i / gw_;
                        const int nb[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
                        for (auto& d : nb) {
                            int nx = x + d[0], ny = y + d[1];
                            if (nx < 0 || ny < 0 || nx >= gw_ || ny >= gh_) continue;
                            int j = ny * gw_ + nx;
                            if (have[j]) continue;
                            have[j] = 1;
                            grid_[j] = grid_[i];
                            queue.push_back(j);
                        }
                    }
                    return true;
                }

                float Factor(float u, float v) const {
                    float fx = std::min(std::max(u / cell_ - 0.5f, 0.0f), gw_ - 1.001f);
                    float fy = std::min(std::max(v / cell_ - 0.5f, 0.0f), gh_ - 1.001f);
                    int x0 = std::min((int)fx, std::max(0, gw_ - 2)), y0 = std::min((int)fy, std::max(0, gh_ - 2));
                    int x1 = std::min(x0 + 1, gw_ - 1), y1 = std::min(y0 + 1, gh_ - 1);
                    float tx = fx - x0, ty = fy - y0;
                    float c = grid_[(size_t)y0 * gw_ + x0] * (1 - tx) * (1 - ty) + grid_[(size_t)y0 * gw_ + x1] * tx * (1 - ty) +
                              grid_[(size_t)y1 * gw_ + x0] * (1 - tx) * ty + grid_[(size_t)y1 * gw_ + x1] * tx * ty;
                    return std::exp(c);
                }

            private:
                float cell_;
                int gw_ = 1, gh_ = 1;
                std::vector<std::vector<float> > values_;
                std::vector<float> grid_;
            };

            // Breadth-first distance (in cells) to the nearest marked cell.
            std::vector<int> CellDistance(const std::vector<char>& marked, int gw, int gh) {
                std::vector<int> dist(marked.size(), INT32_MAX);
                std::deque<int> queue;
                for (size_t i = 0; i < marked.size(); i++)
                    if (marked[i]) { dist[i] = 0; queue.push_back((int)i); }
                while (!queue.empty()) {
                    int i = queue.front();
                    queue.pop_front();
                    int x = i % gw, y = i / gw;
                    const int nb[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
                    for (auto& d : nb) {
                        int nx = x + d[0], ny = y + d[1];
                        if (nx < 0 || ny < 0 || nx >= gw || ny >= gh) continue;
                        int j = ny * gw + nx;
                        if (dist[j] != INT32_MAX) continue;
                        dist[j] = dist[i] + 1;
                        queue.push_back(j);
                    }
                }
                return dist;
            }
        }

        bool AiRebuild(Reconstruction* r, const AiRebuildOptions& options, std::atomic<bool>* cancel,
                       AiRebuildStats* stats_out, std::string* error) {
            AiRebuildStats stats;
            const double t_start = NowS();
            std::string load_error;
            if (cancel && cancel->load()) {
                if (error) *error = "cancelled";
                return false;
            }
            AI_LOG("AI depth rebuild: loading %s %s (%s)", options.model.name.c_str(),
                   options.model.version.c_str(), options.model.path.c_str());
            std::unique_ptr<DepthEstimator> estimator = DepthEstimator::Load(options.model, &load_error);
            if (!estimator) {
                if (error) *error = load_error;
                AI_LOG("AI depth rebuild: model not loaded: %s", load_error.c_str());
                return false;
            }
            AI_LOG("AI depth rebuild: model loaded in %.1f s", NowS() - t_start);

            r->binder_.Acquire();
            struct Release {
                Reconstruction* r;
                ~Release() {
                    r->texturize.SetEvent("");
                    r->binder_.Release();
                }
            } release{r};

            Dataset* dataset = r->dataset;
            // every queued dataset write (3dr-writer, step 4) on disk before anything is read:
            // the frame images below are read with Image, not through the Dataset
            dataset->Flush();
            int count = 0, width = 0, height = 0;
            double cx = 0, cy = 0, fx = 0, fy = 0;
            dataset->ReadState(count, width, height, cx, cy, fx, fy);
            if (count <= 0 || width <= 0 || height <= 0) {
                if (error) *error = "empty dataset";
                return false;
            }
            Intrinsics state_k;
            state_k.cx = (float)cx; state_k.cy = (float)cy; state_k.fx = (float)fx; state_k.fy = (float)fy;
            state_k.ok = fx > 0 && fy > 0;

            // poses of all frames; confident ARCore points in world coordinates only for the frames
            // around the current one (a sliding window of 2 * neighbours + 1 frames, so long scans
            // do not hold every frame's points)
            std::vector<glm::mat4> poses(count);
            std::vector<bool> has_pose(count);
            for (int i = 0; i < count; i++) {
                has_pose[i] = dataset->HasPose(i);
                if (has_pose[i])
                    poses[i] = dataset->ReadPose(i)[COLOR_CAMERA];
            }
            std::map<int, std::vector<glm::vec3> > window;
            auto confident_world = [&](int j) -> const std::vector<glm::vec3>& {
                auto it = window.find(j);
                if (it != window.end())
                    return it->second;
                std::vector<glm::vec3>& out = window[j];
                if (!has_pose[j] || !dataset->HasPointCloud(j))
                    return out;   // no pose: its points cannot be placed in the world; no .pcl: none
                Tango3DR_PointCloud pcl = dataset->ReadPointCloud(j);
                for (uint32_t k = 0; k < pcl.num_points; k++) {
                    const float* p = pcl.points[k];
                    if (p[3] >= kConfidentWeight && p[2] > 0.05f) {
                        glm::vec4 v = poses[j] * glm::vec4(p[0], p[1], p[2], 1.0f);
                        out.emplace_back(v / v.w);
                    }
                }
                Tango3DR_PointCloud_destroy(&pcl);
                return out;
            };

            // fresh Tango3DR context, as Reconstruction::Undo does
            {
                std::lock_guard<std::mutex> lock(r->render_mutex_);
                r->scan.ClearContext();
            }
            if (!r->scan.Context()) {
                if (error) *error = "no Tango3DR context";
                return false;
            }
            const int scale = width > 1000 ? 3 : 1;
            Tango3DR_ImageBuffer grey;
            grey.width = (uint32_t)width / scale;
            grey.height = (uint32_t)height / scale;
            grey.stride = (uint32_t)width / scale;
            grey.format = TANGO_3DR_HAL_PIXEL_FORMAT_YCrCb_420_SP;
            std::vector<unsigned char> grey_data((size_t)grey.width * grey.height * 2, 128);
            grey.data = grey_data.data();

            const DepthModelSpec& spec = estimator->Spec();
            const int gw = options.grid_w, gh = options.grid_h;
            std::unordered_map<GridIndex, bool, GridIndexHasher> added;
            std::vector<float> out, prompt;
            for (int i = 0; i < count; i++) {
                if (cancel && cancel->load()) {
                    if (error) *error = "cancelled";
                    AI_LOG("AI depth rebuild: cancelled at frame %d", i);
                    return false;
                }
                std::ostringstream ev;
                ev << "AIDEPTH " << i + 1 << "/" << count;
                r->texturize.SetEvent(ev.str());
                stats.frames++;

                while (!window.empty() && window.begin()->first < i - options.neighbours)
                    window.erase(window.begin());
                // as Reconstruction::Undo (step 4): a frame without its pose would be fused at the
                // origin, and each frame is fused with its own intrinsics
                if (!has_pose[i]) {
                    Errors::Report("AI depth: frame without pose", i);
                    stats.failed++;
                    continue;
                }
                // nor without its point cloud (the process was killed before its .pcl was written):
                // nothing to align the AI depth to, and Undo leaves it out too
                if (!dataset->HasPointCloud(i)) {
                    Errors::Report("AI depth: frame without point cloud", i);
                    stats.failed++;
                    continue;
                }
                r->texturize.SetCalibration(r->scan.Context(), dataset, i, scale);
                Tango3DR_PointCloud pcl = dataset->ReadPointCloud(i);
                const glm::mat4& pose = poses[i];
                const glm::mat4 world2cam = glm::inverse(pose);
                Intrinsics k = ReadIntrinsics(dataset, i, state_k);
                std::vector<glm::vec4> ai_points;

                Image frame(dataset->GetFileName(i, ".jpg"));
                double infer_ms = 0;
                bool ran = false;
                std::string run_error;
                if (k.ok && frame.GetWidth() == width && frame.GetHeight() == height) {
                    // own confident points (u, v, z) and the grid cells they cover
                    std::vector<glm::vec3> own;
                    std::vector<char> covered((size_t)gw * gh, 0);
                    for (uint32_t n = 0; n < pcl.num_points; n++) {
                        const float* p = pcl.points[n];
                        if (p[3] < kConfidentWeight || p[2] <= 0.05f) continue;
                        float u = k.fx * p[0] / p[2] + k.cx, v = k.fy * p[1] / p[2] + k.cy;
                        if (u < 0 || v < 0 || u >= width || v >= height) continue;
                        own.emplace_back(u, v, p[2]);
                        int gx = (int)(u / width * gw), gy = (int)(v / height * gh);
                        for (int dy = -1; dy <= 1; dy++)          // dilated by one cell
                            for (int dx = -1; dx <= 1; dx++) {
                                int x = gx + dx, y = gy + dy;
                                if (x >= 0 && y >= 0 && x < gw && y < gh) covered[(size_t)y * gw + x] = 1;
                            }
                    }
                    float plo = 0, phi = 1;
                    bool prompt_ok = true;
                    if (spec.kind == DepthKind::METRIC_PROMPT)
                        prompt_ok = MakePrompt(own, width, height, spec.prompt_width, spec.prompt_height, prompt, plo, phi);
                    // Image loads JPEGs bottom row first
                    if (prompt_ok)
                        ran = estimator->Run(frame.GetData(), width, height, true,
                                             spec.kind == DepthKind::METRIC_PROMPT ? prompt.data() : nullptr,
                                             out, &run_error, &infer_ms);
                    if (ran) {
                        stats.inference_ms += infer_ms;
                        const float sx = spec.width / (float)width, sy = spec.height / (float)height;
                        auto sample = [&](float u, float v) {
                            return Bilinear(out, spec.width, spec.height, (u + 0.5f) * sx - 0.5f, (v + 0.5f) * sy - 0.5f);
                        };
                        std::vector<AlignSample> samples;
                        std::vector<glm::vec2> sample_uv;
                        samples.reserve(own.size() * 2);
                        float zmin = 1e9f, zmax = 0;
                        for (const glm::vec3& p : own) {
                            samples.push_back({sample(p.x, p.y), p.z, 1.0f});
                            sample_uv.emplace_back(p.x, p.y);
                            zmin = std::min(zmin, p.z);
                            zmax = std::max(zmax, p.z);
                        }
                        // neighbouring frames' confident points seen from this frame: more inliers
                        // and a fit that agrees with the frames around it (temporal smoothing)
                        for (int j = std::max(0, i - options.neighbours); j <= std::min(count - 1, i + options.neighbours); j++) {
                            if (j == i) continue;
                            const std::vector<glm::vec3>& world = confident_world(j);
                            for (size_t n = 0; n < world.size(); n += 2) {
                                glm::vec4 c = world2cam * glm::vec4(world[n], 1.0f);
                                if (c.z <= 0.05f) continue;
                                float u = k.fx * c.x / c.z + k.cx, v = k.fy * c.y / c.z + k.cy;
                                if (u < 0 || v < 0 || u >= width || v >= height) continue;
                                samples.push_back({sample(u, v), c.z, kNeighbourWeight});
                                sample_uv.emplace_back(u, v);
                            }
                        }
                        DepthFit fit = FitDepth(spec.kind, samples, plo, phi, false);
                        bool accepted = FitAcceptable(fit);
                        int masked = 0, edges = 0, range = 0, far = 0;
                        if (accepted) {
                            stats.fitted++;
                            // local correction from the frame's own confident points
                            LocalCorrection local(width, height, kLocalCell);
                            for (size_t n = 0; n < own.size(); n++) {
                                float zf = fit.Metric(spec.kind, samples[n].r, plo, phi);
                                if (zf > 0) local.Add(sample_uv[n].x, sample_uv[n].y, std::log(samples[n].z / zf));
                            }
                            const bool corrected = spec.kind != DepthKind::METRIC_PROMPT && local.Build(kLocalMinSamples);
                            std::vector<float> z((size_t)gw * gh);
                            for (int y = 0; y < gh; y++)
                                for (int x = 0; x < gw; x++) {
                                    float u = (x + 0.5f) * width / gw - 0.5f, v = (y + 0.5f) * height / gh - 0.5f;
                                    float d = fit.Metric(spec.kind, sample(u, v), plo, phi);
                                    z[(size_t)y * gw + x] = (corrected && d > 0) ? d * local.Factor(u, v) : d;
                                }
                            std::vector<int> dist = CellDistance(covered, gw, gh);
                            const float lo = std::max(options.min_depth, zmin / kRangeMargin);
                            const float hi = std::min(options.max_depth, zmax * kRangeMargin);
                            for (int y = 0; y < gh; y++) {
                                for (int x = 0; x < gw; x++) {
                                    size_t c = (size_t)y * gw + x;
                                    if (covered[c]) { masked++; continue; }        // ARCore has depth here
                                    if (dist[c] > kMaxGapCells) { far++; continue; }
                                    float d = z[c];
                                    if (!(d >= lo && d <= hi)) { range++; continue; }
                                    bool edge = false;
                                    const int nb[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
                                    for (auto& o : nb) {
                                        int nx = x + o[0], ny = y + o[1];
                                        if (nx < 0 || ny < 0 || nx >= gw || ny >= gh) { edge = true; break; }
                                        float dn = z[(size_t)ny * gw + nx];
                                        if (!(dn > 0) || std::fabs(dn - d) > kEdgeJump * d) { edge = true; break; }
                                    }
                                    if (edge) { edges++; continue; }
                                    float u = (x + 0.5f) * width / gw - 0.5f, v = (y + 0.5f) * height / gh - 0.5f;
                                    ai_points.emplace_back((u - k.cx) * d / k.fx, (v - k.cy) * d / k.fy, d, options.weight);
                                }
                            }
                        } else {
                            stats.rejected_fit++;
                        }
                        AI_LOG("frame %d/%d: infer %.0f ms, fit %s scale %.4f shift %.4f samples %d inliers %d (%.0f%%) "
                               "median err %.3f, AI points %d (masked %d, edge %d, range %d, far %d)",
                               i + 1, count, infer_ms, accepted ? "ok" : "REJECTED", fit.scale, fit.shift, fit.samples,
                               fit.inliers, fit.samples ? 100.0 * fit.inliers / fit.samples : 0.0, fit.median_error,
                               (int)ai_points.size(), masked, edges, range, far);
                    }
                }
                if (!ran) {
                    stats.failed++;
                    AI_LOG("frame %d/%d: no AI depth (%s)", i + 1, count,
                           !k.ok ? "no intrinsics" : (frame.GetWidth() != width ? "unreadable frame" : run_error.c_str()));
                }

                // fuse ARCore + AI points with the frame's pose
                Tango3DR_PointCloud cloud;
                Tango3DR_PointCloud_init(pcl.num_points + (uint32_t)ai_points.size(), &cloud);
                memcpy(cloud.points, pcl.points, sizeof(Tango3DR_Vector4) * pcl.num_points);
                for (size_t n = 0; n < ai_points.size(); n++) {
                    float* p = cloud.points[pcl.num_points + n];
                    p[0] = ai_points[n].x; p[1] = ai_points[n].y; p[2] = ai_points[n].z; p[3] = ai_points[n].w;
                }
                cloud.timestamp = 0;   // as the .pcl files (Dataset::ReadPointCloud): no timestamp
                stats.arcore_points += pcl.num_points;
                stats.ai_points += (long long)ai_points.size();
                Tango3DR_Pose t3pose = r->texturize.Extract3DRPose(pose);
                Tango3DR_GridIndexArray updated;
                Tango3DR_Status ret = Tango3DR_updateFromPointCloud(r->scan.Context(), &cloud, &t3pose, &grey, &t3pose, &updated);
                if (ret == TANGO_3DR_SUCCESS) {
                    for (unsigned long n = 0; n < updated.num_indices; n++) {
                        GridIndex index;
                        index.indices[0] = updated.indices[n][0];
                        index.indices[1] = updated.indices[n][1];
                        index.indices[2] = updated.indices[n][2];
                        added[index] = true;
                    }
                    Tango3DR_GridIndexArray_destroy(&updated);
                }
                Tango3DR_PointCloud_destroy(&cloud);
                Tango3DR_PointCloud_destroy(&pcl);
            }

            // extract the mesh, as Reconstruction::Undo does
            std::vector<std::pair<GridIndex, Tango3DR_Mesh*> > meshes;
            for (auto& p : added) {
                Tango3DR_Mesh* mesh = new Tango3DR_Mesh();
                if (Tango3DR_extractMeshSegment(r->scan.Context(), p.first.indices, mesh) != TANGO_3DR_SUCCESS) {
                    delete mesh;
                    continue;
                }
                meshes.emplace_back(p.first, mesh);
            }
            {
                std::lock_guard<std::mutex> lock(r->render_mutex_);
                r->scan.ClearGeometry();
                for (auto& p : meshes)
                    r->scan.Add(p.first, p.second);
                r->frame_index = count;
            }
            stats.total_s = NowS() - t_start;
            AI_LOG("AI depth rebuild: %d frames, %d fitted, %d fits rejected, %d without AI depth; ARCore points %lld, "
                   "AI points %lld (%.0f%%); inference %.0f ms/frame; total %.1f s",
                   stats.frames, stats.fitted, stats.rejected_fit, stats.failed, stats.arcore_points, stats.ai_points,
                   stats.arcore_points ? 100.0 * stats.ai_points / stats.arcore_points : 0.0,
                   stats.frames - stats.failed > 0 ? stats.inference_ms / (stats.frames - stats.failed) : 0.0,
                   stats.total_s);
            if (stats_out) *stats_out = stats;
            return true;
        }
    }
}
