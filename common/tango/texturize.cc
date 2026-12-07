#include <algorithm>
#include <memory>
#include <sstream>
#include <sys/stat.h>
#include <time.h>
#include <turbojpeg.h>
#include "data/file3d.h"
#include "data/image.h"
#include "gl/camera.h"
#include "tango/texturize.h"
#include "thread/errors.h"
namespace oc {

    namespace {
        // Texture frames are written here, on the reconstruction worker thread (not the
        // render thread). 95 instead of image.cc's 85: these JPEGs are the only colour
        // source for the final texture. Chroma must stay 4:4:4: Image::JPG2YUV, which feeds
        // the frames to Tango3DR texturing, assumes full-size U and V planes.
        const int kTextureFrameJpegQuality = 95;

        // A frame is left out of texturing when it is much blurrier than the frames just
        // before and after it in the dataset (motion blur): sharpness < kBlurRatio *
        // median of the +-kBlurWindow neighbours, and a kept neighbour within
        // kBlurWindow frames saw the same area (camera within kCoverDistance and
        // kCoverAngle), so the blurred frame is not the only view of that area.
        const float kBlurRatio = 0.6f;
        const int kBlurWindow = 3;
        const float kCoverDistance = 0.15f;   // m
        const float kCoverAngle = 15.0f;      // degrees

        bool WriteFrameJpeg(const unsigned char* rgba, int width, int height, const std::string& filename, int quality) {
            tjhandle handle = tjInitCompress();
            if (!handle)
                return false;
            unsigned char* dst = nullptr;
            unsigned long size = 0;
            int ret = tjCompress2(handle, const_cast<unsigned char*>(rgba), width, 0, height,
                                  TJPF_RGBA, &dst, &size, TJSAMP_444, quality, TJFLAG_BOTTOMUP | TJFLAG_FASTDCT);
            bool ok = (ret == 0) && dst && Dataset::WriteFile(filename, dst, size);
            if (dst) tjFree(dst);
            tjDestroy(handle);
            return ok;
        }

        // Frame info file: see Dataset::ReadFrameInfo.
        int ReadFrameInfo(Dataset* dataset, int index, double* values) {
            return dataset->ReadFrameInfo(index, values);
        }

        // Frames of the whole dataset (0..count-1) minus the motion-blurred ones (see
        // kBlurRatio). Datasets without sharpness values (older scans) keep all frames.
        std::vector<int> LeaveOutBlurredFrames(Dataset* dataset, int count) {
            std::vector<float> sharpness(count);
            std::vector<glm::mat4> pose(count);
            for (int i = 0; i < count; i++) {
                double info[6];
                sharpness[i] = ReadFrameInfo(dataset, i, info) >= 2 ? (float)info[1] : -1.0f;
                pose[i] = dataset->ReadPose(i)[COLOR_CAMERA];
            }
            //a neighbour only counts as cover if its JPEG exists and is not empty
            std::vector<bool> readable(count, false);
            for (int i = 0; i < count; i++) {
                struct stat info;
                readable[i] = (stat(dataset->GetFileName(i, ".jpg").c_str(), &info) == 0) && (info.st_size > 0);
            }
            std::vector<bool> blurred(count, false);
            for (int i = 0; i < count; i++) {
                std::vector<float> window;
                for (int j = std::max(0, i - kBlurWindow); j <= std::min(count - 1, i + kBlurWindow); j++)
                    if ((j != i) && (sharpness[j] >= 0)) window.push_back(sharpness[j]);
                if ((sharpness[i] < 0) || (window.size() < 2))
                    continue;
                std::nth_element(window.begin(), window.begin() + window.size() / 2, window.end());
                blurred[i] = sharpness[i] < kBlurRatio * window[window.size() / 2];
            }
            std::vector<int> output;
            for (int i = 0; i < count; i++) {
                bool covered = false;
                for (int j = std::max(0, i - kBlurWindow); blurred[i] && !covered &&
                                                           (j <= std::min(count - 1, i + kBlurWindow)); j++) {
                    if ((j == i) || blurred[j] || !readable[j]) continue;
                    float distance = glm::distance(glm::vec3(pose[i][3]), glm::vec3(pose[j][3]));
                    glm::quat a = glm::quat_cast(glm::mat3(pose[i]));
                    glm::quat b = glm::quat_cast(glm::mat3(pose[j]));
                    float angle = glm::degrees(2.0f * acosf(glm::clamp(fabsf(glm::dot(a, b)), 0.0f, 1.0f)));
                    covered = (distance < kCoverDistance) && (angle < kCoverAngle);
                }
                if (!covered)
                    output.push_back(i);
            }
            LOGI("Texturing with %d of %d frames (%d blurred frames left out)",
                 (int)output.size(), count, count - (int)output.size());
            return output;
        }

