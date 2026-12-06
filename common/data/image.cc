#include <cctype>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <png.h>
#include <turbojpeg.h>
#include "data/image.h"

#define JPEG_QUALITY 85

// Image I/O is called from several threads (GL, reconstruction worker, Java
// threads), so nothing here is global any more: every read/write opens its own
// FILE* and TurboJPEG handle (review C9). Only the list of GL textures to delete
// is shared, under a mutex.
static std::mutex image_textureMutex;
static std::vector<long> image_textureToDelete;

namespace {
    /** Reads a whole file; false (and logs) if it cannot be opened or read. */
    bool ReadFile(const std::string& filename, std::vector<unsigned char>& output) {
        FILE* file = fopen(filename.c_str(), "rb");
        if (!file) {
            LOGE("Unable to open %s", filename.c_str());
            return false;
        }
        bool ok = fseek(file, 0, SEEK_END) == 0;
        long size = ok ? ftell(file) : -1;
        ok = ok && (size > 0) && (fseek(file, 0, SEEK_SET) == 0);
        if (ok) {
            output.resize((size_t) size);
            ok = fread(output.data(), 1, (size_t) size, file) == (size_t) size;
        }
        fclose(file);
        if (!ok)
            LOGE("Unable to read %s", filename.c_str());
        return ok;
    }

    /** Writes a buffer to a file; false (and logs) on any error. */
    bool WriteFile(const std::string& filename, const unsigned char* data, size_t size) {
        FILE* file = fopen(filename.c_str(), "wb");
        if (!file) {
            LOGE("Unable to create %s", filename.c_str());
            return false;
        }
        bool ok = fwrite(data, 1, size, file) == size;
        ok = (fclose(file) == 0) && ok;
        if (!ok)
            LOGE("Unable to write %s", filename.c_str());
        return ok;
    }

    /** Lower-case extension of a file name without the dot ("jpeg" -> "jpg"). */
    std::string Extension(const std::string& name) {
        size_t dot = name.find_last_of('.');
        size_t slash = name.find_last_of('/');
        if ((dot == std::string::npos) || ((slash != std::string::npos) && (dot < slash)))
            return std::string();
        std::string ext = name.substr(dot + 1);
        for (char& c : ext)
            c = (char) tolower((unsigned char) c);
        if (ext == "jpeg")
            ext = "jpg";
        return ext;
    }
}

namespace oc {

    Image::Image(unsigned char r, unsigned char g, unsigned char b, unsigned char a) {
        width = 1;
        height = 1;
        data = new unsigned char[4];
        data[0] = r;
        data[1] = g;
        data[2] = b;
        data[3] = a;
        char buffer[1024];
        sprintf(buffer, "%d %d %d %d", r, g, b, a);
        name = std::string(buffer);
        instances = 1;
        texture = -1;
    }

    Image::Image(int w, int h) {
        data = new unsigned char[w * h * 4];
        width = w;
        height = h;
        name = "buffer";
        instances = 1;
        texture = -1;
    }

    Image::Image(std::string filename) {
        LOGI("Reading %s", filename.c_str());
        name = filename;
        instances = 1;
        texture = -1;

        data = nullptr;
        width = 0;
        height = 0;

        bool ok = false;
        std::string ext = GetExtension();
        if (ext.compare("jpg") == 0)
            ok = ReadJPG(filename);
        else if ((ext.compare("png") == 0) || (ext.compare("edg") == 0))
            ok = ReadPNG(filename);
        else
            LOGE("Unsupported image type: %s", filename.c_str());

        //missing, unreadable or unsupported image: 1x1 magenta placeholder
        if (!ok) {
            delete[] data;
            width = 1;
            height = 1;
            data = new unsigned char[4];
            data[0] = 255;
            data[1] = 0;
            data[2] = 255;
            data[3] = 255;
        }
    }

    Image::~Image() {
        delete[] data;
    }

