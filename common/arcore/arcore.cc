#include <arcore/arcore.h>
#include <algorithm>
#include <atomic>
#include <cstring>
#include <mutex>
#include <string>
#include <android/log.h>
#include <sys/system_properties.h>
#include <time.h>
#include "service.h"

// Depth / camera diagnostics: `adb logcat -s 3DScanDepth 3DScanConfig`
#define DEPTH_LOG(...) __android_log_print(ANDROID_LOG_INFO, "3DScanDepth", __VA_ARGS__)
#define CONFIG_LOG(...) __android_log_print(ANDROID_LOG_INFO, "3DScanConfig", __VA_ARGS__)

namespace oc {

    namespace {

        std::atomic<int> g_hint(HINT_NONE);

        // Raw depth pixels below this confidence (0..255) are not fused directly;
        // ARCore suggests 128 (arcore_c_api.h, ArFrame_acquireRawDepthConfidenceImage).
        const int kMinConfidenceSfm = 128;
        const int kMinConfidenceTof = 32;

        // Upper limit for the CPU camera image (long side) when choosing a camera config.
        const int kMaxCpuImageSide = 1920;

        // Depth range for fused points (Tango3DR also clips with the app's min/max depth).
        const float kMinDepth = 0.05f;
        const float kMaxDepth = 100.0f;

        // Minimum time between two fused depth frames (see UpdateFeaturePoints).
        const int64_t kMinFusedIntervalNs = 100000000LL;

        // Debug-only switches for testing ARCore configurations without a rebuild:
        //   adb shell setprop debug.scanner.arcfg "depth=raw,focus=fixed,plane=on,cam=-1,cpuimage=0"
        // depth=off|auto|raw, focus=fixed|auto|default, plane=on|off,
        // cam=<index in the logged camera-config list>|-1 (ARCore's default config),
        // cpuimage=0|1 (texture frames from the CPU image or from the GPU readback).
        // The property is read when a session is created. Empty = app defaults.
        struct DebugConfig {
            int depth = -1;     // -1 app default, 0 off, 1 automatic, 2 raw only
            int focus = -1;     // -1 app default, 0 fixed, 1 auto, 2 leave ARCore's default
            int plane = -1;     // -1 app default (off), 0 off, 1 on
            int cam = -2;       // -2 app default (largest CPU image), -1 ARCore default, >=0 index
            int cpuimage = -1;  // -1 app default (on), 0 off, 1 on
            std::string raw;
        };

        DebugConfig ReadDebugConfig() {
            DebugConfig cfg;
            char value[PROP_VALUE_MAX] = {0};
            if (__system_property_get("debug.scanner.arcfg", value) <= 0)
                return cfg;
            cfg.raw = value;
            std::string s = cfg.raw;
            for (char& c : s) if (c == ',' || c == ';') c = ' ';
            size_t pos = 0;
            while (pos < s.size()) {
                size_t end = s.find(' ', pos);
                if (end == std::string::npos) end = s.size();
                std::string token = s.substr(pos, end - pos);
                pos = end + 1;
                size_t eq = token.find('=');
                if (eq == std::string::npos) continue;
                std::string key = token.substr(0, eq);
                std::string val = token.substr(eq + 1);
                if (key == "depth") cfg.depth = val == "off" ? 0 : (val == "raw" ? 2 : 1);
                else if (key == "focus") cfg.focus = val == "fixed" ? 0 : (val == "auto" ? 1 : 2);
                else if (key == "plane") cfg.plane = val == "on" ? 1 : 0;
                else if (key == "cam") cfg.cam = atoi(val.c_str());
                else if (key == "cpuimage") cfg.cpuimage = atoi(val.c_str()) != 0 ? 1 : 0;
            }
            return cfg;
        }

        // Stride-aware pixel reads (from RoellinRacing/3DLiveScanner efea274, Apache-2.0).
        inline uint16_t ReadDepthPixel(const uint8_t* data, int32_t rowStride,
                                       int32_t pixelStride, int x, int y) {
            uint16_t value = 0;
            std::memcpy(&value, data + y * rowStride + x * pixelStride, sizeof(value));
            return value;
        }

        inline uint8_t ReadConfidencePixel(const uint8_t* data, int32_t rowStride,
                                           int32_t pixelStride, int x, int y) {
            return data[y * rowStride + x * pixelStride];
        }

        struct DepthPlane {
            const uint8_t* data = nullptr;
            int32_t width = 0, height = 0, rowStride = 0, pixelStride = 0;
            int64_t timestamp = 0;

            bool Read(const ArSession* session, const ArImage* image, int bytesPerPixel) {
                int32_t length = 0;
                ArImage_getWidth(session, image, &width);
                ArImage_getHeight(session, image, &height);
                ArImage_getPlaneRowStride(session, image, 0, &rowStride);
                ArImage_getPlanePixelStride(session, image, 0, &pixelStride);
                ArImage_getPlaneData(session, image, 0, &data, &length);
                ArImage_getTimestamp(session, image, &timestamp);
                return data && (length > 0) && (width > 0) && (height > 0) &&
                       (rowStride >= width * bytesPerPixel) && (pixelStride >= bytesPerPixel) &&
                       ((int64_t)rowStride * (height - 1) + (int64_t)pixelStride * (width - 1) + bytesPerPixel <= length);
            }

            uint16_t Depth(int x, int y) const { return ReadDepthPixel(data, rowStride, pixelStride, x, y); }
            uint8_t Confidence(int x, int y) const { return ReadConfidencePixel(data, rowStride, pixelStride, x, y); }
        };

        // 3x3 median outlier / small-hole filter for the smoothed (AUTOMATIC) depth image.
        // From RoellinRacing/3DLiveScanner efea274 ("fuse clean ARCore depth frames"),
        // Apache-2.0; changed to read through DepthPlane.
        bool FilterAutomaticDepth(const DepthPlane& plane, int x, int y,
                                  uint16_t& depthMm, bool& filled) {
            uint16_t neighborhood[9];
            int count = 0;
            for (int oy = -1; oy <= 1; ++oy) {
                const int py = y + oy;
                if (py < 0 || py >= plane.height) continue;
                for (int ox = -1; ox <= 1; ++ox) {
                    const int px = x + ox;
                    if (px < 0 || px >= plane.width) continue;
                    const uint16_t value = plane.Depth(px, py);
                    if (value > 0) neighborhood[count++] = value;
                }
            }

            if (count == 0) return false;
            std::sort(neighborhood, neighborhood + count);
            const uint16_t median = neighborhood[count / 2];

            if (depthMm == 0) {
                // Fill only tiny, locally planar holes. This increases surface
                // continuity without bridging a foreground/background edge.
                if (count < 6) return false;
                const int maxSpread = std::max(50, std::min(150, static_cast<int>(median / 20)));
                if (static_cast<int>(neighborhood[count - 1]) - neighborhood[0] > maxSpread)
                    return false;
                depthMm = median;
                filled = true;
                return true;
            }

            // Reject isolated pixels and strong local deviations before they create
            // floating TSDF islands. Preserve normal surface slope with a depth-scaled gate.
            if (count < 4) return false;
            const int tolerance = std::max(35, std::min(120, static_cast<int>(median / 25)));
            if (std::abs(static_cast<int>(depthMm) - median) > tolerance)
                return false;
            depthMm = static_cast<uint16_t>((3 * static_cast<int>(depthMm) + median) / 4);
            return true;
        }

        // A confident raw pixel must have at least two confident 8-neighbours at a
        // similar depth (same depth-scaled tolerance as above), otherwise it is a
        // "flying pixel" at a depth edge or an isolated mismatch.
        bool SupportedByNeighbours(const DepthPlane& depth, const DepthPlane* conf, int minConfidence,
                                   int x, int y, uint16_t depthMm) {
            const int tolerance = std::max(35, std::min(120, static_cast<int>(depthMm / 25)));
            int support = 0;
            for (int oy = -1; oy <= 1; ++oy) {
                const int py = y + oy;
                if (py < 0 || py >= depth.height) continue;
                for (int ox = -1; ox <= 1; ++ox) {
                    const int px = x + ox;
                    if ((ox == 0 && oy == 0) || px < 0 || px >= depth.width) continue;
                    if (conf && conf->Confidence(px, py) < minConfidence) continue;
                    const uint16_t value = depth.Depth(px, py);
                    if (value > 0 && std::abs(static_cast<int>(value) - depthMm) <= tolerance) {
                        if (++support >= 2) return true;
                    }
                }
            }
            return false;
        }

        const char* TrackingFailureName(ArTrackingFailureReason r) {
            switch (r) {
                case AR_TRACKING_FAILURE_REASON_NONE: return "none";
                case AR_TRACKING_FAILURE_REASON_BAD_STATE: return "bad_state";
                case AR_TRACKING_FAILURE_REASON_INSUFFICIENT_LIGHT: return "light";
                case AR_TRACKING_FAILURE_REASON_EXCESSIVE_MOTION: return "motion";
                case AR_TRACKING_FAILURE_REASON_INSUFFICIENT_FEATURES: return "features";
                case AR_TRACKING_FAILURE_REASON_CAMERA_UNAVAILABLE: return "camera";
            }
            return "?";
        }

    }

