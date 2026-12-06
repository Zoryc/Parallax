#include "exporter/meshformats.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <unordered_map>

#include "data/file3d.h"
#include "thread/errors.h"

namespace oc {

    namespace {

        bool ReadBytes(const std::string& path, std::vector<unsigned char>& out) {
            FILE* file = fopen(path.c_str(), "rb");
            if (!file)
                return false;
            bool ok = fseek(file, 0, SEEK_END) == 0;
            long size = ok ? ftell(file) : -1;
            ok = ok && (size > 0) && (fseek(file, 0, SEEK_SET) == 0);
            if (ok) {
                out.resize((size_t)size);
                ok = fread(out.data(), 1, out.size(), file) == out.size();
            }
            fclose(file);
            return ok;
        }

        /** Writes to path.tmp and renames, so a failure never leaves half a file. */
        bool WriteBytes(const std::string& path, const std::vector<unsigned char>& bytes) {
            std::string temp = path + ".tmp";
            FILE* file = fopen(temp.c_str(), "wb");
            if (!file)
                return false;
            bool ok = fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
            if (fclose(file) != 0)
                ok = false;
            if (ok)
                ok = rename(temp.c_str(), path.c_str()) == 0;
            if (!ok)
                remove(temp.c_str());
            return ok;
        }

        template<typename T> void Append(std::vector<unsigned char>& out, const T& value) {
            const unsigned char* p = reinterpret_cast<const unsigned char*>(&value);
            out.insert(out.end(), p, p + sizeof(T));
        }

        void Pad(std::vector<unsigned char>& out, unsigned char value) {
            while (out.size() % 4)
                out.push_back(value);
        }

        bool Finite(const glm::vec3& v) {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }

        /** Key of a welded vertex: the exact bits of its attributes. */
        struct VertexKey {
            float v[8];
            bool operator==(const VertexKey& o) const { return memcmp(v, o.v, sizeof(v)) == 0; }
        };
        struct VertexKeyHash {
            size_t operator()(const VertexKey& k) const {
                size_t h = 1469598103934665603ULL;
                const unsigned char* p = reinterpret_cast<const unsigned char*>(k.v);
                for (size_t i = 0; i < sizeof(k.v); i++)
                    h = (h ^ p[i]) * 1099511628211ULL;
                return h;
            }
        };

        std::string Float(double value) {
            char buffer[64];
            snprintf(buffer, sizeof(buffer), "%.9g", std::isfinite(value) ? value : 0.0);
            return buffer;
        }

        std::string Escape(const std::string& s) {
            std::string out;
            for (char c : s) {
                if ((c == '"') || (c == '\\')) out += '\\';
                if ((unsigned char)c >= 0x20) out += c;
            }
            return out;
        }

        /** "image/png" or "image/jpeg" from the file's first bytes, "" otherwise. */
        std::string MimeType(const std::vector<unsigned char>& bytes) {
            if ((bytes.size() > 8) && (bytes[0] == 0x89) && (bytes[1] == 'P') && (bytes[2] == 'N') && (bytes[3] == 'G'))
                return "image/png";
            if ((bytes.size() > 3) && (bytes[0] == 0xFF) && (bytes[1] == 0xD8) && (bytes[2] == 0xFF))
                return "image/jpeg";
            return "";
        }

        /** Texture colour at a UV (OBJ convention: v = 1 is the top of the picture). Image
         *  keeps PNG rows top first but JPEG rows bottom first (ReadJPG decodes with
         *  TJFLAG_BOTTOMUP), so the row depends on the format. */
        glm::vec3 Sample(Image* image, const glm::vec2& uv) {
            if (!image || (image->GetWidth() <= 0) || (image->GetHeight() <= 0))
                return glm::vec3(200);
            int w = image->GetWidth(), h = image->GetHeight();
            float u = std::isfinite(uv.x) ? uv.x : 0, v = std::isfinite(uv.y) ? uv.y : 0;
            bool bottomUp = image->GetExtension() == "jpg";
            int x = glm::clamp((int)(u * w), 0, w - 1);
            int y = glm::clamp((int)((bottomUp ? v : 1.0f - v) * h), 0, h - 1);
            glm::ivec4 c = image->GetColorRGBA(x, y);
            return glm::vec3(c.r, c.g, c.b);
        }
    }