    unsigned char* Image::ExtractYUV(unsigned int s) {
        int yIndex = 0;
        unsigned int uvIndex = width * s * height * s;
        int R, G, B, Y, U, V;
        int index = 0;
        unsigned int xRGBIndex, yRGBIndex;
        unsigned char* output = new unsigned char[uvIndex * 2];
        for (int y = 0; y < height * s; y++) {
            xRGBIndex = 0;
            yRGBIndex = ((height - 1 - y) / s) * width * 4;
            for (unsigned int x = 0; x < width; x++) {
                B = data[yRGBIndex + xRGBIndex++];
                G = data[yRGBIndex + xRGBIndex++];
                R = data[yRGBIndex + xRGBIndex++];
                xRGBIndex++;

                //RGB to YUV algorithm
                Y = ( (  66 * R + 129 * G +  25 * B + 128) >> 8) +  16;
                V = ( ( -38 * R -  74 * G + 112 * B + 128) >> 8) + 128;
                U = ( ( 112 * R -  94 * G -  18 * B + 128) >> 8) + 128;

                for (int xs = 0; xs < s; xs++) {
                    output[yIndex++] = (uint8_t) ((Y < 0) ? 0 : ((Y > 255) ? 255 : Y));
                    if (y % 2 == 0 && index % 2 == 0) {
                        output[uvIndex++] = (uint8_t)((V<0) ? 0 : ((V > 255) ? 255 : V));
                        output[uvIndex++] = (uint8_t)((U<0) ? 0 : ((U > 255) ? 255 : U));
                    }
                    index++;
                }
            }
        }
        return output;
    }

    unsigned char* Image::ExtractYUVDownscaled(unsigned int s) {
        // Output is (width / s) x (height / s), as callers tell Tango3DR. Only whole s x s
        // blocks are read: an image smaller than s (e.g. the 1x1 placeholder of an
        // unreadable file) or a size that is not a multiple of s no longer writes past the
        // buffer. The buffer is never empty, so callers can always delete[] it.
        if (s == 0) s = 1;
        const unsigned int ow = width / s, oh = height / s;
        int yIndex = 0;
        unsigned int uvIndex = ow * oh;
        int R, G, B, Y, U, V;
        int index = 0;
        bool odd = false;
        unsigned char* output = new unsigned char[uvIndex * 2 > 0 ? uvIndex * 2 : 2];
        if (uvIndex == 0) {
            output[0] = output[1] = 128;
            return output;
        }
        for (unsigned int y = 0; y < oh * s; y += s) {
            odd = !odd;
            for (unsigned int x = 0; x < ow * s; x += s) {
                B = data[((height - 1 - y) * width + x) * 4 + 0];
                G = data[((height - 1 - y) * width + x) * 4 + 1];
                R = data[((height - 1 - y) * width + x) * 4 + 2];

                //RGB to YUV algorithm
                Y = ( (  66 * R + 129 * G +  25 * B + 128) >> 8) +  16;
                V = ( ( -38 * R -  74 * G + 112 * B + 128) >> 8) + 128;
                U = ( ( 112 * R -  94 * G -  18 * B + 128) >> 8) + 128;

                output[yIndex++] = (uint8_t) ((Y < 0) ? 0 : ((Y > 255) ? 255 : Y));
                if (odd && index % 2 == 0) {
                    output[uvIndex++] = (uint8_t)((V<0) ? 0 : ((V > 255) ? 255 : V));
                    output[uvIndex++] = (uint8_t)((U<0) ? 0 : ((U > 255) ? 255 : U));
                }
                index++;
            }
        }
        return output;
    }

    Image* Image::Blur(int size) {

        //copy current image
        int index;
        Image* output = new Image(width, height);
        memcpy(output->data, data, width * height * 4 * sizeof(unsigned char));

        //multipass blur
        for (int i = 0; i < size; i++) {
            //all channels
            for (int j = 0; j < 3; j++) {
                //blur left-right
                for (int y = 0; y < height; y++) {
                    for (int x = 1; x < width; x++) {
                        index = (y * width + x) * 4 + j;
                        output->data[index] = (output->data[index] + data[index - 4]) / 2;
                    }
                    for (int x = 0; x < width - 1; x++) {
                        index = (y * width + x) * 4 + j;
                        output->data[index] = (output->data[index] + data[index + 4]) / 2;
                    }
                }

                //blur top-bottom
                for (int x = 0; x < width; x++) {
                    for (int y = 1; y < height; y++) {
                        index = (y * width + x) * 4 + j;
                        output->data[index] = (output->data[index] + data[index - 4 * width]) / 2;
                    }
                    for (int y = 0; y < height - 1; y++) {
                        index = (y * width + x) * 4 + j;
                        output->data[index] = (output->data[index] + data[index + 4 * width]) / 2;
                    }
                }
            }
        }
        return output;
    }