    ARCore::ARCore(void *env, void *context, bool faceMode, bool depthCamera) {
        useDepth = false;
        useDepthRaw = false;
#ifndef ARCORE_BACKPORT
        if (env && context) {
            DebugConfig dbg = ReadDebugConfig();
            if (!dbg.raw.empty())
                CONFIG_LOG("debug.scanner.arcfg = \"%s\"", dbg.raw.c_str());

            // ARCore 1.57: the private AR_SESSION_FEATURE_DO_NOT_USE_ACTIVE_DEPTH_SENSOR (5),
            // which had been added by hand to the old 1.31 header, is not part of the public
            // API, so camera-only (SfM) sessions use plain ArSession_create.
            ArStatus status;
            if (faceMode) {
                ArSessionFeature features[2] = {AR_SESSION_FEATURE_FRONT_CAMERA, AR_SESSION_FEATURE_END_OF_LIST};
                status = ArSession_createWithFeatures(env, context, features, &ar_session_);
            } else {
                status = ArSession_create(env, context, &ar_session_);
            }
            if (status != AR_SUCCESS) {
                LOGE("ArSession_create failed: %d", status);
            }

            // 1. camera config (CPU image size) first: depth support depends on it.
            if (!faceMode && ar_session_) {
                int selected = dbg.cam;
                if (selected != -1) {
                    ArCameraConfigFilter* filter = nullptr;
                    ArCameraConfigList* list = nullptr;
                    ArCameraConfigFilter_create(ar_session_, &filter);
                    ArCameraConfigList_create(ar_session_, &list);
                    ArCameraConfigFilter_setFacingDirection(ar_session_, filter, AR_CAMERA_CONFIG_FACING_DIRECTION_BACK);
                    ArCameraConfigFilter_setDepthSensorUsage(ar_session_, filter, depthCamera ?
                            AR_CAMERA_CONFIG_DEPTH_SENSOR_USAGE_REQUIRE_AND_USE :
                            AR_CAMERA_CONFIG_DEPTH_SENSOR_USAGE_DO_NOT_USE);
                    ArSession_getSupportedCameraConfigsWithFilter(ar_session_, filter, list);
                    int32_t count = 0;
                    ArCameraConfigList_getSize(ar_session_, list, &count);
                    int best = -1;
                    int64_t bestArea = 0;
                    for (int32_t i = 0; i < count; i++) {
                        ArCameraConfig* config = nullptr;
                        ArCameraConfig_create(ar_session_, &config);
                        ArCameraConfigList_getItem(ar_session_, list, i, config);
                        int32_t iw = 0, ih = 0, tw = 0, th = 0, fmin = 0, fmax = 0;
                        uint32_t depthUsage = 0;
                        char* cameraId = nullptr;
                        ArCameraConfig_getImageDimensions(ar_session_, config, &iw, &ih);
                        ArCameraConfig_getTextureDimensions(ar_session_, config, &tw, &th);
                        ArCameraConfig_getFpsRange(ar_session_, config, &fmin, &fmax);
                        ArCameraConfig_getDepthSensorUsage(ar_session_, config, &depthUsage);
                        ArCameraConfig_getCameraId(ar_session_, config, &cameraId);
                        CONFIG_LOG("camera config %d: cpu %dx%d, texture %dx%d, fps %d-%d, depth sensor usage %u, camera %s",
                                   i, iw, ih, tw, th, fmin, fmax, depthUsage, cameraId ? cameraId : "?");
                        if (cameraId) ArString_release(cameraId);
                        int64_t area = (int64_t)iw * ih;
                        // Largest CPU image whose long side is at most kMaxCpuImageSide:
                        // bigger images only cost ARCore time, texture frames are 1080x1920.
                        if ((area > bestArea) && (std::max(iw, ih) <= kMaxCpuImageSide)) {
                            bestArea = area;
                            best = i;
                        }
                        ArCameraConfig_destroy(config);
                    }
                    if (selected >= 0 && selected < count)
                        best = selected;
                    if (best >= 0) {
                        ArCameraConfig* config = nullptr;
                        ArCameraConfig_create(ar_session_, &config);
                        ArCameraConfigList_getItem(ar_session_, list, best, config);
                        ArStatus s = ArSession_setCameraConfig(ar_session_, config);
                        CONFIG_LOG("ArSession_setCameraConfig(config %d) = %d", best, s);
                        ArCameraConfig_destroy(config);
                    }
                    ArCameraConfigList_destroy(list);
                    ArCameraConfigFilter_destroy(filter);
                }
                ArCameraConfig* current = nullptr;
                ArCameraConfig_create(ar_session_, &current);
                ArSession_getCameraConfig(ar_session_, current);
                int32_t iw = 0, ih = 0, tw = 0, th = 0;
                ArCameraConfig_getImageDimensions(ar_session_, current, &iw, &ih);
                ArCameraConfig_getTextureDimensions(ar_session_, current, &tw, &th);
                CONFIG_LOG("camera config in use: cpu %dx%d, texture %dx%d", iw, ih, tw, th);
                ArCameraConfig_destroy(current);
            }

            // 2. session config
            ArConfig *ar_config = nullptr;
            ArConfig_create(ar_session_, &ar_config);
            // Autofocus for camera-only scans: close-range texture needs sharp frames (T10).
            // ArCamera intrinsics are read every frame, so focus breathing is followed.
            int focus = dbg.focus >= 0 ? dbg.focus : (faceMode ? 0 : 1);
            if (focus == 0) ArConfig_setFocusMode(ar_session_, ar_config, AR_FOCUS_MODE_FIXED);
            if (focus == 1) ArConfig_setFocusMode(ar_session_, ar_config, AR_FOCUS_MODE_AUTO);
            bool planes = dbg.plane == 1;
            ArConfig_setPlaneFindingMode(ar_session_, ar_config, planes ?
                    AR_PLANE_FINDING_MODE_HORIZONTAL_AND_VERTICAL : AR_PLANE_FINDING_MODE_DISABLED);
            ArDepthMode depthMode = AR_DEPTH_MODE_DISABLED;
            if (faceMode)
                ArConfig_setAugmentedFaceMode(ar_session_, ar_config, AR_AUGMENTED_FACE_MODE_MESH3D);
            else {
                int32_t automaticSupported = 0, rawSupported = 0;
                ArSession_isDepthModeSupported(ar_session_, AR_DEPTH_MODE_AUTOMATIC, &automaticSupported);
                ArSession_isDepthModeSupported(ar_session_, AR_DEPTH_MODE_RAW_DEPTH_ONLY, &rawSupported);
                // Camera-only: AUTOMATIC. It provides the raw depth + confidence that is fused
                // and the smoothed depth that is used to filter it and to fill small holes.
                // The old private AR_DEPTH_MODE_ALWAYS_ENABLED (4) is gone from the 1.57 API.
                depthMode = depthCamera ? AR_DEPTH_MODE_RAW_DEPTH_ONLY : AR_DEPTH_MODE_AUTOMATIC;
                if (dbg.depth == 0) depthMode = AR_DEPTH_MODE_DISABLED;
                if (dbg.depth == 1) depthMode = AR_DEPTH_MODE_AUTOMATIC;
                if (dbg.depth == 2) depthMode = AR_DEPTH_MODE_RAW_DEPTH_ONLY;
                if ((depthMode == AR_DEPTH_MODE_AUTOMATIC) && !automaticSupported && rawSupported)
                    depthMode = AR_DEPTH_MODE_RAW_DEPTH_ONLY;
                if ((depthMode == AR_DEPTH_MODE_AUTOMATIC) && !automaticSupported)
                    depthMode = AR_DEPTH_MODE_DISABLED;
                if ((depthMode == AR_DEPTH_MODE_RAW_DEPTH_ONLY) && !rawSupported)
                    depthMode = AR_DEPTH_MODE_DISABLED;
                ArConfig_setDepthMode(ar_session_, ar_config, depthMode);
                useDepth = depthMode != AR_DEPTH_MODE_DISABLED;
                useDepthRaw = useDepth; // raw depth is available in AUTOMATIC and RAW_DEPTH_ONLY
                CONFIG_LOG("depth support: automatic %d, raw %d", automaticSupported, rawSupported);
            }
            ArConfig_setUpdateMode(ar_session_, ar_config, AR_UPDATE_MODE_BLOCKING);
            ArStatus configured = ArSession_configure(ar_session_, ar_config);
            if ((configured != AR_SUCCESS) && useDepth) {
                LOGE("ArSession_configure failed (%d); retrying without depth", configured);
                useDepth = false;
                useDepthRaw = false;
                depthMode = AR_DEPTH_MODE_DISABLED;
                ArConfig_setDepthMode(ar_session_, ar_config, AR_DEPTH_MODE_DISABLED);
                configured = ArSession_configure(ar_session_, ar_config);
            }
            ArConfig_destroy(ar_config);
            ArFrame_create(ar_session_, &ar_frame_);
            use_cpu_image_ = !faceMode && (dbg.cpuimage != 0);
            CONFIG_LOG("ArSession_configure = %d: depth mode %d, focus %s, planes %s, texture frames from %s",
                       configured, depthMode, focus == 0 ? "fixed" : (focus == 1 ? "auto" : "default"),
                       planes ? "on" : "off", use_cpu_image_ ? "CPU image" : "GPU readback");
        } else
#endif
        {
            useDepth = depthCamera;
            useDepthRaw = depthCamera;
        }

        ar_zero_.second = 0;
        has_coordinate_system_ = false;
        has_depth_sensor = depthCamera;
        lastDepthTimestamp = 0;
        offset = 0;
        resolution = 0;
        face_mode_ = faceMode;
        g_hint = HINT_NONE;
    }

    ARCore::~ARCore() {
        g_hint = HINT_NONE;
        ArSession_destroy(ar_session_);
        ArFrame_destroy(ar_frame_);
    }

    void ARCore::Clear(bool detach) {
        if (detach) {
            for (auto& anchor : ar_anchor_list) {
                ArAnchor_detach(ar_session_, ar_anchor_list[anchor.first]);
                ArAnchor_release(ar_anchor_list[anchor.first]);
            }
            ArAnchor_detach(ar_session_, ar_zero_.second);
            ArAnchor_release(ar_zero_.second);
        }
        ar_anchor_list.clear();
        ar_zero_.second = 0;
        has_coordinate_system_ = false;
    }