        // Variance of the Laplacian of the luma on a 4x subsampled grid: a standard
        // focus / motion-blur measure (higher = sharper), like the texture measure in
        // tools/mesh_stats.py. Stored in <frame>.tms; ApplyFrames leaves out blurred frames.
        float Sharpness(const unsigned char* d, int w, int h) {
            auto luma = [&](int x, int y) {
                const unsigned char* p = d + (y * w + x) * 4;
                return (77 * p[0] + 150 * p[1] + 29 * p[2]) >> 8;
            };
            double sum = 0, sum2 = 0;
            long count = 0;
            for (int y = 2; y < h - 2; y += 4) {
                for (int x = 2; x < w - 2; x += 4) {
                    int lap = luma(x - 2, y) + luma(x + 2, y) + luma(x, y - 2) + luma(x, y + 2) - 4 * luma(x, y);
                    sum += lap;
                    sum2 += (double)lap * lap;
                    count++;
                }
            }
            if (count == 0) return 0;
            double mean = sum / count;
            return (float)(sum2 / count - mean * mean);
        }
    }

    TangoTexturize::TangoTexturize() : poses(0), context(nullptr), width(0), height(0),
                                       meshSimplification(10),
                                       scale(1),
                                       textureCount(4),
                                       textureResolution(2048),
                                       useDistortion(false) {}

    void TangoTexturize::Add(Image *image, double timestamp, Tango3DR_CameraCalibration *camera,
                             const std::vector<glm::mat4>& matrix, Dataset* dataset) {
        if (poses == 0)
            UpdatePoses(dataset);

        //save frame: JPEG encoding, the sharpness measure and the file writes run on the
        //dataset writer thread (review P3), from a copy of the frame (the GL thread
        //replaces frame_image with the next frame)
        width = image->GetWidth();
        height = image->GetHeight();
        int index = poses;
        int w = width, h = height;
        auto rgba = std::make_shared<std::vector<unsigned char> >(image->GetData(), image->GetData() + (size_t)w * h * 4);
        double cx = camera->cx, cy = camera->cy, fx = camera->fx, fy = camera->fy;
        std::string jpg = dataset->GetFileName(index, ".jpg");
        std::string tms = dataset->GetFileName(index, ".tms");
        dataset->Post([rgba, w, h, index, jpg, tms, timestamp, cx, cy, fx, fy] {
            struct timespec t0, t1, t2;
            clock_gettime(CLOCK_MONOTONIC, &t0);
            if (!WriteFrameJpeg(rgba->data(), w, h, jpg, kTextureFrameJpegQuality))
                Errors::Report("texture frame JPEG", index);
            clock_gettime(CLOCK_MONOTONIC, &t1);

            //sharpness (used by ApplyFrames to leave out blurred frames)
            float value = Sharpness(rgba->data(), w, h);
            clock_gettime(CLOCK_MONOTONIC, &t2);
            LOGI("texture frame %d: %dx%d, jpeg %.0f ms, sharpness %.0f (%.0f ms)", index, w, h,
                 (t1.tv_sec - t0.tv_sec) * 1e3 + (t1.tv_nsec - t0.tv_nsec) * 1e-6, value,
                 (t2.tv_sec - t1.tv_sec) * 1e3 + (t2.tv_nsec - t1.tv_nsec) * 1e-6);

            //timestamp, sharpness and this frame's intrinsics (autofocus moves them;
            //ApplyFrames and Undo use them per frame): "timestamp sharpness cx cy fx fy"
            char buffer[256];
            int size = snprintf(buffer, sizeof(buffer), "%lf %f %lf %lf %lf %lf", timestamp, value, cx, cy, fx, fy);
            Dataset::WriteFileReported(tms, buffer, (size_t)std::max(0, size));
        });

        //save transform
        dataset->WritePose(index, matrix);

        //save state
        poses++;
        dataset->WriteState(poses, width, height, camera->cx, camera->cy, camera->fx, camera->fy);
    }

