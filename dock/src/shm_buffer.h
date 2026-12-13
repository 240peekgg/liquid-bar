#pragma once

#include <cairo.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include <cstdint>
#include <cstring>

namespace liquiddock {

struct ShmBuffer {
    wl_buffer *buffer = nullptr;
    cairo_surface_t *surface = nullptr;
    void *data = nullptr;
    size_t size = 0;
    int width = 0;
    int height = 0;
    bool busy = false;

    void destroy() {
        if (surface) {
            cairo_surface_destroy(surface);
            surface = nullptr;
        }
        if (buffer) {
            wl_buffer_destroy(buffer);
            buffer = nullptr;
        }
        if (data && data != MAP_FAILED) {
            munmap(data, size);
            data = nullptr;
        }
        size = 0;
        width = 0;
        height = 0;
        busy = false;
    }

    bool allocate(wl_shm *shm, int w, int h) {
        if (w <= 0 || h <= 0) return false;
        if (buffer && width == w && height == h) return true;
        destroy();

        int stride = w * 4;
        size_t sz = static_cast<size_t>(stride) * static_cast<size_t>(h);
        int fd = memfd_create("liquid-dock-shm", MFD_CLOEXEC);
        if (fd < 0) return false;
        if (ftruncate(fd, static_cast<off_t>(sz)) < 0) {
            close(fd);
            return false;
        }

        void *mem = mmap(nullptr, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (mem == MAP_FAILED) {
            close(fd);
            return false;
        }

        wl_shm_pool *pool = wl_shm_create_pool(shm, fd, static_cast<int32_t>(sz));
        close(fd);
        if (!pool) {
            munmap(mem, sz);
            return false;
        }

        buffer = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        if (!buffer) {
            munmap(mem, sz);
            return false;
        }

        static const wl_buffer_listener kListener = {
            .release = [](void *userData, wl_buffer *) {
                static_cast<ShmBuffer *>(userData)->busy = false;
            }
        };
        wl_buffer_add_listener(buffer, &kListener, this);

        surface = cairo_image_surface_create_for_data(
            static_cast<unsigned char *>(mem), CAIRO_FORMAT_ARGB32, w, h, stride);
        data = mem;
        size = sz;
        width = w;
        height = h;
        busy = false;
        return true;
    }
};

} // namespace liquiddock