    void ARCore::OnPause() {
        g_hint = HINT_NONE;
        ArSession_pause(ar_session_);
    }

    void ARCore::OnResume() {
        ArSession_resume(ar_session_);
        camera.InitializeGlContent();
        texture_initialized_ = false;
        last_motion_ns = 0;
    }

    void ARCore::OnDisplayGeometryChanged(int display_rotation, int width, int height) {
        viewportWidth = width;
        viewportHeight = height;
        ArSession_setDisplayGeometry(ar_session_, display_rotation, width, height);
    }

    void ARCore::Configure(void *session, void *frame) {
        ar_session_ = static_cast<ArSession *>(session);
        ar_frame_ = static_cast<ArFrame *>(frame);

        int out_is_supported = 0;
        ArSession_isDepthModeSupported(ar_session_, AR_DEPTH_MODE_AUTOMATIC, &out_is_supported);
        useDepth = (out_is_supported != 0) || useDepth;
    }

    float ARCore::CountFrameError() {
        int size = 0;
        float error = 10000;
        float data[7] = {0, 0, 0, 1, 0, 0, 0};
        ArPose *ar_pose;
        ArPose_create(ar_session_, data, &ar_pose);
        glm::mat4 matrix = projection_mat * view_mat;

        ArHitResult* hit = 0;
        ArHitResultList* hits = 0;
        ArHitResult_create(ar_session_, &hit);
        ArHitResultList_create(ar_session_, &hits);
        for (glm::vec3& v : GetActiveAnchors()) {
            glm::vec4 point = matrix * glm::vec4(v, 1.0);
            point /= fabs(point.z * point.w);
            point = 0.5f * point + 0.5f;

            ArFrame_hitTest(ar_session_, ar_frame_, viewportWidth * point.x, viewportHeight * point.y, hits);
            ArHitResultList_getSize(ar_session_, hits, &size);
            for (int i = 0; i < size; i++) {
                ArTrackable *trackable = 0;
                ArHitResultList_getItem(ar_session_, hits, i, hit);
                ArHitResult_acquireTrackable(ar_session_, hit, &trackable);
                ArPoint_getPose(ar_session_, ArAsPoint(trackable), ar_pose);
                ArPose_getPoseRaw(ar_session_, ar_pose, data);
                glm::vec3 position = glm::vec3(data[4], data[5], data[6]);
                float dst = glm::distance(v, position);
                if (dst > 0) {
                    error = glm::min(error, dst);
                }
                ArTrackable_release(trackable);
            }
        }

        ArHitResultList_destroy(hits);
        ArHitResult_destroy(hit);
        ArPose_destroy(ar_pose);
        return error;
    }

    bool ARCore::Process(bool update) {
        if (update) {
            if (!texture_initialized_) {
                ArSession_setCameraTextureName(ar_session_, camera.GetTextureName());
                texture_initialized_ = true;
            }
            if (ArSession_update(ar_session_, ar_frame_) != AR_SUCCESS)
                return false;
        }

        ArCamera *ar_camera;
        ArFrame_acquireCamera(ar_session_, ar_frame_, &ar_camera);
        ArCamera_getViewMatrix(ar_session_, ar_camera, glm::value_ptr(view_mat));
        ArCamera_getProjectionMatrix(ar_session_, ar_camera, 0.001f, 100.f,
                                       glm::value_ptr(projection_mat));
        view_mat = view_mat * GetZeroTransform();
        ArFrame_getTimestamp(ar_session_, ar_frame_, &frame_timestamp_ns);
        ArCamera_getTrackingState(ar_session_, ar_camera, &tracking_state_);
        ArCamera_getTrackingFailureReason(ar_session_, ar_camera, &tracking_failure_);
        if (!face_mode_) {
            // physical (unrotated) camera pose and texture intrinsics, for depth back-projection
            float raw[7] = {0, 0, 0, 1, 0, 0, 0};
            ArPose* pose = nullptr;
            ArPose_create(ar_session_, raw, &pose);
            ArCamera_getPose(ar_session_, ar_camera, pose);
            sensor_pose_ = GetMatrix(pose);
            ArPose_destroy(pose);

            ArCameraIntrinsics* intr = nullptr;
            ArCameraIntrinsics_create(ar_session_, &intr);
            ArCamera_getTextureIntrinsics(ar_session_, ar_camera, intr);
            ArCameraIntrinsics_getFocalLength(ar_session_, intr, &depth_fx_, &depth_fy_);
            ArCameraIntrinsics_getPrincipalPoint(ar_session_, intr, &depth_cx_, &depth_cy_);
            ArCameraIntrinsics_getImageDimensions(ar_session_, intr, &depth_intr_w_, &depth_intr_h_);
            ArCameraIntrinsics_destroy(intr);
        }
        ArCamera_release(ar_camera);

        if (!face_mode_) {
            UpdateGuidance();
            LogTelemetry();
        }

        if (face_mode_) {
            return true;
        } else if (ar_anchor_list.empty()) {
            return UpdateAnchor();
        } else {
            return true;
        }
    }

    void ARCore::RenderCamera(ARCoreCamera::Effect effect, int scale) {
        if (effect >= ARCoreCamera::DEPTH) {
            Image* img = 0;
            if (effect == ARCoreCamera::NIGHTVISION)
                img = GetDepthMap(true, false, scale);
            else if (effect == ARCoreCamera::DEPTH_INV)
                img = GetDepthMap(false, false, scale);
            else
                img = GetDepthMap(false, true, scale);
            if (img) {
                GLuint texture = GLSL::Image2GLTexture(img);
                glActiveTexture(GL_TEXTURE0);
                glBindTexture(GL_TEXTURE_2D, texture);
                camera.GetShader()->Bind();
                camera.GetShader()->UniformInt("depth", 0);
                camera.DrawARCore(ar_session_, ar_frame_, effect, viewportWidth, viewportHeight);
                glDeleteTextures(1, &texture);
                delete img;
            }
        } else {
            camera.DrawARCore(ar_session_, ar_frame_, effect, viewportWidth, viewportHeight);
        }
    }

    std::vector<glm::vec3> ARCore::GetActiveAnchors() {
        float data[7] = {0, 0, 0, 1, 0, 0, 0};
        ArPose *ar_pose;
        ArPose_create(ar_session_, data, &ar_pose);
        std::vector<glm::vec3> output;

        glm::mat4 zero = glm::inverse(GetZeroTransform());
        for (auto& anchor : ar_anchor_list) {
            ArTrackingState state = AR_TRACKING_STATE_STOPPED;
            ArAnchor_getTrackingState(ar_session_, anchor.second, &state);
            if (state == AR_TRACKING_STATE_TRACKING) {
                ArAnchor_getPose(ar_session_, anchor.second, ar_pose);
                ArPose_getPoseRaw(ar_session_, ar_pose, data);
                glm::vec3 v = glm::vec3(data[4], data[5], data[6]);
                glm::vec4 p = zero * glm::vec4(v, 1.0f);
                v = p / fabs(p.w);
                output.push_back(v);
            }
        }
        ArPose_destroy(ar_pose);
        return output;
    }