    void TangoTexturize::ApplyDistortion(Tango3DR_CameraCalibration& camera, std::vector<float>& distortion) {
        if (useDistortion) {
            switch (distortion.size()) {
                case 3:
                    camera.calibration_type = TANGO_3DR_CALIBRATION_POLYNOMIAL_3_PARAMETERS;
                    camera.distortion[0] = distortion[0];
                    camera.distortion[1] = distortion[1];
                    camera.distortion[2] = distortion[2];
                    break;
                case 5:
                    camera.calibration_type = TANGO_3DR_CALIBRATION_POLYNOMIAL_5_PARAMETERS;
                    camera.distortion[0] = distortion[0];
                    camera.distortion[1] = distortion[1];
                    camera.distortion[2] = distortion[2];
                    camera.distortion[3] = distortion[3];
                    camera.distortion[4] = distortion[4];
                    break;
            }
        } else {
            camera.calibration_type = TANGO_3DR_CALIBRATION_POLYNOMIAL_3_PARAMETERS;
            camera.distortion[0] = 0;
            camera.distortion[1] = 0;
            camera.distortion[2] = 0;
        }
    }

    void TangoTexturize::ApplyFrames(Dataset* dataset) {
        UpdatePoses(dataset);
        ApplyFrames(dataset, LeaveOutBlurredFrames(dataset, poses));
    }

    void TangoTexturize::ApplyFrames(Dataset *dataset, std::vector<int> frames) {
        UpdatePoses(dataset);

        // No blur filter here: a caller that passes its own frame list (two-pass
        // texturing, postproc/texturize.cc) has kept exactly the frames needed to cover
        // the model. The full-dataset path above filters blurred frames.

        Tango3DR_ImageBuffer image;
        image.width = (uint32_t) width;
        image.height = (uint32_t) height;
        image.stride = (uint32_t) width;
        image.format = TANGO_3DR_HAL_PIXEL_FORMAT_YCrCb_420_SP;
        image.data = new unsigned char[width * height * 3];

        for (int i = 0; i < frames.size(); i++) {
            std::ostringstream ss;
            ss << "IMAGE ";
            ss << i + 1;
            ss << "/";
            ss << frames.size();
            SetEvent(ss.str());

            image.timestamp = 0;
            if (!dataset->HasPose(frames[i])) {
                //texturing with an identity pose would paint this frame in the wrong place
                Errors::Report("texture frame without pose", frames[i]);
                continue;
            }
            if (!Image::JPG2YUV(dataset->GetFileName(frames[i], ".jpg"), image.data, width, height)) {
                //unreadable frame: skip it instead of texturing with the previous frame's data
                Errors::Report("JPG2YUV", frames[i]);
                continue;
            }
            Tango3DR_Pose t3dr_image_pose = Extract3DRPose(dataset->ReadPose(frames[i])[COLOR_CAMERA]);
            t3dr_image_pose.translation[0] *= scale;
            t3dr_image_pose.translation[1] *= scale;
            t3dr_image_pose.translation[2] *= scale;

            //this frame's intrinsics (datasets before step 2: the last frame's, from state)
            double info[6];
            if (ReadFrameInfo(dataset, frames[i], info) == 6) {
                Tango3DR_CameraCalibration frameCamera = camera;
                frameCamera.cx = info[2];
                frameCamera.cy = info[3];
                frameCamera.fx = info[4];
                frameCamera.fy = info[5];
                Tango3DR_TexturingContext_setColorCalibration(context, &frameCamera);
            } else {
                //no per-frame intrinsics: the state calibration, not the previous frame's
                Tango3DR_TexturingContext_setColorCalibration(context, &camera);
            }
            Tango3DR_Status ret = Tango3DR_updateTexture(context, &image, &t3dr_image_pose);
            if (ret != TANGO_3DR_SUCCESS) {
                //this frame does not contribute; the others still can
                Errors::Report("Tango3DR_updateTexture", ret);
            }
        }
        delete[] image.data;
    }

    void TangoTexturize::Clear(Dataset* dataset) {
        poses = 0;
        dataset->WriteState(poses, width, height, camera.cx, camera.cy, camera.fx, camera.fy);
    }

    void TangoTexturize::DeleteLast(Dataset* dataset) {
        UpdatePoses(dataset);
        if (poses > 0) {
            poses--;
            dataset->WriteState(poses, width, height, camera.cx, camera.cy, camera.fx, camera.fy);
        }
    }

    Tango3DR_Pose TangoTexturize::Extract3DRPose(glm::mat4 matrix) {
        Tango3DR_Pose pose;
        glm::quat rotation = glm::quat_cast(matrix);
        pose.translation[0] = matrix[3][0];
        pose.translation[1] = matrix[3][1];
        pose.translation[2] = matrix[3][2];
        pose.orientation[0] = rotation[0];
        pose.orientation[1] = rotation[1];
        pose.orientation[2] = rotation[2];
        pose.orientation[3] = rotation[3];
        return pose;
    }