    Image *Image::Edges() {

        int index, indexM, indexP;

        //grayscale blur
        Image* blur = Blur(1);
        unsigned char value;
        index = width * height * 4;
        unsigned char* input = blur->GetData();
        for (int i = 0; i < index; i += 4) {
            value = (input[i + 0] + input[i + 1] + input[i + 2]) / 3;
            input[i + 0] = value;
            input[i + 1] = value;
            input[i + 2] = value;
        }

        //edge detection
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                index = (y * width + x) * 4;
                indexM = (y * width + glm::max(0, x - 1)) * 4;
                indexP = (y * width + glm::min(width - 1, x + 1)) * 4;
                input[index + 1] = glm::min(abs(input[indexM] - input[index]) + abs(input[indexP] - input[index]), 255);
                indexM = (glm::max(0, y - 1) * width + x) * 4;
                indexP = (glm::min(height - 1, y + 1) * width + x) * 4;
                input[index + 2] = glm::min(abs(input[indexM] - input[index]) + abs(input[indexP] - input[index]), 255);
            }
        }

        //mixed edge detection
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                index = (y * width + x) * 4;
                input[index + 0] = 255 - glm::min(input[index + 1] + input[index + 2], 255);
                input[index + 1] = input[index];
                input[index + 2] = input[index];
                input[index + 3] = 255;

            }
        }

        //noise filter
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                index = (y * width + x) * 4;
                if (input[index] > 248) {
                    input[index + 0] = 255;
                    input[index + 1] = 255;
                    input[index + 2] = 255;
                }
            }
        }

        return blur;
    }

    Image* Image::Downscale(int scale) {
        if (scale < 1) scale = 1;   //an image smaller than the target (1x1 placeholder) gives 0
        int w = width / scale;
        int h = height / scale;
        Image* output = new Image(w, h);
        for (int x = 0; x < w; x++) {
            for (int y = 0; y < h; y++) {
                int i = (y * scale * width + x * scale) * 4;
                int o = (y * w + x) * 4;
                output->data[o + 0] = data[i + 0];
                output->data[o + 1] = data[i + 1];
                output->data[o + 2] = data[i + 2];
                output->data[o + 3] = data[i + 3];
            }
        }
        return output;
    }

    void Image::Clear() {
        for (int i = 0; i < width * height * 4; i++) {
            data[i] = 0;
        }
    }

    bool Image::ClipTest(double p, double q, double &t1, double &t2) {
        //negative cutting
        if (p < 0) {
            double t = q/p;

            //cut nothing
            if (t > t2)
                return false;
                //cut the first coordinate
            else if (t > t1)
                t1 = t;

            //positive cutting
        } else if (p > 0) {
            double t = q/p;

            //cut nothing
            if (t < t1)
                return false;
                //cut the second coordinate
            else if (t < t2)
                t2 = t;

            //line is right to left(or bottom to top)
        } else if (q < 0)
            return false;
        return true;
    }

    void Image::DrawCircle(int cx, int cy, int radius, glm::ivec4 color) {
        int x = 0;
        int y = radius;
        int p = 3 - (2 * radius);

        //draw circle by Bresenham alg.
        while (x <= y) {
            DrawPixel(x + cx, y + cy, color);
            DrawPixel(-x + cx, y + cy, color);
            DrawPixel(x + cx, -y + cy, color);
            DrawPixel(-x + cx, -y + cy, color);

            DrawPixel(y + cx, x + cy, color);
            DrawPixel(-y + cx, x + cy, color);
            DrawPixel(y + cx, -x + cy, color);
            DrawPixel(-y + cx, -x + cy, color);

            if (p < 0) {
                p += 4 * x + 6;
            } else {
                p += 4 * (x - y) + 10;
                y--;
            }
            x++;
        }
    }

    void Image::DrawLine(int x1, int y1, int x2, int y2, glm::ivec4 color) {

        //Liang & Barsky clipping (only top-bottom)
        int w = x2 - x1;
        int h = y2 - y1;
        double t1 = 0, t2 = 1;
        if (ClipTest(-w, x1, t1, t2) & ClipTest(w, width - x1, t1, t2)  &
            ClipTest(-h, y1, t1, t2) & ClipTest(h, height - y1, t1, t2) ) {
            glm::dvec3 z;
            int c0, c1, xp0, xp1, yp0, yp1, y, p;
            bool wp, hp;

            //clip line
            if (t1 > 0) {
                x1 += t1 * w;
                y1 += t1 * h;
            } else
                t1 = 0;
            if (t2 < 1) {
                t2 -= t1;
                x2 = (int) (x1 + t2 * w);
                y2 = (int) (y1 + t2 * h);
            }

            //count new line dimensions
            wp = x2 >= x1;
            w = wp ? x2 - x1 : x1 - x2;
            hp = y2 >= y1;
            h = hp ? y2 - y1 : y1 - y2;

            //line in x axis nearby
            if (w > h) {
                //direction from left to right
                xp0 = wp ? 1 : -1;
                yp0 = 0;

                //direction from top to bottom
                xp1 = wp ? 1 : -1;
                yp1 = hp ? 1 : -1;

                //line in y axis nearby
            } else {
                //direction from top to bottom
                xp0 = 0;
                yp0 = hp ? 1 : -1;

                //direction from left to right
                xp1 = wp ? 1 : -1;
                yp1 = hp ? 1 : -1;

                //apply line length
                y = w;
                w = h;
                h = y;
            }

            //Bresenham's algorithm
            c0 = h + h;
            p = c0 - w;
            c1 = p - w;
            y = y1;
            for (w--; w >= 0; w--) {

                //interpolate
                if (p < 0) {
                    p += c0;
                    x1 += xp0;
                    y1 += yp0;
                } else {
                    p += c1;
                    x1 += xp1;
                    y1 += yp1;
                }

                //write pixel
                DrawPixel(x1, y1, color);
            }
        }
    }

    void Image::DrawPixel(int x, int y, glm::ivec4& color) {
        if ((x >= 0) && (y >= 0) && (x < width) && (y < height)) {
            int index = (y * width + x) * 4;
            data[index + 0] = color.r;
            data[index + 1] = color.g;
            data[index + 2] = color.b;
            data[index + 3] = color.a;
        }
    }

    unsigned int Image::GetColor(int x, int y) {
        glm::ivec4 color = GetColorRGBA(x, y);
        unsigned int output = 0xFF000000;
        output += color.r * 1;
        output += color.g * 256;
        output += color.b * 65536;
        return output;
    }

    glm::ivec4 Image::GetColorRGBA(int x, int y, int s) {
        int index, count = 0;
        glm::ivec4 output(0);
        for (int i = glm::max(0, x - s); i <= glm::min(x + s, width - 1); i++) {
            for (int j = glm::max(0, y - s); j <= glm::min(y + s, height - 1); j++) {
                index = (j * width + i) * 4;
                output.r += data[index + 0];
                output.g += data[index + 1];
                output.b += data[index + 2];
                output.a += data[index + 3];
                count++;
            }
        }
        return output / glm::max(count, 1);
    }

    std::string Image::GetExtension() {
        //was: only 'A' was lower-cased, so ".JPG"/".PNG" textures fell through to a
        //placeholder with uninitialised width/height (review C4)
        return Extension(name);
    }

    void Image::Turn() {
        unsigned char* temp = new unsigned char[width * height * 4];
        int i = 0;
        for (int x = 0; x < width; x++)
            for (int y = 0; y < height; y++) {
                int index = (y * width + x) * 4;
                temp[i++] = data[index + 0];
                temp[i++] = data[index + 1];
                temp[i++] = data[index + 2];
                temp[i++] = data[index + 3];
            }
        int w = width;
        int h = height;
        delete[] data;
        data = temp;
        width = h;
        height = w;
    }

    void Image::UpdateTexture() {
        std::lock_guard<std::mutex> lock(image_textureMutex);
        image_textureToDelete.push_back(texture);
        texture = -1;
    }

    void Image::UpdateYUV(unsigned char* src0, unsigned char* src1, int w, int h, int scale) {
        int index = 0;
        for (int y = 0; y < h; y+=scale) {
            for (int x = 0; x < w; x+=scale) {
                int UVIndex = 2*(x/2) + (y/2) * w;
                int Y = src0[y*w + x] & 0xff;
                float U = (float)(src1[UVIndex + 1] & 0xff) - 128.0f;
                float V = (float)(src1[UVIndex + 0] & 0xff) - 128.0f;

                // Do the YUV -> RGB conversion
                float Yf = 1.164f*((float)Y) - 16.0f;
                int R = (int)(Yf + 1.596f*V);
                int G = (int)(Yf - 0.813f*V - 0.391f*U);
                int B = (int)(Yf            + 2.018f*U);

                // Clip rgb values to 0-255
                R = R < 0 ? 0 : R > 255 ? 255 : R;
                G = G < 0 ? 0 : G > 255 ? 255 : G;
                B = B < 0 ? 0 : B > 255 ? 255 : B;

                // Put that pixel in the buffer
                data[index++] = (unsigned char) R;
                data[index++] = (unsigned char) G;
                data[index++] = (unsigned char) B;
                data[index++] = 255;
            }
        }
    }

    void Image::UpsideDown() {
        unsigned char* temp = new unsigned char[width * height * 4];
        int i = 0;
        for (int y = 0; y < height; y++)
            for (int x = 0; x < width; x++) {
                int index = ((height - y - 1) * width + x) * 4;
                temp[i++] = data[index + 0];
                temp[i++] = data[index + 1];
                temp[i++] = data[index + 2];
                temp[i++] = data[index + 3];
            }
        delete[] data;
        data = temp;
    }

    bool Image::Write(std::string filename) {
        LOGI("Writing %s", filename.c_str());
        std::string ext = Extension(filename);
        if (ext.compare("jpg") == 0)
            return WriteJPG(filename);
        if ((ext.compare("png") == 0) || (ext.compare("edg") == 0))
            return WritePNG(filename);
        LOGE("Unsupported image type: %s", filename.c_str());
        return false;
    }

    bool Image::ReadJPG(std::string filename) {
        std::vector<unsigned char> src;
        if (!ReadFile(filename, src))
            return false;

        tjhandle jpeg = tjInitDecompress();
        if (!jpeg) {
            LOGE("tjInitDecompress failed");
            return false;
        }
        int w = 0, h = 0, sub = 0;
        bool ok = tjDecompressHeader2(jpeg, src.data(), src.size(), &w, &h, &sub) == 0;
        ok = ok && (w > 0) && (h > 0) && (w <= 32768) && (h <= 32768);
        if (ok) {
            width = w;
            height = h;
            data = new unsigned char[(size_t) w * h * 4];
            ok = tjDecompress2(jpeg, src.data(), src.size(), data, width, 0, height, TJPF_RGBA,
                               TJFLAG_FASTDCT | TJFLAG_FASTUPSAMPLE | TJFLAG_BOTTOMUP) == 0;
        }
        //tjGetErrorStr is one buffer for the whole process: read it before tjDestroy
        if (!ok)
            LOGE("Unable to decode %s: %s", filename.c_str(), tjGetErrorStr());
        tjDestroy(jpeg);
        return ok;
    }

    bool Image::ReadPNG(std::string filename) {
        //libpng's simplified API converts every PNG type (palette, gray, gray+alpha,
        //16-bit, tRNS) to 8-bit RGBA and handles setjmp internally. The old code
        //indexed gray+alpha images past the end of the buffer, ignored setjmp and
        //fopen errors, and read the palette with png_get_PLTE (review C4).
        png_image image;
        memset(&image, 0, sizeof(image));
        image.version = PNG_IMAGE_VERSION;
        if (!png_image_begin_read_from_file(&image, filename.c_str())) {
            LOGE("Unable to read %s: %s", filename.c_str(), image.message);
            return false;
        }
        if ((image.width == 0) || (image.height == 0) || (image.width > 32768) || (image.height > 32768)) {
            LOGE("Unsupported PNG size %ux%u: %s", image.width, image.height, filename.c_str());
            png_image_free(&image);
            return false;
        }
        image.format = PNG_FORMAT_RGBA;
        //16-bit files: reduce to 8 bits with the sRGB curve, as the old
        //PNG_TRANSFORM_STRIP_16 read did (without it they come out brighter)
        image.flags |= PNG_IMAGE_FLAG_16BIT_sRGB;
        width = (int) image.width;
        height = (int) image.height;
        data = new unsigned char[PNG_IMAGE_SIZE(image)];
        if (!png_image_finish_read(&image, nullptr, data, 0, nullptr)) {
            LOGE("Unable to decode %s: %s", filename.c_str(), image.message);
            png_image_free(&image);
            return false;
        }
        return true;
    }

    bool Image::WriteJPG(std::string filename) {
        tjhandle jpeg = tjInitCompress();
        if (!jpeg) {
            LOGE("tjInitCompress failed");
            return false;
        }
        unsigned long size = 0;
        unsigned char* dst = nullptr;
        bool ok = tjCompress2(jpeg, data, width, 0, height, TJPF_RGBA, &dst, &size, TJSAMP_444,
                              JPEG_QUALITY, TJFLAG_FASTDCT | TJFLAG_FASTUPSAMPLE | TJFLAG_BOTTOMUP) == 0;
        if (ok)
            ok = WriteFile(filename, dst, size);
        else
            LOGE("Unable to encode %s: %s", filename.c_str(), tjGetErrorStr());
        if (dst)
            tjFree(dst);
        tjDestroy(jpeg);
        return ok;
    }

    bool Image::WritePNG(std::string filename) {
        png_image image;
        memset(&image, 0, sizeof(image));
        image.version = PNG_IMAGE_VERSION;
        image.width = (png_uint_32) width;
        image.height = (png_uint_32) height;
        image.format = PNG_FORMAT_RGBA;
        if (!png_image_write_to_file(&image, filename.c_str(), 0, data, 0, nullptr)) {
            LOGE("Unable to write %s: %s", filename.c_str(), image.message);
            return false;
        }
        return true;
    }

    bool Image::JPG2YUV(std::string filename, unsigned char* data, int width, int height) {
        std::vector<unsigned char> src;
        if (!ReadFile(filename, src))
            return false;

        tjhandle jpeg = tjInitDecompress();
        if (!jpeg) {
            LOGE("tjInitDecompress failed");
            return false;
        }
        //decompress data
        bool ok = tjDecompressToYUV2(jpeg, src.data(), src.size(), data, width, 4, height,
                                TJFLAG_FASTDCT | TJFLAG_FASTUPSAMPLE) == 0;
        if (!ok)
            LOGE("Unable to decode %s: %s", filename.c_str(), tjGetErrorStr());
        tjDestroy(jpeg);
        if (!ok)
            return false;
        int offset, offset2, x;
        int size = width * height;
        for (int y = 0; y < height / 2; y++) {
            offset = size + y * width;
            offset2 = size + y * 2 * width;
            memcpy(data + offset, data + offset2, (size_t) width);
            for (x = 0; x < width; x += 2)
                data[offset + x] = data[size + offset2 + x];
        }
        return true;
    }

    std::vector<unsigned int> Image::TexturesToDelete() {
        std::lock_guard<std::mutex> lock(image_textureMutex);
        std::vector<unsigned int> output;
        for (long & i : image_textureToDelete)
            output.push_back((const unsigned int &) i);
        image_textureToDelete.clear();
        return output;
    }
}