    // Colour frame for texturing from the CPU camera image (R1).
    //
    // The image is cut and rotated exactly like the display (the mapping comes from
    // ArFrame_transformCoordinates2d), so it shares the display projection matrix that
    // reconstr.cc turns into Tango3DR intrinsics (Reconstruction::GetCalibration), and
    // the display-oriented pose. Pixels are sampled from the full-resolution YUV image
    // of the camera config chosen in the constructor (the largest CPU image up to
    // kMaxCpuImageSide), not from
    // the screen-sized GPU texture readback. Memory layout matches the old
    // glReadPixels result: RGBA, bottom row first.
    //
    // ow x oh is the output size, 1080 x 1920 from ARCoreService (the old "fullHD" frame).
    // Several consumers assume integer multiples of 360 x 640: reconstr.cc takes 1/3 for
    // the live colour (width > 1000), postproc/texturize.cc downscales by width / 360 to
    // 360 x 640, app.cc by width / 360 for pose correction. On the S20 FE the display crop
    // of the 1920 x 1080 CPU image is 897 x 1920 px, so x is upsampled 1.2x, y is 1:1.
    Image* ARCore::GetCameraImage(int ow, int oh) {
        if (!use_cpu_image_ || face_mode_ || !ar_session_ || !ar_frame_)
            return nullptr;
        ArImage* image = nullptr;
        if ((ArFrame_acquireCameraImage(ar_session_, ar_frame_, &image) != AR_SUCCESS) || !image) {
            depth_telemetry.camera_image_failures++;
            return nullptr;
        }
        ArImageFormat format = AR_IMAGE_FORMAT_INVALID;
        int32_t planes = 0, iw = 0, ih = 0;
        ArImage_getFormat(ar_session_, image, &format);
        ArImage_getNumberOfPlanes(ar_session_, image, &planes);
        ArImage_getWidth(ar_session_, image, &iw);
        ArImage_getHeight(ar_session_, image, &ih);
        if ((format != AR_IMAGE_FORMAT_YUV_420_888) || (planes < 3) || (iw <= 0) || (ih <= 0)) {
            ArImage_release(image);
            depth_telemetry.camera_image_failures++;
            return nullptr;
        }
        const uint8_t* yData = nullptr;
        const uint8_t* uData = nullptr;
        const uint8_t* vData = nullptr;
        int32_t len = 0, yRow = 0, yPix = 0, uRow = 0, uPix = 0, vRow = 0, vPix = 0;
        ArImage_getPlaneData(ar_session_, image, 0, &yData, &len);
        ArImage_getPlaneData(ar_session_, image, 1, &uData, &len);
        ArImage_getPlaneData(ar_session_, image, 2, &vData, &len);
        ArImage_getPlaneRowStride(ar_session_, image, 0, &yRow);
        ArImage_getPlanePixelStride(ar_session_, image, 0, &yPix);
        ArImage_getPlaneRowStride(ar_session_, image, 1, &uRow);
        ArImage_getPlanePixelStride(ar_session_, image, 1, &uPix);
        ArImage_getPlaneRowStride(ar_session_, image, 2, &vRow);
        ArImage_getPlanePixelStride(ar_session_, image, 2, &vPix);
        if (!yData || !uData || !vData) {
            ArImage_release(image);
            depth_telemetry.camera_image_failures++;
            return nullptr;
        }

        // display NDC corners -> CPU image pixels (affine: rotation, crop, scale)
        float ndc[6] = {-1, -1, 1, -1, -1, 1};
        float px[6];
        ArFrame_transformCoordinates2d(ar_session_, ar_frame_,
                                       AR_COORDINATES_2D_OPENGL_NORMALIZED_DEVICE_COORDINATES, 3, ndc,
                                       AR_COORDINATES_2D_IMAGE_PIXELS, px);
        glm::vec2 a(px[0], px[1]);
        glm::vec2 ex = glm::vec2(px[2], px[3]) - a;   // across the output width
        glm::vec2 ey = glm::vec2(px[4], px[5]) - a;   // across the output height (bottom -> top)
        float spanX = glm::length(ex), spanY = glm::length(ey);
        if (spanX < 16 || spanY < 16) {
            ArImage_release(image);
            depth_telemetry.camera_image_failures++;
            return nullptr;
        }

        if (!logged_intrinsics_) {
            logged_intrinsics_ = true;
            // Check that the display projection describes this image: map the CPU image
            // principal point and a point one focal length away through ARCore and
            // compare with the projection matrix used by reconstr.cc.
            ArCamera* cam = nullptr;
            ArFrame_acquireCamera(ar_session_, ar_frame_, &cam);
            ArCameraIntrinsics* intr = nullptr;
            ArCameraIntrinsics_create(ar_session_, &intr);
            ArCamera_getImageIntrinsics(ar_session_, cam, intr);
            float fx, fy, cx, cy;
            int32_t dw, dh;
            ArCameraIntrinsics_getFocalLength(ar_session_, intr, &fx, &fy);
            ArCameraIntrinsics_getPrincipalPoint(ar_session_, intr, &cx, &cy);
            ArCameraIntrinsics_getImageDimensions(ar_session_, intr, &dw, &dh);
            ArCameraIntrinsics_destroy(intr);
            ArCamera_release(cam);
            float pts[6] = {cx, cy, cx + fx, cy, cx, cy + fy};
            float out[6];
            ArFrame_transformCoordinates2d(ar_session_, ar_frame_, AR_COORDINATES_2D_IMAGE_PIXELS, 3, pts,
                                           AR_COORDINATES_2D_OPENGL_NORMALIZED_DEVICE_COORDINATES, out);
            CONFIG_LOG("CPU image %dx%d (intrinsics %dx%d fx %.1f fy %.1f cx %.1f cy %.1f); display crop "
                       "%.0fx%.0f px -> texture frame %dx%d",
                       iw, ih, dw, dh, fx, fy, cx, cy, spanX, spanY, ow, oh);
            CONFIG_LOG("intrinsics check: principal point NDC (%.4f, %.4f) vs projection (%.4f, %.4f); "
                       "one focal length = NDC (%.4f, %.4f) and (%.4f, %.4f) vs projection P00 %.4f P11 %.4f",
                       out[0], out[1], -projection_mat[2][0], -projection_mat[2][1],
                       out[2] - out[0], out[3] - out[1], out[4] - out[0], out[5] - out[1],
                       projection_mat[0][0], projection_mat[1][1]);
        }

        // Fixed-point (16.16) affine mapping, nearest sample for Y and for the 2x2
        // subsampled U/V, table-driven colour conversion; separable fast path for the
        // usual 90-degree display rotation. Runs on the GL thread for fused frames only
        // (time logged as "colour ... ms").
        struct timespec t0, t1;
        clock_gettime(CLOCK_MONOTONIC, &t0);
        Image* output = new Image(ow, oh);
        uint8_t* dst = output->GetData();
        const int32_t dxx = (int32_t)(ex.x / ow * 65536.0f), dxy = (int32_t)(ex.y / ow * 65536.0f);
        const int32_t dyx = (int32_t)(ey.x / oh * 65536.0f), dyy = (int32_t)(ey.y / oh * 65536.0f);
        const int32_t maxX = (iw - 1) << 16, maxY = (ih - 1) << 16;
        const int32_t x0 = (int32_t)((a.x + 0.5f * (ex.x / ow + ey.x / oh)) * 65536.0f);
        const int32_t y0 = (int32_t)((a.y + 0.5f * (ex.y / ow + ey.y / oh)) * 65536.0f);
        // BT.601 full range (camera YUV_420_888), as in ARCore's samples, with tables
        static int16_t rv[256], gu[256], gv[256], bu[256];
        static uint8_t clamp[1024];
        static bool tables = false;
        if (!tables) {
            for (int i = 0; i < 256; i++) {
                rv[i] = (int16_t)((359 * (i - 128)) >> 8);
                gu[i] = (int16_t)((88 * (i - 128)) >> 8);
                gv[i] = (int16_t)((183 * (i - 128)) >> 8);
                bu[i] = (int16_t)((454 * (i - 128)) >> 8);
            }
            for (int i = 0; i < 1024; i++) clamp[i] = (uint8_t)glm::clamp(i - 384, 0, 255);
            tables = true;
        }
        auto clampX = [&](int32_t v) { return (v < 0 ? 0 : (v > maxX ? maxX : v)) >> 16; };
        auto clampY = [&](int32_t v) { return (v < 0 ? 0 : (v > maxY ? maxY : v)) >> 16; };
        const bool rotated = (dxx == 0) && (dyy == 0);    // display rotated 90/270 deg
        const bool upright = (dxy == 0) && (dyx == 0);    // display not rotated
        if (rotated || upright) {
            // separable: one source axis follows the output column, the other the row
            std::vector<int32_t> colY(ow), colUV(ow), colV(ow);
            for (int c = 0; c < ow; c++) {
                if (rotated) {
                    int py = clampY(y0 + c * dxy);
                    colY[c] = py * yRow;
                    colUV[c] = (py >> 1) * uRow;
                    colV[c] = (py >> 1) * vRow;
                } else {
                    int px = clampX(x0 + c * dxx);
                    colY[c] = px * yPix;
                    colUV[c] = (px >> 1) * uPix;
                    colV[c] = (px >> 1) * vPix;
                }
            }
            for (int r = 0; r < oh; r++) {
                const uint8_t* yb;
                const uint8_t* ub;
                const uint8_t* vb;
                if (rotated) {
                    int px = clampX(x0 + r * dyx);
                    yb = yData + px * yPix;
                    ub = uData + (px >> 1) * uPix;
                    vb = vData + (px >> 1) * vPix;
                } else {
                    int py = clampY(y0 + r * dyy);
                    yb = yData + py * yRow;
                    ub = uData + (py >> 1) * uRow;
                    vb = vData + (py >> 1) * vRow;
                }
                const int32_t* cy = colY.data();
                const int32_t* cu = colUV.data();
                const int32_t* cv = colV.data();
                for (int c = 0; c < ow; c++) {
                    int Y = yb[cy[c]] + 384;
                    int U = ub[cu[c]];
                    int V = vb[cv[c]];
                    dst[0] = clamp[Y + rv[V]];
                    dst[1] = clamp[Y - gu[U] - gv[V]];
                    dst[2] = clamp[Y + bu[U]];
                    dst[3] = 255;
                    dst += 4;
                }
            }
        } else {
            int32_t rowX = x0, rowY = y0;
            for (int r = 0; r < oh; r++, rowX += dyx, rowY += dyy) {
                int32_t sx = rowX, sy = rowY;
                for (int c = 0; c < ow; c++, sx += dxx, sy += dxy) {
                    int px = clampX(sx), py = clampY(sy);
                    int Y = yData[py * yRow + px * yPix] + 384;
                    int U = uData[(py >> 1) * uRow + (px >> 1) * uPix];
                    int V = vData[(py >> 1) * vRow + (px >> 1) * vPix];
                    dst[0] = clamp[Y + rv[V]];
                    dst[1] = clamp[Y - gu[U] - gv[V]];
                    dst[2] = clamp[Y + bu[U]];
                    dst[3] = 255;
                    dst += 4;
                }
            }
        }
        clock_gettime(CLOCK_MONOTONIC, &t1);
        colour_ms_ = (t1.tv_sec - t0.tv_sec) * 1000.0f + (t1.tv_nsec - t0.tv_nsec) * 1e-6f;
        ArImage_release(image);
        depth_telemetry.camera_images++;
        cpu_image_ns_ = frame_timestamp_ns;
        return output;
    }