    int TangoTexturize::GetLatestIndex(Dataset* dataset) {
        UpdatePoses(dataset);
        return poses - 1;
    }

    bool TangoTexturize::Init(std::string filename, bool verbose, bool ignoreConfig) {
        if (verbose)
            SetEvent("MERGE");
        Tango3DR_Mesh mesh;
        Tango3DR_Status ret;
        ret = Tango3DR_Mesh_loadFromObj(filename.c_str(), &mesh);
        if (ret != TANGO_3DR_SUCCESS) {
            Errors::Report("Tango3DR_Mesh_loadFromObj", ret);
            if (verbose)
                SetEvent("");
            return false;
        }

        //prevent crash on saving empty model
        if (mesh.num_faces == 0) {
            ret = Tango3DR_Mesh_destroy(&mesh);
            if (ret != TANGO_3DR_SUCCESS)
                Errors::Report("Tango3DR_Mesh_destroy", ret);
            if (verbose)
                SetEvent("");
            return false;
        }

        //create texturing context
        ScaleMesh(&mesh, scale);
        bool ok = CreateContext(&mesh, verbose, ignoreConfig);
        ret = Tango3DR_Mesh_destroy(&mesh);
        if (ret != TANGO_3DR_SUCCESS)
            Errors::Report("Tango3DR_Mesh_destroy", ret);
        if (!ok && verbose)
            SetEvent("");
        return ok;
    }

    bool TangoTexturize::Process(std::string filename, bool verbose, bool poisson) {
        //texturize mesh
        if (verbose)
            SetEvent("UNWRAP");
        Tango3DR_Mesh mesh;
        Tango3DR_Status ret;
        ret = Tango3DR_getTexturedMesh(context, &mesh);
        if (ret != TANGO_3DR_SUCCESS) {
            Errors::Report("Tango3DR_getTexturedMesh", ret);
            DestroyContext();
            SetEvent("");
            return false;
        }

        //save
        if (verbose)
            SetEvent("CONVERT");
        ScaleMesh(&mesh, 1.0f / scale);
        ret = Tango3DR_Mesh_saveToObj(&mesh, filename.c_str());
        bool saved = ret == TANGO_3DR_SUCCESS;
        if (!saved)
            Errors::Report("Tango3DR_Mesh_saveToObj", ret);

        //cleanup
        ret = Tango3DR_Mesh_destroy(&mesh);
        if (ret != TANGO_3DR_SUCCESS)
            Errors::Report("Tango3DR_Mesh_destroy", ret);
        DestroyContext();
        if (!saved) {
            SetEvent("");
            return false;
        }

        //add alpha channel to textures
        if (poisson) {
            std::vector<Mesh> data;
            File3d(filename, false).ReadModel(INT_MAX, data);
            for (Mesh& m : data) {
                if (m.image && m.imageOwner && m.vertices.size()) {
                    //get color statistics
                    std::map<int, int> colors;
                    for (unsigned int x = 0; x < m.image->GetWidth(); x++) {
                        for (unsigned int y = 0; y < m.image->GetHeight(); y++) {
                            int c = m.image->GetColor(x, y);
                            if (colors.find(c) == colors.end()) {
                                colors[c] = 0;
                            }
                            colors[c]++;
                        }
                    }

                    //get the most used color
                    int best = 0;
                    int count = 0;
                    for (std::map<int, int>::const_iterator it = colors.begin(); it != colors.end(); ++it) {
                        if (count < it->second) {
                            count = it->second;
                            best = it->first;
                        }
                    }

                    //replace color with transparency
                    glm::ivec4 transparent(128, 128, 128, 0);
                    for (unsigned int x = 0; x < m.image->GetWidth(); x++) {
                        for (unsigned int y = 0; y < m.image->GetHeight(); y++) {
                            int c = m.image->GetColor(x, y);
                            if (c == best) {
                                m.image->DrawPixel(x, y, transparent);
                            }
                        }
                    }

                    //save texture
                    m.image->Write(m.image->GetName());
                }
            }
        }
        SetEvent("");
        return true;
    }

    void TangoTexturize::DestroyContext() {
        if (!context)
            return;
        Tango3DR_Status ret = Tango3DR_TexturingContext_destroy(context);
        if (ret != TANGO_3DR_SUCCESS)
            Errors::Report("Tango3DR_TexturingContext_destroy", ret);
        context = 0;
    }