    bool MeshFormats::WriteGLB(std::vector<Mesh>& meshes, const std::string& path) {
        std::vector<unsigned char> bin;
        std::string accessors, views, primitives, materials, textures, images;
        int accessorCount = 0, viewCount = 0, materialCount = 0;
        std::map<std::string, int> textureOfImage;   // image file -> texture index
        std::vector<std::pair<std::string, std::vector<unsigned char> > > imageFiles;

        auto addView = [&](size_t offset, size_t length, int target) {
            if (viewCount) views += ",";
            views += "{\"buffer\":0,\"byteOffset\":" + std::to_string(offset) +
                     ",\"byteLength\":" + std::to_string(length);
            if (target) views += ",\"target\":" + std::to_string(target);
            views += "}";
            return viewCount++;
        };
        auto addAccessor = [&](int view, int componentType, size_t count, const char* type, const std::string& extra) {
            if (accessorCount) accessors += ",";
            accessors += "{\"bufferView\":" + std::to_string(view) + ",\"componentType\":" +
                         std::to_string(componentType) + ",\"count\":" + std::to_string(count) +
                         ",\"type\":\"" + type + "\"" + extra + "}";
            return accessorCount++;
        };

        size_t triangles = 0;
        for (Mesh& mesh : meshes) {
            size_t corners = mesh.vertices.size() - mesh.vertices.size() % 3;
            if (corners == 0)
                continue;
            bool hasUV = mesh.uv.size() >= corners;
            bool hasNormals = mesh.normals.size() >= corners;
            for (size_t i = 0; hasNormals && (i < corners); i++) {
                const glm::vec3& n = mesh.normals[i];
                if (!Finite(n) || (glm::dot(n, n) < 1e-12f))
                    hasNormals = false;
            }

            //texture: embed the image file as it is (PNG/JPEG); a material without a
            //readable image file (OBJ "Kd" colour) gets a base colour instead
            int texture = -1;
            glm::vec4 color(1);
            if (mesh.image) {
                std::string name = mesh.image->GetName();
                auto it = textureOfImage.find(name);
                if (it != textureOfImage.end()) {
                    texture = it->second;
                } else {
                    std::vector<unsigned char> bytes;
                    if (hasUV && (mesh.image->GetWidth() > 1) && ReadBytes(name, bytes) && !MimeType(bytes).empty()) {
                        texture = (int)imageFiles.size();
                        textureOfImage[name] = texture;
                        imageFiles.emplace_back(name, std::move(bytes));
                    } else {
                        glm::ivec4 c = mesh.image->GetColorRGBA(0, 0);
                        color = glm::vec4(c) / 255.0f;
                        color.a = 1;
                    }
                }
            }

            //weld corners with identical position, normal and UV
            std::unordered_map<VertexKey, uint32_t, VertexKeyHash> index;
            std::vector<glm::vec3> positions, normals;
            std::vector<glm::vec2> uvs;
            std::vector<uint32_t> indices;
            for (size_t i = 0; i < corners; i += 3) {
                glm::vec3 a = mesh.vertices[i], b = mesh.vertices[i + 1], c = mesh.vertices[i + 2];
                if (!Finite(a) || !Finite(b) || !Finite(c))
                    continue;
                glm::vec3 face = glm::cross(b - a, c - a);
                float length = glm::length(face);
                if (!(length > 0))
                    continue; //degenerate triangle
                face /= length;
                for (int k = 0; k < 3; k++) {
                    VertexKey key;
                    glm::vec3 p = mesh.vertices[i + k];
                    glm::vec3 n = hasNormals ? glm::normalize(mesh.normals[i + k]) : face;
                    glm::vec2 t = hasUV ? glm::vec2(mesh.uv[i + k].x, 1.0f - mesh.uv[i + k].y) : glm::vec2(0);
                    if (!std::isfinite(t.x) || !std::isfinite(t.y)) t = glm::vec2(0);
                    float values[8] = {p.x, p.y, p.z, hasNormals ? n.x : 0, hasNormals ? n.y : 0, hasNormals ? n.z : 0, t.x, t.y};
                    memcpy(key.v, values, sizeof(values));
                    auto found = index.find(key);
                    if (found == index.end()) {
                        uint32_t id = (uint32_t)positions.size();
                        index.emplace(key, id);
                        positions.push_back(p);
                        normals.push_back(n);
                        uvs.push_back(t);
                        indices.push_back(id);
                    } else {
                        if (!hasNormals)
                            normals[found->second] += n; //smooth the face normals
                        indices.push_back(found->second);
                    }
                }
            }
            if (indices.empty())
                continue;
            for (glm::vec3& n : normals) {
                float l = glm::length(n);
                n = l > 0 ? n / l : glm::vec3(0, 1, 0);
            }
            triangles += indices.size() / 3;

            //binary data (every block is a multiple of 4 bytes)
            glm::vec3 min(INFINITY), max(-INFINITY);
            for (const glm::vec3& p : positions) {
                min = glm::min(min, p);
                max = glm::max(max, p);
            }
            size_t offset = bin.size();
            for (const glm::vec3& p : positions) { Append(bin, p.x); Append(bin, p.y); Append(bin, p.z); }
            int positionView = addView(offset, bin.size() - offset, 34962);
            offset = bin.size();
            for (const glm::vec3& n : normals) { Append(bin, n.x); Append(bin, n.y); Append(bin, n.z); }
            int normalView = addView(offset, bin.size() - offset, 34962);
            int uvView = -1;
            if (texture >= 0) {
                offset = bin.size();
                for (const glm::vec2& t : uvs) { Append(bin, t.x); Append(bin, t.y); }
                uvView = addView(offset, bin.size() - offset, 34962);
            }
            offset = bin.size();
            for (uint32_t i : indices) Append(bin, i);
            int indexView = addView(offset, bin.size() - offset, 34963);

            std::string bounds = ",\"min\":[" + Float(min.x) + "," + Float(min.y) + "," + Float(min.z) +
                                 "],\"max\":[" + Float(max.x) + "," + Float(max.y) + "," + Float(max.z) + "]";
            int position = addAccessor(positionView, 5126, positions.size(), "VEC3", bounds);
            int normal = addAccessor(normalView, 5126, normals.size(), "VEC3", "");
            int uv = texture >= 0 ? addAccessor(uvView, 5126, uvs.size(), "VEC2", "") : -1;
            int indexAccessor = addAccessor(indexView, 5125, indices.size(), "SCALAR", "");

            //material
            if (materialCount) materials += ",";
            materials += "{\"name\":\"" + std::to_string(materialCount) + "\",\"pbrMetallicRoughness\":{";
            if (texture >= 0)
                materials += "\"baseColorTexture\":{\"index\":" + std::to_string(texture) + "},";
            else
                materials += "\"baseColorFactor\":[" + Float(color.r) + "," + Float(color.g) + "," +
                             Float(color.b) + ",1],";
            materials += "\"metallicFactor\":0,\"roughnessFactor\":1},\"extensions\":{\"KHR_materials_unlit\":{}}}";

            if (!primitives.empty()) primitives += ",";
            primitives += "{\"attributes\":{\"POSITION\":" + std::to_string(position) +
                          ",\"NORMAL\":" + std::to_string(normal);
            if (uv >= 0)
                primitives += ",\"TEXCOORD_0\":" + std::to_string(uv);
            primitives += "},\"indices\":" + std::to_string(indexAccessor) +
                          ",\"material\":" + std::to_string(materialCount) + ",\"mode\":4}";
            materialCount++;
        }
        if (primitives.empty()) {
            Errors::Report("glb: empty model", 0);
            return false;
        }

        //images last in the buffer, each 4-byte aligned
        for (size_t i = 0; i < imageFiles.size(); i++) {
            size_t offset = bin.size();
            bin.insert(bin.end(), imageFiles[i].second.begin(), imageFiles[i].second.end());
            int view = addView(offset, bin.size() - offset, 0);
            Pad(bin, 0);
            if (i) { images += ","; textures += ","; }
            images += "{\"bufferView\":" + std::to_string(view) + ",\"mimeType\":\"" +
                      MimeType(imageFiles[i].second) + "\"}";
            textures += "{\"sampler\":0,\"source\":" + std::to_string(i) + "}";
        }
        Pad(bin, 0);

        std::string json = "{\"asset\":{\"version\":\"2.0\",\"generator\":\"3D Live Scanner\"},"
                           "\"extensionsUsed\":[\"KHR_materials_unlit\"],"
                           "\"scene\":0,\"scenes\":[{\"nodes\":[0]}],"
                           "\"nodes\":[{\"mesh\":0,\"name\":\"scan\"}],"
                           "\"meshes\":[{\"name\":\"scan\",\"primitives\":[" + primitives + "]}],"
                           "\"materials\":[" + materials + "],";
        if (!imageFiles.empty()) {
            json += "\"samplers\":[{\"magFilter\":9729,\"minFilter\":9987,\"wrapS\":33071,\"wrapT\":33071}],"
                    "\"textures\":[" + textures + "],\"images\":[" + images + "],";
        }
        json += "\"accessors\":[" + accessors + "],\"bufferViews\":[" + views + "],"
                "\"buffers\":[{\"byteLength\":" + std::to_string(bin.size()) + "}]}";
        while (json.size() % 4)
            json += ' ';

        std::vector<unsigned char> glb;
        uint32_t total = 12 + 8 + (uint32_t)json.size() + 8 + (uint32_t)bin.size();
        Append(glb, (uint32_t)0x46546C67); //"glTF"
        Append(glb, (uint32_t)2);
        Append(glb, total);
        Append(glb, (uint32_t)json.size());
        Append(glb, (uint32_t)0x4E4F534A); //"JSON"
        glb.insert(glb.end(), json.begin(), json.end());
        Append(glb, (uint32_t)bin.size());
        Append(glb, (uint32_t)0x004E4942); //"BIN"
        glb.insert(glb.end(), bin.begin(), bin.end());
        if (!WriteBytes(path, glb)) {
            Errors::Report("glb: writing failed", 0);
            return false;
        }
        LOGI("glb: %s, %zu triangles, %d materials, %zu textures, %zu bytes", path.c_str(), triangles,
             materialCount, imageFiles.size(), glb.size());
        return true;
    }