    // True when this frame will be fused by UpdateFeaturePoints, so it needs the CPU-image
    // colour frame: the scan is recording, and (with the Depth API) the raw depth image has
    // a new timestamp and the minimum interval has passed. app.cc sets recording with
    // SetRecording() on every frame; without that call it is inferred from
    // UpdateFeaturePoints having run in the last 3 s (then the first frame of a recording
    // gets the cheap colour frame and is not fused). ARCoreService::GetImage also checks
    // anchors and pose difference, like GetPointCloud.
    bool ARCore::WillFuse() {
        if (face_mode_)
            return false;
        bool recording = recording_ >= 0 ? recording_ != 0 :
                         (last_points_request_ns_ > 0) &&
                         (frame_timestamp_ns - last_points_request_ns_ < 3000000000LL);
        if (!recording)
            return false;
        if (!useDepth)
            return true;
        if (tracking_state_ != AR_TRACKING_STATE_TRACKING)
            return false;
        ArImage* image = nullptr;
        if ((ArFrame_acquireRawDepthImage16Bits(ar_session_, ar_frame_, &image) != AR_SUCCESS) || !image)
            return false;
        int64_t timestamp = 0;
        ArImage_getTimestamp(ar_session_, image, &timestamp);
        ArImage_release(image);
        return (timestamp != lastDepthTimestamp) &&
               (frame_timestamp_ns - last_fused_ns_ >= kMinFusedIntervalNs);
    }

    std::vector<float> ARCore::GetDistortion() {
        std::vector<float> output;
        for (int i = 0; i < 3; i++) {
            output.push_back(0);
        }
        return output;
    }

    int ARCore::GetHint() {
        return g_hint;
    }

    glm::vec3 ARCore::HitTest(int x, int y) {
        float data[7] = {0, 0, 0, 1, 0, 0, 0};
        ArPose *ar_pose;
        ArPose_create(ar_session_, data, &ar_pose);

        int size = 0;
        ArHitResult* hit = 0;
        ArHitResultList* hits = 0;
        ArHitResult_create(ar_session_, &hit);
        ArHitResultList_create(ar_session_, &hits);
        ArFrame_hitTest(ar_session_, ar_frame_, x, y, hits);
        ArHitResultList_getSize(ar_session_, hits, &size);
        if (size > 0) {
            ArTrackable* trackable = 0;
            ArHitResultList_getItem(ar_session_, hits, 0, hit);
            ArHitResult_acquireTrackable(ar_session_, hit, &trackable);
            ArPoint_getPose(ar_session_, ArAsPoint(trackable), ar_pose);
            ArPose_getPoseRaw(ar_session_, ar_pose, data);
            ArTrackable_release(trackable);
            ArHitResultList_destroy(hits);
            ArHitResult_destroy(hit);
            ArPose_destroy(ar_pose);
            return glm::vec3(data[4], data[5], data[6]);
        }
        ArHitResultList_destroy(hits);
        ArHitResult_destroy(hit);
        ArPose_destroy(ar_pose);
        return glm::vec3(INT_MAX);
    }

    Image* ARCore::GetDepthMap(bool confidence, bool increasing, int s) {

        if (useDepth) {
            ArImage* image = 0;
            int result = 0;
            if (useDepthRaw) {
                result = ArFrame_acquireRawDepthImage16Bits(ar_session_, ar_frame_, &image);
            } else {
                result = ArFrame_acquireDepthImage16Bits(ar_session_, ar_frame_, &image);
            }

            if (result == AR_SUCCESS) {
                DepthPlane depth;
                bool ok = depth.Read(ar_session_, image, 2);

                DepthPlane conf;
                ArImage* confidenceImage = 0;
                bool hasConfidence = false;
                if (ok && useDepthRaw && confidence) {
                    result = ArFrame_acquireRawDepthConfidenceImage(ar_session_, ar_frame_, &confidenceImage);
                    if (result == AR_SUCCESS) {
                        hasConfidence = conf.Read(ar_session_, confidenceImage, 1) &&
                                        (conf.width == depth.width) && (conf.height == depth.height);
                    }
                }

                Image* output = nullptr;
                if (ok) {
                    if (depth.width > 240) s *= depth.width / 240;
                    int w = depth.width / s;
                    int h = depth.height / s;
                    output = new Image(w, h);
                    unsigned char* data = output->GetData();
                    for (int y = 0; y < h; y++) {
                        for (int x = 0; x < w; x++) {
                            int value = static_cast<int>(depth.Depth(s * x, s * y) * 0.001 * 255);
                            if (!increasing && value > 0) value = 768 - value;
                            data[(y * w + x) * 4 + 0] = camera.Convert(value, 0);
                            data[(y * w + x) * 4 + 1] = camera.Convert(value, 1);
                            data[(y * w + x) * 4 + 2] = camera.Convert(value, 2);
                            data[(y * w + x) * 4 + 3] = 255;
                            if (hasConfidence) {
                                data[(y * w + x) * 4 + 3] = 128 + conf.Confidence(s * x, s * y) / 2;
                            }
                        }
                    }
                }

                if (confidenceImage) {
                    ArImage_release(confidenceImage);
                }
                ArImage_release(image);
                return output;
            }
        }
        return 0;
    }

    glm::mat4 ARCore::GetMatrix(ArPose* ar_pose) {
        float* matrix = new float[16];
        ArPose_getMatrix(ar_session_, ar_pose, matrix);

        glm::mat4 output(1);
        output[0][0] = matrix[0];
        output[0][1] = matrix[1];
        output[0][2] = matrix[2];
        output[0][3] = matrix[3];
        output[1][0] = matrix[4];
        output[1][1] = matrix[5];
        output[1][2] = matrix[6];
        output[1][3] = matrix[7];
        output[2][0] = matrix[8];
        output[2][1] = matrix[9];
        output[2][2] = matrix[10];
        output[2][3] = matrix[11];
        output[3][0] = matrix[12];
        output[3][1] = matrix[13];
        output[3][2] = matrix[14];
        output[3][3] = matrix[15];
        delete[] matrix;
        return output;
    }

    glm::mat4 ARCore::GetZeroTransform() {
#ifndef ARCORE_BACKPORT
        if (ar_zero_.second) {
            float data[7] = {0, 0, 0, 1, 0, 0, 0};

            ArPose *ar_pose;
            ArPose_create(ar_session_, data, &ar_pose);
            ArAnchor_getPose(ar_session_, ar_zero_.second, ar_pose);
            glm::mat4 matrix = GetMatrix(ar_pose);
            ArPose_destroy(ar_pose);

            return matrix * glm::inverse(ar_zero_.first.matrix);
        }
#endif
        return glm::mat4(1);
    }

    // Depth pixel (x, y) of a depthWidth x depthHeight image -> app world point.
    // ARCore depth is the distance along the principal axis (arcore_c_api.h), the
    // depth image covers the GPU texture's field of view, so the texture intrinsics
    // are scaled per axis to the depth resolution (as in Google's raw-depth codelab).
    // sensor2world maps the unrotated camera frame (+X right, +Y up, -Z forward in
    // image readout order, ArCamera_getPose) to the app's world (zero transform applied).
    glm::vec4 ARCore::BackProject(const glm::mat4& sensor2world, float u, float v, float depth, float w) {
        float X = (u - depth_cx_) * depth / depth_fx_;
        float Y = -(v - depth_cy_) * depth / depth_fy_;
        glm::vec4 p = sensor2world * glm::vec4(X, Y, -depth, 1.0f);
        p /= p.w;
        p.w = w;
        return p;
    }

    bool ARCore::UpdateAnchor() {
        if (!ar_anchor_list.empty() && GetActiveAnchors().empty()) {
            return false;
        }

        float data[7] = {0, 0, 0, 1, 0, 0, 0};
        ArPose *ar_pose;
        ArPose_create(ar_session_, data, &ar_pose);

        bool valid = false;
        ArAnchor* ar_anchor_ = 0;
        int size = 0;
        ArHitResult* hit = 0;
        ArHitResultList* hits = 0;
        ArHitResult_create(ar_session_, &hit);
        ArHitResultList_create(ar_session_, &hits);
        for (float x = 0.25f; x <= 0.75f; x += 0.5f) {
            for (float y = 0.25f; y <= 0.75f; y += 0.5f) {
                ArFrame_hitTest(ar_session_, ar_frame_, viewportWidth * x, viewportHeight * y, hits);
                ArHitResultList_getSize(ar_session_, hits, &size);
                for (int i = 0; i < size; i++) {
                    ArTrackable* trackable = 0;
                    ArHitResultList_getItem(ar_session_, hits, i, hit);
                    ArHitResult_acquireTrackable(ar_session_, hit, &trackable);
                    ArTrackableType type = AR_TRACKABLE_NOT_VALID;
                    ArTrackable_getType(ar_session_, trackable, &type);
                    if (type == AR_TRACKABLE_POINT) {

                        ArPoint_getPose(ar_session_, ArAsPoint(trackable), ar_pose);
                        ArPose_getPoseRaw(ar_session_, ar_pose, data);
                        glm::vec3 position(data[4], data[5], data[6]);

                        id3d pos;
                        pos.matrix = GetMatrix(ar_pose);
                        float density = ANCHOR_DENSITY_BASE;
                        for (pos.layer = 0; pos.layer < ANCHOR_LAYERS; pos.layer++) {
                            pos.x = static_cast<int>(position.x / density);
                            pos.y = static_cast<int>(position.y / density);
                            pos.z = static_cast<int>(position.z / density);
                            valid = true;
                            if (ar_anchor_list.find(pos) == ar_anchor_list.end()) {
                                ArStatus ret = ArTrackable_acquireNewAnchor(ar_session_, trackable, ar_pose, &ar_anchor_);
                                if (ret == AR_SUCCESS) {
                                    if (ar_zero_.second == 0) {
                                        ar_zero_.first = pos;
                                        ar_zero_.second = ar_anchor_;
                                        break;
                                    }

                                    ar_anchor_list[pos] = ar_anchor_;
                                    while (true) {
                                        int count = 0;
                                        id3d far = pos;
                                        for (auto& anchor : ar_anchor_list) {
                                            if (anchor.first.layer == pos.layer) {
                                                if (Diff(anchor.first, pos) > Diff(far, pos)) {
                                                    far = anchor.first;
                                                }
                                                count++;
                                            }
                                        }
                                        if (count > ANCHOR_CACHE) {
                                            ArAnchor_detach(ar_session_, ar_anchor_list[far]);
                                            ArAnchor_release(ar_anchor_list[far]);
                                            ar_anchor_list.erase(far);
                                        } else {
                                            break;
                                        }
                                    }
                                }
                            }
                            density *= ANCHOR_DENSITY_SCALE;
                        }
                    }
                    ArTrackable_release(trackable);
                }
            }
        }
        ArHitResultList_destroy(hits);
        ArHitResult_destroy(hit);
        ArPose_destroy(ar_pose);

        if (!valid && !GetActiveAnchors().empty()) {
            valid = true;
        }
        return valid;
    }