    bool TangoTexturize::CreateContext(Tango3DR_Mesh* mesh, bool verbose, bool ignoreConfig) {
        if (verbose)
            SetEvent("SIMPLIFY");
        DestroyContext();
        Tango3DR_Config textureConfig = Tango3DR_Config_create(TANGO_3DR_CONFIG_TEXTURING);
        if (!textureConfig) {
            Errors::Report("Tango3DR_Config_create", 0);
            return false;
        }
        auto setInt = [&](const char* key, int value) {
            Tango3DR_Status ret = Tango3DR_Config_setInt32(textureConfig, key, value);
            if (ret != TANGO_3DR_SUCCESS)
                Errors::Report(key, ret);
            return ret == TANGO_3DR_SUCCESS;
        };
        bool ok = setInt("texturing_backend", TANGO_3DR_CPU_TEXTURING);
        if (ignoreConfig) {
            ok = ok && setInt("max_num_textures", 1);
            ok = ok && setInt("mesh_simplification_factor", 5);
            ok = ok && setInt("texture_size", 4096);
        } else {
            ok = ok && setInt("max_num_textures", textureCount);
            ok = ok && setInt("mesh_simplification_factor", meshSimplification);
            ok = ok && setInt("texture_size", textureResolution);
            if (ok) {
                Tango3DR_Status ret = Tango3DR_Config_setDouble(textureConfig, "min_resolution", 0.001 * scale);
                if (ret != TANGO_3DR_SUCCESS) {
                    Errors::Report("min_resolution", ret);
                    ok = false;
                }
            }
        }
        if (ok) {
            context = Tango3DR_TexturingContext_create(textureConfig, mesh);
            if (context == nullptr) {
                Errors::Report("Tango3DR_TexturingContext_create", 0);
                ok = false;
            }
        }
        Tango3DR_Config_destroy(textureConfig);
        return ok;
    }

    void TangoTexturize::UpdatePoses(Dataset* dataset) {
        dataset->ReadState(poses, width, height, cx, cy, fx, fy);

        camera.width = (uint32_t) width;
        camera.height = (uint32_t) height;
        camera.cx = cx;
        camera.cy = cy;
        camera.fx = fx;
        camera.fy = fy;

        std::vector<float> distortion = dataset->ReadDistortion();
        ApplyDistortion(camera, distortion);

        if (context) {
            Tango3DR_TexturingContext_setColorCalibration(context, &camera);
        }
    }

    void TangoTexturize::SetCalibration(Tango3DR_ReconstructionContext context, Dataset* dataset, int scale) {
        Tango3DR_CameraCalibration camera = GetCalibration(dataset, scale);
        Tango3DR_ReconstructionContext_setColorCalibration(context, &camera);
    }

    void TangoTexturize::SetCalibration(Tango3DR_ReconstructionContext context, Dataset* dataset, int index, int scale) {
        Tango3DR_CameraCalibration camera = GetCalibration(dataset, scale);
        //this frame's intrinsics (full-size pixels, step 2+): autofocus moves them during
        //a scan; datasets without them keep the state calibration (the last frame's)
        double info[6];
        if (dataset->ReadFrameInfo(index, info) == 6) {
            camera.cx = info[2] / (double)scale;
            camera.cy = info[3] / (double)scale;
            camera.fx = info[4] / (double)scale;
            camera.fy = info[5] / (double)scale;
        }
        Tango3DR_ReconstructionContext_setColorCalibration(context, &camera);
    }

    Tango3DR_CameraCalibration TangoTexturize::GetCalibration(Dataset* dataset, int scale) {
        Tango3DR_CameraCalibration camera;

        std::vector<float> distortion = dataset->ReadDistortion();
        ApplyDistortion(camera, distortion);

        int t, w, h;
        dataset->ReadState(t, w, h, camera.cx, camera.cy, camera.fx, camera.fy);
        camera.width = w / scale;
        camera.height = h / scale;
        camera.cx /= (float)scale;
        camera.cy /= (float)scale;
        camera.fx /= (float)scale;
        camera.fy /= (float)scale;
        return camera;
    }

    void TangoTexturize::ScaleMesh(Tango3DR_Mesh *mesh, float s) {
        for (unsigned int i = 0; i < mesh->num_vertices; i++) {
            mesh->vertices[i][0] *= s;
            mesh->vertices[i][1] *= s;
            mesh->vertices[i][2] *= s;
        }
    }
}
