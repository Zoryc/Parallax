#include "gl/blockbuffers.h"

#include <cstdint>
#include <vector>

namespace oc {

    void BlockBuffers::Prune(const TangoScan& scan) {
        EGLContext current = eglGetCurrentContext();
        if (current != context_) {
            //buffers of another (destroyed) context: forget the names, nothing to delete
            cache_.clear();
            context_ = current;
            generation_ = 0;
        }
        if (generation_ == scan.Generation())
            return;
        generation_ = scan.Generation();
        for (auto it = cache_.begin(); it != cache_.end();) {
            if (scan.Version(it->first) == 0) {
                Delete(it->second);
                it = cache_.erase(it);
            } else {
                ++it;
            }
        }
    }

    void BlockBuffers::Draw(const GridIndex& index, uint64_t version, const Tango3DR_Mesh* mesh, GLRenderer* renderer) {
        if (!mesh || (mesh->num_faces == 0) || (mesh->num_vertices == 0))
            return;
        Entry& entry = cache_[index];
        if (entry.version != version) {
            if (!entry.vbo)
                glGenBuffers(1, &entry.vbo);
            if (!entry.ibo)
                glGenBuffers(1, &entry.ibo);
            size_t v = sizeof(Tango3DR_Vector3) * mesh->num_vertices;
            size_t c = sizeof(Tango3DR_Color) * mesh->num_vertices;
            glBindBuffer(GL_ARRAY_BUFFER, entry.vbo);
            glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(v + v + c), nullptr, GL_STATIC_DRAW);
            glBufferSubData(GL_ARRAY_BUFFER, 0, (GLsizeiptr)v, mesh->vertices);
            glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)v, (GLsizeiptr)v, mesh->normals);
            glBufferSubData(GL_ARRAY_BUFFER, (GLintptr)(v + v), (GLsizeiptr)c, mesh->colors);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, entry.ibo);
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, (GLsizeiptr)(sizeof(Tango3DR_Face) * mesh->num_faces),
                         mesh->faces, GL_STATIC_DRAW);
            entry.version = version;
            stats_.uploads++;
            stats_.uploadBytes += v + v + c + sizeof(Tango3DR_Face) * mesh->num_faces;
            entry.count = (GLsizei)(mesh->num_faces * 3);
            entry.vertices = mesh->num_vertices;
        }

        size_t v = sizeof(Tango3DR_Vector3) * entry.vertices;
        GLSL::CurrentShader()->UniformMatrix("MVP", glm::value_ptr(renderer->camera.projection * renderer->camera.GetView()));
        glBindBuffer(GL_ARRAY_BUFFER, entry.vbo);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, entry.ibo);
        //with a buffer bound, the attribute "pointers" are byte offsets into it
        GLSL::CurrentShader()->Attrib(reinterpret_cast<float*>((uintptr_t)0),
                                      reinterpret_cast<float*>((uintptr_t)v), 0,
                                      reinterpret_cast<unsigned int*>((uintptr_t)(v + v)));
        glDrawElements(GL_TRIANGLES, entry.count, GL_UNSIGNED_INT, nullptr);
        stats_.draws++;
    }

    BlockBuffers::Stats BlockBuffers::TakeStats() {
        Stats output = stats_;
        output.blocks = cache_.size();
        stats_ = Stats();
        return output;
    }

    void BlockBuffers::Reset() {
        cache_.clear();
        generation_ = 0;
        context_ = eglGetCurrentContext();
    }

    void BlockBuffers::Finish() {
        glBindBuffer(GL_ARRAY_BUFFER, 0);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0);
    }

    void BlockBuffers::Delete(Entry& entry) {
        if (entry.vbo)
            glDeleteBuffers(1, &entry.vbo);
        if (entry.ibo)
            glDeleteBuffers(1, &entry.ibo);
        entry.vbo = 0;
        entry.ibo = 0;
    }
}