    void ARCore::UpdateFace(glm::mat4 matrix) {
#ifndef ARCORE_BACKPORT
        face_mesh.vertices.clear();
        face_mesh.normals.clear();
        face_mesh.uv.clear();
        face_mesh.indices.clear();
        points.clear();
        int32_t size = 0;
        ArTrackableList* faces = 0;
        ArTrackableList_create(ar_session_, &faces);
        ArSession_getAllTrackables(ar_session_, AR_TRACKABLE_FACE, faces);
        ArTrackableList_getSize(ar_session_, faces, &size);
        for (int32_t i = 0; i < size; i++) {
            int32_t count = 0;
            const float* vertices = 0;
            const float* normals = 0;
            ArTrackable* face = 0;
            ArTrackableList_acquireItem(ar_session_, faces, i, &face);
            ArAugmentedFace_getMeshVertices(ar_session_, ArAsFace(face), &vertices, &count);
            ArAugmentedFace_getMeshNormals(ar_session_, ArAsFace(face), &normals, &count);

            float data[7] = {0, 0, 0, 1, 0, 0, 0};
            ArPose *ar_pose;
            ArPose_create(ar_session_, data, &ar_pose);
            ArAugmentedFace_getCenterPose(ar_session_, ArAsFace(face), ar_pose);
            ArPose_getPoseRaw(ar_session_, ar_pose, data);

            GLCamera pose;
            pose.position = glm::vec3(data[4], data[5], data[6]);
            pose.rotation = glm::quat(data[3], data[0], data[1], data[2]);
            pose.scale = glm::vec3(1);
            glm::mat4 transform = pose.GetTransformation();
            for (int j = 0; j < count; j++) {
                glm::vec4 point = glm::vec4(vertices[j * 3 + 0],
                                            vertices[j * 3 + 1],
                                            vertices[j * 3 + 2],
                                            1.0f);
                point = transform * point;
                point /= fabs(point.w);
                point.w = 1.0f;
                face_mesh.vertices.push_back(point);
                face_mesh.normals.push_back(glm::vec3(normals[j * 3 + 0],
                                                      normals[j * 3 + 1],
                                                      normals[j * 3 + 2]));

                point = matrix * point;
                point /= fabs(point.w);
                face_mesh.uv.push_back(0.5f * glm::vec2(point.x, point.y) + 0.5f);
            }

            const uint16_t* indices = 0;
            int32_t triangles = 0;
            ArAugmentedFace_getMeshTriangleIndices(ar_session_, ArAsFace(face), &indices, &triangles);
            for (int j = 0; j < triangles; j++) {
                if (face_not_all) {
                    bool ok = true;
                    for (int l = j * 3 + 0; l < j * 3 + 3; l++)
                    {
                        if ((indices[l] == 13) || (indices[l] == 14))
                            ok = false;
                        if ((indices[l] == 78) || (indices[l] == 95))
                            ok = false;
                        if ((indices[l] >= 80) && (indices[l] <= 82))
                            ok = false;
                        if ((indices[l] == 87) || (indices[l] == 88))
                            ok = false;
                        if ((indices[l] == 178) || (indices[l] == 191))
                            ok = false;
                        if ((indices[l] == 308) || (indices[l] == 324))
                            ok = false;
                        if ((indices[l] >= 310) && (indices[l] <= 312))
                            ok = false;
                        if ((indices[l] == 317) || (indices[l] == 318))
                            ok = false;
                        if ((indices[l] == 402) || (indices[l] == 415))
                            ok = false;
                    }
                    if (!ok)
                        continue;
                }
                face_mesh.indices.push_back(indices[j * 3 + 0]);
                face_mesh.indices.push_back(indices[j * 3 + 1]);
                face_mesh.indices.push_back(indices[j * 3 + 2]);
                points.push_back(glm::vec4(face_mesh.vertices[indices[j * 3 + 0]], 1.0f));
                points.push_back(glm::vec4(face_mesh.vertices[indices[j * 3 + 1]], 1.0f));
                points.push_back(glm::vec4(face_mesh.vertices[indices[j * 3 + 1]], 1.0f));
                points.push_back(glm::vec4(face_mesh.vertices[indices[j * 3 + 2]], 1.0f));
                points.push_back(glm::vec4(face_mesh.vertices[indices[j * 3 + 2]], 1.0f));
                points.push_back(glm::vec4(face_mesh.vertices[indices[j * 3 + 0]], 1.0f));
            }

            ArPose_destroy(ar_pose);
            ArTrackable_release(face);
        }
        ArTrackableList_destroy(faces);
#endif
    }