    bool MeshFormats::WriteBinaryPLY(std::vector<Mesh>& meshes, const std::string& path) {
        struct Welded {
            glm::vec3 position;
            glm::vec3 normal = glm::vec3(0);
            glm::vec3 color = glm::vec3(0);
            int samples = 0;
        };
        std::unordered_map<VertexKey, uint32_t, VertexKeyHash> index;
        std::vector<Welded> vertices;
        std::vector<uint32_t> faces;
        for (Mesh& mesh : meshes) {
            size_t corners = mesh.vertices.size() - mesh.vertices.size() % 3;
            bool hasUV = mesh.uv.size() >= corners;
            for (size_t i = 0; i < corners; i += 3) {
                glm::vec3 a = mesh.vertices[i], b = mesh.vertices[i + 1], c = mesh.vertices[i + 2];
                if (!Finite(a) || !Finite(b) || !Finite(c))
                    continue;
                glm::vec3 face = glm::cross(b - a, c - a); //area-weighted
                uint32_t ids[3];
                for (int k = 0; k < 3; k++) {
                    VertexKey key;
                    glm::vec3 p = mesh.vertices[i + k];
                    float values[8] = {p.x, p.y, p.z, 0, 0, 0, 0, 0};
                    memcpy(key.v, values, sizeof(values));
                    auto found = index.find(key);
                    if (found == index.end()) {
                        ids[k] = (uint32_t)vertices.size();
                        index.emplace(key, ids[k]);
                        Welded w;
                        w.position = p;
                        vertices.push_back(w);
                    } else {
                        ids[k] = found->second;
                    }
                    Welded& w = vertices[ids[k]];
                    w.normal += face;
                    w.color += Sample(mesh.image, hasUV ? mesh.uv[i + k] : glm::vec2(0));
                    w.samples++;
                }
                if ((ids[0] == ids[1]) || (ids[0] == ids[2]) || (ids[1] == ids[2]))
                    continue; //degenerate after welding
                faces.insert(faces.end(), ids, ids + 3);
            }
        }
        if (faces.empty()) {
            Errors::Report("ply: empty model", 0);
            return false;
        }

        char header[512];
        int size = snprintf(header, sizeof(header),
                            "ply\nformat binary_little_endian 1.0\ncomment 3D Live Scanner\n"
                            "element vertex %zu\nproperty float x\nproperty float y\nproperty float z\n"
                            "property float nx\nproperty float ny\nproperty float nz\n"
                            "property uchar red\nproperty uchar green\nproperty uchar blue\n"
                            "element face %zu\nproperty list uchar int vertex_indices\nend_header\n",
                            vertices.size(), faces.size() / 3);
        std::vector<unsigned char> out(header, header + size);
        out.reserve(out.size() + vertices.size() * 27 + faces.size() / 3 * 13);
        for (Welded& w : vertices) {
            float l = glm::length(w.normal);
            glm::vec3 n = l > 0 ? w.normal / l : glm::vec3(0, 1, 0);
            glm::vec3 c = w.samples ? w.color / (float)w.samples : glm::vec3(200);
            Append(out, w.position.x); Append(out, w.position.y); Append(out, w.position.z);
            Append(out, n.x); Append(out, n.y); Append(out, n.z);
            for (int k = 0; k < 3; k++)
                out.push_back((unsigned char)glm::clamp((int)lroundf(c[k]), 0, 255));
        }
        for (size_t i = 0; i < faces.size(); i += 3) {
            out.push_back(3);
            for (int k = 0; k < 3; k++)
                Append(out, (int32_t)faces[i + k]);
        }
        if (!WriteBytes(path, out)) {
            Errors::Report("ply: writing failed", 0);
            return false;
        }
        LOGI("ply: %s, %zu vertices, %zu faces, %zu bytes", path.c_str(), vertices.size(), faces.size() / 3, out.size());
        return true;
    }

    bool MeshFormats::Convert(const std::string& input, const std::string& output) {
        auto endsWith = [](const std::string& s, const char* e) {
            size_t n = strlen(e);
            if (s.size() < n) return false;
            for (size_t i = 0; i < n; i++)
                if (tolower((unsigned char)s[s.size() - n + i]) != e[i]) return false;
            return true;
        };
        FILE* probe = fopen(input.c_str(), "r");
        if (!probe || !endsWith(input, ".obj")) {
            if (probe) fclose(probe);
            Errors::Report("export: no OBJ model", 0);
            return false;
        }
        fclose(probe);

        std::vector<Mesh> meshes;
        File3d(input, false).ReadModel(INT_MAX, meshes);
        bool ok = false;
        if (endsWith(output, ".glb"))
            ok = WriteGLB(meshes, output);
        else if (endsWith(output, ".ply"))
            ok = WriteBinaryPLY(meshes, output);
        else
            Errors::Report("export: unknown format", 0);
        for (Mesh& m : meshes)
            m.Destroy();
        return ok;
    }
}
