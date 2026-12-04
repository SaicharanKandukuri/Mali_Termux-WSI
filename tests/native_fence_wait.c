#include <assert.h>
#include <unistd.h>

#include "../API/Vulkan/Include/shim_dl.h"
#include "../API/EGL/Include/mali_native_fence.h"

int main(void) {
    int fds[2];
    assert(pipe(fds) == 0);
    assert(mali_fence_wait(fds[0], 0) == 0);
    assert(write(fds[1], "x", 1) == 1);
    assert(mali_fence_wait(fds[0], 0) == 1);
    close(fds[1]);
    assert(mali_fence_wait(fds[0], 0) == -1);
    close(fds[0]);
    assert(mali_fence_wait(fds[0], 0) == -1);
}