    // Depth front end for camera-only (depth from motion) and ToF sessions.
    //
    // - Only fresh raw depth frames are fused: ARCore updates raw depth about 10 times
    //   per second and the frames in between are reprojections of old data
    //   (arcore_c_api.h, ArFrame_acquireRawDepthImage16Bits). Frames without fresh depth
    //   return no points, so app.cc skips them.
    // - Raw depth (16-bit mm) with confidence >= threshold is fused; the confidence goes
    //   into the point's 4th component (Tango3DR's XYZC confidence).
    // - The smoothed AUTOMATIC depth (median-filtered, efea274) refines confident raw
    //   pixels and fills low-confidence pixels that lie between confident neighbours.
    // - Sparse feature points are used only when the Depth API is unavailable; they are
    //   never mixed into dense depth (efea274). No feature-point gate on depth (R4).
    // - Back-projection uses the texture intrinsics and the physical camera pose (R5).
    // - Every image is read with its own row and pixel stride (R6).
    void ARCore::UpdateFeaturePoints() {
        points.clear();
        last_points_request_ns_ = frame_timestamp_ns;
        if (!UpdateAnchor()) {
            return;
        }
        has_coordinate_system_ = true;

        // Every fused frame stores its colour frame in the dataset, and all of them must
        // have the same size. So with CPU-image colour, fuse only frames whose colour came
        // from the CPU image (not the GPU-readback fallback after a failed
        // ArFrame_acquireCameraImage, nor the cheap frame WillFuse() asked for).
        if (use_cpu_image_ && !face_mode_ && (cpu_image_ns_ != frame_timestamp_ns)) {
            return;
        }

        if (!useDepth) {
            ArPointCloud *ar_point_cloud = nullptr;
            if (ArFrame_acquirePointCloud(ar_session_, ar_frame_, &ar_point_cloud) == AR_SUCCESS) {
                int32_t number_of_points = 0;
                const float *point_cloud_data;
                ArPointCloud_getNumberOfPoints(ar_session_, ar_point_cloud, &number_of_points);
                ArPointCloud_getData(ar_session_, ar_point_cloud, &point_cloud_data);
                for (int i = 0; i < number_of_points * 4; i += 4) {
                    points.push_back(glm::vec4(point_cloud_data[i + 0], point_cloud_data[i + 1],
                                               point_cloud_data[i + 2], point_cloud_data[i + 3]));
                }
                ArPointCloud_release(ar_point_cloud);
            }
            return;
        }

        if (tracking_state_ != AR_TRACKING_STATE_TRACKING) {
            return;
        }

        camera.InitARCore(ar_session_, ar_frame_);
        ArImage* image = nullptr;
        int result = ArFrame_acquireRawDepthImage16Bits(ar_session_, ar_frame_, &image);
        depth_telemetry.acquire_status = result;
        if ((result != AR_SUCCESS) || !image) {
            depth_telemetry.unavailable_frames++;
            return;
        }
        DepthPlane depth;
        if (!depth.Read(ar_session_, image, 2)) {
            ArImage_release(image);
            depth_telemetry.unavailable_frames++;
            return;
        }
        // ARCore documents ~10 new raw depth images per second, with reprojections in
        // between that keep the old timestamp. On the S20 FE with ARCore 1.57 the
        // timestamp changes on every camera frame (30/s), so also fuse at most every
        // kMinFusedIntervalNs (100 ms = ARCore's documented update rate).
        if ((depth.timestamp == lastDepthTimestamp) ||
            (frame_timestamp_ns - last_fused_ns_ < kMinFusedIntervalNs)) {
            ArImage_release(image);
            depth_telemetry.repeated_frames++;
            return;
        }
        lastDepthTimestamp = depth.timestamp;
        last_fused_ns_ = frame_timestamp_ns;
        depth_telemetry.fresh_frames++;
        depth_telemetry.width = depth.width;
        depth_telemetry.height = depth.height;

        DepthPlane conf;
        ArImage* confidenceImage = nullptr;
        bool hasConfidence = false;
        if (ArFrame_acquireRawDepthConfidenceImage(ar_session_, ar_frame_, &confidenceImage) == AR_SUCCESS) {
            hasConfidence = conf.Read(ar_session_, confidenceImage, 1) &&
                            (conf.width == depth.width) && (conf.height == depth.height);
        }

        DepthPlane smooth;
        ArImage* smoothImage = nullptr;
        bool hasSmooth = false;
        if (!has_depth_sensor &&
            (ArFrame_acquireDepthImage16Bits(ar_session_, ar_frame_, &smoothImage) == AR_SUCCESS)) {
            hasSmooth = smooth.Read(ar_session_, smoothImage, 2) &&
                        (smooth.width == depth.width) && (smooth.height == depth.height);
        }

        const int minConfidence = has_depth_sensor ? kMinConfidenceTof : kMinConfidenceSfm;
        const float maxErrorFilter = resolution * 3.0f;
        const float maxErrorHoles = resolution * 3.0f;
        const float maxErrorWalls = resolution * 3.0f;
        const glm::mat4 sensor2world = glm::inverse(GetZeroTransform()) * sensor_pose_;
        const float su = depth_intr_w_ > 0 ? depth_intr_w_ / (float)depth.width : 1.0f;
        const float sv = depth_intr_h_ > 0 ? depth_intr_h_ / (float)depth.height : 1.0f;
        if (depth_fx_ <= 0 || depth_fy_ <= 0) {
            if (confidenceImage) ArImage_release(confidenceImage);
            if (smoothImage) ArImage_release(smoothImage);
            ArImage_release(image);
            return;
        }

        if (!logged_backprojection_) {
            // One-time check: back-project a few pixels at 1 m with the new method and with
            // the old display-projection method (ToPoint before step 2) and log the distance.
            logged_backprojection_ = true;
            glm::dmat4 screen2world = glm::inverse(projection_mat * view_mat);
            double len = 100 - 0.001;
            const int xs[3] = {depth.width / 2, depth.width / 4, 3 * depth.width / 4};
            const int ys[3] = {depth.height / 2, depth.height / 4, 3 * depth.height / 4};
            for (int i = 0; i < 3; i++) {
                glm::dvec2 t = camera.Transform(xs[i], ys[i], depth.width, depth.height);
                glm::dvec4 p0 = screen2world * glm::dvec4(t, 0, 1);
                p0 /= glm::abs(p0.w);
                glm::dvec4 p1 = screen2world * glm::dvec4(t, 1, 1);
                p1 /= glm::abs(p1.w);
                glm::dvec4 old = p0 + (p1 - p0) / len * 1.0;
                glm::vec4 now = BackProject(sensor2world, (xs[i] + 0.5f) * su - 0.5f, (ys[i] + 0.5f) * sv - 0.5f, 1.0f, 1.0f);
                CONFIG_LOG("back-projection check, depth pixel (%d,%d) of %dx%d at 1 m: new (%.3f %.3f %.3f) old (%.3f %.3f %.3f) diff %.1f mm",
                           xs[i], ys[i], depth.width, depth.height, now.x, now.y, now.z, old.x, old.y, old.z,
                           1000.0 * glm::distance(glm::dvec3(now), glm::dvec3(old)));
            }
            CONFIG_LOG("depth intrinsics (texture %dx%d): fx %.1f fy %.1f cx %.1f cy %.1f", depth_intr_w_, depth_intr_h_,
                       depth_fx_, depth_fy_, depth_cx_, depth_cy_);
        }

        std::vector<glm::vec3> refused;
        std::map<std::pair<int, int>, double> edges2d;
        glm::vec3 cam = glm::inverse(view_mat)[3];
        float maxY = INT_MIN;
        std::map<int, float> distances;
        std::map<std::pair<int, int>, float> distancesLocal;
        int sampled = 0, valid = 0, confident = 0, filledCount = 0, outliers = 0, rangeRejects = 0;

        // depth pixel -> (u, v) in texture pixels (pixel centres)
        auto toPoint = [&](int x, int y, float d, float w) {
            return BackProject(sensor2world, (x + 0.5f) * su - 0.5f, (y + 0.5f) * sv - 0.5f, d, w);
        };
        auto isConfident = [&](int x, int y) {
            return !hasConfidence || conf.Confidence(x, y) >= minConfidence;
        };

        float step = 1;
        int margin = has_depth_sensor ? glm::max(0, (depth.width - depth.height) / 2) : 0;
        if (depth.width > 240) step = depth.width / 240.0f;
        for (float fy = 0; fy < depth.height; fy += step) {
            for (float fx = margin; fx < depth.width - margin; fx += step) {
                int x = (int)fx;
                int y = (int)fy;
                if ((x < 4) && (y == 0))
                    continue;
                sampled++;

                uint16_t rawMm = depth.Depth(x, y);
                if (rawMm > 0) valid++;
                uint16_t smoothMm = 0;
                bool smoothOk = false;
                if (hasSmooth) {
                    smoothMm = smooth.Depth(x, y);
                    bool filled = false;
                    smoothOk = FilterAutomaticDepth(smooth, x, y, smoothMm, filled);
                }

                double d;
                float weight;
                if ((rawMm > 0) && isConfident(x, y)) {
                    confident++;
                    if (!SupportedByNeighbours(depth, hasConfidence ? &conf : nullptr, minConfidence, x, y, rawMm)) {
                        outliers++;
                        continue;
                    }
                    d = rawMm * 0.001;
                    weight = hasConfidence ? conf.Confidence(x, y) / 255.0f : 1.0f;
                    //filter depth noise with the smoothed depth
                    if (smoothOk && (fabs(d - smoothMm * 0.001) < maxErrorFilter)) {
                        d = smoothMm * 0.001;
                    }
                } else if (smoothOk) {
                    //get nearest point with high confidence in 4 directions
                    bool left = false, right = false, up = false, down = false;
                    glm::vec3 c, l, r, u, dn;
                    for (int tx = x; tx >= 0; tx--) {
                        if (depth.Depth(tx, y) > 0 && isConfident(tx, y)) {
                            l = glm::vec3(tx, y, depth.Depth(tx, y) * 0.001f);
                            left = true;
                            break;
                        }
                    }
                    for (int tx = x; tx < depth.width; tx++) {
                        if (depth.Depth(tx, y) > 0 && isConfident(tx, y)) {
                            r = glm::vec3(tx, y, depth.Depth(tx, y) * 0.001f);
                            right = true;
                            break;
                        }
                    }
                    for (int ty = y; ty >= 0; ty--) {
                        if (depth.Depth(x, ty) > 0 && isConfident(x, ty)) {
                            u = glm::vec3(x, ty, depth.Depth(x, ty) * 0.001f);
                            up = true;
                            break;
                        }
                    }
                    for (int ty = y; ty < depth.height; ty++) {
                        if (depth.Depth(x, ty) > 0 && isConfident(x, ty)) {
                            dn = glm::vec3(x, ty, depth.Depth(x, ty) * 0.001f);
                            down = true;
                            break;
                        }
                    }
                    c = glm::vec3(x, y, smoothMm * 0.001f);

                    //"closed" holes filling
                    bool horizontal = false, vertical = false;
                    if (left && right) {
                        glm::vec3 v = glm::lerp(l, r, (c.x - l.x) / (r.x - l.x));
                        if (fabs(v.z - c.z) < maxErrorHoles) {
                            horizontal = true;
                        }
                    }
                    if (up && down) {
                        // R7: interpolate along y (it used x, which is constant here: 0/0)
                        glm::vec3 v = glm::lerp(u, dn, (c.y - u.y) / (dn.y - u.y));
                        if (fabs(v.z - c.z) < maxErrorHoles) {
                            vertical = true;
                        }
                    }
                    if (!horizontal && !vertical) {
                        //store the refused point to process later
                        if ((c.z >= kMinDepth) && (c.z <= kMaxDepth))
                            refused.emplace_back(toPoint(x, y, c.z - offset, 0.5f));

                        //mark edge points for wall validation
                        if (up && !down) edges2d[std::pair<int, int>(u.x, u.y)] = u.z;
                        if (!up && down) edges2d[std::pair<int, int>(dn.x, dn.y)] = dn.z;
                        if (left && !right) edges2d[std::pair<int, int>(l.x, l.y)] = l.z;
                        if (!left && right) edges2d[std::pair<int, int>(r.x, r.y)] = r.z;
                        continue;
                    }
                    d = c.z;
                    weight = 0.5f;
                    filledCount++;
                } else {
                    continue;
                }

                if ((d < kMinDepth) || (d > kMaxDepth) || (d <= 0.05)) {
                    rangeRejects++;
                    continue;
                }

                //add point into output
                d -= offset;
                glm::vec4 p = toPoint(x, y, (float)d, weight);
                if (maxY < p.y) maxY = p.y;
                points.emplace_back(p);

                if (!has_depth_sensor) {
                    // R8: the horizontal direction around the camera; ARCore's world is Y-up
                    int dir = (int)glm::degrees(atan2(p.z - cam.z, p.x - cam.x));
                    float dst = glm::distance(cam, glm::vec3(p));
                    if (distances.find(dir) == distances.end()) {
                        distances[dir] = dst;
                    } else if (distances[dir] > dst) {
                        distances[dir] = dst;
                    }
                    std::pair<int, int> key;
                    key.first = dir;
                    key.second = (int)(p.y * 10);
                    if (distancesLocal.find(key) == distancesLocal.end()) {
                        distancesLocal[key] = dst;
                    } else if (distancesLocal[key] > dst) {
                        distancesLocal[key] = dst;
                    }
                }
            }
        }

        //convert edge points into 3D space
        std::vector<glm::vec3> edges3d;
        for (std::pair<const std::pair<int, int>, double>& e : edges2d) {
            edges3d.emplace_back(toPoint(e.first.first, e.first.second, (float)e.second - offset, 1.0f));
        }

        //add wall points
        for (glm::vec3& r : refused) {
            bool ok = false;
            glm::vec3 v(INT_MIN);
            for (glm::vec3& p : edges3d) {
                if ((r.y > p.y) && (r.y < maxY)) {
                    float x = fabs(p.x - r.x);
                    float z = fabs(p.z - r.z);
                    if (x * x + z * z < maxErrorWalls * maxErrorWalls) {
                        if (v.y < p.y) {
                            ok = true;
                            v = p;
                        }
                    }
                }
            }
            if (ok) {
                int dir = (int)glm::degrees(atan2(v.z - cam.z, v.x - cam.x));
                if (distances.find(dir) != distances.end()) {
                    float dst = glm::distance(cam, v);
                    if ((distances[dir] - maxErrorWalls < dst)) {
                        std::pair<int, int> key;
                        key.first = dir;
                        key.second = (int)(r.y * 10);
                        if (distancesLocal.find(key) == distancesLocal.end()) {
                            points.emplace_back(r, 0.5f);
                        } else if (distancesLocal[key] + maxErrorWalls > dst) {
                            points.emplace_back(r, 0.5f);
                        }
                    }
                }
            }
        }

        depth_telemetry.sampled = sampled;
        depth_telemetry.valid = valid;
        depth_telemetry.confident = confident;
        depth_telemetry.hole_filled = filledCount;
        depth_telemetry.rejected_outlier = outliers;
        depth_telemetry.rejected_range = rangeRejects;
        depth_telemetry.accepted = (int)points.size();

        //cleanup
        if (confidenceImage) ArImage_release(confidenceImage);
        if (smoothImage) ArImage_release(smoothImage);
        ArImage_release(image);
    }

    // Motion and depth-quality guidance ("move slowly and sideways"). Depth from motion
    // needs parallax: sideways translation, not turning in place, and not so fast that
    // frames blur or tracking breaks. Called once per frame from Process().
    void ARCore::UpdateGuidance() {
        // motion from the physical camera pose
        glm::vec3 position = glm::vec3(sensor_pose_[3]);
        glm::quat rotation = glm::quat_cast(glm::mat3(sensor_pose_));
        bool tracking = tracking_state_ == AR_TRACKING_STATE_TRACKING;
        if (tracking && last_motion_ns > 0 && frame_timestamp_ns > last_motion_ns) {
            float dt = (frame_timestamp_ns - last_motion_ns) * 1e-9f;
            if (dt < 0.5f) {
                float lin = glm::distance(position, last_position) / dt;
                glm::quat dq = glm::inverse(last_rotation) * rotation;
                float angle = 2.0f * acosf(glm::clamp(fabsf(dq.w), 0.0f, 1.0f));
                float ang = glm::degrees(angle) / dt;
                const float k = glm::clamp(dt / 0.3f, 0.0f, 1.0f);   // ~0.3 s smoothing
                linear_speed += (lin - linear_speed) * k;
                angular_speed += (ang - angular_speed) * k;
            }
        }
        if (tracking) {
            last_motion_ns = frame_timestamp_ns;
            last_position = position;
            last_rotation = rotation;
        } else {
            last_motion_ns = 0;
        }

        // depth: fresh frames per second and the share of confident raw pixels
        if (useDepth && tracking) {
            ArImage* image = nullptr;
            if ((ArFrame_acquireRawDepthImage16Bits(ar_session_, ar_frame_, &image) == AR_SUCCESS) && image) {
                int64_t ts = 0;
                ArImage_getTimestamp(ar_session_, image, &ts);
                ArImage_release(image);
                if (ts != stats_depth_timestamp_) {
                    float dt = stats_depth_timestamp_ > 0 ? (ts - stats_depth_timestamp_) * 1e-9f : 0;
                    stats_depth_timestamp_ = ts;
                    stats_fresh_++;
                    if (dt > 0 && dt < 2) fresh_rate += (1.0f / dt - fresh_rate) * 0.2f;
                    const int minConfidence = has_depth_sensor ? kMinConfidenceTof : kMinConfidenceSfm;
                    ArImage* confImage = nullptr;
                    if (ArFrame_acquireRawDepthConfidenceImage(ar_session_, ar_frame_, &confImage) == AR_SUCCESS) {
                        DepthPlane c;
                        if (c.Read(ar_session_, confImage, 1)) {
                            int good = 0, total = 0;
                            for (int y = 0; y < c.height; y += 2) {
                                for (int x = 0; x < c.width; x += 2) {
                                    total++;
                                    if (c.Confidence(x, y) >= minConfidence) good++;
                                }
                            }
                            float coverage = total ? good / (float)total : 0;
                            depth_coverage += (coverage - depth_coverage) * 0.2f;
                        }
                        ArImage_release(confImage);
                    }
                }
            }
            // no new depth for a while: let the rate decay
            if (stats_depth_timestamp_ > 0 && frame_timestamp_ns - stats_depth_timestamp_ > 500000000LL)
                fresh_rate *= 0.95f;
            ArImage* smoothImage = nullptr;
            if ((ArFrame_acquireDepthImage16Bits(ar_session_, ar_frame_, &smoothImage) == AR_SUCCESS) && smoothImage) {
                int64_t ts = 0;
                ArImage_getTimestamp(ar_session_, smoothImage, &ts);
                ArImage_release(smoothImage);
                depth_telemetry.smooth_frames++;
                if (ts != lastSmoothTimestamp) {
                    lastSmoothTimestamp = ts;
                    depth_telemetry.smooth_fresh++;
                }
            }
        }
        if (tracking) {
            if (tracking_since_ns_ == 0) tracking_since_ns_ = frame_timestamp_ns;
        } else {
            tracking_since_ns_ = 0;
        }

        int candidate = HINT_NONE;
        if (!tracking) {
            if (tracking_failure_ == AR_TRACKING_FAILURE_REASON_EXCESSIVE_MOTION) candidate = HINT_TOO_FAST;
            else if (tracking_failure_ == AR_TRACKING_FAILURE_REASON_INSUFFICIENT_FEATURES) candidate = HINT_FEW_FEATURES;
            else if (tracking_failure_ == AR_TRACKING_FAILURE_REASON_INSUFFICIENT_LIGHT) candidate = HINT_DARK;
        } else if ((angular_speed > 50.0f) || (linear_speed > 0.6f)) {
            candidate = HINT_TOO_FAST;
        } else if ((angular_speed > 15.0f) && (linear_speed < 0.04f)) {
            candidate = HINT_TURNING;
        } else if (useDepth && (frame_timestamp_ns - tracking_since_ns_ > 3000000000LL) &&
                   ((fresh_rate < 2.0f) || (depth_coverage < 0.10f))) {
            candidate = HINT_LITTLE_DEPTH;
        }

        // show a hint after it has held for 0.5 s; keep it at least 1.5 s
        int shown = g_hint;
        if (candidate != pending_hint) {
            pending_hint = candidate;
            hint_since_ns = frame_timestamp_ns;
        }
        int64_t held = frame_timestamp_ns - hint_since_ns;
        if ((candidate != shown) && (held > 500000000LL)) {
            if ((candidate != HINT_NONE) || (frame_timestamp_ns - hint_shown_ns_ > 1500000000LL)) {
                g_hint = candidate;
                hint_shown_ns_ = frame_timestamp_ns;
            }
        }
    }

    void ARCore::LogTelemetry() {
        frames_since_log++;
        if (last_log_ns == 0) {
            last_log_ns = frame_timestamp_ns;
            return;
        }
        int64_t elapsed = frame_timestamp_ns - last_log_ns;
        if (elapsed < 1000000000LL)
            return;
        float s = elapsed * 1e-9f;
        const DepthTelemetry& t = depth_telemetry;
        DEPTH_LOG("fps %.1f track %s/%s | raw depth new %.1f/s fused %.1f/s repeat %.1f/s unavail %.1f/s"
                  " | smooth ok %.1f/s new %.1f/s | %dx%d valid %d conf %d pts %d filled %d outl %d range %d"
                  " | coverage %.2f rate %.1f | ang %.0f deg/s lin %.2f m/s | hint %d | colour frames %.1f/s fail %lld, %.0f ms | texture fx %.1f fy %.1f cx %.1f cy %.1f",
                  frames_since_log / s,
                  tracking_state_ == AR_TRACKING_STATE_TRACKING ? "ok" : (tracking_state_ == AR_TRACKING_STATE_PAUSED ? "paused" : "stopped"),
                  TrackingFailureName(tracking_failure_),
                  (stats_fresh_ - last_log_stats_fresh_) / s,
                  (t.fresh_frames - last_log_fresh) / s, (t.repeated_frames - last_log_repeat) / s,
                  (t.unavailable_frames - last_log_unavail) / s,
                  (t.smooth_frames - last_log_smooth) / s, (t.smooth_fresh - last_log_smooth_fresh) / s,
                  t.width, t.height, t.valid, t.confident, t.accepted, t.hole_filled, t.rejected_outlier,
                  t.rejected_range, depth_coverage, fresh_rate, angular_speed, linear_speed, (int)g_hint,
                  (t.camera_images - last_log_images) / s, (long long)t.camera_image_failures, colour_ms_,
                  depth_fx_, depth_fy_, depth_cx_, depth_cy_);
        last_log_ns = frame_timestamp_ns;
        frames_since_log = 0;
        last_log_stats_fresh_ = stats_fresh_;
        last_log_fresh = t.fresh_frames;
        last_log_repeat = t.repeated_frames;
        last_log_unavail = t.unavailable_frames;
        last_log_smooth = t.smooth_frames;
        last_log_smooth_fresh = t.smooth_fresh;
        last_log_images = t.camera_images;
    }
}

// Scanning hint for the UI (scanner/.../main/ScanGuidance.java). Lives here so that it
// needs no change in app.cc.
extern "C" JNIEXPORT jint JNICALL
Java_com_lvonasek_arcore3dscanner_main_ScanGuidance_nativeGetHint(JNIEnv*, jclass) {
    return oc::ARCore::GetHint();
}
